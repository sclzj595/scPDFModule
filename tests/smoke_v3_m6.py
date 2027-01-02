#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scChatPdf v3 M6 API smoke test (Windows, ctypes, stdlib only).

用法:
    python tests/smoke_v3_m6.py [--bin <DLL 所在目录>]

默认使用 build/qt65-mingw/bin（也可用环境变量 SCPDF_BIN_DIR 覆盖）。
覆盖范围:
  - PdfEdit_ListFormFields / FreeFormFields：4 字段枚举、类型/只读/初值、跨页/去重口径
  - PdfEdit_SetFormFieldValue：文本/复选/下拉设值、只读拒绝、未知字段、非法布尔/非法下拉
  - Undo/Redo 与 Changed 回调（reason 0 内容 / 1 undo/redo）
  - PdfEdit_RenderPage：0-based、RGBA8888、尺寸/stride、非纯白像素、异常输入
  - PdfEdit_FlattenForm：进度取消、矢量烘焙、字段清空、文字保留、Undo/Redo 恢复
  - PdfEdit_SetProgressCallback：ExportBuffer / Save / FlattenForm 取消返回 CANCELLED
  - PdfEdit_SetTool / GetTool / SetAutoPreviewRefresh / RefreshPreview
  - M6 复审：跨页同名字段 page=-1/rect 不跨页合并、扩展 AnnotStyle(fontPath/bold)、
    Changed/Progress 回调内同步 Close 后安全销毁
  - 未 Attach 预览时的 PdfModule_Preview_LoadFromMemory / PdfEdit_BindPreview 状态码
  - 保存重开：字段值持久化、展平后重开无 AcroForm/字段
"""

import argparse
import base64
import ctypes
import os
import sys
import tempfile
import zlib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN_DIR = os.path.join(REPO_ROOT, "build", "qt65-mingw", "bin")

ERR_BUF = 512
OK = 0
INVALID_ARG = -1
NOT_OPEN = -2
PERMISSION = -5
CANCELLED = -9
STATE = -11

H = ctypes.c_void_p


class Hdr(ctypes.Structure):
    _fields_ = [("structSize", ctypes.c_int), ("version", ctypes.c_int)]


class EditRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double),
                ("w", ctypes.c_double), ("h", ctypes.c_double)]


class Color(ctypes.Structure):
    _fields_ = [("r", ctypes.c_ubyte), ("g", ctypes.c_ubyte),
                ("b", ctypes.c_ubyte), ("a", ctypes.c_ubyte)]


class AnnotStyle(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("color", Color),
        ("interiorColor", Color),
        ("strokeWidthPt", ctypes.c_double),
        ("opacity", ctypes.c_double),
        ("dash", ctypes.c_int),
        ("fontSizePt", ctypes.c_double),
        ("alignment", ctypes.c_int),
        ("rotationDeg", ctypes.c_double),
    ]


class AnnotStyleExt(ctypes.Structure):
    # M6 复审追加：TEXTBOX 字体请求与 bold（尾部可选字段）
    _fields_ = AnnotStyle._fields_ + [
        ("fontPath", ctypes.c_char_p),
        ("bold", ctypes.c_int),
    ]


class FormFieldInfo(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("page", ctypes.c_int),
        ("rect", EditRect),
        ("type", ctypes.c_int),
        ("readOnly", ctypes.c_int),
        ("name", ctypes.c_char_p),
        ("value", ctypes.c_char_p),
    ]


class ImageView(ctypes.Structure):
    _fields_ = [
        ("data", ctypes.c_void_p),
        ("width", ctypes.c_int),
        ("height", ctypes.c_int),
        ("stride", ctypes.c_int),
        ("format", ctypes.c_int),
    ]


class TextHit(ctypes.Structure):
    _fields_ = [("page", ctypes.c_int), ("quadCount", ctypes.c_int),
                ("quads", ctypes.c_void_p)]


# 测试语料：PyMuPDF 生成的单页 AcroForm（fields: fullname 文本=张三 / agree 复选=Off /
# city 下拉=成都[成都,北京,上海] / ro 只读文本=LOCKED；页面文字含后三字段初值）。
FORM_PDF_Z = (
    "eNq1Vltz2jgUftev0Etm4CHRxZYvMwwzvuA20yakgYbdMjwYkKk7xM4a0U36v3Z/QH/ZHsnhEsxswuzWgG0dSef2feeIs5s4OWcXLjr7+dfPv9EZHlW5UrLA0yd8tYZJzC64d8ERYpjicvoNdTpk+PQgSZSqdFkuyE26kCvMYfaWXBZZCfM3VTlfz2TV2tfQ7nZJMKvKpKzuYU2Sy+V8NRZ6H2a0ftj1w9GPSRcuJIu5Nor4gXVjlUTlulCYkQ85qLKfd233WNs9e0L7iCJyJed5GpaPY+2HTSm2KJ2Q21KlSmJKbuWqXFczCNMyYd6klQS7dcxBUZTqlUC21sWBdbOZDNZTpUejfL6QiiRDMnwkw1a2Xi6L9F62yfVVK8vVj/MRbYMzMzW2KeYW/PTTAVcTbJNwAFoH8BlhCrmOg5Z2huJqgcl7ufwOr8OsTZIMIrrrJL0kEQmndo/6AMwN7L3Gvvb3Rd6dA4eTstj5qyWUhOlK1uKyWJBeMSvnObx8LvJ34fnnYcKc8/cklqsZ6EwLpZeuxu5hZtx/MxRdxnp8zB5MDZ5WSt4/c+9WLvKVqp5aAeiF1PWruazAn9a7kLVB4cPDUt5r9ATkSKvRnlX5gyor7NXhb33yjvi0W26G14BPSzvSNsNQk+icA4PMjW1ugNAyXaywQy6havJZUCyWmlmBzgowmFL6nCJldpIBRHSHPbrnjX/gzW/96TfgwjZJurBIuGExNyyekKtUVfnjmBkqmPtkx2ddh+C15g2EgJ0N/OSjLBbqK/YcsA/ZlOk9Ak7i8CpCfyCK/0Q7E7iSaIQKFA7Rhm/w4uDhHNVaLc071BEZkE0C2fDwG+oN0SfUA206umcDmzhNDb2lSEJV1GwettJFJffrhO3qhPkcCw9zdlqZBAPSzzJyZ+51ecAPBpgxU/e/Qztg1iZjezgxdhJQzIPvcZw2KOxAqJP/6Wja+Gulynal8yV9yGKoimmqVruSHeVFUKzyzXg/Juv/iukI976k8RQb91+QT9iHcRuKLRC78LB1IXy4PGF4VmvwNM9aVntLsGNZst9Iruir5hazGHU5EGyWq6c9fvFnfjGhgxWYe3THsP6DGpv+6oDIp0ncrbutxVy7F0T1CPpu4MSu2528lZF3L3VuejYTjabNxGlo6ZNE/NJWUZs43irErlXAEt0q6hiz+eutwjnlPK3KPQStfQTtGkHmnnyUMnLX+tiPPvTi9hYQrwmIe0JtagNS5bP0TYXp/UqoTazG+ZdY2/8Na6O2xnqTvNeQfqxkhnQzR3R7YUcIS+AMb2U2NBEzU2xlzPEaMs5pU2azhsxy3IZM2HZD5th+Q+b6zb2+1VjHmNuwyyzHashsrxEbE65oyFzXOZTBOd1Yx7nVyAv8m2zutf09GVJVmi9lpdk2yH9IwAP+JZcK10fiZTzuOG5keYKHEfd7wrddeAYR98LI8i3hR7zbCaPI4T7UeGj3/AA+lsPjMGJ2JHosisPuxLArrZQBnbvcQ2dnvX6C/gHVBnLD"
)


def load_dll(bin_dir):
    bin_dir = os.path.abspath(bin_dir)
    if not os.path.isdir(bin_dir):
        raise SystemExit(f"bin dir not found: {bin_dir}")
    dlls = [f for f in os.listdir(bin_dir)
            if f.lower().startswith("scchatpdf") and f.lower().endswith(".dll")]
    if not dlls:
        raise SystemExit(f"scChatPdf DLL not found in: {bin_dir}")
    os.chdir(bin_dir)
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(bin_dir)
    os.environ["PATH"] = bin_dir + os.pathsep + os.environ.get("PATH", "")
    return ctypes.WinDLL(os.path.join(bin_dir, dlls[0]))


def bind(dll):
    d = {}

    def fn(name, restype, argtypes):
        f = getattr(dll, name)
        f.restype = restype
        f.argtypes = argtypes
        d[name] = f

    errp = ctypes.c_char_p
    hp = ctypes.POINTER(H)
    ffn = ctypes.POINTER(ctypes.POINTER(FormFieldInfo))

    fn("PdfEdit_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_Close", None, [H])
    fn("PdfEdit_LastError", ctypes.c_int, [H, errp, ctypes.c_int])
    fn("PdfEdit_IsModified", ctypes.c_int, [H])
    fn("PdfEdit_Undo", ctypes.c_int, [H])
    fn("PdfEdit_Redo", ctypes.c_int, [H])
    fn("PdfEdit_BeginBatch", ctypes.c_int, [H, ctypes.c_char_p])
    fn("PdfEdit_EndBatch", ctypes.c_int, [H])
    fn("PdfEdit_Save", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_void_p, errp, ctypes.c_int])
    fn("PdfEdit_ExportBuffer", ctypes.c_int,
       [H, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_int),
        errp, ctypes.c_int])
    fn("PdfEdit_FreeBuffer", None, [ctypes.c_void_p])
    fn("PdfEdit_FindText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ctypes.POINTER(TextHit)), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeHits", None, [ctypes.POINTER(TextHit), ctypes.c_int])
    fn("PdfEdit_ListFormFields", ctypes.c_int, [H, ffn, ctypes.POINTER(ctypes.c_int)])
    fn("PdfEdit_FreeFormFields", None, [ctypes.POINTER(FormFieldInfo), ctypes.c_int])
    fn("PdfEdit_SetFormFieldValue", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_char_p])
    fn("PdfEdit_FlattenForm", ctypes.c_int, [H, ctypes.c_int])
    fn("PdfEdit_RenderPage", ctypes.c_int,
       [H, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ImageView), errp, ctypes.c_int])
    fn("PdfView_FreeImage", None, [ctypes.POINTER(ImageView)])
    fn("PdfEdit_BindPreview", ctypes.c_int, [H, H])
    fn("PdfEdit_SetAutoPreviewRefresh", ctypes.c_int, [H, ctypes.c_int])
    fn("PdfEdit_RefreshPreview", ctypes.c_int, [H])
    fn("PdfEdit_SetTool", ctypes.c_int, [H, ctypes.c_int, ctypes.c_void_p])
    fn("PdfEdit_GetTool", ctypes.c_int, [H])
    fn("PdfEdit_SetChangedCallback", ctypes.c_int, [H, ctypes.c_void_p, ctypes.c_void_p])
    fn("PdfEdit_SetProgressCallback", ctypes.c_int, [H, ctypes.c_void_p, ctypes.c_void_p])
    fn("PdfModule_Create", H, [])
    fn("PdfModule_Destroy", None, [H])
    fn("PdfModule_Preview_LoadFromMemory", ctypes.c_int,
       [H, ctypes.c_void_p, ctypes.c_int, errp, ctypes.c_int])
    fn("PdfModule_Preview_ReloadFromMemory", ctypes.c_int,
       [H, ctypes.c_void_p, ctypes.c_int, errp, ctypes.c_int])
    fn("PdfModule_Preview_SearchHighlight", ctypes.c_int, [H, ctypes.c_char_p])
    fn("PdfModule_Preview_SearchGetHitCount", ctypes.c_int, [H])
    fn("PdfModule_Preview_SearchGetCurrentHit", ctypes.c_int, [H])
    fn("PdfModule_Preview_SearchPrev", ctypes.c_int, [H])
    fn("PdfModule_Preview_SearchNext", ctypes.c_int, [H])
    fn("PdfModule_Preview_SearchClear", ctypes.c_int, [H])
    return d


FAIL_COUNT = 0
PASS_COUNT = 0


def check(cond, msg):
    global FAIL_COUNT, PASS_COUNT
    if cond:
        PASS_COUNT += 1
        print(f"ok: {msg}")
    else:
        FAIL_COUNT += 1
        print(f"FAIL: {msg}")


def expect_eq(actual, expected, msg):
    check(actual == expected, f"{msg} (got {actual}, want {expected})")


def open_edit(api, path):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    rc = api["PdfEdit_Open"](path.encode("utf-8"), None, ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def list_fields(api, h):
    arr = ctypes.POINTER(FormFieldInfo)()
    cnt = ctypes.c_int(0)
    rc = api["PdfEdit_ListFormFields"](h, ctypes.byref(arr), ctypes.byref(cnt))
    out = []
    if rc == OK and cnt.value > 0 and arr:
        for i in range(cnt.value):
            f = arr[i]
            out.append({
                "page": f.page,
                "type": f.type,
                "readOnly": bool(f.readOnly),
                "name": f.name.decode("utf-8", "replace") if f.name else "",
                "value": f.value.decode("utf-8", "replace") if f.value else "",
                "rect": (f.rect.x, f.rect.y, f.rect.w, f.rect.h),
            })
        api["PdfEdit_FreeFormFields"](arr, cnt.value)
    return rc, out


def field_by_name(fields, name):
    for f in fields:
        if f["name"] == name:
            return f
    return None


def find_count(api, h, text):
    hits = ctypes.POINTER(TextHit)()
    cnt = ctypes.c_int(0)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_FindText"](h, text.encode("utf-8"), -1, 0,
                                 ctypes.byref(hits), ctypes.byref(cnt), err, ERR_BUF)
    if rc == OK and hits and cnt.value > 0:
        api["PdfEdit_FreeHits"](hits, cnt.value)
    return rc, cnt.value


def export_buffer(api, h):
    p = ctypes.c_void_p()
    n = ctypes.c_int(0)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_ExportBuffer"](h, None, ctypes.byref(p), ctypes.byref(n), err, ERR_BUF)
    data = b""
    if rc == OK and p.value:
        data = ctypes.string_at(p.value, n.value)
        api["PdfEdit_FreeBuffer"](p)
    return rc, data, err.value.decode("utf-8", "replace")


def test_forms_and_callbacks(api, pdf_path, tmpdir):
    print("== test_forms_and_callbacks ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"open form pdf rc={rc} err={err}")

    rc, fields = list_fields(api, h)
    expect_eq(rc, OK, "ListFormFields rc")
    expect_eq(len(fields), 4, "form field count = 4")
    by = {f["name"]: f for f in fields}
    check("fullname" in by and by["fullname"]["type"] == 0, "fullname is text field")
    check(by.get("fullname", {}).get("value") == "张三", "fullname initial value 张三")
    check(by.get("fullname", {}).get("readOnly") is False, "fullname not readOnly")
    check(by.get("agree", {}).get("type") == 1, "agree is checkbox")
    check(by.get("agree", {}).get("value") == "Off", "agree initial Off")
    check(by.get("city", {}).get("type") == 3 and by.get("city", {}).get("value") == "成都",
          "city is combobox with 成都")
    check(by.get("ro", {}).get("readOnly") is True and by.get("ro", {}).get("value") == "LOCKED",
          "ro is readOnly LOCKED")
    for f in fields:
        check(f["page"] == 0, f"field {f['name']} page=0")
        check(f["rect"][2] > 0 and f["rect"][3] > 0, f"field {f['name']} has positive rect")

    # Changed 回调：内容变化 reason=0，undo/redo reason=1
    reasons = []
    ChangedCB = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p)
    changed_cb = ChangedCB(lambda hh, reason, ud: reasons.append(reason))
    expect_eq(api["PdfEdit_SetChangedCallback"](h, ctypes.cast(changed_cb, ctypes.c_void_p), None),
              OK, "SetChangedCallback OK")

    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"fullname", "李四".encode("utf-8")), OK,
              "set fullname 李四")
    check(api["PdfEdit_IsModified"](h) != 0, "IsModified after field set")
    rc, fields = list_fields(api, h)
    expect_eq(rc, OK, "ListFormFields after set rc")
    check(field_by_name(fields, "fullname")["value"] == "李四", "fullname value persisted 李四")
    check(0 in reasons, f"Changed reason 0 emitted by set value (reasons={reasons})")

    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"agree", b"true"), OK, "set agree true")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "agree")["value"].lower() == "yes",
          f"agree value Yes (got {field_by_name(fields, 'agree')['value']})")

    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"city", "北京".encode("utf-8")), OK,
              "set city 北京")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "city")["value"] == "北京", "city value 北京")

    # 错误分支
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"ro", b"X"), PERMISSION,
              "set readOnly field -> PERMISSION")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"no_such_field", b"X"), INVALID_ARG,
              "set unknown field -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"agree", b"maybe"), INVALID_ARG,
              "set checkbox invalid bool -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"city", "广州".encode("utf-8")), INVALID_ARG,
              "set combobox value not in options -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"", b"X"), INVALID_ARG,
              "empty field name -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, None, b"X"), INVALID_ARG,
              "fieldName=NULL -> INVALID_ARG")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "ro")["value"] == "LOCKED", "readOnly value unchanged")

    # Undo / Redo：最后一步 city 北京 -> 成都 -> 北京
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo city change")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "city")["value"] == "成都", "Undo restored city 成都")
    check(1 in reasons, f"Changed reason 1 emitted by undo (reasons={reasons})")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo city change")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "city")["value"] == "北京", "Redo restored city 北京")

    # 失败调用不得破坏 redo：Undo 到成都后执行非法 SetFormFieldValue，Redo 仍应可用
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo city before failed call")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "city")["value"] == "成都", "city back to 成都 before failed call")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"no_such_field", b"X"), INVALID_ARG,
              "failed set with redo available -> INVALID_ARG")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo survives failed SetFormFieldValue")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "city")["value"] == "北京",
          "Redo restored city 北京 after failed call")

    # 事务内字段校验失败不应结束事务批次
    expect_eq(api["PdfEdit_BeginBatch"](h, b"batch-validation"), OK, "BeginBatch for failed set")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"no_such_field", b"X"), INVALID_ARG,
              "batch unknown field -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"fullname", "王五".encode("utf-8")), OK,
              "batch valid set after failed validation OK")
    expect_eq(api["PdfEdit_EndBatch"](h), OK, "batch still active after failed validation")
    rc, fields = list_fields(api, h)
    check(field_by_name(fields, "fullname")["value"] == "王五", "batch set committed 王五")

    # 保存并重开：字段值持久化
    saved = os.path.join(tmpdir, "m6_form_fields_saved.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              f"Save form values (err={errbuf.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen saved form pdf rc={rc} err={err}")
    rc, fields = list_fields(api, h2)
    expect_eq(len(fields), 4, "reopened form field count = 4")
    check(field_by_name(fields, "fullname")["value"] == "王五", "reopened fullname 王五")
    check(field_by_name(fields, "agree")["value"].lower() == "yes", "reopened agree Yes")
    check(field_by_name(fields, "city")["value"] == "北京", "reopened city 北京")
    check(field_by_name(fields, "ro")["value"] == "LOCKED", "reopened ro LOCKED")
    api["PdfEdit_Close"](h2)


def test_render(api, pdf_path):
    print("== test_render ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for render rc={rc} err={err}")

    view = ImageView()
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 400, 300, 3, ctypes.byref(view), errbuf, ERR_BUF),
              OK, f"RenderPage 400x300 flags=3 (err={errbuf.value.decode('utf-8', 'replace')})")
    expect_eq((view.width, view.height, view.format), (400, 300, 0), "ImageView 400x300 RGBA")
    check(view.data is not None and view.stride >= 400 * 4, f"ImageView stride={view.stride}")
    if view.data:
        raw = ctypes.string_at(view.data, view.stride * view.height)
        non_white = 0
        non_zero_alpha = 0
        step = 4
        for i in range(0, min(len(raw), view.stride * view.height), step):
            if raw[i] < 250 or raw[i + 1] < 250 or raw[i + 2] < 250:
                non_white += 1
            if raw[i + 3] != 0:
                non_zero_alpha += 1
        check(non_white > 20, f"rendered buffer has non-white pixels ({non_white})")
        check(non_zero_alpha > 1000, f"rendered buffer alpha filled ({non_zero_alpha})")
    api["PdfView_FreeImage"](ctypes.byref(view))
    check(view.data is None and view.width == 0, "PdfView_FreeImage resets view")

    # 编辑后再次渲染（工作副本，不落盘）
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"fullname", "李四".encode("utf-8")), OK,
              "set field before re-render")
    v2 = ImageView()
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 200, 150, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              OK, "RenderPage after edit OK")
    expect_eq((v2.width, v2.height), (200, 150), "RenderPage after edit dims")
    api["PdfView_FreeImage"](ctypes.byref(v2))

    # 异常输入
    expect_eq(api["PdfEdit_RenderPage"](h, -1, 100, 100, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage page=-1 -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](h, 5, 100, 100, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage page out of range -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 0, 100, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage width=0 -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 100, -1, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage height=-1 -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 8193, 16, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage width=8193 over 8192 limit -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 64, 8193, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage height=8193 over 8192 limit -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](h, 0, 100, 100, 3, None, errbuf, ERR_BUF),
              INVALID_ARG, "RenderPage out=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_RenderPage"](H(None), 0, 100, 100, 3, ctypes.byref(v2), errbuf, ERR_BUF),
              NOT_OPEN, "RenderPage null handle -> NOT_OPEN")
    api["PdfEdit_Close"](h)


def test_flatten_progress_and_save(api, pdf_path, tmpdir):
    print("== test_flatten_progress_and_save ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for flatten rc={rc} err={err}")

    ProgressCB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                  ctypes.c_char_p, ctypes.c_void_p)
    state = {"cancel": False, "calls": 0, "stages": []}

    def prog_impl(done, total, stage, ud):
        state["calls"] += 1
        state["stages"].append(stage.decode("utf-8", "replace") if stage else "")
        return 1 if state["cancel"] else 0

    prog_cb = ProgressCB(prog_impl)
    expect_eq(api["PdfEdit_SetProgressCallback"](h, ctypes.cast(prog_cb, ctypes.c_void_p), None),
              OK, "SetProgressCallback OK")

    # FlattenForm 取消：进度回调返回非 0 -> CANCELLED，字段保持不变
    state["cancel"] = True
    state["calls"] = 0
    expect_eq(api["PdfEdit_FlattenForm"](h, 0), CANCELLED,
              "FlattenForm cancelled by progress -> CANCELLED")
    check(state["calls"] >= 1, f"FlattenForm progress called ({state['calls']})")
    rc, fields = list_fields(api, h)
    expect_eq(len(fields), 4, "cancelled flatten keeps 4 form fields")

    # ExportBuffer 取消
    p = ctypes.c_void_p()
    n = ctypes.c_int(0)
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    state["calls"] = 0
    expect_eq(api["PdfEdit_ExportBuffer"](h, None, ctypes.byref(p), ctypes.byref(n), errbuf, ERR_BUF),
              CANCELLED, "ExportBuffer cancelled by progress -> CANCELLED")
    check(state["calls"] >= 1, "ExportBuffer progress called")
    check(not p.value, "ExportBuffer cancelled returns null buffer")

    # Save 取消
    cancelled_path = os.path.join(tmpdir, "m6_cancelled_save.pdf")
    if os.path.exists(cancelled_path):
        os.remove(cancelled_path)
    expect_eq(api["PdfEdit_Save"](h, cancelled_path.encode("utf-8"), None, errbuf, ERR_BUF),
              CANCELLED, "Save cancelled by progress -> CANCELLED")
    check(not os.path.exists(cancelled_path), "cancelled Save does not leave output file")

    # 清掉取消回调，正常导出
    state["cancel"] = False
    expect_eq(api["PdfEdit_SetProgressCallback"](h, None, None), OK, "clear progress callback")
    rc_exp, data, e = export_buffer(api, h)
    expect_eq(rc_exp, OK, f"ExportBuffer OK after clear (err={e})")
    check(data.startswith(b"%PDF-") and len(data) > 1000, f"ExportBuffer data PDF len={len(data)}")

    # 正常展平
    expect_eq(api["PdfEdit_FlattenForm"](h, 0), OK, "FlattenForm OK")
    rc, fields = list_fields(api, h)
    expect_eq((rc, len(fields)), (OK, 0), "after FlattenForm fields = 0")
    rc, hits = find_count(api, h, "LOCKED")
    check(rc == OK and hits >= 1, f"flatten keeps searchable text LOCKED (hits={hits})")

    # Undo / Redo 展平
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo FlattenForm")
    rc, fields = list_fields(api, h)
    expect_eq(len(fields), 4, "Undo FlattenForm restores 4 fields")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo FlattenForm")
    rc, fields = list_fields(api, h)
    expect_eq(len(fields), 0, "Redo FlattenForm clears fields again")

    saved = os.path.join(tmpdir, "m6_form_flattened.pdf")
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              f"Save flattened PDF (err={errbuf.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen flattened pdf rc={rc} err={err}")
    rc, fields = list_fields(api, h2)
    expect_eq((rc, len(fields)), (OK, 0), "reopened flattened PDF has 0 form fields")
    rc, hits = find_count(api, h2, "LOCKED")
    check(rc == OK and hits >= 1, f"reopened flattened PDF text searchable (hits={hits})")
    with open(saved, "rb") as f:
        raw = f.read()
    check(b"/AcroForm" not in raw, "saved flattened PDF has no /AcroForm")
    api["PdfEdit_Close"](h2)


def test_tool_preview_and_errors(api, pdf_path, pdf_bytes):
    print("== test_tool_preview_and_errors ==")
    # 空句柄错误
    arr = ctypes.POINTER(FormFieldInfo)()
    cnt = ctypes.c_int(0)
    expect_eq(api["PdfEdit_ListFormFields"](H(None), ctypes.byref(arr), ctypes.byref(cnt)),
              NOT_OPEN, "ListFormFields null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_SetFormFieldValue"](H(None), b"a", b"b"), NOT_OPEN,
              "SetFormFieldValue null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_FlattenForm"](H(None), 0), NOT_OPEN,
              "FlattenForm null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_GetTool"](H(None)), NOT_OPEN, "GetTool null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_SetTool"](H(None), 0, None), NOT_OPEN,
              "SetTool null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_RefreshPreview"](H(None)), NOT_OPEN,
              "RefreshPreview null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_SetAutoPreviewRefresh"](H(None), 1), NOT_OPEN,
              "SetAutoPreviewRefresh null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_SetChangedCallback"](H(None), None, None), NOT_OPEN,
              "SetChangedCallback null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_SetProgressCallback"](H(None), None, None), NOT_OPEN,
              "SetProgressCallback null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_BindPreview"](H(None), H(None)), NOT_OPEN,
              "BindPreview null edit handle -> NOT_OPEN")

    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for tool/preview checks rc={rc} err={err}")

    # ListFormFields 输出参数校验
    expect_eq(api["PdfEdit_ListFormFields"](h, None, ctypes.byref(cnt)), INVALID_ARG,
              "ListFormFields out=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_ListFormFields"](h, ctypes.byref(arr), None), INVALID_ARG,
              "ListFormFields count=NULL -> INVALID_ARG")

    # 工具状态
    expect_eq(api["PdfEdit_GetTool"](h), 0, "initial tool = 0")
    expect_eq(api["PdfEdit_SetTool"](h, 2, None), OK, "SetTool HIGHLIGHT")
    expect_eq(api["PdfEdit_GetTool"](h), 2, "GetTool returns 2")
    expect_eq(api["PdfEdit_SetTool"](h, 13, None), OK, "SetTool FORM_FIELD")
    expect_eq(api["PdfEdit_GetTool"](h), 13, "GetTool returns 13")
    expect_eq(api["PdfEdit_SetTool"](h, 14, None), OK, "SetTool 14 INLINE_TEXT 合法")
    expect_eq(api["PdfEdit_SetTool"](h, 18, None), OK, "SetTool 18 FREE_TEXT 合法")
    expect_eq(api["PdfEdit_SetTool"](h, 19, None), INVALID_ARG, "SetTool 19 -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetTool"](h, -1, None), INVALID_ARG, "SetTool -1 -> INVALID_ARG")
    st = AnnotStyle()
    st.h.structSize = 8
    st.h.version = 1
    expect_eq(api["PdfEdit_SetTool"](h, 2, ctypes.byref(st)), INVALID_ARG,
              "SetTool AnnotStyle structSize too small -> INVALID_ARG")
    st.h.structSize = ctypes.sizeof(AnnotStyle)
    st.opacity = 0.5
    st.strokeWidthPt = 2.0
    expect_eq(api["PdfEdit_SetTool"](h, 2, ctypes.byref(st)), OK,
              "SetTool with valid AnnotStyle OK")
    expect_eq(api["PdfEdit_GetTool"](h), 2, "GetTool returns 2 after style set")
    ext = AnnotStyleExt()
    ext.h.structSize = ctypes.sizeof(AnnotStyleExt)
    ext.h.version = 1
    ext.fontPath = b"@document"
    ext.bold = 1
    expect_eq(api["PdfEdit_SetTool"](h, 7, ctypes.byref(ext)), OK,
              "SetTool extended AnnotStyle (fontPath/bold) OK")
    expect_eq(api["PdfEdit_GetTool"](h), 7, "GetTool returns 7 after extended style")
    expect_eq(api["PdfEdit_SetTool"](h, 2, ctypes.byref(st)), OK,
              "SetTool restore old-size AnnotStyle OK")

    # 未绑定预览 / 未 Attach 时
    expect_eq(api["PdfEdit_SetAutoPreviewRefresh"](h, 1), OK, "SetAutoPreviewRefresh OK")
    expect_eq(api["PdfEdit_SetAutoPreviewRefresh"](h, 0), OK, "SetAutoPreviewRefresh off OK")
    expect_eq(api["PdfEdit_RefreshPreview"](h), STATE, "RefreshPreview unbound -> STATE")

    core = api["PdfModule_Create"]()
    check(bool(core), "PdfModule_Create returns non-null")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_BindPreview"](h, H(None)), INVALID_ARG,
              "BindPreview preview=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_BindPreview"](h, core), STATE,
              "BindPreview without attached preview -> STATE")
    raw_buf = ctypes.create_string_buffer(pdf_bytes, len(pdf_bytes))
    raw_ptr = ctypes.cast(raw_buf, ctypes.c_void_p)
    expect_eq(api["PdfModule_Preview_LoadFromMemory"](core, raw_ptr, len(pdf_bytes), errbuf, ERR_BUF),
              STATE, "Preview_LoadFromMemory without Attach -> STATE")
    expect_eq(api["PdfModule_Preview_ReloadFromMemory"](core, raw_ptr, len(pdf_bytes), errbuf, ERR_BUF),
              STATE, "Preview_ReloadFromMemory without Attach -> STATE")
    expect_eq(api["PdfModule_Preview_LoadFromMemory"](core, raw_ptr, 0, errbuf, ERR_BUF),
              INVALID_ARG, "Preview_LoadFromMemory len=0 -> INVALID_ARG")
    expect_eq(api["PdfModule_Preview_LoadFromMemory"](H(None), raw_ptr, len(pdf_bytes), errbuf, ERR_BUF),
              INVALID_ARG, "Preview_LoadFromMemory core=NULL -> INVALID_ARG")
    # 搜索高亮/定位（v3.0 之后追加）：未 Attach 预览时安全返回
    expect_eq(api["PdfModule_Preview_SearchHighlight"](core, b"test"), 0,
              "Preview_SearchHighlight without Attach -> 0")
    expect_eq(api["PdfModule_Preview_SearchHighlight"](core, None), 0,
              "Preview_SearchHighlight query=NULL -> 0")
    expect_eq(api["PdfModule_Preview_SearchHighlight"](H(None), b"test"), 0,
              "Preview_SearchHighlight core=NULL -> 0")
    expect_eq(api["PdfModule_Preview_SearchGetHitCount"](core), 0,
              "Preview_SearchGetHitCount without Attach -> 0")
    expect_eq(api["PdfModule_Preview_SearchGetCurrentHit"](core), -1,
              "Preview_SearchGetCurrentHit without Attach -> -1")
    expect_eq(api["PdfModule_Preview_SearchNext"](core), -1,
              "Preview_SearchNext without Attach -> -1")
    expect_eq(api["PdfModule_Preview_SearchPrev"](core), -1,
              "Preview_SearchPrev without Attach -> -1")
    expect_eq(api["PdfModule_Preview_SearchClear"](core), 0,
              "Preview_SearchClear without Attach -> 0")
    api["PdfModule_Destroy"](core)
    api["PdfEdit_Close"](h)


def make_shared_field_pdf():
    """两页各有一个同名 widget：用于验证 ListFormFields page=-1 且 rect 不跨页合并。"""
    objs = {
        1: b"<< /Type /Catalog /Pages 2 0 R /AcroForm << /Fields [4 0 R 8 0 R] >> >>",
        2: b"<< /Type /Pages /Kids [3 0 R 7 0 R] /Count 2 >>",
        3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 300] /Resources << /Font << /F1 5 0 R >> >> /Annots [4 0 R] >>",
        4: b"<< /Type /Annot /Subtype /Widget /FT /Tx /T (shared) /V (one) /Rect [50 50 150 90] /P 3 0 R /DA (/Helv 12 Tf 0 g) /F 4 >>",
        5: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        7: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 500 500] /Resources << /Font << /F1 5 0 R >> >> /Annots [8 0 R] >>",
        8: b"<< /Type /Annot /Subtype /Widget /FT /Tx /T (shared) /V (one) /Rect [300 400 400 440] /P 7 0 R /DA (/Helv 12 Tf 0 g) /F 4 >>",
    }
    out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
    offs = {}
    for n in sorted(objs):
        offs[n] = len(out)
        out += f"{n} 0 obj\n".encode() + objs[n] + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 9\n0000000000 65535 f \n"
    for n in range(1, 9):
        if n in offs:
            out += f"{offs[n]:010d} 00000 n \n".encode()
        else:
            out += b"0000000000 65535 f \n"
    out += f"trailer\n<< /Size 9 /Root 1 0 R >>\nstartxref\n{xref}\n%%EOF\n".encode()
    return bytes(out)


def test_shared_field_metadata(api, tmpdir):
    print("== test_shared_field_metadata ==")
    path = os.path.join(tmpdir, "m6_shared_fields.pdf")
    with open(path, "wb") as f:
        f.write(make_shared_field_pdf())
    rc, h, err = open_edit(api, path)
    check(rc == OK and h.value, f"open shared-field pdf rc={rc} err={err}")
    rc, fields = list_fields(api, h)
    expect_eq((rc, len(fields)), (OK, 1), "cross-page same-name field dedup to 1")
    if fields:
        f = fields[0]
        expect_eq(f["page"], -1, "cross-page field page=-1")
        check(abs(f["rect"][0] - 50.0) < 0.6 and abs(f["rect"][1] - 210.0) < 0.6
              and abs(f["rect"][2] - 100.0) < 0.6 and abs(f["rect"][3] - 40.0) < 0.6,
              f"cross-page rect keeps first widget display rect (got {f['rect']})")
    expect_eq(api["PdfEdit_SetFormFieldValue"](h, b"shared", "两页都改".encode("utf-8")),
              OK, "set cross-page shared field OK")
    rc, fields = list_fields(api, h)
    check(bool(fields) and fields[0]["value"] == "两页都改", "shared field value updated")
    api["PdfEdit_Close"](h)


def test_callback_close_reentrancy(api, pdf_path, tmpdir):
    print("== test_callback_close_reentrancy ==")
    # ChangedCallback 内同步 Close：API 返回后安全销毁，且回调内后续 API 调用返回 NOT_OPEN
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"open for callback close rc={rc} err={err}")
    state = {"called": 0, "inner_rc": None, "save_rc": None, "export_rc": None}
    ChangedCB = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p)

    def on_changed(hh, reason, ud):
        state["called"] += 1
        api["PdfEdit_Close"](hh)
        state["inner_rc"] = api["PdfEdit_GetTool"](hh)
        inner_err = ctypes.create_string_buffer(ERR_BUF)
        inner_ptr = ctypes.c_void_p()
        inner_len = ctypes.c_int(0)
        state["save_rc"] = api["PdfEdit_Save"](hh, b"closed_handle_save.pdf", None,
                                               inner_err, ERR_BUF)
        state["export_rc"] = api["PdfEdit_ExportBuffer"](hh, None, ctypes.byref(inner_ptr),
                                                         ctypes.byref(inner_len),
                                                         inner_err, ERR_BUF)

    cb = ChangedCB(on_changed)
    expect_eq(api["PdfEdit_SetChangedCallback"](h, ctypes.cast(cb, ctypes.c_void_p), None),
              OK, "SetChangedCallback for close test OK")
    rc = api["PdfEdit_SetFormFieldValue"](h, b"fullname", b"callback-close")
    expect_eq(rc, OK, "SetFormFieldValue with Close in callback returns OK")
    check(state["called"] >= 1, "Changed callback called before close")
    expect_eq(state["inner_rc"], NOT_OPEN, "API after Close inside callback -> NOT_OPEN")
    expect_eq(state["save_rc"], NOT_OPEN, "Save after Close inside callback -> NOT_OPEN")
    expect_eq(state["export_rc"], NOT_OPEN, "ExportBuffer after Close inside callback -> NOT_OPEN")
    # h 已在 SetFormFieldValue 返回时销毁，后续不能再调用

    # ProgressCallback 内同步 Close：ExportBuffer 正常完成并产出缓冲
    rc, h2, err = open_edit(api, pdf_path)
    check(rc == OK and h2.value, f"open for progress close rc={rc} err={err}")
    pstate = {"called": 0}
    ProgressCB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                  ctypes.c_char_p, ctypes.c_void_p)

    def on_progress(done, total, stage, ud):
        if pstate["called"] == 0:
            pstate["called"] += 1
            api["PdfEdit_Close"](h2)
        return 0

    pcb = ProgressCB(on_progress)
    expect_eq(api["PdfEdit_SetProgressCallback"](h2, ctypes.cast(pcb, ctypes.c_void_p), None),
              OK, "SetProgressCallback for close test OK")
    out_ptr = ctypes.c_void_p()
    out_len = ctypes.c_int(0)
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_ExportBuffer"](h2, None, ctypes.byref(out_ptr), ctypes.byref(out_len),
                                     errbuf, ERR_BUF)
    expect_eq(rc, OK, f"ExportBuffer with Close in progress returns OK (err={errbuf.value!r})")
    check(out_len.value > 0 and bool(out_ptr.value), "ExportBuffer buffer valid after session closed")
    if out_ptr.value:
        api["PdfEdit_FreeBuffer"](out_ptr)
    expect_eq(pstate["called"], 1, "progress callback called once")
    # h2 已销毁，后续不能再调用


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=os.environ.get("SCPDF_BIN_DIR", DEFAULT_BIN_DIR))
    args = parser.parse_args()

    dll = load_dll(args.bin)
    api = bind(dll)

    tmpdir = os.path.join(tempfile.gettempdir(), "scpdf_测试语料_m6")
    os.makedirs(tmpdir, exist_ok=True)
    for name in ("m6_form_output.pdf", "m6_form_fields_saved.pdf", "m6_cancelled_save.pdf",
                 "m6_form_flattened.pdf"):
        p = os.path.join(tmpdir, name)
        if os.path.exists(p):
            os.remove(p)

    pdf_bytes = zlib.decompress(base64.b64decode(FORM_PDF_Z))
    pdf_path = os.path.join(tmpdir, "m6_form_output.pdf")
    with open(pdf_path, "wb") as f:
        f.write(pdf_bytes)

    test_forms_and_callbacks(api, pdf_path, tmpdir)
    test_render(api, pdf_path)
    test_flatten_progress_and_save(api, pdf_path, tmpdir)
    test_tool_preview_and_errors(api, pdf_path, pdf_bytes)
    test_shared_field_metadata(api, tmpdir)
    test_callback_close_reentrancy(api, pdf_path, tmpdir)

    print(f"\n{PASS_COUNT} passed, {FAIL_COUNT} failed")
    if FAIL_COUNT:
        sys.exit(1)
    print("ALL OK")


if __name__ == "__main__":
    main()

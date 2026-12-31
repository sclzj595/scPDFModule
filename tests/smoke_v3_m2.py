#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scChatPdf v3 M1/M2 API smoke test (Windows, ctypes, stdlib only).

用法:
    python tests/smoke_v3_m2.py [--bin <DLL 所在目录>]

默认使用 build/qt65-mingw/bin（也可用环境变量 SCPDF_BIN_DIR 覆盖）。
覆盖范围:
  - PdfView_*: Open(中文路径)/GetPageCount/GetPageInfo(structSize 校验)/
    RenderPage(尺寸上限)/FreeImage/FindText/SetEngine 热切换/OpenFromMemory
  - PdfEdit_*: Open/OpenFromMemory/GetPageInfo(MediaBox/CropBox/Rotate)/
    DeletePages/MovePage/InsertBlankPage/InsertPdf(含密码错误)/ExtractPages/
    SetCropBox/SetPageRotation/BeginBatch->EndBatch 一步撤销/CancelBatch/
    Undo/Redo 栈/SetMetadata/Save(备份+原子写)/ExportBuffer/加密与权限错误码
  - 异常输入: 损坏文件/不存在文件/越界页码/空指针/structSize 不足
"""

import argparse
import ctypes
import os
import sys
import tempfile

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN_DIR = os.path.join(REPO_ROOT, "build", "qt65-mingw", "bin")

ERR_BUF = 512
OK = 0
INVALID_ARG = -1
NOT_OPEN = -2
PASSWORD = -3
BAD_PASSWORD = -4
PERMISSION = -5
UNSUPPORTED = -6
IO = -7
CORRUPT = -8
STATE = -11

PERM_DEFAULT = (1 << 2) | (1 << 3) | (1 << 4) | (1 << 5) | (1 << 8) | (1 << 9) | (1 << 10) | (1 << 11)
PERM_NO_EDIT = PERM_DEFAULT & ~(1 << 3)

H = ctypes.c_void_p


class Hdr(ctypes.Structure):
    _fields_ = [("structSize", ctypes.c_int), ("version", ctypes.c_int)]


class EditPageInfo(ctypes.Structure):
    _fields_ = [
        ("h", Hdr), ("rotation", ctypes.c_int),
        ("widthPt", ctypes.c_double), ("heightPt", ctypes.c_double),
        ("cropX", ctypes.c_double), ("cropY", ctypes.c_double),
        ("cropWPt", ctypes.c_double), ("cropHPt", ctypes.c_double),
        ("mediaX", ctypes.c_double), ("mediaY", ctypes.c_double),
        ("mediaWPt", ctypes.c_double), ("mediaHPt", ctypes.c_double),
    ]


class ViewPageInfo(ctypes.Structure):
    _fields_ = [
        ("h", Hdr), ("rotation", ctypes.c_int),
        ("widthPt", ctypes.c_double), ("heightPt", ctypes.c_double),
        ("cropX", ctypes.c_double), ("cropY", ctypes.c_double),
        ("cropWPt", ctypes.c_double), ("cropHPt", ctypes.c_double),
    ]


class ImageView(ctypes.Structure):
    _fields_ = [
        ("data", ctypes.c_void_p), ("width", ctypes.c_int),
        ("height", ctypes.c_int), ("stride", ctypes.c_int),
        ("format", ctypes.c_int),
    ]


class Quad(ctypes.Structure):
    _fields_ = [
        ("ulx", ctypes.c_double), ("uly", ctypes.c_double),
        ("urx", ctypes.c_double), ("ury", ctypes.c_double),
        ("llx", ctypes.c_double), ("lly", ctypes.c_double),
        ("lrx", ctypes.c_double), ("lry", ctypes.c_double),
    ]


class TextHit(ctypes.Structure):
    _fields_ = [("page", ctypes.c_int), ("quadCount", ctypes.c_int),
                ("quads", ctypes.POINTER(Quad))]


class EditRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double),
                ("w", ctypes.c_double), ("h", ctypes.c_double)]


class SaveOptions(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("mode", ctypes.c_int), ("garbage", ctypes.c_int),
        ("compress", ctypes.c_int), ("compressImages", ctypes.c_int),
        ("compressFonts", ctypes.c_int), ("makeBackup", ctypes.c_int),
        ("preserveMetadata", ctypes.c_int), ("encryptMode", ctypes.c_int),
        ("userPassword", ctypes.c_char_p), ("ownerPassword", ctypes.c_char_p),
        ("permissions", ctypes.c_uint), ("linearize", ctypes.c_int),
    ]


# ---------------------------------------------------------------------------
# 最小 PDF 生成（避免仓库内放二进制测试语料）
# ---------------------------------------------------------------------------
def make_pdf(pages):
    """pages: list of dict(text, width, height, rotate=0)"""
    objs = []
    n = len(pages)
    font_id = 3 + n * 2
    kids = " ".join(f"{3 + i * 2} 0 R" for i in range(n))
    objs.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    objs.append(f"<< /Type /Pages /Kids [{kids}] /Count {n} >>".encode())
    for i, pg in enumerate(pages):
        w = pg.get("width", 612)
        h = pg.get("height", 792)
        rot = pg.get("rotate", 0)
        text = pg["text"]
        content = f"BT /F1 24 Tf 72 720 Td ({text}) Tj ET".encode()
        page_obj = (f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] "
                    f"/Resources << /Font << /F1 {font_id} 0 R >> >> "
                    f"/Contents {3 + i * 2 + 1} 0 R")
        if rot:
            page_obj += f" /Rotate {rot}"
        page_obj += " >>"
        objs.append(page_obj.encode())
        objs.append(b"<< /Length " + str(len(content)).encode() + b" >>\nstream\n"
                    + content + b"\nendstream")
    objs.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")
    out = bytearray(b"%PDF-1.4\n")
    offsets = []
    for idx, body in enumerate(objs, start=1):
        offsets.append(len(out))
        out += f"{idx} 0 obj\n".encode() + body + b"\nendobj\n"
    xref = len(out)
    out += f"xref\n0 {len(objs) + 1}\n".encode()
    out += b"0000000000 65535 f \n"
    for off in offsets:
        out += f"{off:010d} 00000 n \n".encode()
    out += (f"trailer\n<< /Size {len(objs) + 1} /Root 1 0 R >>\n"
            f"startxref\n{xref}\n%%EOF\n").encode()
    return bytes(out)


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
    fn("PdfView_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int, hp, errp, ctypes.c_int])
    fn("PdfView_OpenFromMemory", ctypes.c_int, [ctypes.c_void_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_int, hp, errp, ctypes.c_int])
    fn("PdfView_Close", None, [H])
    fn("PdfView_GetPageCount", ctypes.c_int, [H])
    fn("PdfView_GetPageInfo", ctypes.c_int, [H, ctypes.c_int, ctypes.POINTER(ViewPageInfo)])
    fn("PdfView_SetEngine", None, [H, ctypes.c_int])
    fn("PdfView_GetEngineName", ctypes.c_int, [H, errp, ctypes.c_int])
    fn("PdfView_RenderPage", ctypes.c_int, [H, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ImageView), errp, ctypes.c_int])
    fn("PdfView_FreeImage", None, [ctypes.POINTER(ImageView)])
    fn("PdfView_FindText", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.POINTER(TextHit)), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeHits", None, [ctypes.POINTER(TextHit), ctypes.c_int])

    fn("PdfEdit_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_OpenFromMemory", ctypes.c_int, [ctypes.c_void_p, ctypes.c_int, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_Close", None, [H])
    fn("PdfEdit_GetPageCount", ctypes.c_int, [H])
    fn("PdfEdit_GetPageInfo", ctypes.c_int, [H, ctypes.c_int, ctypes.POINTER(EditPageInfo)])
    fn("PdfEdit_IsModified", ctypes.c_int, [H])
    fn("PdfEdit_Undo", ctypes.c_int, [H])
    fn("PdfEdit_Redo", ctypes.c_int, [H])
    fn("PdfEdit_CanUndo", ctypes.c_int, [H])
    fn("PdfEdit_CanRedo", ctypes.c_int, [H])
    fn("PdfEdit_BeginBatch", ctypes.c_int, [H, ctypes.c_char_p])
    fn("PdfEdit_EndBatch", ctypes.c_int, [H])
    fn("PdfEdit_CancelBatch", ctypes.c_int, [H])
    fn("PdfEdit_Save", ctypes.c_int, [H, ctypes.c_char_p, ctypes.POINTER(SaveOptions), errp, ctypes.c_int])
    fn("PdfEdit_ExportBuffer", ctypes.c_int, [H, ctypes.POINTER(SaveOptions), ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeBuffer", None, [ctypes.c_void_p])
    fn("PdfEdit_DeletePages", ctypes.c_int, [H, ctypes.POINTER(ctypes.c_int), ctypes.c_int])
    fn("PdfEdit_MovePage", ctypes.c_int, [H, ctypes.c_int, ctypes.c_int])
    fn("PdfEdit_InsertBlankPage", ctypes.c_int, [H, ctypes.c_int, ctypes.c_double, ctypes.c_double])
    fn("PdfEdit_InsertPdf", ctypes.c_int, [H, ctypes.c_int, ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_int), ctypes.c_int, errp, ctypes.c_int])
    fn("PdfEdit_ExtractPages", ctypes.c_int, [H, ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_char_p, ctypes.POINTER(SaveOptions), errp, ctypes.c_int])
    fn("PdfEdit_SetCropBox", ctypes.c_int, [H, ctypes.c_int, ctypes.POINTER(EditRect)])
    fn("PdfEdit_SetPageRotation", ctypes.c_int, [H, ctypes.c_int, ctypes.c_int])
    fn("PdfEdit_SetMetadata", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_char_p])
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


def edit_page_info(api, h, page):
    info = EditPageInfo()
    info.h.structSize = ctypes.sizeof(EditPageInfo)
    info.h.version = 3
    rc = api["PdfEdit_GetPageInfo"](h, page, ctypes.byref(info))
    return rc, info


def view_page_info(api, h, page):
    info = ViewPageInfo()
    info.h.structSize = ctypes.sizeof(ViewPageInfo)
    info.h.version = 3
    rc = api["PdfView_GetPageInfo"](h, page, ctypes.byref(info))
    return rc, info


def open_edit(api, path, password=None):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    rc = api["PdfEdit_Open"](str(path).encode("utf-8"),
                             password.encode("utf-8") if password else None,
                             ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def open_view(api, path, password=None, engine=0):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    rc = api["PdfView_Open"](str(path).encode("utf-8"),
                             password.encode("utf-8") if password else None,
                             engine, ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def view_find(api, h, query, page=-1, case_sensitive=0):
    err = ctypes.create_string_buffer(ERR_BUF)
    hits = ctypes.POINTER(TextHit)()
    count = ctypes.c_int(0)
    rc = api["PdfView_FindText"](h, query.encode("utf-8"), page, case_sensitive,
                                 ctypes.byref(hits), ctypes.byref(count), err, ERR_BUF)
    result = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            result.append((hits[i].page, hits[i].quadCount))
        api["PdfEdit_FreeHits"](hits, count.value)
    return rc, result


def make_save_options(encrypt_mode=0, user_pwd=None, owner_pwd=None, permissions=PERM_DEFAULT):
    so = SaveOptions()
    so.h.structSize = ctypes.sizeof(SaveOptions)
    so.h.version = 3
    so.mode = 0
    so.garbage = 2
    so.compress = 1
    so.compressImages = 0
    so.compressFonts = 0
    so.makeBackup = 1
    so.preserveMetadata = 1
    so.encryptMode = encrypt_mode
    so.userPassword = user_pwd.encode("utf-8") if user_pwd else None
    so.ownerPassword = owner_pwd.encode("utf-8") if owner_pwd else None
    so.permissions = permissions
    so.linearize = 0
    return so


# ---------------------------------------------------------------------------
def test_view(api, pdf_path, pdf_bytes):
    print("== test_view ==")
    rc, h, err = open_view(api, pdf_path)
    check(rc == OK and h.value, f"PdfView_Open (Chinese path) rc={rc} err={err}")
    expect_eq(api["PdfView_GetPageCount"](h), 3, "PdfView_GetPageCount")

    name = ctypes.create_string_buffer(64)
    n = api["PdfView_GetEngineName"](h, name, 64)
    check(n > 0, f"PdfView_GetEngineName = {name.value.decode('utf-8', 'replace')}")

    rc, pi = view_page_info(api, h, 1)
    check(rc == OK and pi.widthPt == 600.0 and pi.heightPt == 800.0 and pi.rotation == 0,
          f"View_GetPageInfo p1 rc={rc} {pi.widthPt}x{pi.heightPt} rot={pi.rotation}")
    rc, pi = view_page_info(api, h, 2)
    check(rc == OK and pi.widthPt == 610.0 and pi.heightPt == 810.0,
          f"View_GetPageInfo p2 {pi.widthPt}x{pi.heightPt}")

    bad = ViewPageInfo()
    expect_eq(api["PdfView_GetPageInfo"](h, 1, ctypes.byref(bad)), INVALID_ARG,
              "View_GetPageInfo structSize 未填 -> INVALID_ARG")
    rc, _ = view_page_info(api, h, 0)
    expect_eq(rc, INVALID_ARG, "View_GetPageInfo page=0 越界")
    rc, _ = view_page_info(api, h, 4)
    expect_eq(rc, INVALID_ARG, "View_GetPageInfo page=4 越界")

    img = ImageView()
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfView_RenderPage"](h, 1, 120, 160, 3, ctypes.byref(img), err, ERR_BUF)
    check(rc == OK and img.data and img.width == 120 and img.height == 160 and img.stride >= 480,
          f"View_RenderPage rc={rc} {img.width}x{img.height} stride={img.stride}")
    api["PdfView_FreeImage"](ctypes.byref(img))
    check(not img.data and img.width == 0, "View_FreeImage 清零")

    rc = api["PdfView_RenderPage"](h, 1, 9000, 100, 3, ctypes.byref(img), err, ERR_BUF)
    expect_eq(rc, INVALID_ARG, "View_RenderPage 超过单边上限 -> INVALID_ARG")
    rc = api["PdfView_RenderPage"](h, 0, 100, 100, 0, ctypes.byref(img), err, ERR_BUF)
    expect_eq(rc, INVALID_ARG, "View_RenderPage page=0 越界")

    rc, hits = view_find(api, h, "Hello", -1)
    check(rc == OK and len(hits) >= 1 and hits[0][0] == 1 and hits[0][1] >= 1,
          f"View_FindText all pages -> {hits}")
    rc, hits = view_find(api, h, "Hello", 1)
    check(rc == OK and len(hits) >= 1 and all(p == 1 for p, _ in hits),
          f"View_FindText page=1 -> {hits}")
    rc, hits = view_find(api, h, "PageOne", 2)
    expect_eq(rc, OK, "View_FindText page=2 OK")
    check(len(hits) == 0, "View_FindText page=2 不命中 PageOne")
    rc, hits = view_find(api, h, "Hello", 0)
    check(rc == OK and len(hits) == 0, "View_FindText page=0 -> 0 命中")
    rc, hits = view_find(api, h, "Hello", 99)
    expect_eq(rc, INVALID_ARG, "View_FindText page=99 越界")

    # 引擎热切换（Poppler）
    api["PdfView_SetEngine"](h, 1)
    check(api["PdfView_GetPageCount"](h) == 3, "View_SetEngine(1) 热切后页数不变")
    n2 = api["PdfView_GetEngineName"](h, name, 64)
    check(n2 > 0, f"View_SetEngine 后 engine = {name.value.decode('utf-8', 'replace')}")
    rc, pi = view_page_info(api, h, 3)
    check(rc == OK and pi.widthPt == 620.0 and pi.heightPt == 820.0,
          f"热切后 View_GetPageInfo p3 {pi.widthPt}x{pi.heightPt}")
    api["PdfView_SetEngine"](h, 0)
    check(api["PdfView_GetPageCount"](h) == 3, "View_SetEngine(0) 切回 Auto")
    api["PdfView_Close"](h)

    # OpenFromMemory
    h2 = H()
    buf = ctypes.create_string_buffer(pdf_bytes, len(pdf_bytes))
    rc = api["PdfView_OpenFromMemory"](buf, len(pdf_bytes), None, 0,
                                       ctypes.byref(h2), err, ERR_BUF)
    check(rc == OK and h2.value and api["PdfView_GetPageCount"](h2) == 3,
          f"View_OpenFromMemory rc={rc}")
    rc, pi = view_page_info(api, h2, 3)
    check(rc == OK and pi.widthPt == 620.0, "View_OpenFromMemory 页信息正确")
    api["PdfView_Close"](h2)


def test_edit_core(api, pdf_path):
    print("== test_edit_core ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"PdfEdit_Open (Chinese path) rc={rc} err={err}")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "Edit_GetPageCount")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "打开后 IsModified=0")

    rc, pi = edit_page_info(api, h, 0)
    check(rc == OK and pi.mediaWPt == 600.0 and pi.mediaHPt == 800.0 and pi.rotation == 0,
          f"Edit_GetPageInfo MediaBox {pi.mediaWPt}x{pi.mediaHPt}")
    bad = EditPageInfo()
    expect_eq(api["PdfEdit_GetPageInfo"](h, 0, ctypes.byref(bad)), INVALID_ARG,
              "Edit_GetPageInfo structSize 未填 -> INVALID_ARG")
    expect_eq(edit_page_info(api, h, 3)[0], INVALID_ARG, "Edit_GetPageInfo 越界")

    # 元数据
    expect_eq(api["PdfEdit_SetMetadata"](h, b"title", "测试标题".encode("utf-8")), OK,
              "SetMetadata title(中文)")
    expect_eq(api["PdfEdit_SetMetadata"](h, b"author", b"lzj"), OK, "SetMetadata author")
    expect_eq(api["PdfEdit_SetMetadata"](h, b"unknown_key", b"x"), INVALID_ARG,
              "SetMetadata 未知 key -> INVALID_ARG")
    expect_eq(api["PdfEdit_IsModified"](h), 1, "SetMetadata 后 IsModified=1")
    check(api["PdfEdit_CanUndo"](h) == 1, "SetMetadata 后可撤销")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo SetMetadata")
    check(api["PdfEdit_Redo"](h) == OK, "Redo SetMetadata")
    expect_eq(api["PdfEdit_CanRedo"](h), 0, "Redo 后 CanRedo=0")

    # OpenFromMemory
    ed_bytes = None
    info = os.path.getsize(pdf_path)
    with open(pdf_path, "rb") as f:
        ed_bytes = f.read()
    assert len(ed_bytes) == info
    h2 = H()
    errb = ctypes.create_string_buffer(ERR_BUF)
    buf = ctypes.create_string_buffer(ed_bytes, len(ed_bytes))
    rc = api["PdfEdit_OpenFromMemory"](buf, len(ed_bytes), None, ctypes.byref(h2), errb, ERR_BUF)
    check(rc == OK and h2.value and api["PdfEdit_GetPageCount"](h2) == 3,
          f"Edit_OpenFromMemory rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    expect_eq(api["PdfEdit_InsertBlankPage"](h2, 0, 200.0, 300.0), OK, "OpenFromMemory 后插入空白页")
    expect_eq(api["PdfEdit_GetPageCount"](h2), 4, "OpenFromMemory 插入后页数=4")
    api["PdfEdit_Close"](h2)
    api["PdfEdit_Close"](h)


def test_page_ops(api, pdf_path, src_pdf):
    print("== test_page_ops ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, "PdfEdit_Open for page ops")

    # 初始宽度 [600, 610, 620]
    def widths():
        return [edit_page_info(api, h, i)[1].widthPt for i in range(api["PdfEdit_GetPageCount"](h))]

    check(widths() == [600.0, 610.0, 620.0], f"初始页顺序 {widths()}")

    # MovePage(0 -> 2) => [610, 620, 600]
    expect_eq(api["PdfEdit_MovePage"](h, 0, 2), OK, "MovePage(0,2)")
    check(widths() == [610.0, 620.0, 600.0], f"MovePage 后顺序 {widths()}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo MovePage")
    check(widths() == [600.0, 610.0, 620.0], f"Undo MovePage 恢复 {widths()}")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo MovePage")
    check(widths() == [610.0, 620.0, 600.0], "Redo MovePage 恢复移动后顺序")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo MovePage again")

    # DeletePages([0]) => 2 页；Undo/Redo
    p0 = ctypes.c_int(0)
    expect_eq(api["PdfEdit_DeletePages"](h, ctypes.byref(p0), 1), OK, "DeletePages([0])")
    expect_eq(api["PdfEdit_GetPageCount"](h), 2, "删除后页数=2")
    check(widths() == [610.0, 620.0], f"删首页后顺序 {widths()}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo DeletePages")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "Undo 删除后页数=3")
    check(widths() == [600.0, 610.0, 620.0], "Undo 删除恢复顺序")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo DeletePages")
    expect_eq(api["PdfEdit_GetPageCount"](h), 2, "Redo 删除后页数=2")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo DeletePages again")

    # 删除越界
    badp = ctypes.c_int(9)
    expect_eq(api["PdfEdit_DeletePages"](h, ctypes.byref(badp), 1), INVALID_ARG, "DeletePages 越界 -> INVALID_ARG")
    expect_eq(api["PdfEdit_MovePage"](h, 0, 99), INVALID_ARG, "MovePage 越界 -> INVALID_ARG")

    # InsertBlankPage at=1 -> [600, 300x400, 610, 620]
    expect_eq(api["PdfEdit_InsertBlankPage"](h, 1, 300.0, 400.0), OK, "InsertBlankPage(1, 300x400)")
    expect_eq(api["PdfEdit_GetPageCount"](h), 4, "插空白页后页数=4")
    check(widths() == [600.0, 300.0, 610.0, 620.0], f"插空白页后顺序 {widths()}")
    rc, pi = edit_page_info(api, h, 1)
    check(rc == OK and pi.widthPt == 300.0 and pi.heightPt == 400.0 and pi.mediaWPt == 300.0,
          "空白页尺寸 300x400")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo InsertBlankPage")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "Undo 插页后页数=3")

    # BeginBatch：删页 + 插页，EndBatch 后一步 Undo 全部还原
    expect_eq(api["PdfEdit_BeginBatch"](h, b"batch-op"), OK, "BeginBatch")
    expect_eq(api["PdfEdit_DeletePages"](h, ctypes.byref(p0), 1), OK, "批量内 DeletePages([0])")
    expect_eq(api["PdfEdit_InsertBlankPage"](h, 0, 250.0, 350.0), OK, "批量内 InsertBlankPage")
    expect_eq(api["PdfEdit_EndBatch"](h), OK, "EndBatch")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "批量后页数=3")
    check(widths() == [250.0, 610.0, 620.0], f"批量结果顺序 {widths()}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo 整批")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "Undo 批量后页数=3")
    check(widths() == [600.0, 610.0, 620.0], "Undo 批量恢复原页序")

    # CancelBatch：回滚到 Begin 前
    expect_eq(api["PdfEdit_BeginBatch"](h, b"cancel-op"), OK, "BeginBatch(cancel)")
    expect_eq(api["PdfEdit_DeletePages"](h, ctypes.byref(p0), 1), OK, "批量内删页")
    expect_eq(api["PdfEdit_GetPageCount"](h), 2, "Cancel 前页数=2")
    expect_eq(api["PdfEdit_CancelBatch"](h), OK, "CancelBatch")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "CancelBatch 回滚后页数=3")
    check(widths() == [600.0, 610.0, 620.0], "CancelBatch 恢复原页序")

    # InsertPdf（普通源 + 密码错误/正确源）
    rc_ins = api["PdfEdit_InsertPdf"](h, 3, str(src_pdf).encode("utf-8"), None, None, 0,
                                      ctypes.create_string_buffer(ERR_BUF), ERR_BUF)
    expect_eq(rc_ins, OK, "InsertPdf 尾部插入全部页")
    expect_eq(api["PdfEdit_GetPageCount"](h), 4, "InsertPdf 后页数=4")
    check(widths() == [600.0, 610.0, 620.0, 400.0], f"InsertPdf 后顺序 {widths()}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo InsertPdf")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "Undo InsertPdf 后页数=3")

    # ExtractPages（不改工作副本）
    expect_eq(api["PdfEdit_IsModified"](h), 0, "Extract 前 IsModified=0")
    out_extract = os.path.join(os.path.dirname(pdf_path), "extracted.pdf")
    idx1 = ctypes.c_int(1)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_ExtractPages"](h, ctypes.byref(idx1), 1, str(out_extract).encode("utf-8"),
                                     None, err, ERR_BUF)
    check(rc == OK and os.path.exists(out_extract),
          f"ExtractPages rc={rc} err={err.value.decode('utf-8', 'replace')}")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "Extract 后 IsModified=0")
    rc, hv, verr = open_view(api, out_extract)
    check(rc == OK and hv.value and api["PdfView_GetPageCount"](hv) == 1,
          f"提取产物可打开且 1 页 rc={rc} err={verr}")
    if hv.value:
        rc, pi = view_page_info(api, hv, 1)
        check(rc == OK and pi.widthPt == 610.0 and pi.heightPt == 810.0,
              f"提取页尺寸 610x810（实际 {pi.widthPt}x{pi.heightPt}）")
        api["PdfView_Close"](hv)
    api["PdfEdit_Close"](h)


def test_rotation_crop_batch(api, pdf_path):
    print("== test_rotation_crop_batch ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, "PdfEdit_Open for rotation/crop")

    # 旋转：p2 [610x810] -> 90° 显示 810x610
    expect_eq(api["PdfEdit_SetPageRotation"](h, 1, 90), OK, "SetPageRotation(p1, 90)")
    rc, pi = edit_page_info(api, h, 1)
    check(rc == OK and pi.rotation == 90 and pi.widthPt == 810.0 and pi.heightPt == 610.0,
          f"旋转 90 后 p2 rot={pi.rotation} {pi.widthPt}x{pi.heightPt}")
    expect_eq(api["PdfEdit_SetPageRotation"](h, 1, 180), OK, "SetPageRotation(p1, 180)")
    rc, pi = edit_page_info(api, h, 1)
    check(rc == OK and pi.rotation == 180 and pi.widthPt == 610.0 and pi.heightPt == 810.0,
          f"旋转 180 后 p2 rot={pi.rotation} {pi.widthPt}x{pi.heightPt}")
    expect_eq(api["PdfEdit_SetPageRotation"](h, 1, 45), INVALID_ARG, "非法角度 45 -> INVALID_ARG")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo 旋转(180)")
    expect_eq(edit_page_info(api, h, 1)[1].rotation, 90, "Undo 后 p2 rot=90")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo 旋转(90)")
    expect_eq(edit_page_info(api, h, 1)[1].rotation, 0, "Undo 后 p2 rot=0")

    # CropBox：p1 600x800 取显示矩形 (10,20,300,400)
    rect = EditRect(10.0, 20.0, 300.0, 400.0)
    expect_eq(api["PdfEdit_SetCropBox"](h, 0, ctypes.byref(rect)), OK, "SetCropBox(p0, 300x400)")
    rc, pi = edit_page_info(api, h, 0)
    check(rc == OK and pi.widthPt == 300.0 and pi.heightPt == 400.0,
          f"CropBox 后显示尺寸 {pi.widthPt}x{pi.heightPt}")
    check(abs(pi.cropWPt - 300.0) < 0.01 and abs(pi.cropHPt - 400.0) < 0.01,
          f"CropBox 尺寸字段 {pi.cropX},{pi.cropY},{pi.cropWPt}x{pi.cropHPt}")
    bad_rect = EditRect(0.0, 0.0, 0.0, 10.0)
    expect_eq(api["PdfEdit_SetCropBox"](h, 0, ctypes.byref(bad_rect)), INVALID_ARG,
              "CropBox 宽为 0 -> INVALID_ARG")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo SetCropBox")
    rc, pi = edit_page_info(api, h, 0)
    check(rc == OK and pi.widthPt == 600.0 and pi.heightPt == 800.0 and pi.cropWPt == 0.0,
          f"Undo CropBox 恢复 {pi.widthPt}x{pi.heightPt}")
    # 重设再重置（NULL 重置为 MediaBox）
    expect_eq(api["PdfEdit_SetCropBox"](h, 0, ctypes.byref(rect)), OK, "SetCropBox again")
    expect_eq(api["PdfEdit_SetCropBox"](h, 0, None), OK, "SetCropBox(NULL) 重置")
    rc, pi = edit_page_info(api, h, 0)
    check(rc == OK and pi.widthPt == 600.0 and pi.heightPt == 800.0 and pi.cropWPt == 0.0,
          f"重置 CropBox 后 {pi.widthPt}x{pi.heightPt}")

    # 批量：全部页旋转 90° -> EndBatch 后一次 Undo 全部还原
    n = api["PdfEdit_GetPageCount"](h)
    expect_eq(api["PdfEdit_BeginBatch"](h, b"rotate-all"), OK, "BeginBatch(rotate-all)")
    for i in range(n):
        rot = edit_page_info(api, h, i)[1].rotation
        expect_eq(api["PdfEdit_SetPageRotation"](h, i, (rot + 90) % 360), OK, f"批量旋转 p{i+1}")
    expect_eq(api["PdfEdit_EndBatch"](h), OK, "EndBatch(rotate-all)")
    rots = [edit_page_info(api, h, i)[1].rotation for i in range(n)]
    check(rots == [90, 90, 90], f"批量后旋转 {rots}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "一步 Undo 整批旋转")
    rots = [edit_page_info(api, h, i)[1].rotation for i in range(n)]
    check(rots == [0, 0, 0], f"一步 Undo 后旋转 {rots}")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo 整批旋转")
    rots = [edit_page_info(api, h, i)[1].rotation for i in range(n)]
    check(rots == [90, 90, 90], f"Redo 后旋转 {rots}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo 整批旋转（还原）")

    api["PdfEdit_Close"](h)


def test_save_export_encrypt(api, pdf_path, tmpdir):
    print("== test_save_export_encrypt ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, "PdfEdit_Open for save")

    # 改页 + 保存（目标已存在 -> .bak 备份 + 原子替换）
    expect_eq(api["PdfEdit_DeletePages"](h, ctypes.byref(ctypes.c_int(0)), 1), OK, "DeletePages 准备保存")
    out_path = os.path.join(tmpdir, "saved_out.pdf")
    with open(out_path, "wb") as f:
        f.write(b"OLD-BACKUP-CONTENT")
    errb = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_Save"](h, str(out_path).encode("utf-8"), None, errb, ERR_BUF)
    check(rc == OK and os.path.exists(out_path),
          f"Save rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    bak = out_path + ".bak"
    check(os.path.exists(bak) and open(bak, "rb").read() == b"OLD-BACKUP-CONTENT",
          "Save 生成 .bak 且内容为覆盖前文件")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "Save 后 IsModified=0")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "Save 后撤销历史清空")

    # 保存产物可被 View/Edit 重新打开，页数 2、顺序正确
    rc, hv, verr = open_view(api, out_path)
    check(rc == OK and hv.value and api["PdfView_GetPageCount"](hv) == 2,
          f"保存产物可打开（2 页）rc={rc} err={verr}")
    if hv.value:
        rc, pi = view_page_info(api, hv, 1)
        check(rc == OK and pi.widthPt == 610.0, f"保存产物 p1 宽度 610（实际 {pi.widthPt}）")
        api["PdfView_Close"](hv)
    rc2, h2, _ = open_edit(api, out_path)
    check(rc2 == OK and h2.value and api["PdfEdit_GetPageCount"](h2) == 2, "保存产物可重新进入编辑会话")
    if h2.value:
        api["PdfEdit_Close"](h2)

    # ExportBuffer：不落盘导出 -> View_OpenFromMemory 验证 -> FreeBuffer
    outData = ctypes.c_void_p()
    outLen = ctypes.c_int(0)
    rc = api["PdfEdit_ExportBuffer"](h, None, ctypes.byref(outData), ctypes.byref(outLen), errb, ERR_BUF)
    check(rc == OK and outData.value and outLen.value > 0,
          f"ExportBuffer rc={rc} len={outLen.value}")
    if rc == OK and outData.value:
        hv = H()
        rc = api["PdfView_OpenFromMemory"](outData, outLen.value, None, 0,
                                           ctypes.byref(hv), errb, ERR_BUF)
        check(rc == OK and hv.value and api["PdfView_GetPageCount"](hv) == 2,
              "ExportBuffer 产物可经 View_OpenFromMemory 打开（2 页）")
        if hv.value:
            api["PdfView_Close"](hv)
        api["PdfEdit_FreeBuffer"](outData)
    api["PdfEdit_Close"](h)

    # 加密保存（AES-256）：无密码 / 错密码 / 正确密码
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, "PdfEdit_Open for encrypt save")
    enc_path = os.path.join(tmpdir, "encrypted.pdf")
    so = make_save_options(encrypt_mode=2, user_pwd="user123", owner_pwd="owner456",
                           permissions=PERM_DEFAULT)
    rc = api["PdfEdit_Save"](h, str(enc_path).encode("utf-8"), ctypes.byref(so), errb, ERR_BUF)
    check(rc == OK and os.path.exists(enc_path),
          f"加密 Save(AES-256) rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    api["PdfEdit_Close"](h)

    rc, h, err = open_edit(api, enc_path, None)
    check(rc == PASSWORD, f"加密文档无密码 -> PASSWORD (rc={rc}, err={err})")
    rc, h, err = open_edit(api, enc_path, "wrong-pwd")
    check(rc == BAD_PASSWORD, f"加密文档错密码 -> BAD_PASSWORD (rc={rc}, err={err})")
    rc, h, err = open_edit(api, enc_path, "user123")
    check(rc == OK and h.value, f"加密文档正确密码 -> OK (rc={rc}, err={err})")
    if h.value:
        expect_eq(api["PdfEdit_GetPageCount"](h), 3, "加密文档页数=3")
        api["PdfEdit_Close"](h)
    # PdfView 也可用密码打开
    rc, hv, err = open_view(api, enc_path, "user123")
    check(rc == OK and hv.value and api["PdfView_GetPageCount"](hv) == 3,
          f"加密文档 PdfView_Open(密码) rc={rc} err={err}")
    if hv.value:
        api["PdfView_Close"](hv)
    rc, hv, err = open_view(api, enc_path, None)
    check(rc != OK and not hv.value, f"加密文档 PdfView_Open(无密码) 拒绝 rc={rc}")

    # 无编辑权限加密文档：View 可看，Edit 拒绝 PERMISSION
    no_edit_path = os.path.join(tmpdir, "no_edit_perm.pdf")
    rc, h, err = open_edit(api, pdf_path)
    so2 = make_save_options(encrypt_mode=2, user_pwd="user123", owner_pwd="owner456",
                            permissions=PERM_NO_EDIT)
    rc = api["PdfEdit_Save"](h, str(no_edit_path).encode("utf-8"), ctypes.byref(so2), errb, ERR_BUF)
    check(rc == OK and os.path.exists(no_edit_path), "保存无编辑权限加密文档")
    api["PdfEdit_Close"](h)
    rc, h, err = open_edit(api, no_edit_path, "user123")
    check(rc == PERMISSION, f"无编辑权限文档 Edit_Open -> PERMISSION (rc={rc}, err={err})")
    if h.value:
        check(False, "无编辑权限时不应返回句柄")
        api["PdfEdit_Close"](h)
    rc, hv, err = open_view(api, no_edit_path, "user123")
    check(rc == OK and hv.value and api["PdfView_GetPageCount"](hv) == 3,
          f"无编辑权限文档 PdfView 仍可只读打开 rc={rc}")
    if hv.value:
        api["PdfView_Close"](hv)

    # 带密码源文件 InsertPdf：错密码拒绝 / 正确密码成功
    rc, h, err = open_edit(api, pdf_path)
    errb = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_InsertPdf"](h, 0, str(enc_path).encode("utf-8"), b"wrong",
                                  None, 0, errb, ERR_BUF)
    expect_eq(rc, BAD_PASSWORD, "InsertPdf 源密码错误 -> BAD_PASSWORD")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "InsertPdf 失败不回改页数")
    rc = api["PdfEdit_InsertPdf"](h, 0, str(enc_path).encode("utf-8"), b"user123",
                                  None, 0, errb, ERR_BUF)
    check(rc == OK and api["PdfEdit_GetPageCount"](h) == 6,
          f"InsertPdf 加密源(正确密码) -> 6 页 rc={rc}")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo InsertPdf(加密源)")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "Undo 后 3 页")
    api["PdfEdit_Close"](h)

    # 重设加密保存成功后，后续 KEEP（默认 encryptMode=0）必须沿用上次保存的密码，而不是旧密码/报 STATE
    keep_plain = os.path.join(tmpdir, "keep_after_reset_plain.pdf")
    keep_plain2 = os.path.join(tmpdir, "keep_after_reset_plain2.pdf")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, "open plaintext for KEEP-after-reset")
    so_reset = make_save_options(encrypt_mode=2, user_pwd="keepuser1", owner_pwd="keepowner1",
                                 permissions=PERM_DEFAULT)
    rc = api["PdfEdit_Save"](h, str(keep_plain).encode("utf-8"), ctypes.byref(so_reset), errb, ERR_BUF)
    check(rc == OK, f"Save mode2 then KEEP setup rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    rc = api["PdfEdit_Save"](h, str(keep_plain2).encode("utf-8"), None, errb, ERR_BUF)
    check(rc == OK, f"Save KEEP after mode2 (plaintext source) rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    api["PdfEdit_Close"](h)
    rc, hv, err = open_edit(api, keep_plain2, "keepuser1")
    check(rc == OK and hv.value, f"KEEP after mode2 keeps new password (rc={rc} err={err})")
    if hv.value:
        api["PdfEdit_Close"](hv)
    rc, hv, _ = open_edit(api, keep_plain2, "user123")
    check(rc == BAD_PASSWORD, f"KEEP after mode2 rejects unrelated password rc={rc}")

    keep_enc = os.path.join(tmpdir, "keep_after_reset_enc.pdf")
    keep_enc2 = os.path.join(tmpdir, "keep_after_reset_enc2.pdf")
    rc, h, err = open_edit(api, enc_path, "user123")
    check(rc == OK and h.value, "open encrypted source for KEEP-after-reset")
    so_new = make_save_options(encrypt_mode=2, user_pwd="newuser2", owner_pwd="newowner2",
                               permissions=PERM_DEFAULT)
    rc = api["PdfEdit_Save"](h, str(keep_enc).encode("utf-8"), ctypes.byref(so_new), errb, ERR_BUF)
    check(rc == OK, f"Save mode2 new password on encrypted source rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    rc = api["PdfEdit_Save"](h, str(keep_enc2).encode("utf-8"), None, errb, ERR_BUF)
    check(rc == OK, f"Save KEEP after mode2 (encrypted source) rc={rc} err={errb.value.decode('utf-8', 'replace')}")
    api["PdfEdit_Close"](h)
    rc, hv, err = open_edit(api, keep_enc2, "newuser2")
    check(rc == OK and hv.value, f"KEEP after encrypted reset uses new password (rc={rc} err={err})")
    if hv.value:
        api["PdfEdit_Close"](hv)
    rc, hv, _ = open_edit(api, keep_enc2, "user123")
    check(rc == BAD_PASSWORD, f"KEEP after encrypted reset does not revert to old password rc={rc}")


def test_errors(api, tmpdir):
    print("== test_errors ==")
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    expect_eq(api["PdfEdit_Open"](None, None, ctypes.byref(h), err, ERR_BUF), INVALID_ARG,
              "Edit_Open 空路径 -> INVALID_ARG")
    expect_eq(api["PdfView_Open"](None, None, 0, ctypes.byref(h), err, ERR_BUF), INVALID_ARG,
              "View_Open 空路径 -> INVALID_ARG")
    expect_eq(api["PdfView_Open"](b"x", None, 5, ctypes.byref(h), err, ERR_BUF), INVALID_ARG,
              "View_Open 非法 engine -> INVALID_ARG")
    expect_eq(api["PdfView_GetPageCount"](None), 0, "View_GetPageCount(NULL)=0")
    expect_eq(api["PdfEdit_GetPageCount"](None), 0, "Edit_GetPageCount(NULL)=0")
    expect_eq(api["PdfView_GetPageInfo"](None, 1, ctypes.byref(ViewPageInfo())), NOT_OPEN,
              "View_GetPageInfo(NULL) -> NOT_OPEN")
    expect_eq(api["PdfEdit_GetPageCount"](None), 0, "Edit_GetPageCount(NULL) 再次")

    missing = os.path.join(tmpdir, "no_such_file.pdf")
    rc, _, _ = open_edit(api, missing)
    check(rc != OK, f"Edit_Open 不存在文件失败 rc={rc}")
    rc, _, _ = open_view(api, missing)
    check(rc != OK, f"View_Open 不存在文件失败 rc={rc}")

    corrupt_path = os.path.join(tmpdir, "corrupt.pdf")
    with open(corrupt_path, "wb") as f:
        f.write(b"this is not a valid pdf file")
    rc, _, errs = open_edit(api, corrupt_path)
    expect_eq(rc, CORRUPT, f"Edit_Open 损坏文件 -> CORRUPT (err={errs})")
    rc, _, _ = open_view(api, corrupt_path)
    check(rc != OK, f"View_Open 损坏文件失败 rc={rc}")

    # OpenFromMemory 非法参数
    rc = api["PdfEdit_OpenFromMemory"](None, 0, None, ctypes.byref(h), err, ERR_BUF)
    expect_eq(rc, INVALID_ARG, "Edit_OpenFromMemory 空参数 -> INVALID_ARG")
    rc = api["PdfView_OpenFromMemory"](None, 0, None, 0, ctypes.byref(h), err, ERR_BUF)
    expect_eq(rc, INVALID_ARG, "View_OpenFromMemory 空参数 -> INVALID_ARG")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=os.environ.get("SCPDF_BIN_DIR", DEFAULT_BIN_DIR),
                        help="directory containing scChatPdf_*.dll")
    args = parser.parse_args()

    dll = load_dll(args.bin)
    api = bind(dll)

    tmpdir = os.path.join(tempfile.gettempdir(), "scpdf_测试语料")
    os.makedirs(tmpdir, exist_ok=True)
    # 每次运行清理旧产物
    for name in ("测试文档.pdf", "插入源.pdf", "extracted.pdf",
                 "saved_out.pdf", "saved_out.pdf.bak", "encrypted.pdf", "no_edit_perm.pdf",
                 "keep_after_reset_plain.pdf", "keep_after_reset_plain2.pdf",
                 "keep_after_reset_enc.pdf", "keep_after_reset_enc2.pdf"):
        p = os.path.join(tmpdir, name)
        if os.path.exists(p):
            os.remove(p)

    pdf_bytes = make_pdf([
        {"text": "Hello PageOne", "width": 600, "height": 800},
        {"text": "Hello PageTwo", "width": 610, "height": 810},
        {"text": "PageThree Hello", "width": 620, "height": 820},
    ])
    pdf_path = os.path.join(tmpdir, "测试文档.pdf")
    with open(pdf_path, "wb") as f:
        f.write(pdf_bytes)

    src_pdf = os.path.join(tmpdir, "插入源.pdf")
    with open(src_pdf, "wb") as f:
        f.write(make_pdf([{"text": "INSERTED Page", "width": 400, "height": 500}]))

    test_view(api, pdf_path, pdf_bytes)
    test_edit_core(api, pdf_path)
    test_page_ops(api, pdf_path, src_pdf)
    test_rotation_crop_batch(api, pdf_path)
    test_save_export_encrypt(api, pdf_path, tmpdir)
    test_errors(api, tmpdir)

    print(f"\n{PASS_COUNT} passed, {FAIL_COUNT} failed")
    if FAIL_COUNT:
        sys.exit(1)
    print("ALL OK")


if __name__ == "__main__":
    main()
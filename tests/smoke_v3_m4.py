#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scChatPdf v3 M4 API smoke test (Windows, ctypes, stdlib only).

用法:
    python tests/smoke_v3_m4.py [--bin <DLL 所在目录>]

默认使用 build/qt65-mingw/bin（也可用环境变量 SCPDF_BIN_DIR 覆盖）。
覆盖范围:
  - FindText: 全部页/分页、大小写敏感/忽略、空 query、越界、0-based 页码、quad 边界
  - GetTextQuadsInRects: 整页文本行聚合、子矩形框选、/Rotate+/CropBox 旋转页、异常输入
  - PdfView_GetTextQuadsInRects: 1-based 页码、与 Edit API 结果一致性
  - 标注: AddTextMarkup(0..3)/AddTextAnnot/AddFreeText/AddInk(多笔画)/AddShape(0..3)
  - ListAnnotations/DeleteAnnotation、Undo/Redo、BeginBatch->EndBatch 一步撤销
  - Save 后重开内容仍在、/AP 与 /QuadPoints 已写入、PdfView_RenderPage 可渲染
  - 异常输入: 空指针/越界/非法 kind/shape/strokeStarts/rect/structSize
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
UNSUPPORTED = -6

H = ctypes.c_void_p


class Hdr(ctypes.Structure):
    _fields_ = [("structSize", ctypes.c_int), ("version", ctypes.c_int)]


class Point(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double)]


class EditRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double),
                ("w", ctypes.c_double), ("h", ctypes.c_double)]


class Quad(ctypes.Structure):
    _fields_ = [("ul", Point), ("ur", Point), ("ll", Point), ("lr", Point)]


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


class TextHit(ctypes.Structure):
    _fields_ = [("page", ctypes.c_int), ("quadCount", ctypes.c_int),
                ("quads", ctypes.POINTER(Quad))]


class AnnotInfo(ctypes.Structure):
    _fields_ = [("h", Hdr), ("page", ctypes.c_int), ("annotType", ctypes.c_int),
                ("rect", EditRect), ("content", ctypes.c_char_p)]


class ImageView(ctypes.Structure):
    _fields_ = [("data", ctypes.c_void_p), ("width", ctypes.c_int),
                ("height", ctypes.c_int), ("stride", ctypes.c_int),
                ("format", ctypes.c_int)]


# ---------------------------------------------------------------------------
# 最小 PDF 生成（避免仓库内放二进制测试语料）
# ---------------------------------------------------------------------------
def make_pdf(pages):
    """pages: list of dict(
        lines=[(text, x, y, font_size), ...],
        width=612, height=792, rotate=0, crop=None  # crop=(x0,y0,x1,y1)
    )"""
    n = len(pages)
    font_id = 3 + n * 2
    kids = " ".join(f"{3 + i * 2} 0 R" for i in range(n))
    objs = []
    objs.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    objs.append(f"<< /Type /Pages /Kids [{kids}] /Count {n} >>".encode())
    for i, pg in enumerate(pages):
        w = pg.get("width", 612)
        h = pg.get("height", 792)
        rot = pg.get("rotate", 0)
        crop = pg.get("crop")
        parts = []
        for (text, x, y, size) in pg.get("lines", []):
            esc = text.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
            parts.append(f"BT /F1 {size} Tf {x} {y} Td ({esc}) Tj ET")
        content = "\n".join(parts).encode("latin-1")
        page_obj = (f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] "
                    f"/Resources << /Font << /F1 {font_id} 0 R >> >> "
                    f"/Contents {3 + i * 2 + 1} 0 R")
        if crop is not None:
            page_obj += " /CropBox [{} {} {} {}]".format(*crop)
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
    qptr = ctypes.POINTER(Quad)
    hitptr = ctypes.POINTER(TextHit)
    infoptr = ctypes.POINTER(AnnotInfo)

    fn("PdfEdit_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_Close", None, [H])
    fn("PdfEdit_GetPageCount", ctypes.c_int, [H])
    fn("PdfEdit_IsModified", ctypes.c_int, [H])
    fn("PdfEdit_LastError", ctypes.c_int, [H, errp, ctypes.c_int])
    fn("PdfEdit_Undo", ctypes.c_int, [H])
    fn("PdfEdit_Redo", ctypes.c_int, [H])
    fn("PdfEdit_BeginBatch", ctypes.c_int, [H, ctypes.c_char_p])
    fn("PdfEdit_EndBatch", ctypes.c_int, [H])
    fn("PdfEdit_CancelBatch", ctypes.c_int, [H])
    fn("PdfEdit_Save", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_void_p, errp, ctypes.c_int])

    fn("PdfEdit_FindText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.POINTER(hitptr), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeHits", None, [hitptr, ctypes.c_int])
    fn("PdfEdit_GetTextQuadsInRects", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_int, ctypes.POINTER(qptr), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeQuads", None, [qptr])

    fn("PdfEdit_AddTextMarkup", ctypes.c_int,
       [H, ctypes.c_int, qptr, ctypes.c_int, ctypes.c_int, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_AddTextAnnot", ctypes.c_int,
       [H, ctypes.c_int, Point, ctypes.c_char_p, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_AddFreeText", ctypes.c_int,
       [H, ctypes.c_int, EditRect, ctypes.c_char_p, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_AddInk", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(Point), ctypes.c_int, ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_AddShape", ctypes.c_int,
       [H, ctypes.c_int, ctypes.c_int, EditRect, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_ListAnnotations", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(infoptr), ctypes.POINTER(ctypes.c_int)])
    fn("PdfEdit_FreeAnnotations", None, [infoptr, ctypes.c_int])
    fn("PdfEdit_DeleteAnnotation", ctypes.c_int, [H, ctypes.c_int, ctypes.c_int])

    fn("PdfView_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int, hp, errp, ctypes.c_int])
    fn("PdfView_Close", None, [H])
    fn("PdfView_GetTextQuadsInRects", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_int, ctypes.POINTER(qptr), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfView_FindText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.POINTER(hitptr), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfView_RenderPage", ctypes.c_int,
       [H, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ImageView), errp, ctypes.c_int])
    fn("PdfView_FreeImage", None, [ctypes.POINTER(ImageView)])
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


def make_style(**kw):
    st = AnnotStyle()
    st.h.structSize = ctypes.sizeof(AnnotStyle)
    st.h.version = 3
    for k, v in kw.items():
        setattr(st, k, v)
    return st


def open_edit(api, path):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    rc = api["PdfEdit_Open"](str(path).encode("utf-8"), None, ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def open_view(api, path, engine=0):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    rc = api["PdfView_Open"](str(path).encode("utf-8"), None, engine, ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def edit_find(api, h, query, page=-1, case_sensitive=0):
    err = ctypes.create_string_buffer(ERR_BUF)
    hits = ctypes.POINTER(TextHit)()
    count = ctypes.c_int(0)
    qbytes = query.encode("utf-8") if query is not None else None
    rc = api["PdfEdit_FindText"](h, qbytes, page, case_sensitive,
                                 ctypes.byref(hits), ctypes.byref(count), err, ERR_BUF)
    result = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            quads = []
            for q in range(hits[i].quadCount):
                quad = hits[i].quads[q]
                quads.append({
                    "ul": (quad.ul.x, quad.ul.y), "ur": (quad.ur.x, quad.ur.y),
                    "ll": (quad.ll.x, quad.ll.y), "lr": (quad.lr.x, quad.lr.y),
                })
            result.append((hits[i].page, quads))
        api["PdfEdit_FreeHits"](hits, count.value)
    return rc, result, err.value.decode("utf-8", "replace")


def quads_for_rects(api, h, page, rects):
    """rects: None 或 [(x,y,w,h), ...]；h 为 PdfEditHandle 或 PdfViewHandle。"""
    err = ctypes.create_string_buffer(ERR_BUF)
    out = ctypes.POINTER(Quad)()
    count = ctypes.c_int(0)
    if rects is None:
        arr = None
        n = 0
    else:
        arr = (EditRect * len(rects))(*[EditRect(*r) for r in rects])
        n = len(rects)
    rc = api["PdfEdit_GetTextQuadsInRects"](h, page, arr, n,
                                            ctypes.byref(out), ctypes.byref(count), err, ERR_BUF)
    result = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            q = out[i]
            result.append((q.ul.x, q.ul.y, q.lr.x, q.lr.y))
        api["PdfEdit_FreeQuads"](out)
    return rc, result, err.value.decode("utf-8", "replace")


def view_quads_for_rects(api, h, page, rects):
    err = ctypes.create_string_buffer(ERR_BUF)
    out = ctypes.POINTER(Quad)()
    count = ctypes.c_int(0)
    if rects is None:
        arr = None
        n = 0
    else:
        arr = (EditRect * len(rects))(*[EditRect(*r) for r in rects])
        n = len(rects)
    rc = api["PdfView_GetTextQuadsInRects"](h, page, arr, n,
                                            ctypes.byref(out), ctypes.byref(count), err, ERR_BUF)
    result = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            q = out[i]
            result.append((q.ul.x, q.ul.y, q.lr.x, q.lr.y))
        api["PdfEdit_FreeQuads"](out)
    return rc, result, err.value.decode("utf-8", "replace")


def full_quads(api, h, page, rects, view=False):
    """返回每个文本行完整的 4 角 [(ul,ur,ll,lr), ...]，用于校验定向 quad。"""
    err = ctypes.create_string_buffer(ERR_BUF)
    out = ctypes.POINTER(Quad)()
    count = ctypes.c_int(0)
    if rects is None:
        arr = None
        n = 0
    else:
        arr = (EditRect * len(rects))(*[EditRect(*r) for r in rects])
        n = len(rects)
    key = "PdfView_GetTextQuadsInRects" if view else "PdfEdit_GetTextQuadsInRects"
    rc = api[key](h, page, arr, n, ctypes.byref(out), ctypes.byref(count), err, ERR_BUF)
    result = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            q = out[i]
            result.append(((q.ul.x, q.ul.y), (q.ur.x, q.ur.y),
                           (q.ll.x, q.ll.y), (q.lr.x, q.lr.y)))
        api["PdfEdit_FreeQuads"](out)
    return rc, result, err.value.decode("utf-8", "replace")


def quad_bbox(points):
    xs = [p[0] for p in points]
    ys = [p[1] for p in points]
    return min(xs), min(ys), max(xs), max(ys)


def view_find(api, h, query, page=-1, case_sensitive=0):
    """PdfView_FindText：page 为 1-based（-1 全部页）。"""
    err = ctypes.create_string_buffer(ERR_BUF)
    hits = ctypes.POINTER(TextHit)()
    count = ctypes.c_int(0)
    qbytes = query.encode("utf-8") if query is not None else None
    rc = api["PdfView_FindText"](h, qbytes, page, case_sensitive,
                                 ctypes.byref(hits), ctypes.byref(count), err, ERR_BUF)
    result = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            quads = []
            for q in range(hits[i].quadCount):
                quad = hits[i].quads[q]
                quads.append({
                    "ul": (quad.ul.x, quad.ul.y), "ur": (quad.ur.x, quad.ur.y),
                    "ll": (quad.ll.x, quad.ll.y), "lr": (quad.lr.x, quad.lr.y),
                })
            result.append((hits[i].page, quads))
        api["PdfEdit_FreeHits"](hits, count.value)
    return rc, result, err.value.decode("utf-8", "replace")


def list_annots(api, h, page=-1):
    out = ctypes.POINTER(AnnotInfo)()
    count = ctypes.c_int(0)
    rc = api["PdfEdit_ListAnnotations"](h, page, ctypes.byref(out), ctypes.byref(count))
    items = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            a = out[i]
            items.append({
                "page": a.page,
                "type": a.annotType,
                "rect": (a.rect.x, a.rect.y, a.rect.w, a.rect.h),
                "content": a.content.decode("utf-8", "replace") if a.content else "",
            })
        api["PdfEdit_FreeAnnotations"](out, count.value)
    return rc, items


def bbox_of_quads(quads):
    xs = []
    ys = []
    for q in quads:
        for k in ("ul", "ur", "ll", "lr"):
            xs.append(q[k][0])
            ys.append(q[k][1])
    return min(xs), min(ys), max(xs), max(ys)


# ---------------------------------------------------------------------------
def test_find_text(api, pdf_path):
    print("== test_find_text ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"PdfEdit_Open rc={rc} err={err}")
    expect_eq(api["PdfEdit_GetPageCount"](h), 3, "PdfEdit_GetPageCount")

    rc, hits, err = edit_find(api, h, "hello", -1, 0)
    expect_eq(rc, OK, f"FindText all pages rc={rc} err={err}")
    expect_eq(len(hits), 3, "FindText 'hello' ignore-case total hits")
    expect_eq([p for p, _ in hits], [0, 0, 1], "FindText hit pages (0-based)")

    rc, hits, err = edit_find(api, h, "hello", -1, 1)
    expect_eq(rc, OK, "FindText case-sensitive rc")
    expect_eq(len(hits), 1, "FindText 'hello' case-sensitive hits")
    expect_eq(hits[0][0] if hits else -1, 0, "FindText 'hello' exact page")

    rc, hits, err = edit_find(api, h, "Hello", -1, 1)
    expect_eq(len(hits), 2, "FindText 'Hello' case-sensitive hits (page0+page1)")

    rc, hits, err = edit_find(api, h, "hello", 0, 0)
    expect_eq(len(hits), 2, "FindText page=0 filter")
    rc, hits, err = edit_find(api, h, "hello", 2, 0)
    expect_eq(rc, OK, "FindText empty page rc")
    expect_eq(len(hits), 0, "FindText empty page hits")

    rc, hits, err = edit_find(api, h, "", -1, 0)
    expect_eq(rc, OK, "FindText empty query rc")
    expect_eq(len(hits), 0, "FindText empty query hits")

    rc, hits, err = edit_find(api, h, "hello", -2, 0)
    expect_eq(rc, INVALID_ARG, "FindText page=-2 -> INVALID_ARG")
    check(len(err) > 0, f"FindText error msg returned: {err}")
    rc, hits, err = edit_find(api, h, "hello", 3, 0)
    expect_eq(rc, INVALID_ARG, "FindText page=3 -> INVALID_ARG")

    # quad 落在页面显示尺寸内
    rc, hits, err = edit_find(api, h, "Hello", 0, 1)
    check(len(hits) == 1 and len(hits[0][1]) >= 1, "FindText hit carries quads")
    if hits and hits[0][1]:
        x0, y0, x1, y1 = bbox_of_quads(hits[0][1])
        check(0 <= x0 < x1 <= 612 and 0 <= y0 < y1 <= 792,
              f"FindText quad in page0 display bounds: ({x0:.1f},{y0:.1f})-({x1:.1f},{y1:.1f})")

    # 旋转 90° + CropBox 页面：quad 在 540x360 显示范围内
    rc, hits, err = edit_find(api, h, "Hello", 1, 1)
    check(rc == OK and len(hits) == 1, f"FindText rotated page hit rc={rc} n={len(hits)}")
    if hits and hits[0][1]:
        x0, y0, x1, y1 = bbox_of_quads(hits[0][1])
        check(0 <= x0 < x1 <= 540 and 0 <= y0 < y1 <= 360,
              f"FindText rotated quad in 540x360: ({x0:.1f},{y0:.1f})-({x1:.1f},{y1:.1f})")

    api["PdfEdit_Close"](h)


def test_text_quads(api, pdf_path):
    print("== test_text_quads ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"PdfEdit_Open rc={rc} err={err}")

    rc, quads, err = quads_for_rects(api, h, 0, None)
    expect_eq(rc, OK, f"GetTextQuadsInRects whole page rc={rc} err={err}")
    expect_eq(len(quads), 2, "GetTextQuadsInRects page0 two text lines")
    for q in quads:
        check(q[0] < q[2] and q[1] < q[3], f"line quad valid bbox {q}")
        check(0 <= q[0] and q[2] <= 612 and 0 <= q[1] and q[3] <= 792,
              "line quad within page")

    # 只框第一行（y 45..90），第二行在 display y≈125..147
    rc, quads, err = quads_for_rects(api, h, 0, [(60, 45, 300, 45)])
    expect_eq(rc, OK, "GetTextQuadsInRects sub-rect rc")
    expect_eq(len(quads), 1, "GetTextQuadsInRects sub-rect hits only first line")
    if quads:
        x0, y0, x1, y1 = quads[0]
        check(45 <= y0 and y1 <= 95, f"sub-rect quad y in selection: {y0:.1f}..{y1:.1f}")

    # 旋转页：文本行 quad 应保留行方向（竖向），且四角都落在 540x360 显示范围内
    rc, fquads, err = full_quads(api, h, 1, None)
    expect_eq(rc, OK, f"GetTextQuadsInRects rotated page rc={rc} err={err}")
    expect_eq(len(fquads), 1, "rotated page one text line")
    if fquads:
        ul, ur, ll, lr = fquads[0]
        x0, y0, x1, y1 = quad_bbox(fquads[0])
        check(0 <= x0 and x1 <= 540 and 0 <= y0 and y1 <= 360,
              f"rotated line quad in 540x360: {fquads[0]}")
        # ul->ur 为行方向；旋转 90° 后行方向应接近竖直（|dy| > |dx|）
        check(abs(ur[1] - ul[1]) > abs(ur[0] - ul[0]),
              f"rotated line oriented along vertical: ul={ul} ur={ur}")
        check(abs(lr[1] - ll[1]) > abs(lr[0] - ll[0]),
              f"rotated line ll->lr oriented vertical: ll={ll} lr={lr}")

    rc, quads, err = quads_for_rects(api, h, 2, None)
    expect_eq(rc, OK, "blank page rc")
    expect_eq(len(quads), 0, "blank page 0 quads")

    rc, quads, err = quads_for_rects(api, h, 0, [(60, 45, 0, 45)])
    expect_eq(rc, INVALID_ARG, "rect w=0 -> INVALID_ARG")
    rc, quads, err = quads_for_rects(api, h, 3, None)
    expect_eq(rc, INVALID_ARG, "page=3 -> INVALID_ARG")
    rc, quads, err = quads_for_rects(api, h, -1, None)
    expect_eq(rc, INVALID_ARG, "page=-1 -> INVALID_ARG")

    # PdfView_GetTextQuadsInRects：1-based，与 Edit 一致
    vrc, vh, verr = open_view(api, pdf_path, engine=0)
    check(vrc == OK and vh.value, f"PdfView_Open rc={vrc} err={verr}")
    vrc, vquads, verr = view_quads_for_rects(api, vh, 1, None)
    expect_eq(vrc, OK, f"PdfView_GetTextQuadsInRects rc={vrc} err={verr}")
    expect_eq(len(vquads), 2, "PdfView_GetTextQuadsInRects page 1 two lines")
    rc, equads, _ = quads_for_rects(api, h, 0, None)
    if len(vquads) == len(equads) and vquads:
        same = all(abs(a - b) < 0.01 for qa, qb in zip(vquads, equads) for a, b in zip(qa, qb))
        check(same, "View/Edit GetTextQuadsInRects results match")
    vrc, vquads, _ = view_quads_for_rects(api, vh, 2, None)
    expect_eq(vrc, OK, "PdfView_GetTextQuadsInRects rotated page rc")
    expect_eq(len(vquads), 1, "PdfView_GetTextQuadsInRects rotated page one line")
    # 旋转页 View/Edit 都应返回同一条定向四边形，且落在 540x360 显示范围内
    vrc, vfquads, verr = full_quads(api, vh, 2, None, view=True)
    expect_eq(vrc, OK, f"PdfView rotated full quad rc={vrc} err={verr}")
    if vfquads and fquads:
        vx0, vy0, vx1, vy1 = quad_bbox(vfquads[0])
        check(0 <= vx0 and vx1 <= 540 and 0 <= vy0 and vy1 <= 360,
              f"View rotated quad in 540x360: {vfquads[0]}")
        same = all(abs(a[0] - b[0]) < 0.01 and abs(a[1] - b[1]) < 0.01
                   for qa, qb in zip(vfquads[0], fquads[0])
                   for a, b in zip(qa, qb))
        check(same, f"View/Edit rotated oriented quads match: view={vfquads[0]} edit={fquads[0]}")

    # PdfView_FindText 旋转页不能二次旋转（坐标不应越出页面显示范围）
    vrc, vhits, verr = view_find(api, vh, "Hello", 2, 1)
    expect_eq(vrc, OK, f"PdfView_FindText rotated page rc={vrc} err={verr}")
    expect_eq(len(vhits), 1, "PdfView_FindText rotated page one hit")
    if vhits and vhits[0][1]:
        fx0, fy0, fx1, fy1 = bbox_of_quads(vhits[0][1])
        check(0 <= fx0 < fx1 <= 540 and 0 <= fy0 < fy1 <= 360,
              f"PdfView_FindText rotated quad in 540x360: ({fx0:.1f},{fy0:.1f})-({fx1:.1f},{fy1:.1f})")

    vrc, vquads, _ = view_quads_for_rects(api, vh, 0, None)
    expect_eq(vrc, INVALID_ARG, "PdfView page=0 -> INVALID_ARG")
    vrc, vquads, _ = view_quads_for_rects(api, vh, 4, None)
    expect_eq(vrc, INVALID_ARG, "PdfView page=4 -> INVALID_ARG")
    api["PdfView_Close"](vh)
    api["PdfEdit_Close"](h)


def test_markup_and_list(api, pdf_path):
    print("== test_markup_and_list ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"PdfEdit_Open rc={rc} err={err}")

    rc, hits, err = edit_find(api, h, "Hello", -1, 1)
    check(rc == OK and len(hits) >= 1 and len(hits[0][1]) >= 1, "FindText for markup")
    q = hits[0][1][0]
    quad = Quad()
    quad.ul.x, quad.ul.y = q["ul"]
    quad.ur.x, quad.ur.y = q["ur"]
    quad.ll.x, quad.ll.y = q["ll"]
    quad.lr.x, quad.lr.y = q["lr"]
    page = hits[0][0]
    arr = (Quad * 1)(quad)

    for kind in range(4):
        rc = api["PdfEdit_AddTextMarkup"](h, page, arr, 1, kind, None)
        expect_eq(rc, OK, f"AddTextMarkup kind={kind}")

    rc, items = list_annots(api, h, page)
    expect_eq(rc, OK, "ListAnnotations page rc")
    expect_eq(len(items), 4, "ListAnnotations after 4 markups")
    expect_eq([it["type"] for it in items], [8, 9, 11, 10],
              "markup annot types Highlight/Underline/StrikeOut/Squiggly")
    for it in items:
        check(it["rect"][2] > 0 and it["rect"][3] > 0, f"annot rect positive: {it['rect']}")
        expect_eq(it["page"], page, "annot info page matches")

    expect_eq(api["PdfEdit_IsModified"](h), 1, "IsModified after annot")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo markup")
    rc, items = list_annots(api, h, page)
    expect_eq(len(items), 3, "ListAnnotations after Undo")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo markup")
    rc, items = list_annots(api, h, page)
    expect_eq(len(items), 4, "ListAnnotations after Redo")

    api["PdfEdit_Close"](h)


def test_annot_kinds(api, pdf_path):
    print("== test_annot_kinds ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"PdfEdit_Open rc={rc} err={err}")

    # 便签（中文内容往返）
    rc = api["PdfEdit_AddTextAnnot"](h, 0, Point(40, 40), "中文便签 note".encode("utf-8"), None)
    expect_eq(rc, OK, "AddTextAnnot")
    rc, items = list_annots(api, h, 0)
    check(rc == OK and len(items) == 1 and items[0]["type"] == 0, "Text annot type=0")
    if items:
        expect_eq(items[0]["content"], "中文便签 note", "Text annot content UTF-8 roundtrip")
        check(abs(items[0]["rect"][0] - 40) < 2 and abs(items[0]["rect"][1] - 40) < 2 and
              abs(items[0]["rect"][2] - 20) < 2 and abs(items[0]["rect"][3] - 20) < 2,
              f"Text annot rect ~20x20 at (40,40): {items[0]['rect']}")

    # FreeText（中文 + 字号）
    st = make_style(fontSizePt=14.0, opacity=1.0)
    rc = api["PdfEdit_AddFreeText"](h, 0, EditRect(60, 120, 220, 50), "中文 FreeText 123".encode("utf-8"), ctypes.byref(st))
    expect_eq(rc, OK, "AddFreeText")
    rc, items = list_annots(api, h, 0)
    ft = [it for it in items if it["type"] == 2]
    expect_eq(len(ft), 1, "FreeText annot type=2")
    if ft:
        expect_eq(ft[0]["content"], "中文 FreeText 123", "FreeText content UTF-8 roundtrip")
        check(ft[0]["rect"][2] > 100 and ft[0]["rect"][3] > 20, f"FreeText rect positive {ft[0]['rect']}")

    # Ink 两笔画
    pts = (Point * 7)(Point(100, 320), Point(140, 290), Point(180, 320), Point(220, 290),
                      Point(100, 360), Point(180, 380), Point(240, 350))
    starts = (ctypes.c_int * 2)(0, 4)
    rc = api["PdfEdit_AddInk"](h, 0, pts, 7, starts, 2, None)
    expect_eq(rc, OK, "AddInk 2 strokes")
    rc, items = list_annots(api, h, 0)
    ink = [it for it in items if it["type"] == 15]
    check(len(ink) == 1 and ink[0]["rect"][2] > 100 and ink[0]["rect"][3] > 40,
          f"Ink annot type=15 rect={ink[0]['rect'] if ink else None}")

    # Shape 0..3
    for shape, want in ((0, 3), (1, 3), (2, 4), (3, 5)):
        st = make_style(strokeWidthPt=2.0)
        rect = EditRect(100, 420, 160, 40) if shape <= 1 else EditRect(100, 420, 160, 80)
        rc = api["PdfEdit_AddShape"](h, 0, shape, rect, ctypes.byref(st))
        expect_eq(rc, OK, f"AddShape shape={shape}")
        rc, items = list_annots(api, h, 0)
        check(len(items) > 0 and items[-1]["type"] == want,
              f"AddShape shape={shape} -> annotType={want} (got {items[-1]['type'] if items else None})")

    # 全页列举 = 单页之和
    rc, all_items = list_annots(api, h, -1)
    rc, p0 = list_annots(api, h, 0)
    rc, p1 = list_annots(api, h, 1)
    rc, p2 = list_annots(api, h, 2)
    expect_eq(len(all_items), len(p0) + len(p1) + len(p2), "ListAnnotations all pages = sum")
    expect_eq(len(p0), 9, "page0 annot total (note+freetext+ink+4 shapes)")

    # 删除最后一个 + Undo/Redo
    n_before = len(p0)
    rc = api["PdfEdit_DeleteAnnotation"](h, 0, n_before - 1)
    expect_eq(rc, OK, "DeleteAnnotation last")
    rc, p0_after = list_annots(api, h, 0)
    expect_eq(len(p0_after), n_before - 1, "ListAnnotations after delete")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo delete")
    rc, p0_undo = list_annots(api, h, 0)
    expect_eq(len(p0_undo), n_before, "ListAnnotations after Undo delete")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo delete")
    rc, p0_redo = list_annots(api, h, 0)
    expect_eq(len(p0_redo), n_before - 1, "ListAnnotations after Redo delete")

    api["PdfEdit_Close"](h)


def test_batch_and_save(api, pdf_path, tmpdir):
    print("== test_batch_and_save ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"PdfEdit_Open rc={rc} err={err}")

    rc, hits, err = edit_find(api, h, "Hello", 0, 1)
    check(rc == OK and hits and hits[0][1], "FindText for batch")
    q = hits[0][1][0]
    quad = Quad()
    quad.ul.x, quad.ul.y = q["ul"]
    quad.ur.x, quad.ur.y = q["ur"]
    quad.ll.x, quad.ll.y = q["ll"]
    quad.lr.x, quad.lr.y = q["lr"]
    arr = (Quad * 1)(quad)

    expect_eq(api["PdfEdit_BeginBatch"](h, b"m4 batch"), OK, "BeginBatch")
    expect_eq(api["PdfEdit_AddTextMarkup"](h, 0, arr, 1, 0, None), OK, "batch AddTextMarkup")
    expect_eq(api["PdfEdit_AddTextAnnot"](h, 0, Point(300, 300), b"batch note", None), OK, "batch AddTextAnnot")
    expect_eq(api["PdfEdit_EndBatch"](h), OK, "EndBatch")
    rc, items = list_annots(api, h, 0)
    expect_eq(len(items), 2, "batch added 2 annots")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo batch")
    rc, items = list_annots(api, h, 0)
    expect_eq(len(items), 0, "Undo batch removes both annots in one step")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo batch")
    rc, items = list_annots(api, h, 0)
    expect_eq(len(items), 2, "Redo batch restores both annots")

    out_pdf = os.path.join(tmpdir, "saved_m4.pdf")
    if os.path.exists(out_pdf):
        os.remove(out_pdf)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_Save"](h, out_pdf.encode("utf-8"), None, err, ERR_BUF)
    check(rc == OK, f"PdfEdit_Save rc={rc} err={err.value.decode('utf-8', 'replace')}")
    rc, items_before = list_annots(api, h, -1)
    api["PdfEdit_Close"](h)

    with open(out_pdf, "rb") as f:
        data = f.read()
    check(b"/QuadPoints" in data, "saved pdf contains /QuadPoints")
    check(b"/AP" in data, "saved pdf contains /AP (appearance stream)")

    rc, h2, err = open_edit(api, out_pdf)
    check(rc == OK, f"reopen saved pdf rc={rc} err={err}")
    rc, items_after = list_annots(api, h2, -1)
    expect_eq(len(items_after), len(items_before), "ListAnnotations after reopen count")
    if items_after and items_before:
        check(any(it["content"] == "batch note" for it in items_after),
              "note content preserved after save/reopen")
        check(any(it["type"] == 8 for it in items_after),
              "highlight markup preserved after save/reopen")
    api["PdfEdit_Close"](h2)

    # 保存后工作副本能被 PdfView 渲染（flags bit0=含注释）
    vrc, vh, verr = open_view(api, out_pdf, engine=0)
    check(vrc == OK, f"PdfView_Open saved pdf rc={vrc} err={verr}")
    img = ImageView()
    err = ctypes.create_string_buffer(ERR_BUF)
    vrc = api["PdfView_RenderPage"](vh, 1, 200, 260, 3, ctypes.byref(img), err, ERR_BUF)
    check(vrc == OK and img.data and img.width == 200 and img.height == 260,
          f"PdfView_RenderPage saved pdf rc={vrc}")
    if vrc == OK:
        api["PdfView_FreeImage"](ctypes.byref(img))
    api["PdfView_Close"](vh)


def test_errors(api, pdf_path):
    print("== test_errors ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"PdfEdit_Open rc={rc} err={err}")

    quad0 = Quad()
    quad0.ul.x, quad0.ul.y = 10, 10
    quad0.ur.x, quad0.ur.y = 50, 10
    quad0.ll.x, quad0.ll.y = 10, 30
    quad0.lr.x, quad0.lr.y = 50, 30
    arr1 = (Quad * 1)(quad0)

    expect_eq(api["PdfEdit_AddTextMarkup"](h, 0, arr1, 1, 9, None), INVALID_ARG, "markup kind=9 -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddTextMarkup"](h, 0, None, 0, 0, None), INVALID_ARG, "markup quads=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddTextMarkup"](h, 0, arr1, 1, 0, None), OK, "markup valid baseline")

    expect_eq(api["PdfEdit_AddTextAnnot"](h, 0, Point(40, 40), None, None), INVALID_ARG, "note text=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddTextAnnot"](h, 0, Point(40, 40), b"", None), INVALID_ARG, "note text empty -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddTextAnnot"](h, 5, Point(40, 40), b"x", None), INVALID_ARG, "note page out of range -> INVALID_ARG")
    badst = make_style()
    badst.h.structSize = 4
    expect_eq(api["PdfEdit_AddTextAnnot"](h, 0, Point(40, 40), b"x", ctypes.byref(badst)), INVALID_ARG,
              "style structSize too small -> INVALID_ARG")

    expect_eq(api["PdfEdit_AddFreeText"](h, 0, EditRect(60, 120, 0, 50), b"x", None), INVALID_ARG,
              "freetext w=0 -> INVALID_ARG")

    pts = (Point * 4)(Point(10, 10), Point(20, 20), Point(30, 30), Point(40, 40))
    s0 = (ctypes.c_int * 2)(1, 2)
    expect_eq(api["PdfEdit_AddInk"](h, 0, pts, 4, s0, 2, None), INVALID_ARG,
              "ink strokeStarts[0]!=0 -> INVALID_ARG")
    s1 = (ctypes.c_int * 2)(0, 0)
    expect_eq(api["PdfEdit_AddInk"](h, 0, pts, 4, s1, 2, None), INVALID_ARG,
              "ink strokeStarts not increasing -> INVALID_ARG")
    s2 = (ctypes.c_int * 2)(0, 4)
    expect_eq(api["PdfEdit_AddInk"](h, 0, pts, 4, s2, 2, None), INVALID_ARG,
              "ink strokeStarts[1]>=pointCount -> INVALID_ARG")
    good_starts = (ctypes.c_int * 2)(0, 2)
    expect_eq(api["PdfEdit_AddInk"](h, 0, pts, 4, good_starts, 2, None), OK, "ink valid 2 strokes")

    expect_eq(api["PdfEdit_AddShape"](h, 0, 4, EditRect(10, 10, 50, 50), None), INVALID_ARG,
              "shape=4 -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddShape"](h, 0, 2, EditRect(10, 10, 0, 50), None), INVALID_ARG,
              "shape rect w=0 -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddShape"](h, 0, 0, EditRect(10, 10, 0, 0), None), INVALID_ARG,
              "line rect 0x0 -> INVALID_ARG")

    rc, before = list_annots(api, h, 0)
    expect_eq(api["PdfEdit_DeleteAnnotation"](h, 0, 999), INVALID_ARG, "delete annotIndex=999 -> INVALID_ARG")
    rc, after = list_annots(api, h, 0)
    expect_eq(len(after), len(before), "failed delete leaves annot list unchanged")
    expect_eq(api["PdfEdit_DeleteAnnotation"](h, 0, -1), INVALID_ARG, "delete annotIndex=-1 -> INVALID_ARG")
    expect_eq(api["PdfEdit_DeleteAnnotation"](h, -1, 0), INVALID_ARG, "delete page=-1 -> INVALID_ARG")

    out = ctypes.POINTER(AnnotInfo)()
    cnt = ctypes.c_int(0)
    expect_eq(api["PdfEdit_ListAnnotations"](h, 0, None, ctypes.byref(cnt)), INVALID_ARG,
              "ListAnnotations out=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_ListAnnotations"](h, -2, ctypes.byref(out), ctypes.byref(cnt)), INVALID_ARG,
              "ListAnnotations page=-2 -> INVALID_ARG")

    rc, _, err = edit_find(api, h, None, 0, 0)
    expect_eq(rc, INVALID_ARG, "FindText query=NULL -> INVALID_ARG")

    # 空句柄
    rc, _, _ = edit_find(api, H(None), "hello", 0, 0)
    expect_eq(rc, NOT_OPEN, "FindText null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_AddShape"](H(None), 0, 2, EditRect(10, 10, 50, 50), None), NOT_OPEN,
              "AddShape null handle -> NOT_OPEN")

    api["PdfEdit_Close"](h)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=os.environ.get("SCPDF_BIN_DIR", DEFAULT_BIN_DIR))
    args = parser.parse_args()

    dll = load_dll(args.bin)
    api = bind(dll)

    tmpdir = os.path.join(tempfile.gettempdir(), "scpdf_测试语料_m4")
    os.makedirs(tmpdir, exist_ok=True)
    for name in ("m4_corpus.pdf", "saved_m4.pdf"):
        p = os.path.join(tmpdir, name)
        if os.path.exists(p):
            os.remove(p)

    pdf_bytes = make_pdf([
        {"lines": [("Hello World hello", 72, 720, 24), ("Second line", 72, 650, 24)],
         "width": 612, "height": 792},
        {"lines": [("Hello", 60, 400, 20)],
         "width": 400, "height": 600, "rotate": 90, "crop": (20, 30, 380, 570)},
        {"lines": [], "width": 500, "height": 500},
    ])
    pdf_path = os.path.join(tmpdir, "m4_corpus.pdf")
    with open(pdf_path, "wb") as f:
        f.write(pdf_bytes)

    test_find_text(api, pdf_path)
    test_text_quads(api, pdf_path)
    test_markup_and_list(api, pdf_path)
    test_annot_kinds(api, pdf_path)
    test_batch_and_save(api, pdf_path, tmpdir)
    test_errors(api, pdf_path)

    print(f"\n{PASS_COUNT} passed, {FAIL_COUNT} failed")
    if FAIL_COUNT:
        sys.exit(1)
    print("ALL OK")


if __name__ == "__main__":
    main()

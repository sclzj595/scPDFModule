#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scChatPdf v3 M5 API smoke test (Windows, ctypes, stdlib only).

用法:
    python tests/smoke_v3_m5.py [--bin <DLL 所在目录>]

默认使用 build/qt65-mingw/bin（也可用环境变量 SCPDF_BIN_DIR 覆盖）。
覆盖范围:
  - PdfEdit_ResolveTextFont: 内置/近似/文档嵌入复用/跨页扫描/子集缺字 PARTIAL；令牌 @resolved:n
  - PdfEdit_AddTextBox: 内置字体、@document 复用（本页/跨页空白页）、@resolved 嵌入令牌、
    缺字整段 fallback、opacity=0 默认语义、Undo/Redo
  - PdfEdit_AddImage: 透明 PNG、keepAspect、opacity=0、非法路径/矩形
  - PdfEdit_AddWatermark: 文字水印全部页、图片水印指定页+平铺、opacity=0、文字/图片互斥校验
  - PdfEdit_AddFreeText: 中文使用嵌入/内置字体写自包含 AP，产物无 ChinaS 未嵌入字体；
    旋转 90°+CropBox 页与 AddTextBox 一并验证显示坐标落位
  - PdfEdit_FlattenAnnotations(POC): 注解消失、原文字保留、Undo/Redo 恢复、栅格位图写入；
    flags!=0 与含 Widget 表单页返回 INVALID_ARG
  - Save/ExportBuffer 字体子集化: 产物明显小于完整 11MB 字体、重开后文本可搜索
  - 异常输入: 空句柄/空指针/structSize/页码/矩形/水印互斥等
"""

import argparse
import ctypes
import os
import re
import sys
import tempfile
import zlib
import struct

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN_DIR = os.path.join(REPO_ROOT, "build", "qt65-mingw", "bin")

ERR_BUF = 512
OK = 0
INVALID_ARG = -1
NOT_OPEN = -2
IO_ERR = -7
UNSUPPORTED = -6

H = ctypes.c_void_p


class Hdr(ctypes.Structure):
    _fields_ = [("structSize", ctypes.c_int), ("version", ctypes.c_int)]


class EditRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double),
                ("w", ctypes.c_double), ("h", ctypes.c_double)]


class Color(ctypes.Structure):
    _fields_ = [("r", ctypes.c_ubyte), ("g", ctypes.c_ubyte),
                ("b", ctypes.c_ubyte), ("a", ctypes.c_ubyte)]


class TextStyle(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("fontPath", ctypes.c_char_p),
        ("fontSizePt", ctypes.c_double),
        ("color", Color),
        ("bold", ctypes.c_int),
        ("alignment", ctypes.c_int),
        ("lineHeight", ctypes.c_double),
        ("opacity", ctypes.c_double),
        ("autoWrap", ctypes.c_int),
        ("backgroundRgb", ctypes.c_int),
    ]


class WatermarkStyle(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("text", ctypes.c_char_p),
        ("imgPath", ctypes.c_char_p),
        ("fontSizePt", ctypes.c_double),
        ("color", Color),
        ("opacity", ctypes.c_double),
        ("rotationDeg", ctypes.c_double),
        ("tile", ctypes.c_int),
        ("scale", ctypes.c_double),
        ("behindContent", ctypes.c_int),
    ]


class FontMatchInfo(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("status", ctypes.c_int),
        ("coversAll", ctypes.c_int),
        ("embedded", ctypes.c_int),
        ("missingGlyphCount", ctypes.c_int),
        ("matchScore", ctypes.c_double),
        ("fontName", ctypes.c_char * 128),
        ("token", ctypes.c_char * 64),
        ("message", ctypes.c_char * 512),
    ]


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


class AnnotInfo(ctypes.Structure):
    _fields_ = [("h", Hdr), ("page", ctypes.c_int), ("annotType", ctypes.c_int),
                ("rect", EditRect), ("content", ctypes.c_char_p)]


class TextHit(ctypes.Structure):
    _fields_ = [("page", ctypes.c_int), ("quadCount", ctypes.c_int),
                ("quads", ctypes.c_void_p)]


# ---------------------------------------------------------------------------
# 最小 PDF / PNG 生成（纯标准库）
# ---------------------------------------------------------------------------
def make_pdf(pages):
    n = len(pages)
    font_id = 3 + n * 2
    kids = " ".join(f"{3 + i * 2} 0 R" for i in range(n))
    objs = []
    objs.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    objs.append(f"<< /Type /Pages /Kids [{kids}] /Count {n} >>".encode())
    for i, pg in enumerate(pages):
        w = pg.get("width", 612)
        h = pg.get("height", 792)
        parts = []
        for (text, x, y, size) in pg.get("lines", []):
            esc = text.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
            parts.append(f"BT /F1 {size} Tf {x} {y} Td ({esc}) Tj ET")
        content = "\n".join(parts).encode("latin-1")
        rot = pg.get("rotate", 0)
        crop = pg.get("crop")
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
    return build_pdf(objs)


def build_pdf(objs):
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


def make_widget_pdf():
    """含一个 AcroForm 文本域 Widget 的单页 PDF，用于校验 FlattenAnnotations 拒绝路径。"""
    content = b"BT /F1 16 Tf 60 720 Td (Widget page) Tj ET"
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R /AcroForm 5 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
         b"/Resources << /Font << /F1 6 0 R >> >> /Contents 7 0 R /Annots [4 0 R] >>"),
        (b"<< /Type /Annot /Subtype /Widget /P 3 0 R /Rect [60 120 300 160] "
         b"/FT /Tx /T (field1) /V () /DA (/Helv 0 Tf 0 g) /AP << /N 8 0 R >> >>"),
        b"<< /Fields [4 0 R] /DA (/Helv 0 Tf 0 g) /DR << /Font << /Helv 6 0 R >> >> >>",
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        b"<< /Length " + str(len(content)).encode() + b" >>\nstream\n" + content + b"\nendstream",
        b"<< /Type /XObject /Subtype /Form /BBox [0 0 240 40] /Length 0 >>\nstream\n\nendstream",
    ]
    return build_pdf(objs)


def make_png(path):
    """32x24 RGBA PNG：透明边 + 半透明蓝块 + 不透明红块，覆盖 SMask 路径。"""
    w, h = 32, 24
    rows = []
    for y in range(h):
        row = bytearray([0])
        for x in range(w):
            if 4 <= x < 28 and 4 <= y < 20:
                if x < 12:
                    row += bytes([220, 40, 40, 255])
                else:
                    row += bytes([40, 90, 220, 160])
            else:
                row += bytes([0, 0, 0, 0])
        rows.append(bytes(row))
    raw = b"".join(rows)

    def chunk(tag, body):
        return (struct.pack(">I", len(body)) + tag + body +
                struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF))

    data = (b"\x89PNG\r\n\x1a\n" +
            chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw)) +
            chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(data)


def pdf_streams(raw):
    """提取 PDF 中所有 stream 数据（FlateDecode 尽量解压），供纯标准库断言内容流。"""
    out = []
    pos = 0
    while True:
        i = raw.find(b"stream", pos)
        if i < 0:
            break
        if i >= 3 and raw[i - 3:i] == b"end":
            pos = i + 6
            continue
        d0 = raw.rfind(b"<<", max(0, i - 4096), i)
        d1 = raw.rfind(b">>", d0, i) if d0 >= 0 else -1
        dict_bytes = raw[d0:d1] if d0 >= 0 and d1 >= 0 else b""
        j = i + 6
        if raw[j:j + 2] == b"\r\n":
            j += 2
        elif raw[j:j + 1] in (b"\n", b"\r"):
            j += 1
        end = raw.find(b"endstream", j)
        if end < 0:
            break
        data = raw[j:end]
        if data.endswith(b"\r\n"):
            data = data[:-2]
        elif data.endswith(b"\n") or data.endswith(b"\r"):
            data = data[:-1]
        if b"/FlateDecode" in dict_bytes or b"/Filter" in dict_bytes:
            try:
                data = zlib.decompress(data)
            except zlib.error:
                pass
        out.append(data)
        pos = end + len(b"endstream")
    return out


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

    fn("PdfEdit_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_OpenFromMemory", ctypes.c_int,
       [ctypes.c_void_p, ctypes.c_int, ctypes.c_char_p, hp, errp, ctypes.c_int])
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
    fn("PdfEdit_ExportBuffer", ctypes.c_int,
       [H, ctypes.c_void_p, ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeBuffer", None, [ctypes.c_void_p])
    fn("PdfEdit_FindText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, ctypes.POINTER(ctypes.POINTER(TextHit)),
        ctypes.POINTER(ctypes.c_int), errp, ctypes.c_int])
    fn("PdfEdit_FreeHits", None, [ctypes.POINTER(TextHit), ctypes.c_int])
    fn("PdfEdit_AddShape", ctypes.c_int,
       [H, ctypes.c_int, ctypes.c_int, EditRect, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_ListAnnotations", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(ctypes.POINTER(AnnotInfo)), ctypes.POINTER(ctypes.c_int)])
    fn("PdfEdit_FreeAnnotations", None, [ctypes.POINTER(AnnotInfo), ctypes.c_int])
    fn("PdfEdit_AddTextBox", ctypes.c_int,
       [H, ctypes.c_int, EditRect, ctypes.c_char_p, ctypes.POINTER(TextStyle)])
    fn("PdfEdit_AddFreeText", ctypes.c_int,
       [H, ctypes.c_int, EditRect, ctypes.c_char_p, ctypes.POINTER(AnnotStyle)])
    fn("PdfEdit_ResolveTextFont", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_char_p, ctypes.c_char_p,
        ctypes.POINTER(FontMatchInfo)])
    fn("PdfEdit_AddImage", ctypes.c_int,
       [H, ctypes.c_int, EditRect, ctypes.c_char_p, ctypes.c_double, ctypes.c_int])
    fn("PdfEdit_AddWatermark", ctypes.c_int,
       [H, ctypes.POINTER(WatermarkStyle), ctypes.POINTER(ctypes.c_int), ctypes.c_int])
    fn("PdfEdit_FlattenAnnotations", ctypes.c_int,
       [H, ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_int])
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
    rc = api["PdfEdit_Open"](str(path).encode("utf-8"), None, ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def open_memory(api, data):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    buf = ctypes.create_string_buffer(data, len(data))
    rc = api["PdfEdit_OpenFromMemory"](ctypes.cast(buf, ctypes.c_void_p), len(data),
                                       None, ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def export_bytes(api, h):
    err = ctypes.create_string_buffer(ERR_BUF)
    ptr = ctypes.c_void_p()
    n = ctypes.c_int(0)
    rc = api["PdfEdit_ExportBuffer"](h, None, ctypes.byref(ptr), ctypes.byref(n), err, ERR_BUF)
    if rc != OK:
        return rc, b"", err.value.decode("utf-8", "replace")
    data = ctypes.string_at(ptr, n.value)
    api["PdfEdit_FreeBuffer"](ptr)
    return rc, data, err.value.decode("utf-8", "replace")


def edit_find(api, h, query, page=-1, case_sensitive=0):
    err = ctypes.create_string_buffer(ERR_BUF)
    hits = ctypes.POINTER(TextHit)()
    count = ctypes.c_int(0)
    qbytes = query.encode("utf-8") if query is not None else None
    rc = api["PdfEdit_FindText"](h, qbytes, page, case_sensitive,
                                 ctypes.byref(hits), ctypes.byref(count), err, ERR_BUF)
    out = []
    if rc == OK and count.value > 0:
        for i in range(count.value):
            out.append((hits[i].page, hits[i].quadCount))
        api["PdfEdit_FreeHits"](hits, count.value)
    return rc, out, err.value.decode("utf-8", "replace")


def list_annots(api, h, page=-1):
    out = ctypes.POINTER(AnnotInfo)()
    count = ctypes.c_int(0)
    rc = api["PdfEdit_ListAnnotations"](h, page, ctypes.byref(out), ctypes.byref(count))
    n = count.value if rc == OK else 0
    if rc == OK and n > 0:
        api["PdfEdit_FreeAnnotations"](out, n)
    return rc, n


def make_text_style(font=None, **kw):
    st = TextStyle()
    st.h.structSize = ctypes.sizeof(TextStyle)
    st.h.version = 3
    st.fontPath = font
    st.fontSizePt = 16.0
    st.color = Color(20, 20, 20, 255)
    st.bold = 0
    st.alignment = 0
    st.lineHeight = 1.3
    st.opacity = 1.0
    st.autoWrap = 1
    st.backgroundRgb = -1
    for k, v in kw.items():
        setattr(st, k, v)
    return st


def make_wm_style(**kw):
    st = WatermarkStyle()
    st.h.structSize = ctypes.sizeof(WatermarkStyle)
    st.h.version = 3
    st.fontSizePt = 24.0
    st.color = Color(120, 120, 120, 255)
    st.opacity = 0.3
    st.rotationDeg = -45.0
    st.tile = 0
    st.scale = 0.25
    st.behindContent = 0
    for k, v in kw.items():
        setattr(st, k, v)
    return st


def make_annot_style(**kw):
    st = AnnotStyle()
    st.h.structSize = ctypes.sizeof(AnnotStyle)
    st.h.version = 3
    st.color = Color(220, 40, 40, 255)
    st.interiorColor = Color(255, 240, 200, 255)
    st.strokeWidthPt = 1.5
    st.opacity = 1.0
    st.dash = 0
    st.fontSizePt = 14.0
    st.alignment = 0
    st.rotationDeg = 0.0
    for k, v in kw.items():
        setattr(st, k, v)
    return st


def resolve_font(api, h, page, rect, req, text):
    m = FontMatchInfo()
    m.h.structSize = ctypes.sizeof(FontMatchInfo)
    m.h.version = 3
    rptr = None
    if rect is not None:
        r = EditRect(*rect)
        rptr = ctypes.pointer(r)
    rb = req.encode("utf-8") if req is not None else None
    tb = text.encode("utf-8") if text is not None else None
    rc = api["PdfEdit_ResolveTextFont"](h, page, rptr, rb, tb, ctypes.byref(m))
    return rc, m


def decode_fixed(buf):
    return buf.split(b"\x00", 1)[0].decode("utf-8", "replace")


# ---------------------------------------------------------------------------
def test_font_and_textbox(api, pdf_path, tmpdir):
    print("== test_font_and_textbox ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"Open for M5 rc={rc} err={err}")

    # 1) 字体解析状态
    rc, m = resolve_font(api, h, 0, None, None, "你好")
    expect_eq(rc, OK, "ResolveTextFont builtin rc")
    expect_eq(m.status, 5, "ResolveTextFont NULL -> BUILTIN(5)")
    expect_eq(m.coversAll, 1, "builtin covers Chinese")
    check(decode_fixed(m.fontName).startswith("SCPDF"), f"builtin fontName={decode_fixed(m.fontName)}")
    check(decode_fixed(m.token).startswith("@resolved:"), f"resolved token={decode_fixed(m.token)}")
    check(len(decode_fixed(m.message)) > 0, "builtin message non-empty")

    rc, m_approx = resolve_font(api, h, 0, None, "@name:NoSuchFontXYZ123", "你好")
    expect_eq(rc, OK, "ResolveTextFont unknown name rc")
    expect_eq(m_approx.status, 3, "unknown name -> APPROX(3)")
    expect_eq(m_approx.coversAll, 1, "APPROX fallback covers Chinese")

    rc, m_doc = resolve_font(api, h, 0, (60, 90, 300, 50), "@document", "你好测试")
    expect_eq(rc, OK, "ResolveTextFont @document on Helvetica rc")
    check(m_doc.status in (2, 3), f"@document unembedded -> SYSTEM/APPROX (got {m_doc.status})")
    check(decode_fixed(m_doc.token).startswith("@resolved:"), "document token")

    token = decode_fixed(m.token).encode("utf-8")
    st = make_text_style(font=token)
    rc = api["PdfEdit_AddTextBox"](h, 0, EditRect(60, 100, 320, 80), "M5文本框测试你好".encode("utf-8"), ctypes.byref(st))
    expect_eq(rc, OK, "AddTextBox with @resolved token rc")
    expect_eq(api["PdfEdit_IsModified"](h), 1, "AddTextBox marks modified")

    rc = api["PdfEdit_AddTextBox"](h, 0, EditRect(60, 200, 280, 50), "默认字体默认字体AB".encode("utf-8"), None)
    expect_eq(rc, OK, "AddTextBox NULL style (builtin default) rc")

    # 2) 非法输入不污染状态
    rc0 = api["PdfEdit_AddTextBox"](h, 0, EditRect(60, 260, 0, 50), b"x", None)
    expect_eq(rc0, INVALID_ARG, "AddTextBox w=0 -> INVALID_ARG")
    rc1 = api["PdfEdit_AddTextBox"](h, 0, EditRect(60, 260, 100, 50), b"", None)
    expect_eq(rc1, INVALID_ARG, "AddTextBox empty text -> INVALID_ARG")
    rc2 = api["PdfEdit_AddTextBox"](h, 9, EditRect(60, 260, 100, 50), b"x", None)
    expect_eq(rc2, INVALID_ARG, "AddTextBox page out of range -> INVALID_ARG")
    rc3 = api["PdfEdit_AddTextBox"](h, 0, EditRect(60, 260, 100, 50), b"x", ctypes.byref(TextStyle()))
    expect_eq(rc3, INVALID_ARG, "AddTextBox style structSize=0 -> INVALID_ARG")

    # 3) Save 子集化
    saved = os.path.join(tmpdir, "m5_font_saved.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errbuf, ERR_BUF)
    expect_eq(rc, OK, f"Save font PDF rc (err={errbuf.value.decode('utf-8','replace')})")
    sz = os.path.getsize(saved)
    check(sz < 3 * 1024 * 1024, f"subsetted output size < 3MB (got {sz} bytes)")
    with open(saved, "rb") as f:
        raw = f.read()
    check(b"/FScM5_" in raw, "saved PDF has handwritten new-font resource /FScM5_")
    api["PdfEdit_Close"](h)

    # 4) 重开：文本可搜索 + 嵌入字体复用 + 缺字 PARTIAL + 整段 fallback
    rc, h2, err = open_edit(api, saved)
    check(rc == OK and h2.value, f"reopen saved PDF rc={rc} err={err}")
    rc, hits, err = edit_find(api, h2, "文本框", 0, 1)
    expect_eq(rc, OK, "FindText saved textbox rc")
    check(len(hits) >= 1, f"FindText finds added Chinese text (hits={len(hits)})")
    rc, hits, err = edit_find(api, h2, "默认字体", 0, 1)
    check(len(hits) >= 1, f"FindText finds second textbox text (hits={len(hits)})")

    rc, m_emb = resolve_font(api, h2, 0, (60, 100, 320, 80), "@document", "M5文本框测试你好")
    expect_eq(rc, OK, "ResolveTextFont embedded rc")
    expect_eq(m_emb.status, 0, "reopened saved textbox -> EMBEDDED(0)")
    expect_eq(m_emb.coversAll, 1, "embedded covers all requested chars")
    expect_eq(m_emb.embedded, 1, "embedded flag=1")
    check(decode_fixed(m_emb.message).find("完全匹配") >= 0,
          f"embedded message={decode_fixed(m_emb.message)}")

    # 4.1) @document 跨页扫描：第 2 页只有未嵌入 Helvetica，仍应复用第 1 页嵌入中文字体
    rc, m_page1 = resolve_font(api, h2, 1, None, "@document", "M5文本框测试")
    expect_eq(rc, OK, "ResolveTextFont @document page1 rc")
    expect_eq(m_page1.status, 0, "page1 @document scans doc embedded font -> EMBEDDED(0)")
    expect_eq(m_page1.embedded, 1, "page1 embedded flag=1")
    expect_eq(m_page1.coversAll, 1, "page1 embedded covers all requested chars")
    check("来源第" in decode_fixed(m_page1.message),
          f"cross-page message mentions 来源第: {decode_fixed(m_page1.message)}")

    # 4.2) 嵌入复用实际绘制：@resolved 令牌（同页本地字体字典）+ @document（跨页复制字体）
    emb_token = decode_fixed(m_emb.token).encode("utf-8")
    emb_style = make_text_style(font=emb_token)
    rc = api["PdfEdit_AddTextBox"](h2, 0, EditRect(60, 380, 300, 50),
                                   "M5文本框测试".encode("utf-8"), ctypes.byref(emb_style))
    expect_eq(rc, OK, "AddTextBox with embedded @resolved token rc")

    page1_style = make_text_style(font=b"@document")
    rc = api["PdfEdit_AddTextBox"](h2, 1, EditRect(60, 100, 300, 50),
                                   "M5文本框测试".encode("utf-8"), ctypes.byref(page1_style))
    expect_eq(rc, OK, "AddTextBox page1 @document reuses embedded font cross-page rc")

    # 4.3) opacity=0 沿用默认（1.0）语义，不报错
    st_op0 = make_text_style(font=None, opacity=0.0)
    rc = api["PdfEdit_AddTextBox"](h2, 0, EditRect(60, 450, 260, 40),
                                   "零透明文本框".encode("utf-8"), ctypes.byref(st_op0))
    expect_eq(rc, OK, "AddTextBox opacity=0 uses default OK")

    rc, m_part = resolve_font(api, h2, 0, (60, 100, 320, 80), "@document", "M5文本框测试你好龘靐")
    expect_eq(rc, OK, "ResolveTextFont partial rc")
    expect_eq(m_part.status, 1, "missing chars -> PARTIAL(1)")
    expect_eq(m_part.embedded, 0, "PARTIAL is not pure embedded reuse")
    check(m_part.missingGlyphCount >= 2, f"missingGlyphCount={m_part.missingGlyphCount} >= 2")
    check("部分可用" in decode_fixed(m_part.message), "partial message mentions 部分可用")

    doc_style = make_text_style(font=b"@document")
    rc = api["PdfEdit_AddTextBox"](h2, 0, EditRect(60, 290, 320, 80),
                                   "缺字龘靐整段兜底".encode("utf-8"), ctypes.byref(doc_style))
    expect_eq(rc, OK, "AddTextBox @document with missing chars falls back OK")
    out = os.path.join(tmpdir, "m5_reuse_fallback.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h2, out.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              "Save fallback PDF")
    api["PdfEdit_Close"](h2)

    rc, h3, err = open_edit(api, out)
    check(rc == OK, f"reopen fallback PDF rc={rc} err={err}")
    rc, hits, err = edit_find(api, h3, "龘靐", 0, 1)
    check(len(hits) >= 1, f"fallback text 龘靐 searchable after save (hits={len(hits)})")
    rc, hits, err = edit_find(api, h3, "M5文本框测试", -1, 1)
    check(any(p == 0 for p, _ in hits), "embedded reuse @resolved text searchable on page0")
    check(any(p == 1 for p, _ in hits), f"cross-page @document reuse text searchable on page1 (hits={len(hits)})")
    rc, hits, err = edit_find(api, h3, "零透明", -1, 1)
    check(len(hits) >= 1, f"opacity=0 default textbox saved/searched (hits={len(hits)})")
    api["PdfEdit_Close"](h3)

    # 5) Undo / Redo / ExportBuffer / OpenFromMemory
    rc, h4, err = open_edit(api, pdf_path)
    check(rc == OK, "open fresh for undo")
    rc = api["PdfEdit_AddTextBox"](h4, 0, EditRect(60, 100, 260, 50), "撤销重做测试".encode("utf-8"), None)
    expect_eq(rc, OK, "AddTextBox before undo")
    expect_eq(api["PdfEdit_Undo"](h4), OK, "Undo textbox")
    rc, data, err = export_bytes(api, h4)
    expect_eq(rc, OK, "ExportBuffer after undo")
    rc, hu, _ = open_memory(api, data)
    check(rc == OK, "OpenFromMemory after undo")
    rc, hits, _ = edit_find(api, hu, "撤销重做", 0, 1)
    expect_eq(len(hits), 0, "Undo removed text from exported PDF")
    api["PdfEdit_Close"](hu)

    expect_eq(api["PdfEdit_Redo"](h4), OK, "Redo textbox")
    rc, data, err = export_bytes(api, h4)
    expect_eq(rc, OK, "ExportBuffer after redo")
    rc, hr, _ = open_memory(api, data)
    check(rc == OK, "OpenFromMemory after redo")
    rc, hits, _ = edit_find(api, hr, "撤销重做", 0, 1)
    check(len(hits) >= 1, f"Redo restored text (hits={len(hits)})")
    api["PdfEdit_Close"](hr)
    api["PdfEdit_Close"](h4)


def test_image_watermark(api, pdf_path, png_path, tmpdir):
    print("== test_image_watermark ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for image/watermark rc={rc} err={err}")

    rc = api["PdfEdit_AddImage"](h, 0, EditRect(60, 260, 120, 120), png_path.encode("utf-8"), 0.8, 1)
    expect_eq(rc, OK, "AddImage transparent PNG rc")
    expect_eq(api["PdfEdit_IsModified"](h), 1, "AddImage marks modified")
    rc = api["PdfEdit_AddImage"](h, 0, EditRect(200, 260, 100, 100), png_path.encode("utf-8"), 0.0, 1)
    expect_eq(rc, OK, "AddImage opacity=0 uses default OK")

    rc_missing = api["PdfEdit_AddImage"](h, 0, EditRect(60, 260, 120, 120),
                                         os.path.join(tmpdir, "no_such_image.png").encode("utf-8"), 1.0, 1)
    expect_eq(rc_missing, IO_ERR, "AddImage missing file -> IO(-7)")
    expect_eq(api["PdfEdit_AddImage"](h, 0, EditRect(60, 260, 0, 120), png_path.encode("utf-8"), 1.0, 1),
              INVALID_ARG, "AddImage w=0 -> INVALID_ARG")

    wm_text = make_wm_style(text="水印M5测试".encode("utf-8"))
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(wm_text), None, 0), OK,
              "AddWatermark text all pages rc")
    wm_op0 = make_wm_style(text="零透明水印".encode("utf-8"), opacity=0.0)
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(wm_op0), None, 0), OK,
              "AddWatermark opacity=0 uses default OK")
    # M4~M6 复审修复：文字水印支持 \n 多行逐行居中绘制
    wm_multi = make_wm_style(text="第一行\n第二行".encode("utf-8"), rotationDeg=0.0)
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(wm_multi), None, 0), OK,
              "AddWatermark multiline text rc")

    page0 = ctypes.c_int(0)
    wm_img = make_wm_style(imgPath=png_path.encode("utf-8"), opacity=0.4, rotationDeg=20.0,
                           tile=1, scale=0.2)
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(wm_img), ctypes.byref(page0), 1), OK,
              "AddWatermark image page 0 tiled rc")

    both = make_wm_style(text=b"x", imgPath=png_path.encode("utf-8"))
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(both), None, 0), INVALID_ARG,
              "AddWatermark text+img both -> INVALID_ARG")
    neither = make_wm_style()
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(neither), None, 0), INVALID_ARG,
              "AddWatermark neither text nor img -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddWatermark"](h, None, None, 0), INVALID_ARG,
              "AddWatermark style=NULL -> INVALID_ARG")
    badp = ctypes.c_int(9)
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(wm_text), ctypes.byref(badp), 1), INVALID_ARG,
              "AddWatermark page out of range -> INVALID_ARG")
    tiny = WatermarkStyle()
    tiny.h.structSize = 8
    expect_eq(api["PdfEdit_AddWatermark"](h, ctypes.byref(tiny), None, 0), INVALID_ARG,
              "AddWatermark structSize too small -> INVALID_ARG")

    saved = os.path.join(tmpdir, "m5_content_saved.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              f"Save content PDF (err={errbuf.value.decode('utf-8','replace')})")
    sz = os.path.getsize(saved)
    check(sz < 3 * 1024 * 1024, f"content PDF size < 3MB (got {sz})")
    with open(saved, "rb") as f:
        raw = f.read()
    check(b"/ImScM5_" in raw, "content PDF has image XObject /ImScM5_")
    check(b"/FScM5_" in raw, "content PDF has watermark font /FScM5_")
    content = b"\n".join(pdf_streams(raw))
    tiled = re.findall(rb"q\n[^\n]* cm\n/ImScM5_[A-Za-z0-9_]+ Do\nQ", content)
    check(len(tiled) >= 2,
          f"tiled image watermark wraps every tile in q/Q (matched {len(tiled)})")
    api["PdfEdit_Close"](h)

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen content PDF rc={rc} err={err}")
    rc, hits, err = edit_find(api, h2, "水印", -1, 1)
    check(len(hits) >= 2, f"watermark text searchable on both pages (hits={len(hits)})")
    rc, hits1, err = edit_find(api, h2, "第一行", -1, 1)
    check(len(hits1) >= 2, f"multiline watermark line 1 searchable (hits={len(hits1)})")
    rc, hits2, err = edit_find(api, h2, "第二行", -1, 1)
    check(len(hits2) >= 2, f"multiline watermark line 2 searchable (hits={len(hits2)})")
    api["PdfEdit_Close"](h2)


def test_flatten(api, pdf_path, tmpdir):
    print("== test_flatten ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for flatten rc={rc} err={err}")

    expect_eq(api["PdfEdit_AddShape"](h, 0, 2, EditRect(80, 80, 120, 60), None), OK,
              "AddShape rect on page0")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 1), "page0 has 1 annotation before flatten")
    p0 = ctypes.c_int(0)
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p0), 1, 2), INVALID_ARG,
              "FlattenAnnotations flags=2 -> INVALID_ARG")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 1), "rejected flags=2 leaves annotation intact")

    # 默认 flags=0：矢量烘焙（/AP 作为 Form XObject 挂入页面资源）
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p0), 1, 0), OK,
              "FlattenAnnotations page0 rc")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 0), "page0 annotations removed after flatten")
    rc, hits, err = edit_find(api, h, "Embedded", 0, 1)
    check(len(hits) >= 1, f"original text still searchable after flatten (hits={len(hits)})")

    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo flatten")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 1), "Undo flatten restores annotation")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo flatten")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 0), "Redo flatten removes annotation again")

    # 无注解页跳过；整篇展平合法
    p1 = ctypes.c_int(1)
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p1), 1, 0), OK,
              "FlattenAnnotations blank page no-op OK")
    bad = ctypes.c_int(5)
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(bad), 1, 0), INVALID_ARG,
              "FlattenAnnotations page out of range -> INVALID_ARG")
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, None, 1, 0), INVALID_ARG,
              "FlattenAnnotations pages=NULL count=1 -> INVALID_ARG")

    saved = os.path.join(tmpdir, "m5_flatten_saved.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              f"Save flattened PDF (err={errbuf.value.decode('utf-8','replace')})")
    with open(saved, "rb") as f:
        raw = f.read()
    check(b"/ApScFlt_" in raw, "vector flattened PDF bakes AP as Form XObject /ApScFlt_")
    check(b"/ImScM5_" not in raw, "vector flattened PDF has no full-page raster overlay")
    api["PdfEdit_Close"](h)

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen flattened PDF rc={rc} err={err}")
    rc, n = list_annots(api, h2, -1)
    expect_eq((rc, n), (OK, 0), "reopened flattened PDF has 0 annotations")
    rc, hits, err = edit_find(api, h2, "Embedded", 0, 1)
    check(len(hits) >= 1, "reopened flattened PDF original text searchable")
    api["PdfEdit_Close"](h2)

    # flags=PDF_EDIT_FLATTEN_RASTER(1)：整页 2x 栅格回退
    rc, hr, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for raster flatten rc={rc} err={err}")
    expect_eq(api["PdfEdit_AddShape"](hr, 0, 2, EditRect(80, 80, 120, 60), None), OK,
              "AddShape rect for raster flatten")
    p0r = ctypes.c_int(0)
    expect_eq(api["PdfEdit_FlattenAnnotations"](hr, ctypes.byref(p0r), 1, 1), OK,
              "FlattenAnnotations flags=1 (raster) OK")
    rc, n = list_annots(api, hr, 0)
    expect_eq((rc, n), (OK, 0), "raster flatten removes annotations")
    saved_r = os.path.join(tmpdir, "m5_flatten_raster.pdf")
    errbuf2 = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](hr, saved_r.encode("utf-8"), None, errbuf2, ERR_BUF), OK,
              f"Save raster flattened PDF (err={errbuf2.value.decode('utf-8','replace')})")
    with open(saved_r, "rb") as f:
        raw_r = f.read()
    check(b"/ImScM5_" in raw_r, "raster flattened PDF uses /ImScM5_ overlay image")
    check(b"/ApScFlt_" not in raw_r, "raster flattened PDF does not bake /ApScFlt_")
    api["PdfEdit_Close"](hr)


def test_freetext_embedded(api, pdf_path, tmpdir):
    print("== test_freetext_embedded ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open for freetext rc={rc} err={err}")
    st = make_annot_style(fontSizePt=14.0, opacity=1.0)
    rc = api["PdfEdit_AddFreeText"](h, 0, EditRect(60, 120, 240, 60),
                                    "中文FreeText嵌入测试".encode("utf-8"), ctypes.byref(st))
    expect_eq(rc, OK, "AddFreeText Chinese with embedded/builtin font AP rc")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 1), "FreeText created")

    saved = os.path.join(tmpdir, "m5_freetext_embedded.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errbuf, ERR_BUF)
    expect_eq(rc, OK, f"Save FreeText PDF rc (err={errbuf.value.decode('utf-8','replace')})")
    with open(saved, "rb") as f:
        raw = f.read()
    check(b"/FontFile2" in raw, "FreeText PDF embeds TrueType font subset (/FontFile2)")
    check(b"/ChinaS" not in raw, "FreeText PDF does not fall back to unembedded ChinaS")
    check(b"/FScM5_" in raw, "FreeText AP uses embedded font resource /FScM5_")
    api["PdfEdit_Close"](h)

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen FreeText PDF rc={rc} err={err}")
    rc, n = list_annots(api, h2, 0)
    expect_eq((rc, n), (OK, 1), "reopened FreeText annotation exists")
    api["PdfEdit_Close"](h2)

    # 旋转 90° + CropBox 页：FreeText 自定义 AP 与 AddTextBox 都应落在显示坐标矩形内
    rot_pdf = os.path.join(tmpdir, "m5_rot_doc.pdf")
    with open(rot_pdf, "wb") as f:
        f.write(make_pdf([{"lines": [("Rotated original", 60, 400, 20)],
                           "width": 612, "height": 792, "rotate": 90,
                           "crop": (20, 30, 380, 570)}]))
    rc, hr, err = open_edit(api, rot_pdf)
    check(rc == OK, f"open rotated PDF rc={rc} err={err}")
    st_rot = make_annot_style(fontSizePt=14.0, opacity=1.0)
    rc = api["PdfEdit_AddFreeText"](hr, 0, EditRect(80, 60, 240, 60),
                                    "旋转页中文FreeText".encode("utf-8"), ctypes.byref(st_rot))
    expect_eq(rc, OK, "AddFreeText on rotated/cropped page rc")
    st_tb = make_text_style(font=None, fontSizePt=16.0)
    rc = api["PdfEdit_AddTextBox"](hr, 0, EditRect(60, 200, 260, 60),
                                   "旋转页文本框ABC".encode("utf-8"), ctypes.byref(st_tb))
    expect_eq(rc, OK, "AddTextBox on rotated/cropped page rc")
    rot_saved = os.path.join(tmpdir, "m5_rot_saved.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](hr, rot_saved.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              f"Save rotated FreeText/textbox PDF (err={errbuf.value.decode('utf-8','replace')})")
    with open(rot_saved, "rb") as f:
        raw_rot = f.read()
    check(b"/FontFile2" in raw_rot, "rotated FreeText/textbox embeds TrueType font subset")
    check(b"/ChinaS" not in raw_rot, "rotated FreeText does not use unembedded ChinaS")
    api["PdfEdit_Close"](hr)
    rc, hr2, err = open_edit(api, rot_saved)
    check(rc == OK, f"reopen rotated saved PDF rc={rc} err={err}")
    rc, n = list_annots(api, hr2, 0)
    expect_eq((rc, n), (OK, 1), "rotated PDF still has 1 FreeText annotation")
    rc, hits, err = edit_find(api, hr2, "旋转页文本框", 0, 1)
    check(len(hits) >= 1, f"rotated page textbox text searchable (hits={len(hits)})")
    api["PdfEdit_Close"](hr2)


def test_flatten_widget_guard(api, tmpdir):
    """含 Widget 的页：FlattenAnnotations 自动先做 FlattenForm 整表展平再展平注解。"""
    print("== test_flatten_widget_auto ==")
    widget_path = os.path.join(tmpdir, "m5_widget_guard.pdf")
    with open(widget_path, "wb") as f:
        f.write(make_widget_pdf())
    rc, h, err = open_edit(api, widget_path)
    check(rc == OK, f"open widget PDF rc={rc} err={err}")
    p0 = ctypes.c_int(0)
    rc = api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p0), 1, 0)
    expect_eq(rc, OK, "FlattenAnnotations page with Widget auto-flattens form")
    rc, n = list_annots(api, h, 0)
    expect_eq((rc, n), (OK, 0), "auto-flattened widget page has 0 annotations")
    rc, hits, err = edit_find(api, h, "Widget page", 0, 1)
    check(len(hits) >= 1, f"widget page original text kept after auto-flatten (hits={len(hits)})")
    saved_w = os.path.join(tmpdir, "m5_widget_flattened.pdf")
    errbuf = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved_w.encode("utf-8"), None, errbuf, ERR_BUF), OK,
              f"save auto-flattened widget PDF (err={errbuf.value.decode('utf-8','replace')})")
    with open(saved_w, "rb") as f:
        raw_w = f.read()
    check(b"/AcroForm" not in raw_w, "auto-flattened widget PDF has no /AcroForm")
    check(b"/Widget" not in raw_w, "auto-flattened widget PDF has no /Widget annotation")
    api["PdfEdit_Close"](h)


def test_errors(api, pdf_path):
    print("== test_errors ==")
    expect_eq(api["PdfEdit_AddTextBox"](H(None), 0, EditRect(10, 10, 100, 50), b"x", None),
              NOT_OPEN, "AddTextBox null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_AddImage"](H(None), 0, EditRect(10, 10, 100, 50), b"x", 1.0, 1),
              NOT_OPEN, "AddImage null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_AddWatermark"](H(None), None, None, 0),
              NOT_OPEN, "AddWatermark null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_FlattenAnnotations"](H(None), None, 0, 0),
              NOT_OPEN, "FlattenAnnotations null handle -> NOT_OPEN")
    expect_eq(api["PdfEdit_ResolveTextFont"](H(None), 0, None, None, b"x", None),
              NOT_OPEN, "ResolveTextFont null handle -> NOT_OPEN")

    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, "open for error checks")
    m = FontMatchInfo()
    m.h.structSize = 8
    expect_eq(api["PdfEdit_ResolveTextFont"](h, 0, None, None, b"x", ctypes.byref(m)),
              INVALID_ARG, "ResolveTextFont structSize too small -> INVALID_ARG")
    m2 = FontMatchInfo()
    m2.h.structSize = ctypes.sizeof(FontMatchInfo)
    expect_eq(api["PdfEdit_ResolveTextFont"](h, 0, None, None, None, ctypes.byref(m2)),
              INVALID_ARG, "ResolveTextFont text=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_ResolveTextFont"](h, 99, None, None, b"x", ctypes.byref(m2)),
              INVALID_ARG, "ResolveTextFont page out of range -> INVALID_ARG")
    expect_eq(api["PdfEdit_ResolveTextFont"](h, 0, None, None, b"x", None),
              INVALID_ARG, "ResolveTextFont out=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_AddTextBox"](h, 0, EditRect(10, 10, 100, 50), None, None),
              INVALID_ARG, "AddTextBox text=NULL -> INVALID_ARG")
    # 非法/过期 @resolved 令牌必须是参数错误 INVALID_ARG，不能落到 INTERNAL
    rc_bad_tok, _ = resolve_font(api, h, 0, None, "@resolved:999", "x")
    expect_eq(rc_bad_tok, INVALID_ARG, "ResolveTextFont invalid @resolved token -> INVALID_ARG")
    rc_tail_tok, _ = resolve_font(api, h, 0, None, "@resolved:1abc", "x")
    expect_eq(rc_tail_tok, INVALID_ARG, "ResolveTextFont trailing garbage token -> INVALID_ARG")
    st_bad_font = make_text_style(font=b"@resolved:999")
    expect_eq(api["PdfEdit_AddTextBox"](h, 0, EditRect(10, 10, 100, 50), b"bad font",
                                        ctypes.byref(st_bad_font)),
              INVALID_ARG, "AddTextBox invalid @resolved token -> INVALID_ARG")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "invalid font request does not mark modified")
    api["PdfEdit_Close"](h)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=os.environ.get("SCPDF_BIN_DIR", DEFAULT_BIN_DIR))
    args = parser.parse_args()

    dll = load_dll(args.bin)
    api = bind(dll)

    tmpdir = os.path.join(tempfile.gettempdir(), "scpdf_测试语料_m5")
    os.makedirs(tmpdir, exist_ok=True)
    for name in ("m5_corpus.pdf", "m5_alpha.png", "m5_font_saved.pdf",
                 "m5_reuse_fallback.pdf", "m5_content_saved.pdf", "m5_flatten_saved.pdf",
                 "m5_freetext_embedded.pdf", "m5_widget_guard.pdf",
                 "m5_rot_doc.pdf", "m5_rot_saved.pdf", "m5_flatten_raster.pdf",
                 "m5_widget_flattened.pdf"):
        p = os.path.join(tmpdir, name)
        if os.path.exists(p):
            os.remove(p)

    pdf_path = os.path.join(tmpdir, "m5_corpus.pdf")
    with open(pdf_path, "wb") as f:
        f.write(make_pdf([
            {"lines": [("Embedded original title", 60, 720, 22)], "width": 612, "height": 792},
            {"lines": [], "width": 612, "height": 792},
        ]))
    png_path = os.path.join(tmpdir, "m5_alpha.png")
    make_png(png_path)

    test_font_and_textbox(api, pdf_path, tmpdir)
    test_image_watermark(api, pdf_path, png_path, tmpdir)
    test_freetext_embedded(api, pdf_path, tmpdir)
    test_flatten(api, pdf_path, tmpdir)
    test_flatten_widget_guard(api, tmpdir)
    test_errors(api, pdf_path)

    print(f"\n{PASS_COUNT} passed, {FAIL_COUNT} failed")
    if FAIL_COUNT:
        sys.exit(1)
    print("ALL OK")


if __name__ == "__main__":
    main()

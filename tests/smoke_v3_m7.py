#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""scChatPdf v3 M7 API smoke test (Windows, ctypes, stdlib only).

用法:
    python tests/smoke_v3_m7.py [--bin <DLL 所在目录>]

默认使用 build/qt65-mingw/bin（也可用环境变量 SCPDF_BIN_DIR 覆盖）。
覆盖范围（对应 docs 的 r01~r17）:
  r01 RedactRects(NULL opt -> 默认黑块)：旧词 0 命中、邻词保留、渲染像素≈#000
  r02 RedactRects(fill=0 透明)：像素不出现黑块但文字已删
  r03 RedactRects(fillRgb=0xFF0000)：像素≈红；removeMetadata=1 清 Info
  r04 参数边界：structSize 不足 / w/h=0 / page 越界 / count=0 / 空指针 -> INVALID_ARG
  r05 RedactQuads 接 FindText quads：字被删、邻字保留
  r06 RedactSearchText(page=-1 全页)：两页都删；query="" / 0 命中 -> OK 且不改会话
  r07 旋转 90/180/270 页 + CropBox 页：quads 脱敏落位正确
  r08 Undo 恢复原文可搜 / Redo 再删
  r09 进度取消：回调返回 1 -> CANCELLED(-9)，undo/redo 栈与调用前一致
  r10 ReplaceText：旧词 0 命中、新词 1 命中；style 生效；page=-1 全页
  r11 ReplaceText 0 命中 -> OK 且 canUndo/IsModified 不变；newText="" 等价删除
  r12 Optimize：大图 PDF 体积下降、页数/文字不变；Undo 可回退
  r13 Optimize 边界：越界参数 -> -1；同参数第二次 no-op（字节不再变）
  r14 SetPasswords：KEEP 后重开需密码；encryptMode=1 后 KEEP 明文；encryptMode=2 覆盖；owner 空 -> -1
  r15 maxSnapshotBytes：小预算压缩 canUndo 步数但 >=1、撤销不崩；maxSteps 生效
  r16 回调重入：ProgressCallback 内调 PdfEdit_Undo -> BUSY(-12)
  r17 保存重开：OpenFromMemory 校验搜索/像素；Save 取消不落盘
  r18 CommitInlineText 段落回流：整行加长换行 → 同段落后续行按下移量顺序下移、
      行距保持原段行距、下段不动、单步 Undo；对已下移行再次编辑仍回流；
      行中改长自动升级整行回流不竖排溢出；行中同长改词走片段模式不回流；
      空串删除 / 无变化不产生撤销步 / 参数与页越界拒绝 / 导出重开可搜
  r19 CommitInlineText 旋转页（90/180/270 + CropBox）：整行透明删除后按原旋转角重绘
  r20 脱敏深层资源（Pattern / SMask / Type3）：占用 CTM 后精确映射到资源流，保存文件不残留
      被脱敏内容，非脱敏区内容保留（含 SMask 像素级验证 / Type3 未用 CharProcs 清空）
  r21 FlattenAnnotations 生产化：矢量烘焙（像素 0 差、/ApScFlt、文字可搜、Undo/Redo 恢复
      注解）、flags=1 栅格回退(/ImScM5)、flags=2 拒绝、Widget 页自动先展平表单（清字段/
      AcroForm）、进度取消回滚且不改 undo/redo
"""

import argparse
import ctypes
import os
import random
import sys
import tempfile
import zlib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN_DIR = os.path.join(REPO_ROOT, "build", "qt65-mingw", "bin")

ERR_BUF = 512
OK = 0
INVALID_ARG = -1
NOT_OPEN = -2
PASSWORD = -3
BAD_PASSWORD = -4
CANCELLED = -9
STATE = -11
BUSY = -12

API_VERSION = 3
PERM_DEFAULT = (1 << 2) | (1 << 3) | (1 << 4) | (1 << 5) | (1 << 8) | (1 << 9) | (1 << 10) | (1 << 11)

H = ctypes.c_void_p


# ---------------------------------------------------------------------------
# ctypes 结构（与 include/scChatPdfEditApi.h 对齐）
# ---------------------------------------------------------------------------
class Hdr(ctypes.Structure):
    _fields_ = [("structSize", ctypes.c_int), ("version", ctypes.c_int)]


class EditRect(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double),
                ("w", ctypes.c_double), ("h", ctypes.c_double)]


class Point(ctypes.Structure):
    _fields_ = [("x", ctypes.c_double), ("y", ctypes.c_double)]


class Quad(ctypes.Structure):
    _fields_ = [("ul", Point), ("ur", Point), ("ll", Point), ("lr", Point)]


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


class RedactOptions(ctypes.Structure):
    _fields_ = [("h", Hdr), ("fillRgb", ctypes.c_int),
                ("removeMetadata", ctypes.c_int), ("fill", ctypes.c_int)]


class OptimizeOptions(ctypes.Structure):
    _fields_ = [("h", Hdr), ("maxImageDpi", ctypes.c_int),
                ("jpegQuality", ctypes.c_int), ("removeMetadata", ctypes.c_int)]


class SaveOptions(ctypes.Structure):
    _fields_ = [
        ("h", Hdr),
        ("mode", ctypes.c_int),
        ("garbage", ctypes.c_int),
        ("compress", ctypes.c_int),
        ("compressImages", ctypes.c_int),
        ("compressFonts", ctypes.c_int),
        ("makeBackup", ctypes.c_int),
        ("preserveMetadata", ctypes.c_int),
        ("encryptMode", ctypes.c_int),
        ("userPassword", ctypes.c_char_p),
        ("ownerPassword", ctypes.c_char_p),
        ("permissions", ctypes.c_uint),
        ("linearize", ctypes.c_int),
    ]


class TextHit(ctypes.Structure):
    _fields_ = [("page", ctypes.c_int), ("quadCount", ctypes.c_int),
                ("quads", ctypes.POINTER(Quad))]


class ImageView(ctypes.Structure):
    _fields_ = [("data", ctypes.c_void_p), ("width", ctypes.c_int),
                ("height", ctypes.c_int), ("stride", ctypes.c_int),
                ("format", ctypes.c_int)]


class FontMatchInfo(ctypes.Structure):
    _fields_ = [("h", Hdr), ("status", ctypes.c_int), ("coversAll", ctypes.c_int),
                ("embedded", ctypes.c_int), ("missingGlyphCount", ctypes.c_int),
                ("matchScore", ctypes.c_double),
                ("fontName", ctypes.c_char * 128), ("token", ctypes.c_char * 64),
                ("message", ctypes.c_char * 512)]


class AnnotInfo(ctypes.Structure):
    _fields_ = [("h", Hdr), ("page", ctypes.c_int), ("annotType", ctypes.c_int),
                ("rect", EditRect), ("content", ctypes.c_char_p)]


class FormFieldInfo(ctypes.Structure):
    _fields_ = [("h", Hdr), ("page", ctypes.c_int), ("rect", EditRect),
                ("type", ctypes.c_int), ("readOnly", ctypes.c_int),
                ("name", ctypes.c_char_p), ("value", ctypes.c_char_p)]


# ---------------------------------------------------------------------------
# 最小 PDF 生成（避免仓库内放二进制测试语料）
# ---------------------------------------------------------------------------
def _build_pdf(objs, info_id=None):
    out = bytearray(b"%PDF-1.4\n")
    offsets = []
    for i, body in enumerate(objs, start=1):
        offsets.append(len(out))
        out += f"{i} 0 obj\n".encode() + body + b"\nendobj\n"
    xref = len(out)
    out += f"xref\n0 {len(objs) + 1}\n".encode()
    out += b"0000000000 65535 f \n"
    for off in offsets:
        out += f"{off:010d} 00000 n \n".encode()
    trailer = f"<< /Size {len(objs) + 1} /Root 1 0 R"
    if info_id:
        trailer += f" /Info {info_id} 0 R"
    trailer += " >>"
    out += f"trailer\n{trailer}\nstartxref\n{xref}\n%%EOF\n".encode()
    return bytes(out)


def make_text_pdf(pages, title=None):
    """pages: list of dict(
        lines=[(text, x, y, font_size), ...],
        width=612, height=792, rotate=0,
        crop=None,                       # (x0, y0, x1, y1)
        image=(w, h, draw_w, draw_h, dx, dy)  # 内嵌 Flate RGB 大图
    )"""
    n = len(pages)
    page_ids = [3 + i * 2 for i in range(n)]
    content_ids = [4 + i * 2 for i in range(n)]
    font_id = 3 + n * 2
    next_id = font_id + 1
    has_image = any(pg.get("image") for pg in pages)
    img_id = None
    if has_image:
        img_id = next_id
        next_id += 1
    info_id = None
    if title is not None:
        info_id = next_id
        next_id += 1

    objs = [b"<< /Type /Catalog /Pages 2 0 R >>"]
    kids = " ".join(f"{pid} 0 R" for pid in page_ids)
    objs.append(f"<< /Type /Pages /Kids [{kids}] /Count {n} >>".encode())
    for i, pg in enumerate(pages):
        w = pg.get("width", 612)
        h = pg.get("height", 792)
        parts = []
        res = f"/Font << /F1 {font_id} 0 R >>"
        if pg.get("image") and img_id:
            iw, ih, dw, dh, dx, dy = pg["image"]
            parts.append(f"q {dw} 0 0 {dh} {dx} {dy} cm /Im0 Do Q")
            res += f" /XObject << /Im0 {img_id} 0 R >>"
        for (text, x, y, size) in pg.get("lines", []):
            esc = text.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
            parts.append(f"BT /F1 {size} Tf {x} {y} Td ({esc}) Tj ET")
        content = "\n".join(parts).encode("latin-1")
        pgobj = (f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {w} {h}] "
                 f"/Resources << {res} >> /Contents {content_ids[i]} 0 R")
        if pg.get("crop"):
            pgobj += " /CropBox [{} {} {} {}]".format(*pg["crop"])
        if pg.get("rotate"):
            pgobj += f" /Rotate {pg['rotate']}"
        pgobj += " >>"
        objs.append(pgobj.encode())
        objs.append(b"<< /Length " + str(len(content)).encode()
                    + b" >>\nstream\n" + content + b"\nendstream")
    objs.append(f"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>".encode())
    if img_id:
        iw, ih = 0, 0
        for pg in pages:
            if pg.get("image"):
                iw, ih = pg["image"][0], pg["image"][1]
                break
        rnd = random.Random(20270101)
        try:
            pix = rnd.randbytes(iw * ih * 3)
        except AttributeError:  # Python < 3.9
            pix = bytes(rnd.getrandbits(8) for _ in range(iw * ih * 3))
        comp = zlib.compress(pix, 6)
        objs.append((f"<< /Type /XObject /Subtype /Image /Width {iw} /Height {ih} "
                     f"/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode "
                     f"/Length {len(comp)} >>\nstream\n").encode() + comp + b"\nendstream")
    if info_id:
        esc = title.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
        objs.append(f"<< /Title ({esc}) /Producer (scpdf-smoke-m7) >>".encode())
    return _build_pdf(objs, info_id)


TEXT_PDF_PAGES = [
    {"lines": [("SECRET WORD", 72, 700, 14), ("PUBLIC LINE", 72, 660, 12)]},
    {"lines": [("SECRET AGAIN", 72, 700, 14), ("PUBLIC TWO", 72, 660, 12)]},
]
ROT_PDF_PAGES = [
    {"lines": [("ROTWORD NINETY", 72, 700, 14)], "rotate": 90},
    {"lines": [("ROTWORD HALF", 72, 700, 14)], "rotate": 180},
    {"lines": [("ROTWORD CROP", 60, 300, 14)], "rotate": 270, "crop": (0, 0, 400, 400)},
]
IMG_PDF_PAGES = [
    {"lines": [("IMGPAGE HEAD", 72, 720, 14)],
     "image": (400, 400, 100, 100, 72, 450)},   # 400px 图缩到 100pt（约 288dpi），便于验证降采样
]


def stream_obj(d, data):
    if isinstance(d, str):
        d = d.encode("latin-1")
    return d + f" /Length {len(data)} >>\nstream\n".encode() + data + b"\nendstream"


def pdf_stream_contains(raw, token):
    """保存字节或其任一可解压流中是否包含 token（bytes）"""
    if token in raw:
        return True
    pos = 0
    while True:
        i = raw.find(b"stream", pos)
        if i < 0:
            break
        if i >= 3 and raw[i - 3:i] == b"end":
            pos = i + 6
            continue
        j = i + 6
        if raw[j:j + 2] == b"\r\n":
            j += 2
        elif raw[j:j + 1] in (b"\n", b"\r"):
            j += 1
        e = raw.find(b"endstream", j)
        if e < 0:
            break
        data = raw[j:e].rstrip(b"\r\n")
        try:
            if token in zlib.decompress(data):
                return True
        except Exception:
            pass
        pos = e + 9
    return False


def make_deep_pattern_pdf():
    """Tiling Pattern：cell 内含 HIDDENWORD / PUBLICWORD 两段文字；页面用平移 cm 后
    以 pattern 填充大矩形，用于验证 pattern 空间的 CTM 映射与 cell 局部脱敏。"""
    content = b"q 1 0 0 1 30 0 cm /Pattern cs /P1 scn 60 560 300 80 re f Q"
    pat = stream_obj(
        "<< /Type /Pattern /PatternType 1 /PaintType 1 /TilingType 1 /BBox [0 0 160 40] "
        "/XStep 160 /YStep 40 /Resources << /Font << /F1 4 0 R >> >>",
        b"BT /F1 12 Tf 4 14 Td (HIDDENWORD) Tj ET "
        b"BT /F1 12 Tf 90 14 Td (PUBLICWORD) Tj ET")
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
         b"/Resources << /Font << /F1 4 0 R >> /Pattern << /P1 5 0 R >> >> /Contents 6 0 R >>"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        pat,
        stream_obj(b"<<", content),
    ]
    return _build_pdf(objs)


def make_deep_smask_pdf():
    """ExtGState/Luminosity 软蒙版 Form：mask 内黑底 + 两段白字（MASKSECRET / MASKPUBLIC），
    页面在平移 cm 下用该 gs 填充矩形（只显示 mask 白字形状），用于验证 CTM 映射与
    局部脱敏后像素行为。"""
    content = b"q 1 0 0 1 100 50 cm /GS1 gs 0 0 0 rg 0 0 320 90 re f Q"
    mask_data = (b"0 g 0 0 320 90 re f 1 g "
                 b"BT /F1 18 Tf 12 40 Td (MASKSECRET) Tj ET "
                 b"BT /F1 18 Tf 170 40 Td (MASKPUBLIC) Tj ET")
    mask = stream_obj(
        "<< /Type /XObject /Subtype /Form /BBox [0 0 320 90] "
        "/Group << /S /Transparency /CS /DeviceGray >> "
        "/Resources << /Font << /F1 4 0 R >> >>",
        mask_data)
    gs = b"<< /Type /ExtGState /SMask << /S /Luminosity /G 5 0 R >> >>"
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
         b"/Resources << /Font << /F1 4 0 R >> /ExtGState << /GS1 7 0 R >> >> /Contents 6 0 R >>"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        mask,
        stream_obj(b"<<", content),
        gs,
    ]
    return _build_pdf(objs)


def make_deep_type3_pdf():
    """Type3 字体：A..G 七个字符各用独立 CharProc 流，流内除方块外还藏一段 S4CRET_x 文本；
    页面显示 ABCDEFG。用于验证脱敏后仅清空未被显示引用的 CharProcs。"""
    n_cp = 7
    first_cp = 6
    charprocs = " ".join(f"/g{chr(65 + i)} {first_cp + i} 0 R" for i in range(n_cp))
    diffs = " ".join(f"{65 + i} /g{chr(65 + i)}" for i in range(n_cp))
    font = (f"<< /Type /Font /Subtype /Type3 /Name /T3 /FontBBox [0 0 1000 1000] "
            f"/FontMatrix [0.001 0 0 0.001 0 0] /CharProcs << {charprocs} >> "
            f"/Encoding << /Type /Encoding /Differences [{diffs}] >> "
            f"/FirstChar 65 /LastChar 71 /Widths [1000 1000 1000 1000 1000 1000 1000] "
            f"/Resources << /Font << /F1 4 0 R >> >> >>").encode()
    content = b"BT /T3 20 Tf 72 600 Td (ABCDEFG) Tj ET"
    objs = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        (b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
         b"/Resources << /Font << /T3 5 0 R /F1 4 0 R >> >> /Contents 13 0 R >>"),
        b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
        font,
    ]
    for i in range(n_cp):
        ch = chr(65 + i)
        objs.append(stream_obj(
            "<< /Resources << /Font << /F1 4 0 R >> >> /BBox [0 0 1000 1000]",
            f"1000 0 0 0 600 800 d1 0 0 700 700 re f BT /F1 40 Tf 20 200 Td (S4CRET_{ch}) Tj ET".encode()))
    objs.append(stream_obj(b"<<", content))
    return _build_pdf(objs)


def make_widget_form_pdf():
    """含一个 AcroForm 文本域 Widget 的单页 PDF（FlattenAnnotations 自动先展平表单）。"""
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
        stream_obj(b"<<", content),
        b"<< /Type /XObject /Subtype /Form /BBox [0 0 240 40] /Length 0 >>\nstream\n\nendstream",
    ]
    return _build_pdf(objs)


# ---------------------------------------------------------------------------
# DLL 加载 / 绑定
# ---------------------------------------------------------------------------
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
    hitpp = ctypes.POINTER(ctypes.POINTER(TextHit))
    cpp = ctypes.POINTER(ctypes.c_int)
    vp = ctypes.c_void_p

    fn("PdfEdit_Open", ctypes.c_int, [ctypes.c_char_p, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_OpenFromMemory", ctypes.c_int,
       [vp, ctypes.c_int, ctypes.c_char_p, hp, errp, ctypes.c_int])
    fn("PdfEdit_Close", None, [H])
    fn("PdfEdit_GetPageCount", ctypes.c_int, [H])
    fn("PdfEdit_IsModified", ctypes.c_int, [H])
    fn("PdfEdit_LastError", ctypes.c_int, [H, errp, ctypes.c_int])
    fn("PdfEdit_CanUndo", ctypes.c_int, [H])
    fn("PdfEdit_CanRedo", ctypes.c_int, [H])
    fn("PdfEdit_Undo", ctypes.c_int, [H])
    fn("PdfEdit_Redo", ctypes.c_int, [H])
    fn("PdfEdit_SetHistoryLimit", ctypes.c_int, [H, ctypes.c_int, ctypes.c_int])
    fn("PdfEdit_SetMetadata", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_char_p])
    fn("PdfEdit_Save", ctypes.c_int, [H, ctypes.c_char_p, vp, errp, ctypes.c_int])
    fn("PdfEdit_ExportBuffer", ctypes.c_int,
       [H, vp, ctypes.POINTER(vp), cpp, errp, ctypes.c_int])
    fn("PdfEdit_FreeBuffer", None, [vp])
    fn("PdfEdit_SetPasswords", ctypes.c_int, [H, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint])
    fn("PdfEdit_FindText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_int, ctypes.c_int, hitpp, cpp, errp, ctypes.c_int])
    fn("PdfEdit_FreeHits", None, [ctypes.POINTER(TextHit), ctypes.c_int])
    fn("PdfEdit_RenderPage", ctypes.c_int,
       [H, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ImageView), errp, ctypes.c_int])
    fn("PdfView_FreeImage", None, [ctypes.POINTER(ImageView)])
    fn("PdfEdit_SetProgressCallback", ctypes.c_int, [H, vp, vp])
    fn("PdfEdit_SetChangedCallback", ctypes.c_int, [H, vp, vp])
    fn("PdfEdit_RedactRects", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_int, vp])
    fn("PdfEdit_RedactQuads", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(Quad), ctypes.c_int, vp])
    fn("PdfEdit_RedactSearchText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_int, vp])
    fn("PdfEdit_ReplaceText", ctypes.c_int,
       [H, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int, vp])
    fn("PdfEdit_Optimize", ctypes.c_int, [H, vp, errp, ctypes.c_int])
    # ---- 就地编辑（INLINE_TEXT）链路 ----
    fn("PdfEdit_GetTextQuadsInRects", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_int,
        ctypes.POINTER(ctypes.POINTER(Quad)), cpp, errp, ctypes.c_int])
    fn("PdfEdit_FreeQuads", None, [ctypes.POINTER(Quad)])
    fn("PdfEdit_GetTextInRect", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_char_p, ctypes.c_int,
        cpp, errp, ctypes.c_int])
    fn("PdfEdit_BeginBatch", ctypes.c_int, [H, ctypes.c_char_p])
    fn("PdfEdit_EndBatch", ctypes.c_int, [H])
    fn("PdfEdit_CancelBatch", ctypes.c_int, [H])
    fn("PdfEdit_AddTextBox", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_char_p, ctypes.POINTER(TextStyle)])
    fn("PdfEdit_ResolveTextFont", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_char_p, ctypes.c_char_p,
        ctypes.POINTER(FontMatchInfo), errp, ctypes.c_int])
    fn("PdfEdit_CommitInlineText", ctypes.c_int,
       [H, ctypes.c_int, ctypes.POINTER(EditRect), ctypes.c_char_p, errp, ctypes.c_int])
    fn("PdfEdit_SetTool", ctypes.c_int, [H, ctypes.c_int, vp])
    fn("PdfEdit_GetTool", ctypes.c_int, [H])
    # ---- 注解 / 表单 / 展平（r21） ----
    annotpp = ctypes.POINTER(ctypes.POINTER(AnnotInfo))
    fieldpp = ctypes.POINTER(ctypes.POINTER(FormFieldInfo))
    fn("PdfEdit_AddShape", ctypes.c_int, [H, ctypes.c_int, ctypes.c_int, EditRect, vp])
    fn("PdfEdit_ListAnnotations", ctypes.c_int, [H, ctypes.c_int, annotpp, cpp])
    fn("PdfEdit_FreeAnnotations", None, [ctypes.POINTER(AnnotInfo), ctypes.c_int])
    fn("PdfEdit_ListFormFields", ctypes.c_int, [H, fieldpp, cpp])
    fn("PdfEdit_FreeFormFields", None, [ctypes.POINTER(FormFieldInfo), ctypes.c_int])
    fn("PdfEdit_FlattenAnnotations", ctypes.c_int,
       [H, ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_int])
    fn("PdfEdit_FlattenForm", ctypes.c_int, [H, ctypes.c_int])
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


# ---------------------------------------------------------------------------
# 通用辅助
# ---------------------------------------------------------------------------
def open_edit(api, path, password=None):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    rc = api["PdfEdit_Open"](path.encode("utf-8"),
                             password.encode("utf-8") if password else None,
                             ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def open_mem(api, data, password=None):
    err = ctypes.create_string_buffer(ERR_BUF)
    h = H()
    buf = ctypes.create_string_buffer(data, len(data))
    rc = api["PdfEdit_OpenFromMemory"](ctypes.cast(buf, ctypes.c_void_p), len(data),
                                       password.encode("utf-8") if password else None,
                                       ctypes.byref(h), err, ERR_BUF)
    return rc, h, err.value.decode("utf-8", "replace")


def find_hits(api, h, text, page=-1, case_sensitive=0):
    hits = ctypes.POINTER(TextHit)()
    cnt = ctypes.c_int(0)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_FindText"](h, text.encode("utf-8"), page, case_sensitive,
                                 ctypes.byref(hits), ctypes.byref(cnt), err, ERR_BUF)
    out = []
    if rc == OK and cnt.value > 0 and hits:
        for i in range(cnt.value):
            ht = hits[i]
            quads = []
            for k in range(ht.quadCount):
                q = ht.quads[k]
                # 注意：ht.quads[k].ul 是共享 DLL 数组内存的视图，FreeHits 后即失效，
                # 这里必须立即拷贝成 ctypes 自己持有的 Point/Quad 对象
                quads.append((Point(q.ul.x, q.ul.y), Point(q.ur.x, q.ur.y),
                              Point(q.ll.x, q.ll.y), Point(q.lr.x, q.lr.y)))
            out.append({"page": ht.page, "quads": quads})
        api["PdfEdit_FreeHits"](hits, cnt.value)
    return rc, out


def find_count(api, h, text, page=-1):
    rc, hits = find_hits(api, h, text, page)
    return rc, len(hits)


def hit_box(hit):
    xs = []
    ys = []
    for q in hit["quads"]:
        for p in q:
            xs.append(p.x)
            ys.append(p.y)
    return (min(xs), min(ys), max(xs) - min(xs), max(ys) - min(ys))


def rect_struct(x, y, w, h):
    r = EditRect()
    r.x, r.y, r.w, r.h = x, y, w, h
    return r


def box_to_rect(box, pad=1.0):
    return rect_struct(box[0] - pad, box[1] - pad, box[2] + pad * 2, box[3] + pad * 2)


def list_annots(api, h, page=-1):
    ptr = ctypes.POINTER(AnnotInfo)()
    cnt = ctypes.c_int(0)
    rc = api["PdfEdit_ListAnnotations"](h, page, ctypes.byref(ptr), ctypes.byref(cnt))
    items = []
    if rc == OK and cnt.value > 0 and ptr:
        for i in range(cnt.value):
            items.append({"page": ptr[i].page, "type": ptr[i].annotType})
        api["PdfEdit_FreeAnnotations"](ptr, cnt.value)
    return rc, items


def list_form_fields(api, h):
    ptr = ctypes.POINTER(FormFieldInfo)()
    cnt = ctypes.c_int(0)
    rc = api["PdfEdit_ListFormFields"](h, ctypes.byref(ptr), ctypes.byref(cnt))
    items = []
    if rc == OK and cnt.value > 0 and ptr:
        for i in range(cnt.value):
            items.append({"name": ptr[i].name.decode("utf-8", "replace") if ptr[i].name else "",
                          "page": ptr[i].page})
        api["PdfEdit_FreeFormFields"](ptr, cnt.value)
    return rc, items


def line_quads(api, h, page):
    """整页文本行 quads（一行一个定向四边形）"""
    ptr = ctypes.POINTER(Quad)()
    cnt = ctypes.c_int(0)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_GetTextQuadsInRects"](h, page, None, 0, ctypes.byref(ptr),
                                            ctypes.byref(cnt), err, ERR_BUF)
    out = []
    if rc == OK and cnt.value > 0 and ptr:
        for i in range(cnt.value):
            q = ptr[i]
            out.append(Quad(Point(q.ul.x, q.ul.y), Point(q.ur.x, q.ur.y),
                            Point(q.ll.x, q.ll.y), Point(q.lr.x, q.lr.y)))
        api["PdfEdit_FreeQuads"](ptr)
    return out


def quad_rect(q):
    xs = [q.ul.x, q.ur.x, q.ll.x, q.lr.x]
    ys = [q.ul.y, q.ur.y, q.ll.y, q.lr.y]
    return rect_struct(min(xs), min(ys), max(xs) - min(xs), max(ys) - min(ys))


def get_text_in_rect(api, h, page, rect=None):
    """两段式取值：先问长度再取内容；rect=None 表示整页"""
    buf = ctypes.create_string_buffer(16384)
    need = ctypes.c_int(0)
    err = ctypes.create_string_buffer(ERR_BUF)
    rp = ctypes.byref(rect) if rect is not None else None
    rc = api["PdfEdit_GetTextInRect"](h, page, rp, None, 0, ctypes.byref(need), err, ERR_BUF)
    if rc != OK:
        return None
    if need.value <= 0:
        return ""
    rc = api["PdfEdit_GetTextInRect"](h, page, rp, buf, len(buf), ctypes.byref(need), err, ERR_BUF)
    if rc != OK:
        return None
    return buf.value.decode("utf-8", "replace")


def resolve_font(api, h, page, rect, request, text):
    info = FontMatchInfo()
    info.h.structSize = ctypes.sizeof(FontMatchInfo)
    info.h.version = API_VERSION
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_ResolveTextFont"](h, page, ctypes.byref(rect), request.encode("utf-8"),
                                        text.encode("utf-8"), ctypes.byref(info), err, ERR_BUF)
    return info if rc == OK else None


def inline_commit(api, h, page, quads, rect, text, token=b"", font_pt=12.0):
    """与 Qt overlay 的就地提交同口径：BeginBatch → RedactQuads(fill=0) → AddTextBox → EndBatch"""
    ts = TextStyle()
    ts.h.structSize = ctypes.sizeof(TextStyle)
    ts.h.version = API_VERSION
    ts.fontPath = token or None
    ts.fontSizePt = font_pt
    ts.alignment = 0
    ts.lineHeight = 1.0
    ts.opacity = 1.0
    ts.autoWrap = 0
    ts.backgroundRgb = -1
    if api["PdfEdit_BeginBatch"](h, "inline".encode("utf-8")) != OK:
        return -1
    arr = (Quad * len(quads))(*quads) if quads else None
    ropt = redact_opt(fill=0)          # 必须持有到调用结束（opt_ptr 只转指针不持有对象）
    if api["PdfEdit_RedactQuads"](h, page, arr, len(quads), opt_ptr(ropt)) != OK:
        api["PdfEdit_CancelBatch"](h)
        return -2
    if text:
        rc = api["PdfEdit_AddTextBox"](h, page, ctypes.byref(rect), text.encode("utf-8"),
                                       ctypes.byref(ts))
        if rc != OK:
            api["PdfEdit_CancelBatch"](h)
            return rc
    return api["PdfEdit_EndBatch"](h)


def test_inline_edit(api, pdf_path):
    print("== test_inline_edit (Qt overlay 就地改字口径) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"open pdf rc={rc} err={err}")

    expect_eq(api["PdfEdit_SetTool"](h, 14, None), OK, "SetTool(14 就地编辑) 合法")
    expect_eq(api["PdfEdit_GetTool"](h), 14, "GetTool 回读 14")
    expect_eq(api["PdfEdit_SetTool"](h, 15, None), OK, "SetTool(15 SQUIGGLY) 合法")
    expect_eq(api["PdfEdit_SetTool"](h, 19, None), INVALID_ARG, "SetTool(19) 越界拒绝")
    expect_eq(api["PdfEdit_SetTool"](h, 0, None), OK, "SetTool(0 选择) 恢复")

    quads = line_quads(api, h, 0)
    check(len(quads) >= 2, f"整页文本行 quads = {len(quads)}")
    if len(quads) < 2:
        api["PdfEdit_Close"](h)
        return

    # 第二行（PUBLIC LINE）作为就地编辑目标
    ordered = sorted(quads, key=lambda q: min(q.ul.y, q.ur.y))
    target = ordered[1]
    line = quad_rect(target)
    expect_eq(get_text_in_rect(api, h, 0, line), "PUBLIC LINE", "GetTextInRect 命中该行原文")

    # 双击命中判定（与 Qt overlay 同口径：落在行 bbox 内取最小面积行）
    cx = line.x + line.w * 0.5
    cy = line.y + line.h * 0.5
    hit = None
    best = None
    for q in quads:
        r = quad_rect(q)
        if r.x - 2 <= cx <= r.x + r.w + 2 and r.y - 2 <= cy <= r.y + r.h + 2:
            area = r.w * r.h
            if best is None or area < best:
                best = area
                hit = r
    check(hit is not None and abs(hit.y - line.y) < 0.5, "点击命中该文本行（最小面积）")

    # 预填原文 → 输入新内容 → 提交（覆盖）
    info = resolve_font(api, h, 0, line, "@document", "REWRITTEN INLINE")
    token = (info.token if info is not None else b"") or b""
    expect_eq(inline_commit(api, h, 0, [target], line, "REWRITTEN INLINE", token, 12.0),
              OK, "就地覆盖提交（单步事务）")
    new_text = get_text_in_rect(api, h, 0, line)
    check(new_text is not None and "REWRITTEN" in new_text, f"该行已变成新内容（{new_text!r}）")
    expect_eq(find_count(api, h, "PUBLIC LINE", 0)[1], 0, "原词被真正删除（不可再搜到）")
    expect_eq(api["PdfEdit_CanUndo"](h), 1, "就地覆盖合并为 1 步撤销")

    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo 就地覆盖 OK")
    expect_eq(get_text_in_rect(api, h, 0, line), "PUBLIC LINE", "Undo 恢复原文")

    # 空内容 = 只删除
    quads2 = line_quads(api, h, 0)
    target2 = None
    for q in quads2:
        if get_text_in_rect(api, h, 0, quad_rect(q)) == "PUBLIC LINE":
            target2 = q
            break
    check(target2 is not None, "删除前重新定位到该行")
    if target2 is not None:
        line2 = quad_rect(target2)
        expect_eq(inline_commit(api, h, 0, [target2], line2, ""), OK, "空内容提交 = 只删除")
        expect_eq(get_text_in_rect(api, h, 0, line2), "", "该行内容已清空（Del 清空即删除）")
        expect_eq(find_count(api, h, "SECRET", 0)[1], 1, "其它行不受影响")

    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r18 / r19：PdfEdit_CommitInlineText 就地改字 + 段落回流
# ---------------------------------------------------------------------------
REFLOW_PAGES = [
    {"lines": [("First line of the paragraph here", 72, 700, 12),
               ("Second line continues the text", 72, 682, 12),
               ("Third line holds the rest", 72, 664, 12),
               ("Fourth line closes it", 72, 646, 12),
               ("Next paragraph body line", 72, 480, 12)]},
    {"lines": [("The quick brown fox jumps", 72, 700, 12),
               ("Second row stays below", 72, 682, 12)]},
]


def commit_inline(api, h, page, rect, text):
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_CommitInlineText"](h, page, ctypes.byref(rect),
                                         text.encode("utf-8") if text is not None else None,
                                         err, ERR_BUF)
    return rc, err.value.decode("utf-8", "replace")


def find_rect(api, h, text, page=0):
    """FindText 命中框（多 quad 并集）转 EditRect；未命中返回 None"""
    rc, hits = find_hits(api, h, text, page)
    if rc != OK or not hits:
        return None
    return rect_struct(*hit_box(hits[0]))


def count_text(api, h, text, page=0):
    return find_count(api, h, text, page)[1]


def ink_pixels(api, h, page, box, pw=612, ph=792):
    """渲染页面并统计 box（页面显示坐标）覆盖像素里的深色墨点数量（校验渲染未空白/未裁掉）"""
    rc, img = render(api, h, page, pw, ph)
    if rc != OK or img is None:
        return -1
    sx = img["w"] / float(pw)
    sy = img["h"] / float(ph)
    x0 = max(0, int(box.x * sx))
    y0 = max(0, int(box.y * sy))
    x1 = min(img["w"], int((box.x + box.w) * sx) + 1)
    y1 = min(img["h"], int((box.y + box.h) * sy) + 1)
    n = 0
    for yy in range(y0, y1):
        for xx in range(x0, x1):
            px = pixel(img, xx, yy)
            if px is not None and (px[0] + px[1] + px[2]) < 384:
                n += 1
    return n


def test_inline_commit_reflow(api, tmpdir):
    print("== test_inline_commit_reflow (r18 CommitInlineText 段落回流) ==")
    path = os.path.join(tmpdir, "m7_reflow.pdf")
    with open(path, "wb") as f:
        f.write(make_text_pdf(REFLOW_PAGES))

    rc, h, err = open_edit(api, path)
    check(rc == OK and h.value, f"open reflow pdf rc={rc} err={err}")

    first = find_rect(api, h, "First line of the paragraph here", 0)
    second = find_rect(api, h, "Second line continues the text", 0)
    third = find_rect(api, h, "Third line holds the rest", 0)
    fourth = find_rect(api, h, "Fourth line closes it", 0)
    nextp = find_rect(api, h, "Next paragraph body line", 0)
    check(all(r is not None for r in (first, second, third, fourth, nextp)),
          "初始段落 4 行 + 下段 1 行均可定位")
    if any(r is None for r in (first, second, third, fourth, nextp)):
        api["PdfEdit_Close"](h)
        return
    pitch0 = second.y - first.y
    check(17.0 <= pitch0 <= 19.0, f"原段行距≈18pt（实测 {pitch0:.2f}）")

    # --- 整行加长：在首行宽度内换出 2 行，同段后续 3 行整体下移 ---
    long1 = "First line of the paragraph here with a much longer tail that wraps to a second line"
    expect_eq(commit_inline(api, h, 0, first, long1)[0], OK, "首行加长改字 OK")
    old_line_left = any(
        (get_text_in_rect(api, h, 0, quad_rect(q)) or "").strip()
        == "First line of the paragraph here"
        for q in line_quads(api, h, 0))
    check(not old_line_left, "旧整行文本已被透明删除（不再存在单独一整行原文）")
    expect_eq(count_text(api, h, "First line of the paragraph here with", 0), 1,
              "新文本接续原行内容可搜")
    wrap1 = find_rect(api, h, "much longer tail that wraps", 0)
    wrap2 = find_rect(api, h, "wraps to a second line", 0)
    check(wrap1 is not None and wrap2 is not None, "新文本换出的后续行均存在")
    second1 = find_rect(api, h, "Second line continues the text", 0)
    third1 = find_rect(api, h, "Third line holds the rest", 0)
    fourth1 = find_rect(api, h, "Fourth line closes it", 0)
    nextp1 = find_rect(api, h, "Next paragraph body line", 0)
    check(all(r is not None for r in (wrap1, wrap2, second1, third1, fourth1, nextp1)),
          "回流后新行/后续行/下段仍可定位")
    if not all(r is not None for r in (wrap1, wrap2, second1, third1, fourth1, nextp1)):
        api["PdfEdit_Close"](h)
        return

    deep = second1.y - second.y          # 下移量（top-down y 增大 = 向下）
    check(deep > 25.0, f"Second 随新换行整体下移（Δy={deep:.2f}）")
    check(wrap1.y < wrap2.y < second1.y < third1.y < fourth1.y,
          "阅读顺序：新行1 < 新行2 < Second < Third < Fourth（自上而下 y 递增）")
    check(abs((third1.y - second1.y) - pitch0) < 0.2,
          f"Second→Third 保持原段行距（{third1.y - second1.y:.2f} vs {pitch0:.2f}）")
    check(abs((fourth1.y - third1.y) - pitch0) < 0.2,
          f"Third→Fourth 保持原段行距（{fourth1.y - third1.y:.2f} vs {pitch0:.2f}）")
    check(abs((second1.y - wrap2.y) - pitch0) < 1.0,
          f"新换行末行→Second 间距=原段行距（{second1.y - wrap2.y:.2f} vs {pitch0:.2f}）")
    check(abs(nextp1.y - nextp.y) < 0.05, "下段首行位置不变（跨段不回流）")
    check(ink_pixels(api, h, 0, wrap1) > 20, "新换行行渲染有墨迹（未丢失/未裁空）")
    check(ink_pixels(api, h, 0, second1) > 20, "下移后的 Second 行渲染有墨迹（未裁字）")
    check(ink_pixels(api, h, 0, fourth1) > 20, "下移后的 Fourth 行渲染有墨迹")
    expect_eq(api["PdfEdit_CanUndo"](h), 1, "整行换行+回流合并为 1 步撤销")

    # --- Undo / Redo 恢复与重放 ---
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo 段落回流 OK")
    expect_eq(count_text(api, h, "First line of the paragraph here", 0), 1,
              "Undo 恢复首行原文")
    second_u = find_rect(api, h, "Second line continues the text", 0)
    check(second_u is not None and abs(second_u.y - second.y) < 0.05,
          "Undo 恢复 Second 原位置")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo 段落回流 OK")
    second1b = find_rect(api, h, "Second line continues the text", 0)
    check(second1b is not None and abs(second1b.y - second1.y) < 0.05,
          "Redo 回到回流后位置")
    if second1b is None:
        api["PdfEdit_Close"](h)
        return

    # --- 对已下移的行再次加长：继续回流且顺序/行距不倒退 ---
    long2 = "Second line continues the text and also grows long enough to wrap into another line"
    expect_eq(commit_inline(api, h, 0, second1b, long2)[0], OK, "对已下移行再次加长 OK")
    expect_eq(count_text(api, h, "Second line continues the", 0), 1,
              "第二次编辑首行可搜")
    expect_eq(count_text(api, h, "text and also grows", 0), 1,
              "第二次编辑折行保留词间空格")
    expect_eq(count_text(api, h, "textand", 0), 0, "不存在丢空格的粘连词 textand")
    third2 = find_rect(api, h, "Third line holds the rest", 0)
    fourth2 = find_rect(api, h, "Fourth line closes it", 0)
    check(third2 is not None and fourth2 is not None, "第二次回流后 Third/Fourth 可定位")
    if third2 is not None and fourth2 is not None:
        check(third2.y - third1.y > 20.0, f"Third 再次下移（Δy={third2.y - third1.y:.2f}）")
        check(abs((fourth2.y - third2.y) - pitch0) < 0.2,
              "第二次回流 Third→Fourth 行距不变")
    nextp2 = find_rect(api, h, "Next paragraph body line", 0)
    check(nextp2 is not None and abs(nextp2.y - nextp.y) < 0.05,
          "第二次回流下段仍不动")
    expect_eq(api["PdfEdit_Undo"](h), OK, "第二次编辑可一步撤销")
    expect_eq(count_text(api, h, "Second line continues the text", 0), 1,
              "撤销第二次编辑恢复 Second 整行原文")
    api["PdfEdit_Close"](h)

    # --- 第二页：片段改词 / 行中改长升级整行 / 删除 / 边界 / 导出重开 ---
    rc, h, err = open_edit(api, path)
    check(rc == OK, f"open reflow pdf (page1) rc={rc} err={err}")
    line = find_rect(api, h, "The quick brown fox jumps", 1)
    below = find_rect(api, h, "Second row stays below", 1)
    check(line is not None and below is not None, "page1 两行可定位")
    if line is None or below is None:
        api["PdfEdit_Close"](h)
        return
    pitch1 = below.y - line.y

    # 无变化：OK 且不产生撤销步、不置修改标记
    expect_eq(commit_inline(api, h, 1, line, "The quick brown fox jumps")[0], OK,
              "内容无变化提交 OK")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "无变化不产生撤销步")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "无变化不改修改标记")

    # 行中同长改词：片段模式（保留 "The " 前缀，不触发回流）
    expect_eq(commit_inline(api, h, 1, line, "The slow brown fox jumps")[0], OK,
              "行中同长改词 OK")
    expect_eq(count_text(api, h, "quick", 1), 0, "旧词 quick 已删除")
    expect_eq(count_text(api, h, "slow brown fox jumps", 1), 1, "新词 + 原后缀已重绘")
    expect_eq(count_text(api, h, "The", 1), 1, "改词点前的行首前缀原样保留")
    below_f = find_rect(api, h, "Second row stays below", 1)
    check(below_f is not None and abs(below_f.y - below.y) < 0.05,
          "片段模式不回流（下一行位置不变）")
    expect_eq(api["PdfEdit_Undo"](h), OK, "片段改词 Undo OK")
    expect_eq(count_text(api, h, "quick", 1), 1, "Undo 恢复 quick")

    # 行中改长（前缀 "The " + 保留后缀 "quick brown fox jumps"，插入 "very "）：
    # 片段在剩余宽度内换行溢出 → 自动升级整行模式并回流
    long_mid = "The very quick brown fox jumps"
    expect_eq(commit_inline(api, h, 1, line, long_mid)[0], OK, "行中改长 OK")
    expect_eq(count_text(api, h, "very quick brown fox", 1), 1, "行中改长新文本可搜")
    expect_eq(count_text(api, h, "quick brown fox jumps", 1), 1, "未改动的行尾后缀保留")
    below_m = find_rect(api, h, "Second row stays below", 1)
    last_new = find_rect(api, h, "jumps", 1)
    check(below_m is not None and last_new is not None, "行中改长后换行与下一行可定位")
    if below_m is not None and last_new is not None:
        moved = below_m.y - below.y
        check(moved > 10.0, f"行中改长后下一行随回流下移（Δy={moved:.2f}）")
        check(below_m.y > last_new.y, "回流顺序正确（下一行在换行末行之下）")
        check(abs((below_m.y - last_new.y) - pitch1) < 1.0,
              f"换行末行→下一行间距=原段行距（{below_m.y - last_new.y:.2f} vs {pitch1:.2f}）")
        check(ink_pixels(api, h, 1, below_m, 612, 792) > 20,
              "行中改长回流后下一行渲染有墨迹（未竖排压字覆盖）")
    # 导出重开校验改字已落盘
    rc_ex, data = export_bytes(api, h, save_opt())
    expect_eq(rc_ex, OK, "导出改字页面 OK")
    rc_m, h2, err_m = open_mem(api, data) if data else (-1, H(), "no data")
    expect_eq(rc_m, OK, f"重开导出字节 rc={rc_m} err={err_m}")
    if rc_m == OK:
        expect_eq(count_text(api, h2, "very quick brown fox", 1), 1, "重开后新文本可搜")
        re_below = find_rect(api, h2, "Second row stays below", 1)
        check(re_below is not None and below_m is not None and
              abs(re_below.y - below_m.y) < 0.05, "重开后回流位置保持")
        api["PdfEdit_Close"](h2)
    expect_eq(api["PdfEdit_Undo"](h), OK, "行中改长 Undo OK")
    expect_eq(count_text(api, h, "quick", 1), 1, "Undo 恢复原行")
    below_u = find_rect(api, h, "Second row stays below", 1)
    check(below_u is not None and abs(below_u.y - below.y) < 0.05,
          "Undo 后下一行回到原位")

    # 空串 = 只删除该行
    expect_eq(commit_inline(api, h, 1, below_u, "")[0], OK, "空串提交 = 只删除")
    expect_eq(count_text(api, h, "Second row stays below", 1), 0, "该行文本已清空")
    expect_eq(count_text(api, h, "The quick brown fox jumps", 1), 1, "其它行不受影响")
    expect_eq(api["PdfEdit_Undo"](h), OK, "删除行 Undo OK")
    expect_eq(count_text(api, h, "Second row stays below", 1), 1, "Undo 恢复被删行")

    # 参数边界与页越界
    err = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(commit_inline(api, h, 9, line, "x")[0], INVALID_ARG, "page 越界拒绝")
    expect_eq(commit_inline(api, h, 1, rect_struct(0, 0, 0, 0), "x")[0], INVALID_ARG,
              "宽高为 0 的矩形拒绝")
    expect_eq(api["PdfEdit_CommitInlineText"](h, 1, None, b"x", err, ERR_BUF),
              INVALID_ARG, "rect=NULL 拒绝")
    expect_eq(commit_inline(api, h, 1, rect_struct(10, 10, 40, 10), "x")[0], INVALID_ARG,
              "矩形内无文字拒绝")
    api["PdfEdit_Close"](h)


def test_inline_commit_rotated(api, rot_path):
    print("== test_inline_commit_rotated (r19 旋转页就地改字) ==")
    for page in range(3):
        rc, h, err = open_edit(api, rot_path)
        check(rc == OK, f"open rot pdf page{page} rc={rc} err={err}")
        quads = line_quads(api, h, page)
        check(len(quads) >= 1, f"page{page} 文本行可定位")
        if not quads:
            api["PdfEdit_Close"](h)
            continue
        rect = quad_rect(quads[0])
        old_text = get_text_in_rect(api, h, page, rect)
        check(old_text is not None and "ROTWORD" in old_text,
              f"page{page} 原行文本含 ROTWORD（{old_text!r}）")
        expect_eq(commit_inline(api, h, page, rect, "ROTATED OK")[0], OK,
                  f"page{page} 旋转行整行改字 OK")
        expect_eq(count_text(api, h, "ROTATED OK", page), 1, f"page{page} 新文本可搜")
        expect_eq(count_text(api, h, "ROTWORD", page), 0, f"page{page} 旧文本已删除")
        expect_eq(api["PdfEdit_CanUndo"](h), 1, f"page{page} 合并为 1 步撤销")
        expect_eq(api["PdfEdit_Undo"](h), OK, f"page{page} Undo OK")
        expect_eq(count_text(api, h, "ROTWORD", page), 1, f"page{page} Undo 恢复旧文本")
        api["PdfEdit_Close"](h)


def redact_opt(fill_rgb=0x000000, remove_meta=0, fill=1, struct_size=None):
    o = RedactOptions()
    o.h.structSize = ctypes.sizeof(RedactOptions) if struct_size is None else struct_size
    o.h.version = API_VERSION
    o.fillRgb = fill_rgb
    o.removeMetadata = remove_meta
    o.fill = fill
    return o


def optimize_opt(max_dpi=0, jpeg_q=0, remove_meta=0, struct_size=None):
    o = OptimizeOptions()
    o.h.structSize = ctypes.sizeof(OptimizeOptions) if struct_size is None else struct_size
    o.h.version = API_VERSION
    o.maxImageDpi = max_dpi
    o.jpegQuality = jpeg_q
    o.removeMetadata = remove_meta
    return o


def save_opt(encrypt_mode=0, user=None, owner=None, perms=PERM_DEFAULT, preserve_meta=1):
    o = SaveOptions()
    o.h.structSize = ctypes.sizeof(SaveOptions)
    o.h.version = API_VERSION
    o.mode = 1
    o.garbage = 2
    o.compress = 1
    o.compressImages = 0
    o.compressFonts = 0
    o.makeBackup = 0
    o.preserveMetadata = preserve_meta
    o.encryptMode = encrypt_mode
    o.userPassword = user.encode("utf-8") if user is not None else None
    o.ownerPassword = owner.encode("utf-8") if owner is not None else None
    o.permissions = perms
    o.linearize = 0
    return o


def opt_ptr(opt):
    """把结构体转成 c_void_p 参数（opt=None -> NULL）"""
    return None if opt is None else ctypes.cast(ctypes.byref(opt), ctypes.c_void_p)


def redact_rects(api, h, page, rects, opt=None):
    arr = (EditRect * len(rects))(*rects) if rects else None
    return api["PdfEdit_RedactRects"](h, page, arr, len(rects), opt_ptr(opt))


def redact_quads(api, h, page, quads, opt=None):
    if not quads:
        return api["PdfEdit_RedactQuads"](h, page, None, 0, opt_ptr(opt))
    flat = []
    for hit in quads:
        for pts in hit["quads"]:
            q = Quad()
            q.ul, q.ur, q.ll, q.lr = pts[0], pts[1], pts[2], pts[3]
            flat.append(q)
    arr = (Quad * len(flat))(*flat)
    return api["PdfEdit_RedactQuads"](h, page, arr, len(flat), opt_ptr(opt))


def replace_text(api, h, page, old, new, style=None):
    return api["PdfEdit_ReplaceText"](
        h,
        old.encode("utf-8") if old is not None else None,
        new.encode("utf-8") if new is not None else None,
        page,
        opt_ptr(style))


def optimize(api, h, opt=None):
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_Optimize"](h, opt_ptr(opt), err, ERR_BUF)
    return rc, err.value.decode("utf-8", "replace")


def export_bytes(api, h, opt=None):
    p = ctypes.c_void_p()
    n = ctypes.c_int(0)
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_ExportBuffer"](h, ctypes.byref(opt) if opt is not None else None,
                                     ctypes.byref(p), ctypes.byref(n), err, ERR_BUF)
    data = b""
    if rc == OK and p.value:
        data = ctypes.string_at(p.value, n.value)
        api["PdfEdit_FreeBuffer"](p)
    return rc, data


def render(api, h, page, w, hh, flags=3):
    view = ImageView()
    err = ctypes.create_string_buffer(ERR_BUF)
    rc = api["PdfEdit_RenderPage"](h, page, w, hh, flags, ctypes.byref(view), err, ERR_BUF)
    if rc != OK:
        return rc, None
    raw = ctypes.string_at(view.data, view.stride * view.height)
    img = {"w": view.width, "h": view.height, "stride": view.stride, "raw": raw}
    api["PdfView_FreeImage"](ctypes.byref(view))
    return rc, img


def pixel(img, x, y):
    """返回 (r,g,b,a)；越界返回 None"""
    if img is None or x < 0 or y < 0 or x >= img["w"] or y >= img["h"]:
        return None
    off = y * img["stride"] + x * 4
    b = img["raw"]
    return (b[off], b[off + 1], b[off + 2], b[off + 3])


def center_pixel(api, h, page, w, hh, box):
    rc, img = render(api, h, page, w, hh)
    if rc != OK:
        return rc, None
    cx = int(round((box[0] + box[2] / 2.0) * (img["w"] / float(w))))
    cy = int(round((box[1] + box[3] / 2.0) * (img["h"] / float(hh))))
    return rc, pixel(img, cx, cy)


# ---------------------------------------------------------------------------
# r01 / r02 / r03 / r04：RedactRects 基础与选项
# ---------------------------------------------------------------------------
def test_redact_rects_default(api, pdf_path):
    print("== test_redact_rects_default (r01/r08) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK and h.value, f"open pdf rc={rc} err={err}")

    rc, hits0 = find_hits(api, h, "SECRET", 0)
    expect_eq(rc, OK, "FindText SECRET page0 rc")
    expect_eq(len(hits0), 1, "SECRET page0 hits = 1")
    rc, pub0 = find_hits(api, h, "PUBLIC", 0)
    expect_eq(len(pub0), 1, "PUBLIC page0 hits = 1")
    box = hit_box(hits0[0])
    check(box[2] > 10 and box[3] > 5, f"hit box positive ({box})")

    expect_eq(redact_rects(api, h, 0, [box_to_rect(box)], None), OK, "RedactRects(NULL opt) OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "SECRET page0 removed")
    expect_eq(find_count(api, h, "PUBLIC", 0)[1], 1, "PUBLIC page0 kept")
    expect_eq(find_count(api, h, "SECRET", -1)[1], 1, "SECRET page1 untouched")
    expect_eq(api["PdfEdit_CanUndo"](h), 1, "CanUndo after redact")
    check(api["PdfEdit_IsModified"](h) != 0, "IsModified after redact")

    prc, px = center_pixel(api, h, 0, 612, 792, box)
    expect_eq(prc, OK, "RenderPage after redact rc")
    check(px is not None and px[0] < 60 and px[1] < 60 and px[2] < 60,
          f"redacted area rendered black-ish (px={px})")

    # r08：Undo 恢复原文可搜，Redo 再删
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo redact OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 1, "Undo restored SECRET")
    prc, px0 = center_pixel(api, h, 0, 612, 792, box)
    check(prc == OK and px0 is not None and max(px0[0], px0[1], px0[2]) > 150,
          f"after Undo pixel not black (px={px0})")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo redact OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "Redo removed SECRET again")
    # 全部撤销回基线：IsModified 归零
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo back to baseline OK")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "IsModified back to 0 after full undo")
    api["PdfEdit_Close"](h)


def test_redact_options(api, pdf_path):
    print("== test_redact_options (r02/r03) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")
    rc, hits0 = find_hits(api, h, "SECRET", 0)
    box = hit_box(hits0[0])
    rect = box_to_rect(box)

    # fill=0 透明删除：文字没了，但该区域不是黑块
    expect_eq(redact_rects(api, h, 0, [rect], redact_opt(fill=0)), OK, "RedactRects(fill=0) OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "fill=0 removed SECRET")
    prc, px = center_pixel(api, h, 0, 612, 792, box)
    check(prc == OK and px is not None and max(px[0], px[1], px[2]) > 150,
          f"fill=0 leaves no black block (px={px})")
    api["PdfEdit_Close"](h)

    # fillRgb=0xFF0000：像素≈红
    rc, h, err = open_edit(api, pdf_path)
    rc, hits0 = find_hits(api, h, "SECRET", 0)
    box = hit_box(hits0[0])
    expect_eq(redact_rects(api, h, 0, [box_to_rect(box)], redact_opt(fill_rgb=0xFF0000, fill=1)),
              OK, "RedactRects(fillRgb=0xFF0000) OK")
    prc, px = center_pixel(api, h, 0, 612, 792, box)
    check(prc == OK and px is not None and px[0] > 180 and px[1] < 90 and px[2] < 90,
          f"redacted area rendered red-ish (px={px})")

    # removeMetadata=1 清 Info
    rc, data_before = export_bytes(api, h)
    check(rc == OK and b"M7-META-MARKER" in data_before, "Info marker present before removeMetadata")
    rc2, hits1 = find_hits(api, h, "SECRET", 1)
    box1 = hit_box(hits1[0])
    expect_eq(redact_rects(api, h, 1, [box_to_rect(box1)],
                           redact_opt(fill_rgb=0x000000, remove_meta=1)), OK,
              "RedactRects(removeMetadata=1) OK")
    rc, data_after = export_bytes(api, h)
    check(rc == OK and b"M7-META-MARKER" not in data_after, "Info marker cleared after removeMetadata=1")

    # r04 参数边界
    r = box_to_rect(box)
    expect_eq(redact_rects(api, h, 0, [r], redact_opt(struct_size=8)),
              INVALID_ARG, "opt structSize=8 -> INVALID_ARG")
    expect_eq(redact_rects(api, h, 0, [r], redact_opt(struct_size=12)),
              INVALID_ARG, "opt structSize=12 (缺 removeMetadata) -> INVALID_ARG")
    expect_eq(redact_rects(api, h, 0, [rect_struct(10, 10, 0, 20)]),
              INVALID_ARG, "rect w=0 -> INVALID_ARG")
    expect_eq(redact_rects(api, h, 0, [rect_struct(10, 10, 20, 0)]),
              INVALID_ARG, "rect h=0 -> INVALID_ARG")
    expect_eq(redact_rects(api, h, 0, [rect_struct(10, 10, -5, 5)]),
              INVALID_ARG, "rect w<0 -> INVALID_ARG")
    expect_eq(redact_rects(api, h, 2, [r]), INVALID_ARG, "page out of range -> INVALID_ARG")
    expect_eq(redact_rects(api, h, -1, [r]), INVALID_ARG, "page=-1 -> INVALID_ARG")
    expect_eq(redact_rects(api, h, 0, []), INVALID_ARG, "count=0 -> INVALID_ARG")
    expect_eq(api["PdfEdit_RedactRects"](h, 0, None, 1, None), INVALID_ARG,
              "rects=NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_RedactRects"](H(None), 0, (EditRect * 1)(r), 1, None),
              NOT_OPEN, "null handle -> NOT_OPEN")
    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r05 / r06：RedactQuads / RedactSearchText
# ---------------------------------------------------------------------------
def test_redact_quads_and_search(api, pdf_path):
    print("== test_redact_quads_and_search (r05/r06) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")

    # r05：quads 直接接 FindText 命中，只删该词
    rc, hits0 = find_hits(api, h, "SECRET", 0)
    expect_eq(len(hits0), 1, "SECRET page0 hit for quads")
    expect_eq(redact_quads(api, h, 0, hits0), OK, "RedactQuads OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "RedactQuads removed SECRET")
    expect_eq(find_count(api, h, "PUBLIC", 0)[1], 1, "RedactQuads kept PUBLIC")
    expect_eq(find_count(api, h, "SECRET", 1)[1], 1, "RedactQuads kept page1 SECRET")

    # 退化 quad -> INVALID_ARG
    bad = Quad()
    for p in (bad.ul, bad.ur, bad.ll, bad.lr):
        p.x = 0.0
        p.y = 0.0
    expect_eq(api["PdfEdit_RedactQuads"](h, 0, (Quad * 1)(bad), 1, None),
              INVALID_ARG, "degenerate quad -> INVALID_ARG")
    expect_eq(api["PdfEdit_RedactQuads"](h, 0, None, 0, None),
              INVALID_ARG, "quads count=0 -> INVALID_ARG")
    api["PdfEdit_Close"](h)

    # r06：RedactSearchText page=-1 全页删除
    rc, h, err = open_edit(api, pdf_path)
    expect_eq(api["PdfEdit_RedactSearchText"](h, b"SECRET", -1, None), OK,
              "RedactSearchText(-1) OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "search redact page0 removed")
    expect_eq(find_count(api, h, "SECRET", 1)[1], 0, "search redact page1 removed")
    expect_eq(find_count(api, h, "PUBLIC", -1)[1], 2, "search redact kept PUBLIC both pages")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo search redact OK")
    expect_eq(find_count(api, h, "SECRET", -1)[1], 2, "Undo restored SECRET both pages")
    api["PdfEdit_Close"](h)

    # 空词 / 0 命中：OK 且不改会话
    rc, h, err = open_edit(api, pdf_path)
    expect_eq(api["PdfEdit_RedactSearchText"](h, b"", -1, None), OK, "empty query -> OK")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "empty query no undo push")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "empty query not modified")
    expect_eq(api["PdfEdit_RedactSearchText"](h, b"NOSUCHWORD", -1, None), OK,
              "zero-hit query -> OK")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "zero-hit query no undo push")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "zero-hit query not modified")
    expect_eq(api["PdfEdit_RedactSearchText"](h, None, -1, None), INVALID_ARG, "query NULL -> -1")
    expect_eq(api["PdfEdit_RedactSearchText"](h, b"SECRET", -2, None), INVALID_ARG,
              "page=-2 -> INVALID_ARG")
    expect_eq(api["PdfEdit_RedactSearchText"](h, b"SECRET", 5, None), INVALID_ARG,
              "page=5 -> INVALID_ARG")
    bad_opt = redact_opt(struct_size=8)
    expect_eq(api["PdfEdit_RedactSearchText"](h, b"SECRET", -1, opt_ptr(bad_opt)), INVALID_ARG,
              "search + bad structSize -> INVALID_ARG")
    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r07：旋转页 / CropBox 页
# ---------------------------------------------------------------------------
def test_redact_rotated(api, rot_path):
    print("== test_redact_rotated (r07) ==")
    for page in (0, 1, 2):
        rc, h, err = open_edit(api, rot_path)
        check(rc == OK, f"open rotated pdf rc={rc} err={err}")
        rc, hits = find_hits(api, h, "ROTWORD", page)
        expect_eq(rc, OK, f"FindText ROTWORD page{page} rc")
        expect_eq(len(hits), 1, f"ROTWORD hit on page{page}")
        if hits:
            expect_eq(redact_quads(api, h, page, hits), OK,
                      f"RedactQuads on rotated page{page} OK")
            expect_eq(find_count(api, h, "ROTWORD", page)[1], 0,
                      f"ROTWORD removed on rotated page{page}")
            box = hit_box(hits[0])
            expect_eq(redact_rects(api, h, page, [box_to_rect(box)],
                                   redact_opt(fill_rgb=0x00FF00)), OK,
                      f"RedactRects on rotated page{page} OK (rect path)")
        api["PdfEdit_Close"](h)

    # 旋转页用 RedactRects 单独验证：命中矩形落位后该页 0 命中
    rc, h, err = open_edit(api, rot_path)
    for page in (0, 1, 2):
        rc, hits = find_hits(api, h, "ROTWORD", page)
        if hits:
            box = hit_box(hits[0])
            rc2 = redact_rects(api, h, page, [rect_struct(box[0], box[1], box[2], box[3])], None)
            expect_eq(rc2, OK, f"RedactRects(no pad) page{page} OK")
    expect_eq(find_count(api, h, "ROTWORD", -1)[1], 0, "all rotated pages redacted")
    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r10 / r11：ReplaceText
# ---------------------------------------------------------------------------
def test_replace_text(api, pdf_path, tmpdir):
    print("== test_replace_text (r10/r11) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")

    # 基本替换（style=NULL，fontPath 空走 @document）
    expect_eq(replace_text(api, h, 0, "SECRET", "REPLACED", None), OK, "ReplaceText OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "old word removed")
    expect_eq(find_count(api, h, "REPLACED", 0)[1], 1, "new word inserted")
    expect_eq(api["PdfEdit_CanUndo"](h), 1, "ReplaceText pushed 1 undo step")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo replace OK")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 1, "Undo restored old word")
    expect_eq(find_count(api, h, "REPLACED", 0)[1], 0, "Undo removed new word")

    # page=-1 全页替换
    expect_eq(replace_text(api, h, -1, "SECRET", "ZZZ", None), OK, "ReplaceText page=-1 OK")
    expect_eq(find_count(api, h, "SECRET", -1)[1], 0, "all SECRET replaced")
    expect_eq(find_count(api, h, "ZZZ", -1)[1], 2, "ZZZ appears on both pages")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo all-page replace OK")
    expect_eq(find_count(api, h, "SECRET", -1)[1], 2, "restored both pages")

    # r11：0 命中 -> OK 且不改会话
    can_undo_before = api["PdfEdit_CanUndo"](h)
    mod_before = api["PdfEdit_IsModified"](h)
    expect_eq(replace_text(api, h, 0, "NOSUCHWORD", "X", None), OK, "0-hit replace -> OK")
    expect_eq(api["PdfEdit_CanUndo"](h), can_undo_before, "0-hit replace keeps CanUndo")
    expect_eq(api["PdfEdit_IsModified"](h), mod_before, "0-hit replace keeps IsModified")

    # newText="" 等价只删除
    expect_eq(replace_text(api, h, 0, "PUBLIC", "", None), OK, "ReplaceText newText='' OK")
    expect_eq(find_count(api, h, "PUBLIC", 0)[1], 0, "empty newText deletes old word")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo delete OK")
    expect_eq(find_count(api, h, "PUBLIC", 0)[1], 1, "Undo restored PUBLIC")

    # 非法参数
    expect_eq(replace_text(api, h, 0, "", "X", None), INVALID_ARG, "oldText empty -> INVALID_ARG")
    expect_eq(replace_text(api, h, 0, None, "X", None), INVALID_ARG, "oldText NULL -> INVALID_ARG")
    expect_eq(replace_text(api, h, 9, "SECRET", "X", None), INVALID_ARG,
              "page out of range -> INVALID_ARG")
    expect_eq(replace_text(api, h, -2, "SECRET", "X", None), INVALID_ARG,
              "page=-2 -> INVALID_ARG")

    # style 生效（红色 + 指定字号）
    st = TextStyle()
    st.h.structSize = ctypes.sizeof(TextStyle)
    st.h.version = API_VERSION
    st.fontPath = None
    st.fontSizePt = 16.0
    st.color = Color(220, 30, 30, 255)
    st.bold = 0
    st.alignment = 0
    st.lineHeight = 1.2
    st.opacity = 1.0
    st.autoWrap = 0
    st.backgroundRgb = -1
    expect_eq(replace_text(api, h, 0, "SECRET", "NEWWORD", st), OK, "ReplaceText with style OK")
    expect_eq(find_count(api, h, "NEWWORD", 0)[1], 1, "styled new word found")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "old word gone with style")

    # 保存重开校验新词仍在
    saved = os.path.join(tmpdir, "m7_replace_saved.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"Save after replace OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)
    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen replaced pdf rc={rc} err={err}")
    expect_eq(find_count(api, h2, "NEWWORD", -1)[1], 1, "reopened: new word persisted")
    expect_eq(find_count(api, h2, "SECRET", 0)[1], 0, "reopened: old word still gone")
    api["PdfEdit_Close"](h2)


# ---------------------------------------------------------------------------
# r12 / r13：Optimize
# ---------------------------------------------------------------------------
def test_optimize(api, img_path, tmpdir):
    print("== test_optimize (r12/r13) ==")
    rc, h, err = open_edit(api, img_path)
    check(rc == OK, f"open img pdf rc={rc} err={err}")
    expect_eq(api["PdfEdit_GetPageCount"](h), 1, "img pdf pageCount = 1")
    expect_eq(find_count(api, h, "IMGPAGE", -1)[1], 1, "img pdf text found")

    rc, s0 = export_bytes(api, h)
    expect_eq(rc, OK, "export baseline OK")
    base_size = len(s0)
    check(base_size > 50000, f"baseline size large ({base_size})")

    # opt=NULL：仅回收/压缩，体积不增
    rc, oerr = optimize(api, h, None)
    expect_eq(rc, OK, f"Optimize(NULL) OK (err={oerr})")
    rc, s1 = export_bytes(api, h)
    check(rc == OK and len(s1) <= base_size, f"Optimize(NULL) size not larger ({len(s1)} <= {base_size})")
    expect_eq(api["PdfEdit_GetPageCount"](h), 1, "page count unchanged after Optimize(NULL)")
    expect_eq(find_count(api, h, "IMGPAGE", -1)[1], 1, "text preserved after Optimize(NULL)")

    # 降采样：体积明显下降
    rc, oerr = optimize(api, h, optimize_opt(max_dpi=72))
    expect_eq(rc, OK, f"Optimize(maxImageDpi=72) OK (err={oerr})")
    rc, s2 = export_bytes(api, h)
    check(rc == OK and len(s2) < len(s1), f"downsample reduced size ({len(s2)} < {len(s1)})")
    expect_eq(api["PdfEdit_GetPageCount"](h), 1, "page count unchanged after Optimize")
    expect_eq(find_count(api, h, "IMGPAGE", -1)[1], 1, "text preserved after Optimize")
    expect_eq(api["PdfEdit_CanUndo"](h), 1, "Optimize pushed 1 undo step")

    # 幂等：同参数第二次 no-op（字节不再变、不重复压栈）
    rc, oerr = optimize(api, h, optimize_opt(max_dpi=72))
    expect_eq(rc, OK, f"Optimize same params again OK (err={oerr})")
    rc, s3 = export_bytes(api, h)
    expect_eq(len(s3), len(s2), "second Optimize identical size (no-op)")
    expect_eq(api["PdfEdit_CanUndo"](h), 1, "no-op Optimize did not push another undo")

    # 换参数（removeMetadata=1）应重新生效
    rc, oerr = optimize(api, h, optimize_opt(max_dpi=72, remove_meta=1))
    expect_eq(rc, OK, f"Optimize with removeMetadata OK (err={oerr})")
    rc, s4 = export_bytes(api, h)
    check(rc == OK and len(s4) < len(s3) + 4096, "Optimize new params succeeded")

    # Undo 逐步回退：先撤 removeMetadata 那次，再撤降采样那次（体积回升到降采样前）
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo Optimize(removeMetadata) OK")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo Optimize(downsample) OK")
    rc, su = export_bytes(api, h)
    check(rc == OK and len(su) > len(s2), f"Undo restored larger doc ({len(su)} > {len(s2)})")
    expect_eq(find_count(api, h, "IMGPAGE", -1)[1], 1, "Undo Optimize keeps text")

    # r13 边界
    rc, _ = optimize(api, h, optimize_opt(max_dpi=-1))
    expect_eq(rc, INVALID_ARG, "maxImageDpi=-1 -> INVALID_ARG")
    rc, _ = optimize(api, h, optimize_opt(max_dpi=2401))
    expect_eq(rc, INVALID_ARG, "maxImageDpi=2401 -> INVALID_ARG")
    rc, _ = optimize(api, h, optimize_opt(jpeg_q=-5))
    expect_eq(rc, INVALID_ARG, "jpegQuality=-5 -> INVALID_ARG")
    rc, _ = optimize(api, h, optimize_opt(jpeg_q=101))
    expect_eq(rc, INVALID_ARG, "jpegQuality=101 -> INVALID_ARG")
    rc, _ = optimize(api, h, optimize_opt(struct_size=8))
    expect_eq(rc, INVALID_ARG, "optimize opt structSize=8 -> INVALID_ARG")
    # 空句柄
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Optimize"](H(None), None, errb, ERR_BUF), NOT_OPEN,
              "Optimize null handle -> NOT_OPEN")
    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r14：SetPasswords
# ---------------------------------------------------------------------------
def test_passwords(api, pdf_path, tmpdir):
    print("== test_passwords (r14) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")

    expect_eq(api["PdfEdit_SetPasswords"](h, b"u", b"", PERM_DEFAULT), INVALID_ARG,
              "ownerPassword empty -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetPasswords"](h, b"u", None, PERM_DEFAULT), INVALID_ARG,
              "ownerPassword NULL -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetPasswords"](h, b"u" * 200, b"o", PERM_DEFAULT), INVALID_ARG,
              "userPassword > 127B -> INVALID_ARG")
    expect_eq(api["PdfEdit_SetPasswords"](h, b"", b"o" * 200, PERM_DEFAULT), INVALID_ARG,
              "ownerPassword > 127B -> INVALID_ARG")

    # SetPasswords 独立生效：不改工作副本、不新增 Undo、不影响 IsModified
    expect_eq(api["PdfEdit_SetPasswords"](h, b"userpw", b"ownerpw", PERM_DEFAULT), OK,
              "SetPasswords OK")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "SetPasswords does not modify doc")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "SetPasswords does not push undo")

    # KEEP 保存 -> 按密码重设 AES-256，重开需密码
    p1 = os.path.join(tmpdir, "m7_pwd_keep.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, p1.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"Save(KEEP with SetPasswords) OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    rc, h1, err = open_edit(api, p1, None)
    expect_eq(rc, PASSWORD, f"reopen without password -> PASSWORD (rc={rc})")
    if h1.value:
        api["PdfEdit_Close"](h1)
    rc, h1, err = open_edit(api, p1, "wrongpw")
    expect_eq(rc, BAD_PASSWORD, f"reopen with wrong password -> BAD_PASSWORD (rc={rc})")
    if h1.value:
        api["PdfEdit_Close"](h1)
    rc, h1, err = open_edit(api, p1, "userpw")
    expect_eq(rc, OK, f"reopen with user password OK (rc={rc} err={err})")
    if h1.value:
        api["PdfEdit_Close"](h1)

    # encryptMode=1 保存后基线视为明文，后续 KEEP 输出明文
    rc, h, err = open_edit(api, pdf_path)
    expect_eq(api["PdfEdit_SetPasswords"](h, b"userpw", b"ownerpw", PERM_DEFAULT), OK,
              "SetPasswords again OK")
    p2 = os.path.join(tmpdir, "m7_pwd_plain.pdf")
    expect_eq(api["PdfEdit_Save"](h, p2.encode("utf-8"), ctypes.byref(save_opt(encrypt_mode=1)),
                                  errb, ERR_BUF), OK, "Save(encryptMode=1) OK")
    rc, h2, err = open_edit(api, p2, None)
    expect_eq(rc, OK, f"reopen encryptMode=1 output without password OK (rc={rc} err={err})")
    if h2.value:
        api["PdfEdit_Close"](h2)
    # 仍持有会话 h：KEEP 再保存应输出明文
    p3 = os.path.join(tmpdir, "m7_pwd_keep_after_plain.pdf")
    expect_eq(api["PdfEdit_Save"](h, p3.encode("utf-8"), None, errb, ERR_BUF), OK,
              "Save(KEEP after encryptMode=1) OK")
    rc, h3, err = open_edit(api, p3, None)
    expect_eq(rc, OK, f"KEEP after encryptMode=1 outputs plaintext (rc={rc} err={err})")
    if h3.value:
        api["PdfEdit_Close"](h3)
    api["PdfEdit_Close"](h)

    # encryptMode=2 覆盖：以该次选项为准
    rc, h, err = open_edit(api, pdf_path)
    expect_eq(api["PdfEdit_SetPasswords"](h, b"olduser", b"oldowner", PERM_DEFAULT), OK,
              "SetPasswords(old) OK")
    p4 = os.path.join(tmpdir, "m7_pwd_override.pdf")
    expect_eq(api["PdfEdit_Save"](h, p4.encode("utf-8"),
                                  ctypes.byref(save_opt(encrypt_mode=2, user="u2", owner="o2")),
                                  errb, ERR_BUF), OK, "Save(encryptMode=2 override) OK")
    api["PdfEdit_Close"](h)
    rc, h4, err = open_edit(api, p4, "olduser")
    check(rc == BAD_PASSWORD or rc == PASSWORD, f"old password rejected after override (rc={rc})")
    if h4.value:
        api["PdfEdit_Close"](h4)
    rc, h4, err = open_edit(api, p4, "u2")
    expect_eq(rc, OK, f"override password opens file (rc={rc} err={err})")
    if h4.value:
        api["PdfEdit_Close"](h4)


# ---------------------------------------------------------------------------
# r15：maxSnapshotBytes / maxSteps
# ---------------------------------------------------------------------------
def undo_steps(api, h):
    n = 0
    while api["PdfEdit_Undo"](h) == OK and n < 100:
        n += 1
    return n


def test_history_budget(api, pdf_path):
    print("== test_history_budget (r15) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")

    expect_eq(api["PdfEdit_SetHistoryLimit"](h, 0, -1), INVALID_ARG,
              "SetHistoryLimit maxSnapshotBytes=-1 -> INVALID_ARG")

    # 字节预算：10 步编辑后应被 FIFO 裁剪，但仍至少保留最近 1 步
    expect_eq(api["PdfEdit_SetHistoryLimit"](h, 0, 4096), OK, "SetHistoryLimit(0, 4096) OK")
    for i in range(10):
        rc2 = api["PdfEdit_SetMetadata"](h, b"title", f"BUDGET-{i}".encode("utf-8"))
        expect_eq(rc2, OK, f"SetMetadata step {i} OK")
    steps = undo_steps(api, h)
    check(1 <= steps < 10, f"byte budget trimmed undo steps (steps={steps})")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "fully undone after budget trim")
    api["PdfEdit_Close"](h)

    # maxSteps=3：最多保留 3 步
    rc, h, err = open_edit(api, pdf_path)
    expect_eq(api["PdfEdit_SetHistoryLimit"](h, 3, 0), OK, "SetHistoryLimit(3, 0) OK")
    for i in range(5):
        expect_eq(api["PdfEdit_SetMetadata"](h, b"author", f"STEPS-{i}".encode("utf-8")), OK,
                  f"SetMetadata for steps {i} OK")
    steps = undo_steps(api, h)
    expect_eq(steps, 3, "maxSteps=3 keeps exactly 3 undo steps")
    api["PdfEdit_Close"](h)

    # 调大/调小不破坏会话
    rc, h, err = open_edit(api, pdf_path)
    expect_eq(api["PdfEdit_SetHistoryLimit"](h, 20, 0), OK, "restore default steps OK")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "no undo on fresh session")
    expect_eq(api["PdfEdit_Undo"](h), STATE, "Undo with empty stack -> STATE")
    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r09 / r16：进度取消与回调重入
# ---------------------------------------------------------------------------
def test_progress_cancel_and_reentrancy(api, pdf_path, tmpdir):
    print("== test_progress_cancel_and_reentrancy (r09/r16) ==")
    ProgressCB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                  ctypes.c_char_p, ctypes.c_void_p)

    # r09：取消不碰历史（undo/redo 栈与调用前一致）
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")
    expect_eq(replace_text(api, h, 0, "PUBLIC", "PUB2", None), OK, "prepare edit OK")
    expect_eq(api["PdfEdit_Undo"](h), OK, "prepare undo OK")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "state before cancel: canUndo=0")
    expect_eq(api["PdfEdit_CanRedo"](h), 1, "state before cancel: canRedo=1")

    cancel_calls = {"n": 0}

    def cancel_prog(done, total, stage, ud):
        cancel_calls["n"] += 1
        return 1

    ccb = ProgressCB(cancel_prog)
    expect_eq(api["PdfEdit_SetProgressCallback"](h, ctypes.cast(ccb, ctypes.c_void_p), None),
              OK, "SetProgressCallback(cancel) OK")
    rc, hits = find_hits(api, h, "SECRET", 0)
    box = hit_box(hits[0])
    expect_eq(redact_rects(api, h, 0, [box_to_rect(box)]), CANCELLED,
              "RedactRects cancelled -> CANCELLED(-9)")
    check(cancel_calls["n"] >= 1, f"cancel callback invoked ({cancel_calls['n']})")
    expect_eq(api["PdfEdit_CanUndo"](h), 0, "cancel keeps canUndo=0")
    expect_eq(api["PdfEdit_CanRedo"](h), 1, "cancel preserves redo stack")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 1, "cancel leaves document untouched")
    expect_eq(api["PdfEdit_IsModified"](h), 0, "cancel leaves IsModified=0")

    # Save 取消不落盘
    out_path = os.path.join(tmpdir, "m7_cancelled_save.pdf")
    if os.path.exists(out_path):
        os.remove(out_path)
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, out_path.encode("utf-8"), None, errb, ERR_BUF), CANCELLED,
              "Save cancelled -> CANCELLED(-9)")
    check(not os.path.exists(out_path), "cancelled Save did not write file")

    # Optimize 取消 -> 回滚
    rc, oerr = optimize(api, h, optimize_opt(max_dpi=72))
    expect_eq(rc, CANCELLED, f"Optimize cancelled -> CANCELLED (err={oerr})")
    expect_eq(api["PdfEdit_CanRedo"](h), 1, "cancelled Optimize preserves redo")

    # 清掉回调，恢复可用
    expect_eq(api["PdfEdit_SetProgressCallback"](h, None, None), OK, "clear progress callback OK")
    api["PdfEdit_Close"](h)

    # r16：回调内重入撤销 -> BUSY(-12)
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf for reentrancy rc={rc} err={err}")
    undo_rcs = []

    def reentrant_prog(done, total, stage, ud):
        undo_rcs.append(api["PdfEdit_Undo"](h))
        return 0

    rcb = ProgressCB(reentrant_prog)
    expect_eq(api["PdfEdit_SetProgressCallback"](h, ctypes.cast(rcb, ctypes.c_void_p), None),
              OK, "SetProgressCallback(reentrant) OK")
    rc, hits = find_hits(api, h, "SECRET", 0)
    box = hit_box(hits[0])
    expect_eq(redact_rects(api, h, 0, [box_to_rect(box)]), OK,
              "RedactRects still OK when callback ignores BUSY")
    check(len(undo_rcs) >= 1, f"reentrant undo attempted ({len(undo_rcs)} times)")
    check(all(x == BUSY for x in undo_rcs),
          f"reentrant Undo inside progress callback -> BUSY(-12) (got {undo_rcs})")
    expect_eq(find_count(api, h, "SECRET", 0)[1], 0, "outer redact applied normally")
    expect_eq(api["PdfEdit_SetProgressCallback"](h, None, None), OK, "clear reentrant callback OK")
    api["PdfEdit_Close"](h)


# ---------------------------------------------------------------------------
# r17：保存重开（搜索 + 像素）
# ---------------------------------------------------------------------------
def test_save_reopen_validate(api, pdf_path, tmpdir):
    print("== test_save_reopen_validate (r17) ==")
    rc, h, err = open_edit(api, pdf_path)
    check(rc == OK, f"open pdf rc={rc} err={err}")
    rc, hits = find_hits(api, h, "SECRET", 0)
    box = hit_box(hits[0])
    expect_eq(redact_rects(api, h, 0, [box_to_rect(box)], redact_opt(fill_rgb=0x000000)),
              OK, "redact before save OK")
    saved = os.path.join(tmpdir, "m7_saved.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"Save redacted pdf OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    data = open(saved, "rb").read()
    rc, h2, err = open_mem(api, data)
    check(rc == OK, f"OpenFromMemory(saved) rc={rc} err={err}")
    expect_eq(api["PdfEdit_GetPageCount"](h2), 2, "reopened pageCount = 2")
    expect_eq(find_count(api, h2, "SECRET", 0)[1], 0, "reopened: SECRET gone on page0")
    expect_eq(find_count(api, h2, "SECRET", 1)[1], 1, "reopened: SECRET kept on page1")
    expect_eq(find_count(api, h2, "PUBLIC", 0)[1], 1, "reopened: PUBLIC kept on page0")
    prc, px = center_pixel(api, h2, 0, 612, 792, box)
    expect_eq(prc, OK, "reopened render rc")
    check(px is not None and px[0] < 60 and px[1] < 60 and px[2] < 60,
          f"reopened redacted area still black-ish (px={px})")
    api["PdfEdit_Close"](h2)


# ---------------------------------------------------------------------------
# r20：脱敏深层资源（Pattern / SMask / Type3）
# ---------------------------------------------------------------------------
def test_redact_deep_pattern(api, tmpdir):
    print("== test_redact_deep_pattern (r20) ==")
    path = os.path.join(tmpdir, "m7_deep_pattern.pdf")
    with open(path, "wb") as f:
        f.write(make_deep_pattern_pdf())
    rc, h, err = open_edit(api, path)
    check(rc == OK, f"open pattern pdf rc={rc} err={err}")
    rc, hidden0 = find_hits(api, h, "HIDDENWORD", 0)
    expect_eq((rc, len(hidden0)), (OK, 1), "pattern HIDDENWORD searchable before redact")
    rc, public0 = find_hits(api, h, "PUBLICWORD", 0)
    expect_eq((rc, len(public0)), (OK, 1), "pattern PUBLICWORD searchable before redact")

    # 页面内容在 cm(30,0) 平移后使用 pattern；第一处可见 HIDDENWORD 位于用户空间
    # x192..268 / y568..588（显示坐标 y204..224），脱敏框只覆盖该处，不触及 PUBLICWORD
    expect_eq(redact_rects(api, h, 0, [rect_struct(192, 204, 76, 20)], redact_opt(fill=0)),
              OK, "RedactRects over pattern secret OK")
    expect_eq(find_count(api, h, "HIDDENWORD", 0)[1], 0, "pattern HIDDENWORD removed")
    expect_eq(find_count(api, h, "PUBLICWORD", 0)[1], 1, "pattern PUBLICWORD kept")

    saved = os.path.join(tmpdir, "m7_deep_pattern_saved.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"save pattern redacted PDF OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    raw = open(saved, "rb").read()
    check(not pdf_stream_contains(raw, b"HIDDENWORD"),
          "saved PDF no longer contains HIDDENWORD (raw or decompressed pattern stream)")
    check(pdf_stream_contains(raw, b"PUBLICWORD"),
          "saved PDF still contains PUBLICWORD in pattern stream (precision kept)")

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen pattern redacted PDF rc={rc} err={err}")
    expect_eq(find_count(api, h2, "HIDDENWORD", 0)[1], 0, "reopened: HIDDENWORD still gone")
    expect_eq(find_count(api, h2, "PUBLICWORD", 0)[1], 1, "reopened: PUBLICWORD still searchable")
    api["PdfEdit_Close"](h2)


def test_redact_deep_smask(api, tmpdir):
    print("== test_redact_deep_smask (r20) ==")
    path = os.path.join(tmpdir, "m7_deep_smask.pdf")
    with open(path, "wb") as f:
        f.write(make_deep_smask_pdf())
    rc, h, err = open_edit(api, path)
    check(rc == OK, f"open smask pdf rc={rc} err={err}")
    rc, hs = find_hits(api, h, "MASKSECRET", 0)
    expect_eq((rc, len(hs)), (OK, 1), "smask MASKSECRET searchable before redact")
    rc, hp = find_hits(api, h, "MASKPUBLIC", 0)
    expect_eq((rc, len(hp)), (OK, 1), "smask MASKPUBLIC searchable before redact")
    box_s = hit_box(hs[0])
    box_p = hit_box(hp[0])
    rs = EditRect(box_s[0], box_s[1], box_s[2], box_s[3])
    rp = EditRect(box_p[0], box_p[1], box_p[2], box_p[3])
    dark_s0 = ink_pixels(api, h, 0, rs)
    dark_p0 = ink_pixels(api, h, 0, rp)
    check(dark_s0 > 50 and dark_p0 > 50,
          f"luminosity mask makes masked fill visible (secret_ink={dark_s0}, public_ink={dark_p0})")

    # 只脱敏 MASKSECRET（gs 发生在 cm(100,50) 平移后：mask 空间需按 CTM 映射）
    expect_eq(redact_rects(api, h, 0, [box_to_rect(box_s)], redact_opt(fill=0)),
              OK, "RedactRects over smask secret OK")
    expect_eq(find_count(api, h, "MASKSECRET", 0)[1], 0, "smask MASKSECRET removed")
    expect_eq(find_count(api, h, "MASKPUBLIC", 0)[1], 1, "smask MASKPUBLIC kept")
    dark_s1 = ink_pixels(api, h, 0, rs)
    dark_p1 = ink_pixels(api, h, 0, rp)
    expect_eq(dark_s1, 0, "redacted smask text no longer rendered (ink pixels 0)")
    check(dark_p1 > 50, f"masked public text still rendered (ink={dark_p1})")

    saved = os.path.join(tmpdir, "m7_deep_smask_saved.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"save smask redacted PDF OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    raw = open(saved, "rb").read()
    check(not pdf_stream_contains(raw, b"MASKSECRET"),
          "saved PDF no longer contains MASKSECRET (raw or decompressed smask stream)")
    check(pdf_stream_contains(raw, b"MASKPUBLIC"),
          "saved PDF still contains MASKPUBLIC in smask stream")

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen smask redacted PDF rc={rc} err={err}")
    expect_eq(find_count(api, h2, "MASKSECRET", 0)[1], 0, "reopened: MASKSECRET still gone")
    expect_eq(find_count(api, h2, "MASKPUBLIC", 0)[1], 1, "reopened: MASKPUBLIC still searchable")
    api["PdfEdit_Close"](h2)


def test_redact_deep_type3(api, tmpdir):
    print("== test_redact_deep_type3 (r20) ==")
    path = os.path.join(tmpdir, "m7_deep_type3.pdf")
    with open(path, "wb") as f:
        f.write(make_deep_type3_pdf())
    rc, h, err = open_edit(api, path)
    check(rc == OK, f"open type3 pdf rc={rc} err={err}")
    rc, hits = find_hits(api, h, "ABCDEFG", 0)
    expect_eq((rc, len(hits)), (OK, 1), "type3 ABCDEFG searchable before redact")

    # 字形宽 20pt：A 72..92, B 92..112, C 112..132, D 132..152, E 152..172 ...
    # 脱敏框 (94,166,56,32) 只覆盖 B/C/D，留下 A/E/F/G 仍显示
    expect_eq(redact_rects(api, h, 0, [rect_struct(94, 166, 56, 32)], redact_opt(fill=0)),
              OK, "RedactRects over middle Type3 glyphs OK")
    saved = os.path.join(tmpdir, "m7_deep_type3_saved.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"save type3 redacted PDF OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)

    raw = open(saved, "rb").read()
    for ch in ("B", "C", "D"):
        check(not pdf_stream_contains(raw, f"S4CRET_{ch}".encode()),
              f"unused Type3 CharProc g{ch} cleared (S4CRET_{ch} gone from PDF)")
    for ch in ("A", "E", "F", "G"):
        check(pdf_stream_contains(raw, f"S4CRET_{ch}".encode()),
              f"still-shown Type3 CharProc g{ch} kept")

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen type3 redacted PDF rc={rc} err={err}")
    ink = ink_pixels(api, h2, 0, EditRect(70, 168, 150, 30))
    check(ink > 50, f"remaining Type3 glyphs still render (ink={ink})")
    api["PdfEdit_Close"](h2)


# ---------------------------------------------------------------------------
# r21：FlattenAnnotations 生产化（矢量烘焙 / 栅格回退 / 自动展平表单 / 取消回滚）
# ---------------------------------------------------------------------------
def pixel_diff(img_a, img_b, step=2):
    if img_a is None or img_b is None:
        return -1
    w = min(img_a["w"], img_b["w"])
    h = min(img_a["h"], img_b["h"])
    diff = 0
    for y in range(0, h, step):
        for x in range(0, w, step):
            pa = pixel(img_a, x, y)
            pb = pixel(img_b, x, y)
            if pa is not None and pb is not None and (
                    abs(pa[0] - pb[0]) + abs(pa[1] - pb[1]) + abs(pa[2] - pb[2])) > 60:
                diff += 1
    return diff


def test_flatten_annotations_production(api, tmpdir):
    print("== test_flatten_annotations_production (r21) ==")
    src = os.path.join(tmpdir, "m7_flatten_src.pdf")
    with open(src, "wb") as f:
        f.write(make_text_pdf([
            {"lines": [("FLATTEN VECTOR PAGE", 72, 700, 16), ("KEEP TEXT SEARCH", 72, 660, 12)]},
            {"lines": [("SECOND PAGE", 72, 700, 16)]},
        ]))
    rc, h, err = open_edit(api, src)
    check(rc == OK, f"open flatten src rc={rc} err={err}")
    expect_eq(api["PdfEdit_AddShape"](h, 0, 2, EditRect(80, 80, 120, 60), None),
              OK, "AddShape on page0")
    ts = TextStyle()
    ts.h.structSize = ctypes.sizeof(TextStyle)
    ts.h.version = API_VERSION
    ts.fontSizePt = 14.0
    ts.lineHeight = 1.2
    expect_eq(api["PdfEdit_AddTextBox"](h, 0, ctypes.byref(EditRect(80, 500, 200, 60)),
                                        b"BoxLabel", ctypes.byref(ts)),
              OK, "AddTextBox on page0")
    # AddTextBox 直接写入页面内容流（矢量文字），不产生注解；此处只有 AddShape 的 1 个 Square 注解
    expect_eq(len(list_annots(api, h, 0)[1]), 1, "page0 has 1 annotation (shape) before flatten")
    rc, before = render(api, h, 0, 612, 792)
    expect_eq(rc, OK, "render before flatten rc")

    p0 = ctypes.c_int(0)
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p0), 1, 2),
              INVALID_ARG, "FlattenAnnotations flags=2 -> INVALID_ARG")
    expect_eq(len(list_annots(api, h, 0)[1]), 1, "rejected flags keeps annotations")

    # 进度取消：回滚文档且不产生撤销步
    ProgressCB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                  ctypes.c_char_p, ctypes.c_void_p)
    cancel_calls = {"n": 0}

    def cancel_prog(done, total, stage, ud):
        cancel_calls["n"] += 1
        return 1

    ccb = ProgressCB(cancel_prog)
    expect_eq(api["PdfEdit_SetProgressCallback"](h, ctypes.cast(ccb, ctypes.c_void_p), None),
              OK, "SetProgressCallback(cancel) OK")
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p0), 1, 0),
              CANCELLED, "cancelled flatten -> CANCELLED(-9)")
    check(cancel_calls["n"] >= 1, f"flatten progress callback invoked ({cancel_calls['n']})")
    expect_eq(len(list_annots(api, h, 0)[1]), 1, "cancelled flatten keeps annotation")
    expect_eq(api["PdfEdit_SetProgressCallback"](h, None, None), OK, "clear progress callback OK")

    # 默认 flags=0：矢量烘焙
    expect_eq(api["PdfEdit_FlattenAnnotations"](h, ctypes.byref(p0), 1, 0),
              OK, "FlattenAnnotations vector bake OK")
    expect_eq(len(list_annots(api, h, 0)[1]), 0, "page0 annotations removed after vector flatten")
    rc, after = render(api, h, 0, 612, 792)
    expect_eq(rc, OK, "render after vector flatten rc")
    expect_eq(pixel_diff(before, after), 0, "vector flatten pixel-identical in memory")
    expect_eq(api["PdfEdit_Undo"](h), OK, "Undo vector flatten OK")
    expect_eq(len(list_annots(api, h, 0)[1]), 1, "Undo restores annotation")
    expect_eq(api["PdfEdit_Redo"](h), OK, "Redo vector flatten OK")
    expect_eq(len(list_annots(api, h, 0)[1]), 0, "Redo removes annotations again")

    saved = os.path.join(tmpdir, "m7_flatten_vector.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h, saved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"save vector flattened PDF OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h)
    raw = open(saved, "rb").read()
    check(b"/ApScFlt_" in raw, "vector flattened PDF bakes annotation AP as Form XObject (/ApScFlt_)")
    check(b"/ImScM5_" not in raw, "vector flattened PDF has no full-page raster overlay")

    rc, h2, err = open_edit(api, saved)
    check(rc == OK, f"reopen vector flattened PDF rc={rc} err={err}")
    expect_eq(len(list_annots(api, h2, 0)[1]), 0, "reopened flattened PDF has 0 annotations")
    expect_eq(find_count(api, h2, "KEEP TEXT SEARCH", 0)[1], 1,
              "reopened: original text still searchable")
    expect_eq(find_count(api, h2, "BoxLabel", 0)[1], 1,
              "reopened: flattened textbox text still searchable (vector kept)")
    rc, reopened = render(api, h2, 0, 612, 792)
    expect_eq(rc, OK, "render reopened flattened PDF rc")
    expect_eq(pixel_diff(before, reopened), 0,
              "reopened flattened PDF pixel-identical to live annotations")
    api["PdfEdit_Close"](h2)

    # flags=1：整页栅格回退（旧 POC 行为）
    rc, h3, err = open_edit(api, src)
    check(rc == OK, f"open flatten src for raster rc={rc} err={err}")
    expect_eq(api["PdfEdit_AddShape"](h3, 1, 2, EditRect(80, 80, 120, 60), None),
              OK, "AddShape on page1")
    p1 = ctypes.c_int(1)
    expect_eq(api["PdfEdit_FlattenAnnotations"](h3, ctypes.byref(p1), 1, 1),
              OK, "FlattenAnnotations raster (flags=1) OK")
    expect_eq(len(list_annots(api, h3, 1)[1]), 0, "page1 annotations removed after raster flatten")
    rsaved = os.path.join(tmpdir, "m7_flatten_raster.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](h3, rsaved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"save raster flattened PDF OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](h3)
    rraw = open(rsaved, "rb").read()
    check(b"/ImScM5_" in rraw, "raster flattened PDF uses /ImScM5_ overlay image")
    check(b"/ApScFlt_" not in rraw, "raster flattened PDF does not use /ApScFlt_")

    # Widget 页：自动先整表展平（等价 FlattenForm）再烘焙其余注解
    wsrc = os.path.join(tmpdir, "m7_flatten_widget_src.pdf")
    with open(wsrc, "wb") as f:
        f.write(make_widget_form_pdf())
    rc, hw, err = open_edit(api, wsrc)
    check(rc == OK, f"open widget form PDF rc={rc} err={err}")
    rc, fields0 = list_form_fields(api, hw)
    check(rc == OK and len(fields0) == 1, f"widget PDF starts with 1 form field (rc={rc}, n={len(fields0)})")
    expect_eq(api["PdfEdit_FlattenAnnotations"](hw, None, 0, 0), OK,
              "FlattenAnnotations(pages=NULL) auto-flattens widget form")
    rc, fields1 = list_form_fields(api, hw)
    expect_eq((rc, len(fields1)), (OK, 0), "widget auto-flatten clears form fields")
    expect_eq(len(list_annots(api, hw, 0)[1]), 0, "widget auto-flatten removes annotations")
    expect_eq(find_count(api, hw, "Widget", 0)[1], 1, "widget page text kept after auto-flatten")
    wsaved = os.path.join(tmpdir, "m7_flatten_widget.pdf")
    errb = ctypes.create_string_buffer(ERR_BUF)
    expect_eq(api["PdfEdit_Save"](hw, wsaved.encode("utf-8"), None, errb, ERR_BUF), OK,
              f"save widget flattened PDF OK (err={errb.value.decode('utf-8', 'replace')})")
    api["PdfEdit_Close"](hw)
    wraw = open(wsaved, "rb").read()
    check(b"/AcroForm" not in wraw, "auto-flattened widget PDF has no /AcroForm")
    check(b"/Widget" not in wraw, "auto-flattened widget PDF has no /Widget annotations")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", default=os.environ.get("SCPDF_BIN_DIR", DEFAULT_BIN_DIR))
    args = parser.parse_args()

    dll = load_dll(args.bin)
    api = bind(dll)

    tmpdir = os.path.join(tempfile.gettempdir(), "scpdf_测试语料_m7")
    os.makedirs(tmpdir, exist_ok=True)
    for name in ("m7_text.pdf", "m7_rot.pdf", "m7_img.pdf", "m7_replace_saved.pdf",
                 "m7_pwd_keep.pdf", "m7_pwd_plain.pdf", "m7_pwd_keep_after_plain.pdf",
                 "m7_pwd_override.pdf", "m7_cancelled_save.pdf", "m7_saved.pdf",
                 "m7_deep_pattern.pdf", "m7_deep_pattern_saved.pdf",
                 "m7_deep_smask.pdf", "m7_deep_smask_saved.pdf",
                 "m7_deep_type3.pdf", "m7_deep_type3_saved.pdf",
                 "m7_flatten_src.pdf", "m7_flatten_vector.pdf", "m7_flatten_raster.pdf",
                 "m7_flatten_widget_src.pdf", "m7_flatten_widget.pdf"):
        p = os.path.join(tmpdir, name)
        if os.path.exists(p):
            os.remove(p)

    text_path = os.path.join(tmpdir, "m7_text.pdf")
    with open(text_path, "wb") as f:
        f.write(make_text_pdf(TEXT_PDF_PAGES, title="M7-META-MARKER"))
    rot_path = os.path.join(tmpdir, "m7_rot.pdf")
    with open(rot_path, "wb") as f:
        f.write(make_text_pdf(ROT_PDF_PAGES))
    img_path = os.path.join(tmpdir, "m7_img.pdf")
    with open(img_path, "wb") as f:
        f.write(make_text_pdf(IMG_PDF_PAGES))

    test_redact_rects_default(api, text_path)
    test_redact_options(api, text_path)
    test_redact_quads_and_search(api, text_path)
    test_redact_rotated(api, rot_path)
    test_inline_edit(api, text_path)
    test_inline_commit_reflow(api, tmpdir)
    test_inline_commit_rotated(api, rot_path)
    test_replace_text(api, text_path, tmpdir)
    test_optimize(api, img_path, tmpdir)
    test_passwords(api, text_path, tmpdir)
    test_history_budget(api, text_path)
    test_progress_cancel_and_reentrancy(api, text_path, tmpdir)
    test_save_reopen_validate(api, text_path, tmpdir)
    test_redact_deep_pattern(api, tmpdir)
    test_redact_deep_smask(api, tmpdir)
    test_redact_deep_type3(api, tmpdir)
    test_flatten_annotations_production(api, tmpdir)

    print(f"\n{PASS_COUNT} passed, {FAIL_COUNT} failed")
    if FAIL_COUNT:
        sys.exit(1)
    print("ALL OK")


if __name__ == "__main__":
    main()

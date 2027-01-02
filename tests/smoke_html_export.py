#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""HTML 导出依赖治理冒烟测试（Windows，Python 3 标准库 + ctypes，无需安装第三方包）。

覆盖 PdfModule_ExportHtmlToPdf（v2）与 PdfModule_ExportHtmlToPdfEx（扩展选项）：
  1. 未找到 wkhtmltopdf：诊断信息含“wkhtmltopdf 未找到 / 已搜索 / 安装引导 / 环境变量提示”，不产生输出；
     传入 NULL 错误缓冲也不崩溃。
  2. 正常导出（环境变量 SCPDF_WKHTMLTOPDF 指向测试假 wkhtmltopdf）：参数组装（页面尺寸/边距/横向/
     javascript-delay）、UTF-8 HTML 写入、临时 HTML 目录返回前删除、临时输出先写后替换已有文件、
     无残留 .scpdf-tmp/.scpdf-bak 文件。
  3. 失败路径：非零退出码（诊断含 exitCode 与 stderr）、退出 0 但无输出、输出非 PDF（%PDF 校验）、
     启动失败（损坏的可执行文件）；已有输出文件在失败时保持不变；conf 非法/空指针校验；conf=NULL 默认值。
  4. 扩展选项 PdfExportOptions：wkPath 优先于环境变量、dpi/zoom/disableSmartShrinking/extraArgs
     （引号分组）；structSize/version/flags/timeoutMs/dpi/zoom 非法值诊断；opt=NULL 等价 v2。
  5. ini 配置（SCPDF_CONFIG_INI 指向临时 scChatPdf.ini）：[HtmlExport] wkPath/dpi/zoom/
     disableSmartShrinking/extraArgs；优先级 显式 > 环境变量 > ini；ini 非法值忽略。
  6. 超时取消：显式 timeoutMs=1000 对 4s 慢渲染在 ~1s 内返回“渲染超时”并终止子进程（无 DONE 日志、
     无输出/临时文件残留）；timeoutMs=0 自动时限覆盖 jsDelayMs（3000+jsDelay+7000）。

用法:
    python tests/smoke_html_export.py [--bin <DLL 目录>] [--fake-wk <fake_wkhtmltopdf.exe>]

默认 DLL 目录 build/qt65-msvc/bin，默认假 wkhtmltopdf 位于 build/qt65-msvc/testbin/
（需 -DSC_PDF_BUILD_TESTS=ON 构建 scpdf_fake_wkhtmltopdf 目标）。
"""

import argparse
import ctypes
import os
import shutil
import sys
import tempfile
import time

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN_DIR = os.path.join(REPO_ROOT, "build", "qt65-msvc", "bin")
DEFAULT_FAKE_WK = os.path.join(REPO_ROOT, "build", "qt65-msvc", "testbin",
                               "fake_wkhtmltopdf.exe")

ERR_BUF = 512
API_VERSION = 3
OK = 0
ENV_KEYS = ("SCPDF_WKHTMLTOPDF", "SCPDF_CONFIG_INI", "SCPDF_FAKE_WK_LOG",
            "SCPDF_FAKE_WK_CAPTURE_HTML", "SCPDF_FAKE_WK_EXIT", "SCPDF_FAKE_WK_STDERR",
            "SCPDF_FAKE_WK_SLEEP_MS", "SCPDF_FAKE_WK_NO_OUTPUT", "SCPDF_FAKE_WK_BAD_OUTPUT")

PASS_COUNT = 0
FAIL_COUNT = 0


def check(cond, name):
    global PASS_COUNT, FAIL_COUNT
    if cond:
        PASS_COUNT += 1
        print(f"ok: {name}")
    else:
        FAIL_COUNT += 1
        print(f"FAIL: {name}")


def expect_eq(got, want, name):
    check(got == want, f"{name} (got {got!r}, want {want!r})")


class PdfExportConf(ctypes.Structure):
    _fields_ = [
        ("pageSizeW", ctypes.c_int),
        ("pageSizeH", ctypes.c_int),
        ("marginTopMm", ctypes.c_int),
        ("marginBottomMm", ctypes.c_int),
        ("marginLeftMm", ctypes.c_int),
        ("marginRightMm", ctypes.c_int),
        ("jsDelayMs", ctypes.c_int),
        ("landscape", ctypes.c_bool),
    ]


class PdfEditHeader(ctypes.Structure):
    _fields_ = [("structSize", ctypes.c_int), ("version", ctypes.c_int)]


class PdfExportOptions(ctypes.Structure):
    _fields_ = [
        ("h", PdfEditHeader),
        ("wkPath", ctypes.c_char_p),
        ("timeoutMs", ctypes.c_int),
        ("dpi", ctypes.c_int),
        ("zoom", ctypes.c_double),
        ("flags", ctypes.c_uint),
        ("extraArgs", ctypes.c_char_p),
    ]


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

    fn("PdfModule_Create", ctypes.c_void_p, [])
    fn("PdfModule_Destroy", None, [ctypes.c_void_p])
    conf_p = ctypes.POINTER(PdfExportConf)
    opt_p = ctypes.POINTER(PdfExportOptions)
    fn("PdfModule_ExportHtmlToPdf", ctypes.c_int,
       [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, conf_p, ctypes.c_char_p, ctypes.c_int])
    fn("PdfModule_ExportHtmlToPdfEx", ctypes.c_int,
       [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, conf_p, opt_p, ctypes.c_char_p, ctypes.c_int])
    return d


def clear_env():
    for k in ENV_KEYS:
        os.environ.pop(k, None)


def a4_conf(**kw):
    c = PdfExportConf()
    c.pageSizeW = kw.get("pageSizeW", 210)
    c.pageSizeH = kw.get("pageSizeH", 297)
    c.marginTopMm = kw.get("marginTopMm", 10)
    c.marginBottomMm = kw.get("marginBottomMm", 10)
    c.marginLeftMm = kw.get("marginLeftMm", 10)
    c.marginRightMm = kw.get("marginRightMm", 10)
    c.jsDelayMs = kw.get("jsDelayMs", 0)
    c.landscape = kw.get("landscape", False)
    return c


def make_opt(wk_path=None, timeout_ms=0, dpi=0, zoom=1.0, flags=0, extra_args=None,
             struct_size=None, version=API_VERSION):
    o = PdfExportOptions()
    o.h.structSize = ctypes.sizeof(PdfExportOptions) if struct_size is None else struct_size
    o.h.version = version
    o.wkPath = wk_path.encode("utf-8") if wk_path else None
    o.timeoutMs = timeout_ms
    o.dpi = dpi
    o.zoom = zoom
    o.flags = flags
    o.extraArgs = extra_args.encode("utf-8") if extra_args else None
    return o


def call_v2(api, h, html, out_path, conf, err_len=ERR_BUF):
    err = ctypes.create_string_buffer(max(err_len, 1))
    rc = api["PdfModule_ExportHtmlToPdf"](
        h,
        html.encode("utf-8") if isinstance(html, str) else html,
        out_path.encode("utf-8") if isinstance(out_path, str) else out_path,
        ctypes.byref(conf) if conf is not None else None,
        err if err_len > 0 else None, err_len)
    return rc, err.value.decode("utf-8", "replace")


def call_ex(api, h, html, out_path, conf, opt, err_len=ERR_BUF):
    err = ctypes.create_string_buffer(max(err_len, 1))
    rc = api["PdfModule_ExportHtmlToPdfEx"](
        h,
        html.encode("utf-8") if isinstance(html, str) else html,
        out_path.encode("utf-8") if isinstance(out_path, str) else out_path,
        ctypes.byref(conf) if conf is not None else None,
        ctypes.byref(opt) if opt is not None else None,
        err if err_len > 0 else None, err_len)
    return rc, err.value.decode("utf-8", "replace")


def read_log(path):
    if not os.path.exists(path):
        return []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        return [line.rstrip("\n") for line in f if line.strip()]


def log_args(lines):
    return [ln[4:] for ln in lines if ln.startswith("ARG|")]


def arg_pairs(args):
    """把 --opt value 形式整理成 dict（可重复的保留最后一个）"""
    out = {}
    i = 0
    while i < len(args):
        a = args[i]
        if a.startswith("--") and i + 1 < len(args) and not args[i + 1].startswith("--"):
            out[a] = args[i + 1]
            i += 2
        else:
            out[a] = True
            i += 1
    return out


def has_pair(args, key, value):
    for i in range(len(args) - 1):
        if args[i] == key and args[i + 1] == value:
            return True
    return False


def sentinel(path, content=b"KEEP-ME-OLD-OUTPUT"):
    with open(path, "wb") as f:
        f.write(content)
    return content


def out_dir_clean(d):
    leftover = [f for f in os.listdir(d) if ".scpdf-tmp-" in f or ".scpdf-bak-" in f]
    return leftover


def test_not_found(api, tmpdir):
    print("== test_not_found ==")
    clear_env()
    empty_bin = os.path.join(tmpdir, "nobin")
    os.makedirs(empty_bin, exist_ok=True)
    saved_path = os.environ.get("PATH", "")
    os.environ["PATH"] = empty_bin
    os.environ["SCPDF_CONFIG_INI"] = os.path.join(tmpdir, "no_such.ini")
    try:
        out_pdf = os.path.join(tmpdir, "notfound.pdf")
        rc, err = call_v2(api, api["_h"], "<html><body>x</body></html>", out_pdf, a4_conf())
        expect_eq(rc, -1, "v2 missing wkhtmltopdf -> -1")
        check("wkhtmltopdf 未找到" in err, f"error says not found: {err}")
        check("已搜索" in err, "error lists searched locations")
        check("wkhtmltopdf.org" in err, "error gives install guidance")
        check("SCPDF_WKHTMLTOPDF" in err, "error mentions env override")
        check(not os.path.exists(out_pdf), "no output file when binary missing")
        # 短缓冲：截断且仍是合法 UTF-8（不产生半截多字节字符）
        rc2, err2 = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf(), err_len=64)
        expect_eq(rc2, -1, "short error buffer still fails")
        check(len(err2.encode("utf-8")) <= 63, f"error truncated within buffer ({len(err2.encode('utf-8'))} bytes)")
        # NULL 错误缓冲不崩溃
        err = ctypes.create_string_buffer(ERR_BUF)
        rc3 = api["PdfModule_ExportHtmlToPdf"](
            api["_h"], b"<html></html>", out_pdf.encode("utf-8"),
            ctypes.byref(a4_conf()), None, 0)
        expect_eq(rc3, -1, "NULL error buffer still returns -1")
    finally:
        os.environ["PATH"] = saved_path


def test_success(api, tmpdir, fake_wk):
    print("== test_success ==")
    clear_env()
    outdir = os.path.join(tmpdir, "输出 dir")
    os.makedirs(outdir, exist_ok=True)
    out_pdf = os.path.join(outdir, "导出 结果.pdf")
    log_path = os.path.join(tmpdir, "success.log")
    cap_html = os.path.join(tmpdir, "captured.html")
    os.environ["SCPDF_WKHTMLTOPDF"] = fake_wk
    os.environ["SCPDF_FAKE_WK_LOG"] = log_path
    os.environ["SCPDF_FAKE_WK_CAPTURE_HTML"] = cap_html
    sentinel(out_pdf)

    html = "<html><head><meta charset=\"utf-8\"></head><body><h1>中文标题 ECharts</h1></body></html>"
    conf = a4_conf(marginTopMm=12, marginBottomMm=13, marginLeftMm=14, marginRightMm=15,
                   jsDelayMs=1200, landscape=True)
    rc, err = call_v2(api, api["_h"], html, out_pdf, conf)
    expect_eq(rc, 0, f"v2 export ok (err={err})")
    lines = read_log(log_path)
    args = log_args(lines)
    check(has_pair(args, "--page-size", "210mmx297mm"), "page-size arg")
    check(has_pair(args, "--margin-top", "12") and has_pair(args, "--margin-bottom", "13")
          and has_pair(args, "--margin-left", "14") and has_pair(args, "--margin-right", "15"),
          "margin args")
    check(has_pair(args, "--orientation", "Landscape"), "landscape orientation arg")
    check(has_pair(args, "--javascript-delay", "1200"), "javascript-delay arg")
    check(not any(a in ("--dpi", "--zoom", "--disable-smart-shrinking") for a in args),
          "no extra option flags by default")

    # 输入/输出位置：最后两个位置参数固定为临时 HTML 与临时输出
    input_line = [ln for ln in lines if ln.startswith("INPUT|")]
    check(len(input_line) == 1, "fake received input html")
    if input_line:
        _, html_path, html_size = input_line[0].split("|")
        expect_eq(int(html_size), len(html.encode("utf-8")), "temporary html written as UTF-8 bytes")
        check(html_path.endswith("page.html"), "temporary html filename page.html")
        check(not os.path.exists(html_path), "temporary html removed after export")
        check(not os.path.exists(os.path.dirname(html_path)),
              "temporary html dir removed after export")
        expect_eq(args[-2], html_path, "input html is second-to-last arg")
        check(".scpdf-tmp-" in args[-1] and args[-1].endswith(".pdf"),
              f"output goes to temp pdf first ({args[-1]})")
        expect_eq(os.path.normpath(os.path.dirname(args[-1])), os.path.normpath(outdir),
                  "temp output in target directory")
        check(not os.path.exists(args[-1]), "temp output renamed away")
    with open(cap_html, "rb") as f:
        expect_eq(f.read().decode("utf-8"), html, "html content and UTF-8 preserved")
    check("DONE" in lines, "fake finished")
    with open(out_pdf, "rb") as f:
        data = f.read()
    check(data.startswith(b"%PDF"), "output replaced with PDF (old sentinel overwritten)")
    check(b"KEEP-ME-OLD-OUTPUT" not in data, "old output content gone after replace")
    expect_eq(out_dir_clean(outdir), [], "no temp/bak leftovers in output dir")


def test_failures(api, tmpdir, fake_wk):
    print("== test_failures ==")
    clear_env()
    outdir = os.path.join(tmpdir, "fail_out")
    os.makedirs(outdir, exist_ok=True)
    out_pdf = os.path.join(outdir, "keep.pdf")
    log_path = os.path.join(tmpdir, "fail.log")
    os.environ["SCPDF_WKHTMLTOPDF"] = fake_wk
    os.environ["SCPDF_FAKE_WK_LOG"] = log_path
    old = sentinel(out_pdf)

    # 非零退出码 + stderr
    os.environ["SCPDF_FAKE_WK_EXIT"] = "3"
    os.environ["SCPDF_FAKE_WK_STDERR"] = "line1\nFAKE_FAIL_DETAIL: bad html"
    rc, err = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "non-zero exit -> -1")
    check("exitCode=3" in err, "error includes exit code")
    check("FAKE_FAIL_DETAIL" in err, "error includes stderr text")
    check("\n" not in err, "error message compacted to single line")
    with open(out_pdf, "rb") as f:
        expect_eq(f.read(), old, "existing output preserved on failure")
    expect_eq(out_dir_clean(outdir), [], "no temp files on failure")
    os.environ.pop("SCPDF_FAKE_WK_EXIT", None)
    os.environ.pop("SCPDF_FAKE_WK_STDERR", None)

    # 退出 0 但没有生成输出
    os.environ["SCPDF_FAKE_WK_NO_OUTPUT"] = "1"
    rc, err = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "no output -> -1")
    check("未生成有效 PDF" in err, f"error reports missing output: {err}")
    with open(out_pdf, "rb") as f:
        expect_eq(f.read(), old, "existing output preserved when no output")
    os.environ.pop("SCPDF_FAKE_WK_NO_OUTPUT", None)

    # 输出不是 PDF
    os.environ["SCPDF_FAKE_WK_BAD_OUTPUT"] = "1"
    rc, err = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "non-pdf output -> -1")
    check("%PDF" in err, f"error reports invalid PDF header: {err}")
    with open(out_pdf, "rb") as f:
        expect_eq(f.read(), old, "existing output preserved when output invalid")
    os.environ.pop("SCPDF_FAKE_WK_BAD_OUTPUT", None)
    expect_eq(out_dir_clean(outdir), [], "no temp files after output failures")

    # 启动失败：存在但不是合法可执行文件
    broken = os.path.join(tmpdir, "broken.exe")
    with open(broken, "wb") as f:
        f.write(b"this is not a PE executable")
    os.environ["SCPDF_WKHTMLTOPDF"] = broken
    rc, err = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "broken executable -> -1")
    check("启动失败" in err, f"error reports start failure: {err}")
    with open(out_pdf, "rb") as f:
        expect_eq(f.read(), old, "existing output preserved on start failure")

    # 参数校验
    os.environ["SCPDF_WKHTMLTOPDF"] = fake_wk
    rc, err = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf(pageSizeW=0))
    expect_eq(rc, -1, "pageSizeW=0 -> -1")
    check("页面尺寸非法" in err, f"invalid page size message: {err}")
    rc, err = call_v2(api, api["_h"], "<html></html>", "", a4_conf())
    expect_eq(rc, -1, "empty outPath -> -1")
    check("输出路径为空" in err, "empty outPath message")
    rc, err = call_v2(api, api["_h"], "<html></html>",
                      os.path.join(tmpdir, "no_such_dir", "a.pdf"), a4_conf())
    expect_eq(rc, -1, "missing output dir -> -1")
    check("输出目录不存在" in err, f"missing dir message: {err}")

    # NULL 参数
    rc, err = call_v2(api, None, "<html></html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "NULL handle -> -1")
    check("句柄为空" in err, "NULL handle message")
    rc, err = call_v2(api, api["_h"], None, out_pdf, a4_conf())
    expect_eq(rc, -1, "NULL html -> -1")
    check("html 为空" in err, "NULL html message")
    rc, err = call_v2(api, api["_h"], "<html></html>", None, a4_conf())
    expect_eq(rc, -1, "NULL outPath -> -1")
    check("outPath 为空" in err, "NULL outPath message")

    # conf=NULL：默认 A4 纵向 / 边距 10 / jsDelay 0
    log_path2 = os.path.join(tmpdir, "defaults.log")
    os.environ["SCPDF_FAKE_WK_LOG"] = log_path2
    out2 = os.path.join(outdir, "defaults.pdf")
    rc, err = call_v2(api, api["_h"], "<html></html>", out2, None)
    expect_eq(rc, 0, f"conf=NULL defaults ok (err={err})")
    a2 = arg_pairs(log_args(read_log(log_path2)))
    expect_eq(a2.get("--page-size"), "210mmx297mm", "default page size A4")
    expect_eq(a2.get("--margin-top"), "10", "default margin 10")
    expect_eq(a2.get("--javascript-delay"), "0", "default jsDelay 0")
    check("--orientation" not in a2, "default portrait (no orientation arg)")
    check(os.path.exists(out2), "defaults output written")


def test_ex_options(api, tmpdir, fake_wk):
    print("== test_ex_options ==")
    clear_env()
    outdir = os.path.join(tmpdir, "ex_out")
    os.makedirs(outdir, exist_ok=True)
    out_pdf = os.path.join(outdir, "ex.pdf")
    log_path = os.path.join(tmpdir, "ex.log")
    os.environ["SCPDF_FAKE_WK_LOG"] = log_path
    # 环境变量指向无效路径：opt.wkPath 应优先并成功
    os.environ["SCPDF_WKHTMLTOPDF"] = os.path.join(tmpdir, "missing-env-wk.exe")

    opt = make_opt(wk_path=fake_wk, dpi=144, zoom=1.25, flags=1,
                   extra_args='--disable-local-file-access --title "My Title" --custom-flag')
    rc, err = call_ex(api, api["_h"], "<html><body>ex</body></html>", out_pdf, a4_conf(), opt)
    expect_eq(rc, 0, f"Ex options export ok (err={err})")
    args = log_args(read_log(log_path))
    check(has_pair(args, "--dpi", "144"), "dpi option passed")
    check(has_pair(args, "--zoom", "1.25"), "zoom option passed")
    check("--disable-smart-shrinking" in args, "disable smart shrinking flag passed")
    check("--disable-local-file-access" in args, "extraArgs flag passed")
    check(has_pair(args, "--title", "My Title"), "extraArgs quoted value grouped")
    check("--custom-flag" in args, "extraArgs trailing flag passed")
    # extraArgs 位于标准参数后、输入路径前
    idx_title = args.index("--title")
    idx_input = args.index([ln for ln in read_log(log_path) if ln.startswith("INPUT|")][0].split("|")[1])
    check(idx_title < idx_input, "extraArgs before input html path")
    check(os.path.exists(out_pdf) and open(out_pdf, "rb").read(4) == b"%PDF", "ex output pdf valid")

    # opt=NULL 等价 v2（本次环境变量指向有效 fake）
    log2 = os.path.join(tmpdir, "ex_null.log")
    os.environ["SCPDF_WKHTMLTOPDF"] = fake_wk
    os.environ["SCPDF_FAKE_WK_LOG"] = log2
    rc, err = call_ex(api, api["_h"], "<html></html>", os.path.join(outdir, "null.pdf"),
                      a4_conf(), None)
    expect_eq(rc, 0, f"opt=NULL works (err={err})")
    a2 = arg_pairs(log_args(read_log(log2)))
    check("--dpi" not in a2 and "--zoom" not in a2 and "--disable-smart-shrinking" not in a2,
          "opt=NULL no extra options")

    # 选项非法值
    cases = [
        (make_opt(wk_path=fake_wk, struct_size=ctypes.sizeof(PdfExportOptions) - 8), "structSize"),
        (make_opt(wk_path=fake_wk, version=99), "version"),
        (make_opt(wk_path=fake_wk, flags=2), "flags"),
        (make_opt(wk_path=fake_wk, timeout_ms=500), "timeoutMs"),
        (make_opt(wk_path=fake_wk, timeout_ms=-1), "timeoutMs"),
        (make_opt(wk_path=fake_wk, dpi=-1), "dpi"),
        (make_opt(wk_path=fake_wk, dpi=5000), "dpi"),
        (make_opt(wk_path=fake_wk, zoom=-0.5), "zoom"),
        (make_opt(wk_path=fake_wk, zoom=11.0), "zoom"),
    ]
    for o, kw in cases:
        rc, err = call_ex(api, api["_h"], "<html></html>", out_pdf, a4_conf(), o)
        expect_eq(rc, -1, f"invalid option ({kw}) -> -1")
        check(kw in err, f"invalid option ({kw}) message: {err}")

    # 显式 wkPath 指定的文件不存在：直接失败，不回退到环境变量/自动探测
    os.environ["SCPDF_WKHTMLTOPDF"] = fake_wk
    bad = os.path.join(tmpdir, "no-such-wk.exe")
    rc, err = call_ex(api, api["_h"], "<html></html>", out_pdf, a4_conf(),
                      make_opt(wk_path=bad))
    expect_eq(rc, -1, "explicit missing wkPath -> -1")
    check("配置的路径无效" in err and "显式" in err, f"explicit path error: {err}")


def test_ini(api, tmpdir, fake_wk):
    print("== test_ini ==")
    clear_env()
    outdir = os.path.join(tmpdir, "ini_out")
    os.makedirs(outdir, exist_ok=True)
    out_pdf = os.path.join(outdir, "ini.pdf")
    ini_path = os.path.join(tmpdir, "custom.ini")
    log_path = os.path.join(tmpdir, "ini.log")
    with open(ini_path, "w", encoding="utf-8") as f:
        f.write("[Engine]\ntype=auto\n\n[HtmlExport]\n")
        f.write(f"wkPath={fake_wk}\n")
        f.write("dpi=96\nzoom=1.5\ndisableSmartShrinking=true\nextraArgs=--ini-flag\n")
    os.environ["SCPDF_CONFIG_INI"] = ini_path
    os.environ["SCPDF_FAKE_WK_LOG"] = log_path

    rc, err = call_v2(api, api["_h"], "<html>ini</html>", out_pdf, a4_conf())
    expect_eq(rc, 0, f"ini config export ok (err={err})")
    args = log_args(read_log(log_path))
    check(has_pair(args, "--dpi", "96"), "ini dpi applied")
    check(has_pair(args, "--zoom", "1.5"), "ini zoom applied")
    check("--disable-smart-shrinking" in args, "ini disableSmartShrinking applied")
    check("--ini-flag" in args, "ini extraArgs applied")

    # 环境变量覆盖 ini
    os.environ["SCPDF_WKHTMLTOPDF"] = os.path.join(tmpdir, "bad-env-wk.exe")
    rc, err = call_v2(api, api["_h"], "<html>ini</html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "env override of ini (bad env path) fails")
    check("环境变量" in err, f"error points at env source: {err}")
    os.environ.pop("SCPDF_WKHTMLTOPDF", None)

    # ini 非法值忽略（timeoutMs<1000、dpi 越界、zoom 越界）
    ini2 = os.path.join(tmpdir, "bad_values.ini")
    with open(ini2, "w", encoding="utf-8") as f:
        f.write(f"[HtmlExport]\nwkPath={fake_wk}\ntimeoutMs=500\ndpi=99999\nzoom=99\n")
    os.environ["SCPDF_CONFIG_INI"] = ini2
    log2 = os.path.join(tmpdir, "ini2.log")
    os.environ["SCPDF_FAKE_WK_LOG"] = log2
    rc, err = call_v2(api, api["_h"], "<html>ini2</html>", out_pdf, a4_conf())
    expect_eq(rc, 0, f"ini invalid numeric values ignored (err={err})")
    a2 = arg_pairs(log_args(read_log(log2)))
    check("--dpi" not in a2 and "--zoom" not in a2, "invalid ini dpi/zoom ignored")
    # ini 配置的 wkPath 不存在：直接失败且提示来源
    ini3 = os.path.join(tmpdir, "bad_wk.ini")
    with open(ini3, "w", encoding="utf-8") as f:
        f.write("[HtmlExport]\nwkPath=definitely_not_existing_wk.exe\n")
    os.environ["SCPDF_CONFIG_INI"] = ini3
    rc, err = call_v2(api, api["_h"], "<html></html>", out_pdf, a4_conf())
    expect_eq(rc, -1, "ini missing wkPath -> -1")
    check("配置的路径无效" in err and "wkPath" in err, f"ini path error mentions source: {err}")


def test_timeout(api, tmpdir, fake_wk):
    print("== test_timeout ==")
    clear_env()
    outdir = os.path.join(tmpdir, "timeout_out")
    os.makedirs(outdir, exist_ok=True)
    out_pdf = os.path.join(outdir, "timeout.pdf")
    log_path = os.path.join(tmpdir, "timeout.log")
    os.environ["SCPDF_FAKE_WK_LOG"] = log_path
    os.environ["SCPDF_FAKE_WK_SLEEP_MS"] = "4000"

    opt = make_opt(wk_path=fake_wk, timeout_ms=1000)
    t0 = time.monotonic()
    rc, err = call_ex(api, api["_h"], "<html>slow</html>", out_pdf, a4_conf(), opt)
    elapsed = time.monotonic() - t0
    expect_eq(rc, -1, "slow render with timeoutMs=1000 -> -1")
    check("超时" in err and "1000" in err, f"timeout error message: {err}")
    check(elapsed < 3.5, f"timeout enforced promptly ({elapsed:.2f}s)")
    check(not os.path.exists(out_pdf), "no output on timeout")
    expect_eq(out_dir_clean(outdir), [], "no temp files left after timeout")
    time.sleep(0.2)
    lines = read_log(log_path)
    check("SLEEP|4000" in lines, "fake entered sleep (render started)")
    check("DONE" not in lines, "child process killed before completing (no DONE log)")

    # timeoutMs=0 自动时限覆盖 jsDelayMs（3000 + jsDelay + 7000）
    log2 = os.path.join(tmpdir, "auto_timeout.log")
    os.environ["SCPDF_FAKE_WK_LOG"] = log2
    os.environ["SCPDF_FAKE_WK_SLEEP_MS"] = "1500"
    out2 = os.path.join(outdir, "auto.pdf")
    opt2 = make_opt(wk_path=fake_wk, timeout_ms=0)
    rc, err = call_ex(api, api["_h"], "<html>auto</html>", out2,
                      a4_conf(jsDelayMs=2500), opt2)
    expect_eq(rc, 0, f"auto timeout includes jsDelay (err={err})")
    a2 = arg_pairs(log_args(read_log(log2)))
    expect_eq(a2.get("--javascript-delay"), "2500", "jsDelay passed to wkhtmltopdf")
    check(os.path.exists(out2), "auto-timeout output produced")


def main():
    ap = argparse.ArgumentParser(description="scChatPdf HTML 导出依赖治理冒烟测试")
    ap.add_argument("--bin", default=os.environ.get("SCPDF_BIN_DIR", DEFAULT_BIN_DIR),
                    help="scChatPdf DLL 目录")
    ap.add_argument("--fake-wk", default=DEFAULT_FAKE_WK,
                    help="测试假 wkhtmltopdf 可执行文件")
    args = ap.parse_args()

    fake_wk = os.path.abspath(args.fake_wk)
    if not os.path.isfile(fake_wk):
        raise SystemExit(f"fake wkhtmltopdf not found: {fake_wk}\n"
                         "请先用 -DSC_PDF_BUILD_TESTS=ON 构建 scpdf_fake_wkhtmltopdf 目标")

    dll = load_dll(args.bin)
    api = bind(dll)
    api["_h"] = api["PdfModule_Create"]()
    if not api["_h"]:
        raise SystemExit("PdfModule_Create returned NULL")

    tmpdir = tempfile.mkdtemp(prefix="scpdf_html_测试_")
    try:
        test_not_found(api, tmpdir)
        test_success(api, tmpdir, fake_wk)
        test_failures(api, tmpdir, fake_wk)
        test_ex_options(api, tmpdir, fake_wk)
        test_ini(api, tmpdir, fake_wk)
        test_timeout(api, tmpdir, fake_wk)
    finally:
        clear_env()
        api["PdfModule_Destroy"](api["_h"])
        shutil.rmtree(tmpdir, ignore_errors=True)

    print(f"\n{PASS_COUNT} passed, {FAIL_COUNT} failed")
    if FAIL_COUNT:
        sys.exit(1)
    print("ALL OK")


if __name__ == "__main__":
    main()

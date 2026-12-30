#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""校验 scChatPdf DLL 的 PE 导出表是否涵盖公开头文件声明的 C API 符号。

用法:
    python tests/check_exports.py --dll build/qt65-msvc/bin/scChatPdf_qt65.dll
    python tests/check_exports.py --dll <dll> --headers include/scChatPdfApi.h include/scChatPdfEditApi.h
    python tests/check_exports.py --dll <dll> --baseline-header <v1.0.0 的 scChatPdfApi.h>
    python tests/check_exports.py --dll <dll> --write dist/.../exports.txt

默认头文件为仓库 include/scChatPdfApi.h + include/scChatPdfEditApi.h；
--baseline-header 用于把 v1.0.0 冻结头里的 v2 符号全部按基线再校验一遍。
仅用 Python 标准库（直接解析 PE32/PE32+ 导出目录，不依赖 dumpbin/objdump）。
"""
import argparse
import os
import re
import struct
import sys


def pe_exports(path):
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 0x40 or data[:2] != b"MZ":
        raise SystemExit(f"不是有效 PE 文件: {path}")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        raise SystemExit(f"缺少 PE 签名: {path}")
    coff = e_lfanew + 4
    num_sec = struct.unpack_from("<H", data, coff + 2)[0]
    opt_size = struct.unpack_from("<H", data, coff + 16)[0]
    opt = coff + 20
    magic = struct.unpack_from("<H", data, opt)[0]
    if magic == 0x20B:       # PE32+
        dd_off = opt + 112
    elif magic == 0x10B:     # PE32
        dd_off = opt + 96
    else:
        raise SystemExit(f"未知 PE 可选头 magic=0x{magic:x}: {path}")
    exp_rva, exp_size = struct.unpack_from("<II", data, dd_off)
    if exp_rva == 0 or exp_size == 0:
        raise SystemExit(f"PE 文件没有导出表: {path}")

    sec_off = opt + opt_size
    sections = []
    for i in range(num_sec):
        off = sec_off + i * 40
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, off + 8)
        sections.append((vaddr, max(vsize, rawsize), rawptr))

    def rva_to_off(rva):
        for va, size, ptr in sections:
            if va <= rva < va + size:
                return ptr + (rva - va)
        raise SystemExit(f"RVA 0x{rva:x} 不在任何节中: {path}")

    ed_off = rva_to_off(exp_rva)
    num_names = struct.unpack_from("<I", data, ed_off + 24)[0]
    names_rva = struct.unpack_from("<I", data, ed_off + 32)[0]
    names_off = rva_to_off(names_rva)
    exports = set()
    for i in range(num_names):
        name_rva = struct.unpack_from("<I", data, names_off + i * 4)[0]
        name_off = rva_to_off(name_rva)
        end = data.index(b"\x00", name_off)
        exports.add(data[name_off:end].decode("ascii", "replace"))
    return exports


def header_symbols(path):
    with open(path, "r", encoding="utf-8") as f:
        text = f.read()
    pattern = r"PDF_API\s+[^;{}]*?\b((?:PdfModule|PdfEdit|PdfView)_[A-Za-z0-9_]+)\s*\("
    return sorted(set(re.findall(pattern, text, re.S)))


def main():
    ap = argparse.ArgumentParser(description="校验 scChatPdf DLL 导出符号")
    ap.add_argument("--dll", required=True, help="DLL 路径（scChatPdf_qt65.dll）")
    ap.add_argument("--headers", nargs="*", default=None, help="要校验的公开头文件")
    ap.add_argument("--baseline-header", default=None, help="基线头文件（如 tag v1.0.0 的 scChatPdfApi.h）")
    ap.add_argument("--write", default=None, help="把 DLL 导出符号写入该文本文件（每行一个）")
    args = ap.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    if args.headers is None:
        args.headers = [
            os.path.join(repo_root, "include", "scChatPdfApi.h"),
            os.path.join(repo_root, "include", "scChatPdfEditApi.h"),
        ]

    exports = pe_exports(args.dll)
    if args.write:
        with open(args.write, "w", encoding="utf-8", newline="\n") as f:
            for name in sorted(exports):
                f.write(name + "\n")

    missing_total = 0
    print(f"DLL: {args.dll}")
    print(f"导出符号总数: {len(exports)}")

    for hdr in args.headers:
        syms = header_symbols(hdr)
        missing = [s for s in syms if s not in exports]
        print(f"头文件 {os.path.basename(hdr)}: 声明 {len(syms)} 个，缺 {len(missing)} 个")
        for s in missing:
            print(f"  MISSING: {s}")
        missing_total += len(missing)

    baseline_syms = []
    if args.baseline_header:
        baseline_syms = header_symbols(args.baseline_header)
        missing = [s for s in baseline_syms if s not in exports]
        print(f"基线 {args.baseline_header}: v2 符号 {len(baseline_syms)} 个，缺 {len(missing)} 个")
        for s in missing:
            print(f"  MISSING(v2 基线): {s}")
        missing_total += len(missing)

    v2_declared = [s for s in exports if s.startswith("PdfModule_")]
    v3_declared = [s for s in exports if s.startswith("PdfEdit_") or s.startswith("PdfView_")]
    print(f"按前缀统计: PdfModule_*={len(v2_declared)}, PdfEdit_/PdfView_*={len(v3_declared)}")

    if missing_total:
        print(f"FAILED: 共缺少 {missing_total} 个符号")
        return 1
    print("ALL OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())

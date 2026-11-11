#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 PDF 提取纯文本，供 MiniEmbedBuddy 原理图助手使用。用法: python extract_pdf.py <pdf_path>"""
import sys

def extract(path):
    try:
        from pypdf import PdfReader
    except ImportError:
        print("ERROR: pypdf 未安装，请执行 python -m pip install pypdf", file=sys.stderr)
        return ""
    try:
        reader = PdfReader(path)
    except Exception as e:
        print("ERROR: 无法打开 PDF: %s" % e, file=sys.stderr)
        return ""
    parts = []
    for i, page in enumerate(reader.pages):
        try:
            t = page.extract_text()
        except Exception:
            t = ""
        if t and t.strip():
            parts.append("=== 第 %d 页 ===\n%s" % (i + 1, t.strip()))
    return "\n\n".join(parts)

if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("usage: extract_pdf.py <pdf_path>", file=sys.stderr)
        sys.exit(1)
    text = extract(sys.argv[1])
    if text:
        sys.stdout.buffer.write(text.encode("utf-8", errors="ignore"))

#!/usr/bin/env python3
"""Extrae el HTML/JS embebido en http.h para poder probarlo con node."""
import re, pathlib, sys

base = pathlib.Path(__file__).resolve().parent.parent
t = (base / 'http.h').read_text(encoding='utf-8')
body = re.search(r'RS_PAGE\[\]\s*=\s*(.*?);\s*\n\s*#endif', t, re.S).group(1)
parts = re.findall(r'"((?:\\.|[^"\\])*)"', body)

ESC = {'n': '\n', 't': '\t', 'r': '\r', '\\': '\\', '"': '"', "'": "'", '0': '\0'}
def unescape(s):
    out, i = [], 0
    while i < len(s):
        if s[i] == '\\' and i + 1 < len(s):
            out.append(ESC.get(s[i+1], s[i+1])); i += 2
        else:
            out.append(s[i]); i += 1
    return ''.join(out)

html = ''.join(unescape(p) for p in parts)
js = re.search(r'<script>(.*?)</script>', html, re.S).group(1)
(base / 'tests' / 'page.html').write_text(html, encoding='utf-8')
(base / 'tests' / 'page.js').write_text(js, encoding='utf-8')
print(f'HTML {len(html)} bytes, JS {len(js)} bytes')

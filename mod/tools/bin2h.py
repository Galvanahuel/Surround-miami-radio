#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""bin2h.py ENTRADA SALIDA NOMBRE [TAMANO_MAXIMO]: un binario como array de C."""
import sys

src, dst, name = sys.argv[1], sys.argv[2], sys.argv[3]
limit = int(sys.argv[4]) if len(sys.argv) > 4 else 0
data = open(src, "rb").read()
if not data:
    sys.exit(f"{src} esta vacio")
if limit and len(data) > limit:
    sys.exit(f"{src}: {len(data)} bytes, el maximo es {limit}")
with open(dst, "w", newline="\n") as f:
    f.write(f"// generado por tools/bin2h.py desde {src}: no editar\n#pragma once\n")
    f.write(f"static const unsigned char {name}[{len(data)}] = {{\n")
    for i in range(0, len(data), 16):
        f.write("  " + ", ".join(f"0x{b:02x}" for b in data[i:i + 16]) + ",\n")
    f.write("};\n")
print(f"{name}: {len(data)} bytes")

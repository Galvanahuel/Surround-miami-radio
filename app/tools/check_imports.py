#!/usr/bin/env python3
"""Surround Test - comprueba los imports de libc contra el libc.prx de la plantilla.

La plantilla mete en sce_module/ su propio libc.prx: un shim que exporta
solo una parte de la API de libc (docs/RUNTIME_SHIM.md: "It is a
compatibility shim, not a complete ISO C library"). Un import que el shim no
exporta queda sin resolver en la consola y la app se cae al usarlo. Eso paso
con la 0.2: printf usa __stdoutp, que el shim no exporta, y la app daba
SIGSEGV en la primera linea del log.

Este script reproduce como el conversor de la plantilla asigna cada simbolo
a un modulo (tooling/native/sce_module_writer.cpp: en el orden de DT_NEEDED,
el primer stub del SDK que lo exporta) y, para los que van al modulo "libc",
busca su NID en tooling/native/runtime/api-surface.txt. Si falta alguno, el
build falla y lo nombra. Tambien falla si nuestro codigo importa stdout, y si
un import cae en libScePosixForWebKit: ese modulo no se carga en una app
nativa, asi que enlaza bien pero la llamada salta a la direccion 0
(docs/CURL.md de la plantilla).

  check_imports.py <llvm-pie.elf> <sdk target/lib> <api-surface.txt> <carpeta de .o> [informe.txt]
"""
import base64
import glob
import hashlib
import os
import struct
import sys

NID_SUFFIX = bytes.fromhex("518D64A635DED8C1E6B039B1C3E55230")

# stdout no esta inicializado en una app nativa de la plantilla: su codigo
# nunca usa printf (el self-update-helper escribe con write(STDOUT_FILENO)).
# Cualquier printf/puts/putchar lo importa, asi que se prohibe en nuestros .o.
# En el ejecutable puede aparecer igual: libcurl guarda el puntero como destino
# por defecto, sin usarlo si hay CURLOPT_WRITEFUNCTION (siempre, en src/net/).
FORBIDDEN = {"__stdoutp"}
NOT_LOADED = {"libScePosixForWebKit"}
# La SDL2 de pacbrew importa stdin y stderr en caminos que la app no usa, y
# OliSe Player (mismas librerias) funciona en hardware: solo aviso.
WARN = {"__stderrp", "__stdinp"}


def nid(name):
    digest = hashlib.sha1(name.encode() + NID_SUFFIX).digest()[:8]
    return base64.b64encode(digest[::-1]).decode()[:11].replace("/", "-")


def sections(data):
    if data[:4] != b"\x7fELF":
        raise ValueError("no es ELF")
    shoff, = struct.unpack_from("<Q", data, 0x28)
    shentsize, shnum, _ = struct.unpack_from("<HHH", data, 0x3A)
    return [struct.unpack_from("<IIQQQQIIQQ", data, shoff + i * shentsize) for i in range(shnum)]


def cstr(data, off):
    return data[off:data.index(b"\0", off)].decode()


def symbols(data, secs, kind):
    out = []
    for s in secs:
        if s[1] != kind:
            continue
        strtab = secs[s[6]]
        for off in range(s[4] + 24, s[4] + s[5], 24):
            name, info, _, shndx, _, _ = struct.unpack_from("<IBBHQQ", data, off)
            out.append((cstr(data, strtab[4] + name), info >> 4, shndx))
    return out


def dynamic(data, secs, tag):
    out = []
    for s in secs:
        if s[1] != 6:  # SHT_DYNAMIC
            continue
        strtab = secs[s[6]]
        for off in range(s[4], s[4] + s[5], 16):
            t, v = struct.unpack_from("<qQ", data, off)
            if t == tag:
                out.append(cstr(data, strtab[4] + v))
    return out


def norm(soname):
    return soname[:-5] + ".prx" if soname.endswith(".sprx") else soname


def main():
    pie, libdir, surface, objects = sys.argv[1:5]
    report = sys.argv[5] if len(sys.argv) > 5 else None

    data = open(pie, "rb").read()
    secs = sections(data)
    needed = [norm(n) for n in dynamic(data, secs, 1)]           # DT_NEEDED
    wanted = [n for n, _, sh in symbols(data, secs, 11) if sh == 0 and n]

    stubs = {}
    for path in sorted(glob.glob(os.path.join(libdir, "*.so"))):
        d = open(path, "rb").read()
        sc = sections(d)
        soname = norm((dynamic(d, sc, 14) or [os.path.basename(path)])[0])  # DT_SONAME
        syms = symbols(d, sc, 2) or symbols(d, sc, 11)
        stubs.setdefault(soname, set()).update(
            n for n, bind, sh in syms if sh != 0 and n and bind in (1, 2))

    shim = set()
    for line in open(surface):
        if "|" in line and not line.startswith("#"):
            shim.add(line.split("|", 1)[0])

    lines, missing = [], []
    ours = sorted(glob.glob(os.path.join(objects, "**", "*.o"), recursive=True))
    if not ours:
        sys.exit("ERROR: no hay archivos .o en " + objects)
    for path in ours:
        d = open(path, "rb").read()
        if any(n in FORBIDDEN and sh == 0 for n, _, sh in symbols(d, sections(d), 2)):
            lines.append("%s: PROHIBIDO (stdio sin inicializar: no usar printf/stdout/stderr)" % path)
            missing.append("stdout en " + os.path.basename(path))
    for name in sorted(wanted):
        module = next((m for m in needed if name in stubs.get(m, ())), None)
        modname = module.split(".")[0] if module else "?"
        status = ""
        if name in FORBIDDEN:
            status = "aviso: stdout, solo desde una biblioteca"
        elif modname in NOT_LOADED:
            status = "MODULO QUE NO SE CARGA: definirlo en la app"
            missing.append(name)
        elif name in WARN:
            status = "aviso: stdin/stderr (no usarlos; el log va a archivo)"
        elif module is None:
            status = "SIN MODULO"
            missing.append(name)
        elif modname == "libc":
            if nid(name) in shim:
                status = "shim ok"
            else:
                status = "FALTA EN EL libc.prx DE LA PLANTILLA"
                missing.append(name)
        lines.append(f"{name:40s} {modname:28s} {nid(name)}  {status}")

    text = "imports de %s (%d)\nmodulos: %s\n\n%s\n" % (
        os.path.basename(pie), len(wanted), ", ".join(needed), "\n".join(lines))
    if report:
        with open(report, "w") as f:
            f.write(text)
    if missing:
        sys.stderr.write(text)
        sys.stderr.write("\nERROR: imports sin resolver en la consola: %s\n" % ", ".join(missing))
        return 1
    libc = sum(1 for l in lines if l.endswith("shim ok"))
    print("imports: %d (al modulo libc %d, todos en el libc.prx de la plantilla); nuestro codigo no usa stdout" % (len(wanted), libc))
    return 0


if __name__ == "__main__":
    sys.exit(main())

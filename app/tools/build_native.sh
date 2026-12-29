#!/usr/bin/env bash
# Surround Test - arma la app nativa (dist/<TITLE_ID>/) con la plantilla
# ps5-native-app-boilerplate de BlackBearReloaded, fijada en un commit.
#
# Es lo mismo que hacen los ejemplos de la plantilla (su Makefile,
# update-check-example): tools/build.sh con APP_SOURCE_DIR, APP_PARAM y
# APP_SCE_SYS apuntando a otra carpeta. La SDL2 de pacbrew se enlaza como en
# OliSe Player: como archivos sueltos (libSDL2.a, libiconv.a, y los
# decodificadores libfaad, libvorbis, libogg y libopus), porque su
# pkg-config agrega -lSce* que el enlazador de la plantilla no resuelve.
# libcurl si va por PACBREW_PACKAGES, con src/net/console_curl.c y el envoltorio
# de fcntl, como indica docs/CURL.md de la plantilla. Los envoltorios de malloc y
# compania son los de src/heap.c (el bloque de memoria propio de la app).
#
# Necesita Linux o WSL con clang-18, lld-18, ninja, python3, git, curl y wget
# (la lista de la plantilla: README.md, "Prerequisites").
#
#   bash tools/build_native.sh          -> dist/PPSA99515/ y dist/PPSA99515.zip
set -euo pipefail

app=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
BOILER_REPO=https://github.com/BlackBearRevived/ps5-native-app-boilerplate.git
BOILER_COMMIT=1b8dc0181f8cbfefdea43985cdc84967f5500ee1
work=${BOILER_DIR:-$app/build/boilerplate}

title_id=$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["titleId"])' \
    "$app/sce_sys/param.json")
grep -q "#define TITLE_ID    \"$title_id\"" "$app/src/main.c" || {
    echo "TITLE_ID de src/main.c no coincide con titleId de sce_sys/param.json ($title_id)" >&2
    exit 2
}

# 1. La plantilla, en el commit fijado.
if [[ ! -d $work/.git ]]; then
    git clone --quiet "$BOILER_REPO" "$work"
fi
git -C "$work" fetch --quiet origin "$BOILER_COMMIT" || true
git -C "$work" checkout --quiet --detach "$BOILER_COMMIT"
echo "plantilla: $(git -C "$work" rev-parse HEAD)"

# 2. Nuestras fuentes dentro de la plantilla (sus rutas no admiten espacios,
#    y tienen que estar debajo de su raiz).
rm -rf "$work/surround"
mkdir -p "$work/surround"
cp -r "$app/src" "$app/third_party" "$app/sce_sys" "$app/scanner" "$work/surround/"

# 2b. El escaner de musica (music-scan.elf): un payload que la app le manda al
#     cargador de payloads, porque desde el sandbox no se pueden listar
#     carpetas. Se arma como store-worker.elf de ProsperoStore: con el SDK de
#     payloads que trae la plantilla, y va en la raiz de la app.
(cd "$work" && bash tools/setup-native-dependencies.sh >/dev/null)
make -C "$work/surround/scanner" \
    PS5_PAYLOAD_SDK="$work/.deps/native/ps5-payload-sdk" \
    OUTPUT="$work/surround/music-scan.elf"
python3 "$work/tools/validate-loader-elf.py" "$work/surround/music-scan.elf"

# 2c. La plantilla no enlaza la libc++ (std::string, que usa src/net/). Se
#     agrega como ProsperoRadio (tools/prepare-opengl.sh): un archivo que le
#     nombra al enlazador las bibliotecas del mismo SDK.
sdk_lib="$work/.deps/native/ps5-payload-sdk/target/lib"
builtins="$("$(command -v "${PS5_CLANG:-clang-18}")" --print-resource-dir)/lib/linux/libclang_rt.builtins-x86_64.a"
{
    printf 'SEARCH_DIR("%s")\n' "$sdk_lib"      # libc++ pide -lpthread por su cuenta
    echo 'GROUP ('
    for library in "$sdk_lib/libunwind.a" "$sdk_lib/libc++abi.a" "$sdk_lib/libc++.a" "$builtins"; do
        [[ -s $library ]] || { echo "error: falta $library" >&2; exit 2; }
        printf '  "%s"\n' "$library"
    done
    echo ')'
} > "$work/surround/libcxx.a"
# El guion del enlazador, con los limites de las tablas de excepciones que pide
# libunwind: las mismas lineas que le agrega ProsperoRadio (GPL-3.0-or-later).
git -C "$work" checkout --quiet -- tooling/native/ps5-pie.ld
cat >> "$work/tooling/native/ps5-pie.ld" <<'LD'
PROVIDE(__eh_frame_start = ADDR(.eh_frame));
PROVIDE(__eh_frame_end = ADDR(.eh_frame) + SIZEOF(.eh_frame));
PROVIDE(__eh_frame_hdr_start = ADDR(.eh_frame_hdr));
PROVIDE(__eh_frame_hdr_end = ADDR(.eh_frame_hdr) + SIZEOF(.eh_frame_hdr));
LD

# 3. Compilar, enlazar, firmar y armar la carpeta.
make -C "$work" app \
    APP_SOURCE_DIR=surround/src \
    APP_PARAM=surround/sce_sys/param.json \
    APP_SCE_SYS=surround/sce_sys \
    APP_ASSETS= \
    PACBREW_PACKAGES=libcurl \
    APP_WRAP_SYMBOLS="fcntl malloc calloc realloc free posix_memalign malloc_usable_size" \
    APP_STATIC_ARCHIVES=surround/libcxx.a \
    APP_INCLUDE_PATHS="surround/src surround/src/net" \
    PACBREW_INCLUDE_PATHS=include \
    PACBREW_STATIC_ARCHIVES="lib/libSDL2.a lib/libiconv.a lib/libfaad.a lib/libvorbisfile.a lib/libvorbis.a lib/libogg.a lib/libopus.a" \
    APP_LAPY_HELPER=1 \
    APP_ROOT_FILES=surround/music-scan.elf \
    USE_CCACHE="${USE_CCACHE:-0}"

# 3b. Cada import tiene que existir en la consola, y nada puede usar
#     stdout (la 0.2 se caia en el primer printf). Ver tools/check_imports.py.
rm -rf "$app/dist"
mkdir -p "$app/dist"
python3 "$app/tools/check_imports.py" "$work/build/llvm-pie.elf" \
    "$work/.deps/native/ps5-payload-sdk/target/lib" \
    "$work/tooling/native/runtime/api-surface.txt" "$work/build/obj/surround" "$app/dist/imports.txt"

# 4. Copiar el resultado y agregar la carpeta music/ (como OliSe Player).
cp -a "$work/dist/$title_id" "$app/dist/$title_id"
out="$app/dist/$title_id"
[[ -f $out/music-scan.elf ]] || { echo "falta music-scan.elf en la app" >&2; exit 2; }
# Tambien suelto, para cargarlo a mano con PLDMGR si el cargador no contesta.
cp "$out/music-scan.elf" "$app/dist/music-scan.elf"
mkdir -p "$out/music"
cp "$app/music/LEEME.txt" "$out/music/LEEME.txt"
# index.txt: los archivos de música que vengan en app/music (respaldo para
# cuando la consola no deja listar la carpeta).
( cd "$app/music" && ls -1 2>/dev/null | grep -iE '\.(mp3|m4a|m4b|aac|ogg|oga|opus|flac|wav|aif|aiff)$' || true ) > "$out/music/index.txt"
find "$app/music" -maxdepth 1 -type f ! -name LEEME.txt ! -name '.*' -exec cp {} "$out/music/" \;

# La consola solo arranca una app con permisos 777 (ProsperoStore, README,
# CE-107750-0). El zip guarda cada entrada como 0777, como el de la plantilla.
chmod -R 0777 "$out"
python3 - "$app/dist" "$title_id" <<'PY'
import os, sys, zipfile
root, tid = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(os.path.join(root, tid + ".zip"), "w", zipfile.ZIP_DEFLATED) as z:
    # La carpeta raiz tambien, como tools/package-app.py de la plantilla.
    info = zipfile.ZipInfo(tid + "/")
    info.external_attr = (0o40777 << 16) | 0x10
    z.writestr(info, b"")
    for base, dirs, files in os.walk(os.path.join(root, tid)):
        dirs.sort()
        for name in sorted(dirs) + sorted(files):
            path = os.path.join(base, name)
            arc = os.path.relpath(path, root).replace(os.sep, "/")
            if os.path.isdir(path):
                info = zipfile.ZipInfo(arc + "/")
                info.external_attr = (0o40777 << 16) | 0x10
                z.writestr(info, b"")
            else:
                info = zipfile.ZipInfo.from_file(path, arc)
                info.external_attr = 0o100777 << 16
                info.compress_type = zipfile.ZIP_DEFLATED
                with open(path, "rb") as f:
                    z.writestr(info, f.read())
PY
echo "listo: $out"
find "$out" -type f | sort

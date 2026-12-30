#!/usr/bin/env bash
# Compila y corre una prueba de la parte en linea contra tests/net_server.py.
#   bash tests/run_net.sh <programa> <puerto> <sanitizador>
# <programa> es net_test o ui_test; <sanitizador>, lo que va en -fsanitize=.
set -euo pipefail
cd "$(dirname "$0")/.."
name=$1 port=$2 check=$3
out=build/$name-${check%%,*}
mkdir -p "$out/salida"

sources=(src/stream.c src/decode.c src/io.c src/net/third_party/yyjson/yyjson.c
         src/net/{http,links,hls,source,search,radio_playlist,radio_ts_aac,icy_metadata}.cpp
         src/net/yt/{types,http,innertube}.cpp tests/stub_curl.cpp)
libs=(-lcurl -lfaad -lvorbisfile -lvorbis -logg -lopus -lm -lpthread)
flags=(-g -O1 "-fsanitize=$check" -Wall -Wextra "-DTEST_SERVER=\"http://127.0.0.1:$port\""
       "-DTEST_YOUTUBE=\"http://localhost:$port\"" "-DTEST_ONLY4=\"http://localhost:$((port + 100))\"" -Isrc -Isrc/net)
if [[ $name == ui_test ]]; then
    read -ra sdl < <(sdl2-config --cflags)
    flags+=("${sdl[@]}")
    sources+=(src/audio.c src/phone.c tests/ui_test.c)
    libs+=(-lSDL2)
else
    sources+=(tests/net_test.cpp)
fi

objects=() jobs=()
for source in "${sources[@]}"; do
    object=$out/${source//\//_}.o
    objects+=("$object")
    if [[ $source == *.c ]]; then
        gcc -c "${flags[@]}" -o "$object" "$source" & jobs+=($!)
    else
        g++ -c -std=gnu++20 -fno-exceptions -fno-rtti "${flags[@]}" -o "$object" "$source" & jobs+=($!)
    fi
    if (( ${#jobs[@]} >= 4 )); then wait "${jobs[0]}"; jobs=("${jobs[@]:1}"); fi
done
for job in "${jobs[@]}"; do wait "$job"; done
g++ "-fsanitize=$check" -o "$out/$name" "${objects[@]}" "${libs[@]}"

python3 tests/net_server.py "$port" build/online &
server=$!
trap 'kill $server 2>/dev/null || true' EXIT
for _ in $(seq 50); do
    curl -s -o /dev/null "http://127.0.0.1:$port/pagina" && break
    sleep 0.1
done
# setarch -R: el control de carreras no acepta cualquier disposicion de memoria.
TSAN_OPTIONS=exitcode=66 timeout 420 setarch "$(uname -m)" -R "$out/$name" "$out/salida"

#!/usr/bin/env bash
# Genera con ffmpeg los archivos de tests/formats_test.c: 3 s de un tono por
# canal (canal k = 300 + 200*k Hz), en cada formato que reproduce la app.
#   bash tests/make_formats.sh <carpeta>
set -euo pipefail
out=${1:-build/formatos}
rm -rf "$out"; mkdir -p "$out"
ff() { ffmpeg -nostdin -v error -y "$@"; }
tones() { # cantidad de canales, layout
    local e="" k
    for ((k = 0; k < $1; k++)); do e+="${e:+|}0.25*sin(2*PI*$((300 + 200 * k))*t)"; done
    printf 'aevalsrc=%s:c=%s:s=%s:d=3' "$e" "$2" "$3"
}
s2=$(tones 2 stereo 44100); s6=$(tones 6 5.1 48000); s1=$(tones 1 mono 44100)
ff -f lavfi -i "$s2" -c:a aac -b:a 192k "$out/aac_2.m4a"
ff -f lavfi -i "$s2" -c:a aac -b:a 192k -movflags +faststart "$out/aac_inicio_2.m4a"
ff -f lavfi -i "$s2" -c:a aac -b:a 192k -movflags frag_keyframe+empty_moov+default_base_moof -frag_duration 500000 "$out/aac_fragmentado_2.m4a"
ff -f lavfi -i "$s2" -c:a aac -b:a 192k -f mp4 "$out/m4a_disfrazado_2.mp3"
ff -f lavfi -i "$s2" -c:a aac -b:a 192k "$out/adts_2.aac"
ff -f lavfi -i "$s2" -c:a aac -b:a 192k -write_id3v2 1 -metadata title=prueba "$out/adts_id3_2.aac"
ff -f lavfi -i "$s1" -c:a aac -b:a 128k "$out/mono_2.m4a"      # faad entrega el mono en dos canales iguales
ff -f lavfi -i "$s6" -c:a aac -b:a 448k "$out/aac_6.m4a"
ff -f lavfi -i "$s2" -c:a libvorbis -q:a 6 "$out/vorbis_2.ogg"
ff -f lavfi -i "$s6" -c:a libvorbis -q:a 6 "$out/vorbis_6.ogg"
ff -f lavfi -i "$s2" -ar 48000 -c:a libopus -b:a 160k "$out/opus_2.opus"
ff -f lavfi -i "$s6" -c:a libopus -b:a 448k -mapping_family 1 "$out/opus_6.opus"
ff -f lavfi -i "$s2" -c:a pcm_s16be "$out/aiff_2.aiff"
ff -f lavfi -i "$s2" -c:a libmp3lame -b:a 320k -id3v2_version 3 "$out/mp3_2.mp3"
ff -f lavfi -i "$s2" -c:a flac "$out/flac_2.flac"
ff -f lavfi -i "$s2" -c:a flac -f ogg "$out/oggflac_2.oga"
ff -f lavfi -i "$s2" -c:a alac "$out/no_alac.m4a"
ff -f lavfi -i "$s2" -c:a wmav2 "$out/no_wma.wma"
ff -f lavfi -i "$s2" -ar 48000 -c:a libopus -b:a 160k "$out/webm_2.webm"
ff -f lavfi -i "$s6" -c:a libopus -b:a 448k -mapping_family 1 "$out/webm_6.webm"
ff -f lavfi -i "$s2" -c:a libvorbis "$out/no_vorbis.webm"
echo "formatos en $out: $(ls "$out" | wc -l) archivos"

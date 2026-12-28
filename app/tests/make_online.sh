#!/usr/bin/env bash
# Genera con ffmpeg lo que sirve tests/net_server.py: los mismos tonos que
# make_formats.sh (canal k = 300 + 200*k Hz), como llegan de YouTube, de una
# radio y de una transmision HLS.
#   bash tests/make_online.sh <carpeta>
set -euo pipefail
out=${1:-build/online}
rm -rf "$out"; mkdir -p "$out/hls"
cd "$out"
ff() { ffmpeg -nostdin -v error -y "$@"; }
tones() { # canales, layout, frecuencia, segundos
    local e="" k
    for ((k = 0; k < $1; k++)); do e+="${e:+|}0.25*sin(2*PI*$((300 + 200 * k))*t)"; done
    printf 'aevalsrc=%s:c=%s:s=%s:d=%s' "$e" "$2" "$3" "$4"
}
# YouTube: WebM/Opus y MP4 fragmentado con indice (DASH), de mas de un pedazo de 1 MiB.
ff -f lavfi -i "$(tones 2 stereo 48000 3)" -c:a libopus -b:a 160k corto.webm
ff -f lavfi -i "$(tones 2 stereo 48000 45)" -c:a libopus -b:a 510k -vbr off largo.webm
ff -f lavfi -i "$(tones 6 5.1 48000 45)" -c:a aac -b:a 510k \
    -movflags +dash+global_sidx+frag_keyframe+empty_moov+default_base_moof -frag_duration 5000000 envolvente.m4a
ff -f lavfi -i "$(tones 6 5.1 48000 3)" -c:a libopus -b:a 448k -mapping_family 1 doblado.webm
# Archivos y radios.
ff -f lavfi -i "$(tones 2 stereo 44100 12)" -c:a libmp3lame -b:a 320k archivo.mp3
ff -f lavfi -i "$(tones 2 stereo 44100 12)" -c:a flac archivo.flac
ff -f lavfi -i "$(tones 2 stereo 44100 12)" -c:a aac -b:a 192k al_final.m4a
ff -f lavfi -i "$(tones 2 stereo 44100 3)" -c:a libmp3lame -b:a 192k -id3v2_version 0 -write_xing 0 radio.mp3
ff -f lavfi -i "$(tones 2 stereo 44100 3)" -c:a aac -b:a 128k radio.aac
ff -f lavfi -i "$(tones 2 stereo 48000 3)" -c:a libopus -b:a 128k radio.opus
ff -f lavfi -i "$(tones 2 stereo 44100 3)" -c:a libvorbis -q:a 5 radio.ogg
# HLS: TS con video (como los vivos de YouTube), TS solo audio, AAC suelto, MP4, y todo en un archivo.
cd hls
s=$(tones 2 stereo 44100 20)
hls=(-f hls -hls_time 2 -hls_list_size 0 -hls_playlist_type vod)
ff -f lavfi -i "$s" -c:a aac -b:a 128k "${hls[@]}" -hls_segment_filename 'ts%03d.ts' ts.m3u8
ff -f lavfi -i "$s" -f lavfi -i testsrc=s=160x120:r=10:d=20 -c:a aac -b:a 128k -c:v libx264 -preset ultrafast \
    -g 20 "${hls[@]}" -hls_segment_filename 'video%03d.ts' video.m3u8
ff -f lavfi -i "$s" -c:a aac -b:a 128k "${hls[@]}" -hls_segment_type fmp4 -hls_fmp4_init_filename inicio.mp4 \
    -hls_segment_filename 'mp4%03d.m4s' mp4.m3u8
ff -f lavfi -i "$s" -c:a aac -b:a 128k "${hls[@]}" -hls_segment_type fmp4 -hls_flags single_file \
    -hls_segment_filename uno.mp4 uno.m3u8
ff -f lavfi -i "$s" -c:a aac -b:a 128k -f segment -segment_time 2 -segment_format adts -segment_list aac.m3u8 'aac%03d.aac'
sed 's/^#EXTINF/#EXT-X-KEY:METHOD=AES-128,URI="clave"\n#EXTINF/' ts.m3u8 > cifrada.m3u8
echo "fuentes en linea en $out: $(ls . | wc -l) archivos HLS"

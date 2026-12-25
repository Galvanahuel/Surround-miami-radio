# Surround Test - app nativa de PS5 (se instala con ShadowMount+)
#
#   make        -> dist/PPSA99515/ (y su zip): copiar esa carpeta a /data/homebrew/
#   make test   -> prueba del motor de audio en la PC (necesita gcc, ffmpeg y las
#                  bibliotecas de desarrollo de SDL2, faad, vorbis y opus)
#   make clean
#
# El build usa la plantilla ps5-native-app-boilerplate (ver tools/build_native.sh)
# y necesita Linux o WSL con clang-18, lld-18, ninja, python3, git, curl y wget.

all:
	bash tools/build_native.sh

test:
	python3 tests/make_wavs.py build/wavs
	gcc -O2 -Wall -Wextra -Wno-unused-parameter $$(sdl2-config --cflags) \
	    -o build/host_test tests/host_test.c src/audio.c src/decode.c \
	    -lfaad -lvorbisfile -lvorbis -logg -lopus -lm -lpthread
	build/host_test build/wavs
	bash tests/make_formats.sh build/formatos
	gcc -g -O1 -fsanitize=address,undefined -Wall -Wextra -o build/formats_test tests/formats_test.c src/decode.c \
	    -lfaad -lvorbisfile -lvorbis -logg -lopus -lm
	build/formats_test build/formatos
	gcc -O2 -Wall -Wextra -o build/walk_test tests/walk_test.c
	rm -rf build/walk-tree
	build/walk_test build/walk-tree

clean:
	rm -rf build dist

.PHONY: all test clean

# Surround Test - app nativa de PS5 (se instala con ShadowMount+)
#
#   make        -> dist/PPSA99515/ (y su zip): copiar esa carpeta a /data/homebrew/
#   make test   -> prueba del motor de audio en la PC (necesita gcc y SDL2 de desarrollo)
#   make clean
#
# El build usa la plantilla ps5-native-app-boilerplate (ver tools/build_native.sh)
# y necesita Linux o WSL con clang-18, lld-18, ninja, python3, git, curl y wget.

all:
	bash tools/build_native.sh

test:
	python3 tests/make_wavs.py build/wavs
	gcc -O2 -Wall -Wextra -Wno-unused-parameter $$(sdl2-config --cflags) \
	    -o build/host_test tests/host_test.c src/audio.c src/decode.c -lm -lpthread
	build/host_test build/wavs

clean:
	rm -rf build dist

.PHONY: all test clean

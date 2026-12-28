# Surround Test - app nativa de PS5 (se instala con ShadowMount+)
#
#   make        -> dist/PPSA99515/ (y su zip): copiar esa carpeta a /data/homebrew/
#   make test   -> prueba del motor de audio en la PC (necesita gcc, ffmpeg y las
#                  bibliotecas de desarrollo de SDL2, faad, vorbis, opus y curl)
#   make clean
#
# El build usa la plantilla ps5-native-app-boilerplate (ver tools/build_native.sh)
# y necesita Linux o WSL con clang-18, lld-18, ninja, python3, git, curl y wget.

all:
	bash tools/build_native.sh

LIBS = -lfaad -lvorbisfile -lvorbis -logg -lopus -lm -lpthread
WARN = -Wall -Wextra
CHECK = -g -O1 -fsanitize=address,undefined

test: test-audio test-formats test-walk test-net test-races test-ui

test-audio:
	python3 tests/make_wavs.py build/wavs
	gcc -O2 $(WARN) -Wno-unused-parameter $$(sdl2-config --cflags) -o build/host_test tests/host_test.c \
	    src/audio.c src/decode.c src/stream.c src/io.c $(LIBS)
	build/host_test build/wavs

test-formats:
	bash tests/make_formats.sh build/formatos
	gcc $(CHECK) $(WARN) -o build/formats_test tests/formats_test.c src/decode.c src/io.c $(LIBS)
	build/formats_test build/formatos

test-walk:
	mkdir -p build
	gcc -O2 $(WARN) -o build/walk_test tests/walk_test.c
	rm -rf build/walk-tree
	build/walk_test build/walk-tree

# La parte en linea contra un servidor en esta misma PC (tests/net_server.py):
# con el control de memoria, y otra vez con el de carreras entre hilos. Despues,
# la interfaz entera, que deja capturas en build/ui_test-address/salida.
build/online: tests/make_online.sh
	bash tests/make_online.sh build/online

test-net: build/online
	bash tests/run_net.sh net_test 18231 address,undefined

test-races: build/online
	bash tests/run_net.sh net_test 18232 thread

test-ui: build/online
	bash tests/run_net.sh ui_test 18233 address,undefined

clean:
	rm -rf build dist

.PHONY: all test test-audio test-formats test-walk test-net test-races test-ui clean

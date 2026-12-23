# Surround Test - app homebrew para PS5 (se lanza desde websrv)
#
# Requiere el SDK de ps5-payload-dev con los paquetes de pacbrew (SDL2):
#   wget https://github.com/ps5-payload-dev/pacbrew-repo/releases/latest/download/ps5-payload-dev.tar.gz
#   sudo tar xf ps5-payload-dev.tar.gz -C /
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
# (asi instala el toolchain el workflow de Wolf4SDL en ps5-payload-dev/websrv)
#
#   make            -> surround-test.elf
#   make package    -> dist/SurroundTest/ lista para copiar a /data/homebrew/

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK no esta definido)
endif

ELF := surround-test.elf

SDL_CONFIG ?= $(PS5_PAYLOAD_SDK)/bin/prospero-sdl2-config
SDL_CFLAGS := $(shell $(SDL_CONFIG) --cflags)
SDL_LIBS   := $(shell $(SDL_CONFIG) --static-libs)

CFLAGS  := -Wall -Wextra -Wno-unused-parameter -O2 -g $(SDL_CFLAGS)
# Stubs de sce_stubs/ del SDK. SDL tambien los usa, pero los nombramos para
# no depender de lo que liste sdl2-config.
LDADD   := $(SDL_LIBS) -lSceAudioOut -lSceUserService -lSceSystemService \
           -lScePad -lSceVideoOut

SRCS := src/main.c src/audio.c src/decode.c
OBJS := $(SRCS:.c=.o)

all: $(ELF)

$(ELF): $(OBJS)
	$(CC) -o $@ $(OBJS) $(LDADD)

src/%.o: src/%.c src/audio.h src/decode.h
	$(CC) $(CFLAGS) -c -o $@ $<

package: $(ELF)
	rm -rf dist/SurroundTest
	mkdir -p dist/SurroundTest/sce_sys dist/SurroundTest/music
	cp $(ELF) dist/SurroundTest/
	cp homebrew/SurroundTest/homebrew.js dist/SurroundTest/
	cp homebrew/SurroundTest/sce_sys/icon0.png dist/SurroundTest/sce_sys/
	cp README.md dist/SurroundTest/LEEME.md

clean:
	rm -rf $(OBJS) $(ELF) dist

print-sdl:
	@echo "cflags: $(SDL_CFLAGS)"
	@echo "libs:   $(SDL_LIBS)"

.PHONY: all clean package print-sdl

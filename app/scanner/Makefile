# Surround Test - el escaner de musica, un payload para el cargador de la consola.
# Se arma como el store-worker de ProsperoStore y el self-updater de la plantilla:
# con el SDK de payloads que trae la plantilla (.deps/native/ps5-payload-sdk).
#
#   make PS5_PAYLOAD_SDK=... OUTPUT=.../music-scan.elf

ifdef PS5_PAYLOAD_SDK
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
include /opt/ps5-payload-sdk/toolchain/prospero.mk
endif

OUTPUT ?= music-scan.elf
CFLAGS := -std=c11 -O2 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I../src
LDFLAGS := -Wl,--build-id=none

.PHONY: all clean

all: $(OUTPUT)

$(OUTPUT): scanner.c ../src/walk.h
	@mkdir -p -- $(dir $(OUTPUT))
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ scanner.c

clean:
	rm -f -- $(OUTPUT)

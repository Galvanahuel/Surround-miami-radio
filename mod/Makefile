# radio-surround - salida por los 8 canales del puerto de audio de la PS5
#
# Requiere el SDK de payloads: https://github.com/ps5-payload-dev/sdk
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#
# Compilar: make

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK no esta definido)
endif

ELF := radio-surround.elf

CFLAGS  := -Wall -g -O2
# sin(), cos() del upmix y de la sonda de tonos
LDLIBS  := -lm

all: $(ELF)

$(ELF): main.c
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

clean:
	rm -f $(ELF)

send: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean send

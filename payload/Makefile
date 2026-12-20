# radio-diag - payload de diagnostico de solo lectura para GTA VI en PS5
#
# Requiere el SDK de payloads de John Tornblom:
#   https://github.com/ps5-payload-dev/sdk
#
#   sudo make DESTDIR=/opt/ps5-payload-sdk install
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#
# Compilar:        make
# Enviar a la PS5: make send PS5_HOST=192.168.0.xx

PS5_HOST ?= ps5
PS5_PORT ?= 9021

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK no esta definido)
endif

ELF := radio-diag.elf

# Sin -Werror a proposito: un warning no deberia costarte un ciclo de consola.
CFLAGS := -Wall -g -O2

all: $(ELF)

$(ELF): main.c
	$(CC) $(CFLAGS) -o $@ $^

clean:
	rm -f $(ELF)

send: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean send

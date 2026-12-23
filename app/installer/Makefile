# Instalador del icono propio (payload de una sola vez). Ver ../README.md.

ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK no esta definido)
endif

ELF := install-icon.elf

CFLAGS := -Wall -Wextra -O2 -g
# Las mismas bibliotecas que enlaza websrv (Makefile.ps5) para instalar su tile
LDADD  := -lkernel_sys -lSceSystemService -lSceUserService -lSceAppInstUtil

all: $(ELF)

$(ELF): install_icon.c
	$(CC) $(CFLAGS) -o $@ $< $(LDADD)

clean:
	rm -f $(ELF)

.PHONY: all clean

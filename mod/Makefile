# radio-surround: la radio del auto de GTA VI por todos los parlantes.
#
# Requiere el SDK de payloads: https://github.com/ps5-payload-dev/sdk
#   export PS5_PAYLOAD_SDK=/opt/ps5-payload-sdk
#
#   make          compila radio-surround.elf
#   make test     prueba en la PC el codigo que corre dentro del juego

PS5_HOST ?= ps5
PS5_PORT ?= 9021

# Herramientas para la imagen plana que va dentro del juego (la misma receta que
# src/game/mixer/build.sh de radio305-ps5).
IGCC     ?= clang-18
IGLD     ?= ld.lld-18
IGCOPY   ?= llvm-objcopy-18
HOSTCC   ?= cc
PYTHON   ?= python3

IGFLAGS := --target=x86_64-unknown-none -ffreestanding -fno-builtin -fPIC -fno-stack-protector \
           -fno-exceptions -fno-asynchronous-unwind-tables -fno-vectorize -fno-slp-vectorize -O2 -Wall -Wextra

ELF := radio-surround.elf

all: $(ELF)

build/ingame.o: ingame/ingame.c ingame/state.h
	mkdir -p build
	$(IGCC) $(IGFLAGS) -c $< -o $@

# --no-undefined: si el compilador metiera un memset o memcpy, falla aca.
build/ingame.bin: build/ingame.o ingame/ingame.ld
	$(IGLD) -T ingame/ingame.ld --no-undefined -e hook -o build/ingame.elf $<
	$(IGCOPY) -O binary -j .text build/ingame.elf $@

ingame_bin.h: build/ingame.bin tools/bin2h.py
	$(PYTHON) tools/bin2h.py $< $@ kIngame 12288

ifeq ($(MAKECMDGOALS),test)
else ifeq ($(MAKECMDGOALS),clean)
else
ifdef PS5_PAYLOAD_SDK
    include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
else
    $(error PS5_PAYLOAD_SDK no esta definido)
endif
endif

CFLAGS := -Wall -g -O2

$(ELF): main.c duck.h web.h wheel.h srv.h ingame_bin.h ingame/state.h ingame/boot_bin.h
	$(CC) $(CFLAGS) -o $@ main.c

# Cada prueba es independiente: con make -j corren a la vez.
TESTS := host duck1 duck2 duck3 srv wheel main
test: $(TESTS:%=run-%)

run-host: build/host_test
	./build/host_test
run-duck1 run-duck2 run-duck3: run-duck%: build/duck_test
	./build/duck_test $*
run-srv: build/srv_test
	./build/srv_test
run-wheel: build/wheel_test
	./build/wheel_test
run-main: build/main_test
	./build/main_test

build/host_test: tests/host_test.c ingame/ingame.c ingame/state.h
	mkdir -p build
	$(HOSTCC) -O1 -Wall -Wextra -o $@ tests/host_test.c ingame/ingame.c -lm

build/duck_test: tests/duck_test.c duck.h
	mkdir -p build
	$(HOSTCC) -O2 -Wall -Wextra -o $@ tests/duck_test.c -lm

build/srv_test: tests/srv_test.c srv.h
	mkdir -p build
	$(HOSTCC) -O1 -Wall -Wextra -o $@ tests/srv_test.c

build/wheel_test: tests/wheel_test.c wheel.h
	mkdir -p build
	$(HOSTCC) -O1 -Wall -Wextra -fsanitize=address,undefined -o $@ tests/wheel_test.c

# El payload completo en una consola simulada. La imagen del juego no importa: va una de relleno.
build/main_test: tests/main_test.c main.c duck.h web.h wheel.h srv.h ingame/state.h ingame/boot_bin.h
	mkdir -p build/relleno
	echo 'static const unsigned char kIngame[64] = {0x90, 0xC3};' > build/relleno/ingame_bin.h
	$(HOSTCC) -O1 -g -Wall -Wextra -Wno-format -Wno-unused-result -Wno-format-truncation -fsanitize=address \
	    -iquote build/relleno -Itests/shim -Ibuild/relleno -o $@ tests/main_test.c -lm

clean:
	rm -rf build $(ELF) ingame_bin.h

send: $(ELF)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(ELF)

.PHONY: all clean send test $(TESTS:%=run-%)

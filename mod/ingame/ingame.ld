/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Imagen plana de nuestro bloque en el juego (offsets en state.h).
   Basado en src/game/mixer/mixer.ld de radio305-ps5 (ZackBeal, GPL-3.0). */
SECTIONS {
  . = 0;
  .text : { *(.text.hook) *(.text*) *(.rodata*) *(.data*) *(.bss*) }
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
  st    = 0x3000;
  ring  = 0x4000;
  outb  = 0x14000;
  dmid  = 0x16000;
  dside = 0x1A000;
}

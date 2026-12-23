/* Pantalla por VideoOut directo, para una app nativa (eboot.bin).
 *
 * El driver de video de SDL para PS5 no funciona dentro del sandbox de una
 * app instalada (lo dice OliSe Player en src/display_native.cpp), asi que se
 * dibuja por CPU en los buffers de VideoOut, como hace la plantilla
 * ps5-native-app-boilerplate (src/demo_renderer.cpp, GPL-3.0-or-later,
 * BlackBearReloaded). Se dibuja directo en el buffer trasero, con su
 * disposicion en mosaico (tiled), y se presenta en el vblank.
 */
#ifndef VIDEO_H
#define VIDEO_H

#include <stdint.h>

#define VID_W 1920
#define VID_H 1080

/* Color en el orden de bytes del formato RGBA8: R en el byte bajo. */
#define VID_RGB(r, g, b) (0xFF000000u | ((uint32_t)(b) << 16) | ((uint32_t)(g) << 8) | (uint32_t)(r))

/* Abre VideoOut y registra dos buffers. 0 si anduvo; si no, un numero de
 * paso (1..7) y el codigo de error queda en *rc. Oculta el splash. */
int  vid_init(int *rc);

/* Empieza un cuadro: lo que se dibuje va al buffer trasero. */
void vid_begin(void);
/* Presenta el cuadro (flip en el vblank). 0 si anduvo. */
int  vid_end(void);

void vid_clear(uint32_t color);
void vid_rect(int x, int y, int w, int h, uint32_t color);

/* Notificacion del sistema (la burbuja de arriba). */
void vid_notify(const char *msg);

#endif

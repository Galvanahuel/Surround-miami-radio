/* Dos piezas de libc que la app nativa necesita y la plataforma no exporta:
 * libiconv (la arrastra SDL2) pide el charset del locale y el ancho maximo de
 * un caracter multibyte. La app solo usa UTF-8.
 *
 * Copiado de OliSe Player, src/compat_native.c (Marice Lamain,
 * GPL-3.0-or-later), que enlaza las mismas libSDL2.a y libiconv.a de pacbrew
 * en su build nativo por VideoOut. Solo se compila en la consola: en la PC
 * (prueba del host) la libc ya los tiene. */
#ifdef __PROSPERO__

#include <stddef.h>

int ___mb_cur_max(void) {
    return 4;
}

char *nl_langinfo(int item) {
    (void)item;
    return (char *)"UTF-8";
}

#endif

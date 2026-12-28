/* Piezas de libc que la app nativa necesita y la plataforma no exporta:
 * libiconv (la arrastra SDL2) pide el charset del locale y el ancho maximo de
 * un caracter multibyte. La app solo usa UTF-8.
 *
 * Copiado de OliSe Player, src/compat_native.c (Marice Lamain,
 * GPL-3.0-or-later), que enlaza las mismas libSDL2.a y libiconv.a de pacbrew
 * en su build nativo por VideoOut. Solo se compila en la consola: en la PC
 * (prueba del host) la libc ya los tiene. */
#ifdef __PROSPERO__

#include <stddef.h>
#include <string.h>
#include <strings.h>

#include "audio.h"      /* lg */

int ___mb_cur_max(void) {
    return 4;
}

char *nl_langinfo(int item) {
    (void)item;
    return (char *)"UTF-8";
}

/* La libc++ del SDK (la usa net/) controla sus supuestos con assert, y el libc
 * de la plantilla no lo trae. ProsperoRadio agrega el mismo reemplazo. */
__attribute__((noreturn)) void __assert(const char *function, const char *file, int line, const char *expression) {
    lg("assert: %s (%s:%d, %s)", expression ? expression : "?", file ? file : "?", line, function ? function : "?");
    __builtin_trap();
}

/* Lo pide libcurl y solo esta en libScePosixForWebKit, un modulo que una app
 * nativa no carga: sin esto la llamada saltaria a la direccion 0. */
char *strcasestr(const char *text, const char *what) {
    const size_t n = strlen(what);
    for (;; text++) {
        if (!strncasecmp(text, what, n)) return (char *)text;
        if (!*text) return NULL;
    }
}

#endif

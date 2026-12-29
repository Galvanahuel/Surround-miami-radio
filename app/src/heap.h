/* Surround Test - memoria propia de la app en la consola. Ver heap.c. */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bytes en uso, el maximo desde el arranque y los pedidos que no entraron en el
 * bloque propio. *size queda en 0 si la app esta usando el malloc del sistema. */
void heap_stats(size_t *size, size_t *live, size_t *peak, size_t *misses);

#ifdef __cplusplus
}
#endif

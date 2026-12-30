/* Surround Test - la pagina para el celular: http://IP-DE-LA-PS5:8090
 *
 * Escribir una busqueda o pegar un enlace con el mando es lento; desde el
 * celular se hace en la misma red de la casa. La pagina muestra la misma lista
 * que la television. El servidor solo atiende y anota los pedidos: los ejecuta
 * el bucle principal (phone_poll), como si fueran botones del mando. */
#pragma once

#include "online.h"

enum { PH_NONE, PH_SEARCH, PH_FAVS, PH_PLAY, PH_FAV, PH_STOP, PH_STEP, PH_VOL, PH_MIX, PH_PAD };

typedef struct {
    int      op;            /* PH_* */
    int      a;             /* que busqueda, fila, direccion, volumen o modo */
    unsigned gen;           /* la lista que estaba viendo el celular */
    char     text[600];
} phone_cmd_t;

typedef struct {
    unsigned   gen;
    int        busy, n;
    char       heading[128], err[160];
    const ol_item_t *items;
    const unsigned char *fav;       /* fav[i] = 1 si esta en favoritos */
} phone_list_t;

void phone_logs(const char *dir);           /* antes de phone_start: la carpeta de /registro/log.txt */
int  phone_start(void);                     /* 0 = atendiendo */
void phone_address(char *out, size_t n);    /* "http://192.168.1.50:8090", o "" */
void phone_publish(const phone_list_t *l);  /* copia la lista que se ve */
int  phone_poll(phone_cmd_t *c);            /* 1 = habia un pedido */

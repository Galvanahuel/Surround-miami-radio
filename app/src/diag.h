/* Archivos de diagnostico de Surround Test.
 *
 * Todos van a la carpeta de datos (/data/surround-test, o /download0 si no se
 * puede escribir ahi):
 *   log.txt        el log de esta ejecucion (log.prev.txt: el de la anterior)
 *   system.txt     una foto del arranque: carpetas, VideoOut, SDL, mando, audio
 *   status.txt     el estado completo, reescrito cada 2 s (sirve si la app se cuelga)
 *   tracks.txt     que carpetas de musica se probaron y que se encontro
 *   crash.txt      solo si la app se cae: senal, direccion, registros y el ultimo
 *                  paso; al arrancar de nuevo pasa a crash.prev.txt
 */
#ifndef DIAG_H
#define DIAG_H

/* Instala el informe de crash. dir tiene que existir y poder escribirse. */
int  diag_init(const char *dir, const char *version);
/* Paso actual (aparece en crash.txt si la app se cae). Texto corto y fijo. */
void diag_step(const char *step);
/* Escribe dir/name completo de una vez (archivo temporal + rename). */
int  diag_write(const char *name, const char *text);
/* Segundos desde el arranque. */
double diag_uptime(void);

#endif

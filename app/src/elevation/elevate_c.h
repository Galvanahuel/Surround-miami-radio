/* Surround Test - cliente de elevacion de la plantilla, visto desde C. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif
/* 0 = ok (se puede listar /data). Si no, un elevation::Status (1..11).
 * *how recibe "existing", "resident", "helper" o "none". Llamar una sola
 * vez, al arrancar, antes de lanzar otros hilos. */
int surround_elevate(const char *helper_path, const char **how);
#ifdef __cplusplus
}
#endif

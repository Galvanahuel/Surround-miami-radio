/* Surround Test - instalador del icono propio en el menu principal.
 * EXPERIMENTAL: ver app/README.md antes de usarlo.
 *
 * Payload de una sola vez (se carga con PLDMGR / elfldr, NO es la app).
 * Hace exactamente lo que hace websrv para instalar su tile "Homebrew
 * Launcher" (src/ps5/sys.c, install_launcher + install_app), con otro
 * titleId y otro deeplinkUri:
 *   1. kernel_set_ucred_authid(-1, 0x4801000000000013)
 *   2. escribe /user/app/<TID>/sce_sys/param.json e icon0.png
 *   3. sceAppInstUtilInitialize()
 *   4. sceAppInstUtilAppInstallTitleDir(<TID>, "/user/app/", 0), resuelta
 *      por NID "Wudg3Xe3heE"; si no existe, sceAppInstUtilAppInstallAll(0)
 *
 * El tile del Homebrew Launcher tiene deeplinkUri "http://127.0.0.1:8080"
 * (websrv/param.json). El nuestro apunta al endpoint /hbldr de websrv, el
 * mismo que usa el boton del launcher (assets/apiClient.js, launchApp), para
 * que el icono lance la app directamente. Requiere websrv corriendo.
 */

#include <errno.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <ps5/kernel.h>

#define TITLE_ID   "FAKE51001"
#define APP_DIR    "/data/homebrew/SurroundTest"
#define APP_ELF    APP_DIR "/surround-test.elf"
#define USER_APP   "/user/app/" TITLE_ID

int sceAppInstUtilInitialize(void);
int sceAppInstUtilAppInstallAll(void *);

/* websrv src/ps5/notify.c */
typedef struct notify_request {
    char useless1[45];
    char message[3075];
} notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void notify(const char *fmt, ...) {
    notify_request_t req;
    va_list ap;
    bzero(&req, sizeof req);
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof req.message, fmt, ap);
    va_end(ap);
    printf("%s\n", req.message);
    sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

static const char param_json[] =
    "{\n"
    "    \"titleId\": \"" TITLE_ID "\",\n"
    "    \"deeplinkUri\": \"http://127.0.0.1:8080/hbldr?daemon=0&pipe=0&path=" APP_ELF "&cwd=" APP_DIR "\",\n"
    "    \"localizedParameters\": {\n"
    "\t\"defaultLanguage\": \"en-US\",\n"
    "\t\"en-US\": {\n"
    "\t    \"titleName\": \"Surround Test\"\n"
    "\t}\n"
    "    }\n"
    "}\n";

static int write_file(const char *path, const void *data, size_t size) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    if (fwrite(data, size, 1, f) != 1) { fclose(f); return -1; }
    fclose(f);
    return 0;
}

static int copy_file(const char *from, const char *to) {
    FILE *f = fopen(from, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0 || n > 8 * 1024 * 1024) { fclose(f); return -1; }
    void *buf = malloc((size_t)n);
    if (!buf || fread(buf, (size_t)n, 1, f) != 1) { free(buf); fclose(f); return -1; }
    fclose(f);
    int rc = write_file(to, buf, (size_t)n);
    free(buf);
    return rc;
}

static int install_title(void) {
    int (*title_dir)(const char *, const char *, void *) = 0;
    uint32_t handle;
    if (!kernel_dynlib_handle(-1, "libSceAppInstUtil.sprx", &handle))
        title_dir = (void *)kernel_dynlib_resolve(-1, handle, "Wudg3Xe3heE");
    if (title_dir) return title_dir(TITLE_ID, "/user/app/", 0);
    printf("sin sceAppInstUtilAppInstallTitleDir: uso AppInstallAll\n");
    return sceAppInstUtilAppInstallAll(0);
}

int main(void) {
    struct stat st;

    if (stat(APP_ELF, &st)) {
        notify("Surround Test: primero copiá la app a " APP_DIR);
        return 1;
    }
    /* Igual que install_launcher de websrv: si ya esta instalado, no tocar. */
    if (!stat("/user/appmeta/" TITLE_ID "/param.json", &st)) {
        notify("Surround Test: el icono ya estaba instalado");
        return 0;
    }

    /* websrv fija el authid antes de escribir nada (sys_init, sys.c) */
    kernel_set_ucred_authid(-1, 0x4801000000000013L);

    if (mkdir(USER_APP, 0755) && errno != EEXIST) {
        notify("Surround Test: no se pudo crear " USER_APP " (%d)", errno);
        return 1;
    }
    if (mkdir(USER_APP "/sce_sys", 0755) && errno != EEXIST) {
        notify("Surround Test: no se pudo crear sce_sys (%d)", errno);
        return 1;
    }
    if (write_file(USER_APP "/sce_sys/param.json", param_json, sizeof param_json - 1)) {
        notify("Surround Test: no se pudo escribir param.json (%d)", errno);
        return 1;
    }
    if (copy_file(APP_DIR "/sce_sys/icon0.png", USER_APP "/sce_sys/icon0.png")) {
        notify("Surround Test: no se pudo copiar el icono (%d)", errno);
        return 1;
    }

    int rc = sceAppInstUtilInitialize();
    if (rc) {
        notify("Surround Test: sceAppInstUtilInitialize -> %#x", (unsigned)rc);
        return 1;
    }
    rc = install_title();
    if (rc) {
        notify("Surround Test: instalacion -> %#x", (unsigned)rc);
        return 1;
    }
    notify("Surround Test: icono instalado en el menu principal");
    return 0;
}

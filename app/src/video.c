/* Pantalla por VideoOut directo. La secuencia (memoria directa, atributos
 * del buffer, registro, flip y espera del vblank) y la funcion del mosaico
 * son las de ps5-native-app-boilerplate, src/demo_renderer.cpp y
 * src/frame_submission.hpp (Copyright (C) 2026 BlackBearReloaded,
 * GPL-3.0-or-later), probadas en consola por la plantilla y por OliSe Player
 * (src/display_native.cpp). Aca estan pasadas a C. */
#include "video.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

size_t sceKernelGetDirectMemorySize(void);
int sceKernelAllocateDirectMemory(int64_t search_start, int64_t search_end, size_t length,
                                  size_t alignment, int memory_type, int64_t *physical_address);
int sceKernelMapDirectMemory(void **address, size_t length, int protection, int flags,
                             int64_t physical_address, size_t alignment);
int sceKernelSendNotificationRequest(uint32_t device, void *request, size_t size, int blocking);
int sceSystemServiceHideSplashScreen(void);
int sceVideoOutOpen(int32_t user_id, int32_t bus_type, int32_t index, const void *param);
int sceVideoOutSetFlipRate(int32_t handle, int32_t rate);
int sceVideoOutSubmitFlip(int32_t handle, int32_t buffer_index, uint32_t flip_mode,
                          int64_t flip_argument);
int sceVideoOutWaitVblank(int32_t handle);

typedef struct { void *data; void *metadata; void *reserved0; void *reserved1; } video_buffer_t;
typedef struct { uint8_t reserved[80]; } video_attribute_t;

void sceVideoOutSetBufferAttribute2(video_attribute_t *attribute, uint64_t pixel_format,
                                    uint32_t tiling_mode, uint32_t width, uint32_t height,
                                    uint64_t option, uint32_t dcc_control, uint64_t dcc_clear_color);
int sceVideoOutRegisterBuffers2(int32_t handle, int32_t set_index, int32_t buffer_index_start,
                                video_buffer_t *buffers, int32_t buffer_count,
                                video_attribute_t *attribute, int32_t category, void *option);

/* Constantes de demo_renderer.cpp */
#define FRAME_BYTES      0x1000000u
#define MEMORY_BYTES     (FRAME_BYTES * 2u)
#define MEMORY_ALIGN     0x200000u
#define MEMORY_TYPE_WC   3            /* memory_type_wc_garlic */
#define MAP_PROT         0x33
#define PIXFMT_RGBA8     0x8000000022000000ull   /* pixel_format_rgba8_srgb */

/* Bloques de 128x128 pixeles de 64 KiB: 15 de ancho y 9 de alto en 1080p. */
#define BLOCKS_PER_ROW   ((VID_W + 127u) >> 7)
#define BLOCK_ROWS       ((VID_H + 127u) >> 7)
#define USED_BYTES       ((size_t)BLOCKS_PER_ROW * BLOCK_ROWS * 0x10000u)

static int       g_video = -1;
static uint8_t  *g_frame[2];
static int       g_displayed;        /* buffer en pantalla */
static int       g_back;             /* buffer en el que se dibuja */
static uint64_t  g_flip_arg = 2;     /* frame_submission.hpp: el 0 y el 1 los uso el arranque */

/* tiled_byte_offset() de demo_renderer.cpp, separado en la parte de x y la
 * de y (las dos se combinan con XOR dentro del bloque) para tablearlo. */
static uint32_t g_xbits[VID_W], g_ybits[VID_H];
static uint32_t g_xblk[VID_W], g_yblk[VID_H];

static void build_tables(void) {
    for (uint32_t x = 0; x < VID_W; x++) {
        g_xbits[x] = ((x << 2) & 0xcU) ^ ((x << 5) & 0x380U) ^ ((x << 4) & 0x400U) ^
                     ((x << 6) & 0x800U) ^ ((x << 9) & 0xa000U);
        g_xblk[x] = x >> 7;
    }
    for (uint32_t y = 0; y < VID_H; y++) {
        g_ybits[y] = ((y << 4) & 0x70U) ^ ((y << 5) & 0xf00U) ^ ((y << 9) & 0x1000U) ^
                     ((y << 8) & 0x4000U);
        g_yblk[y] = (y >> 7) * BLOCKS_PER_ROW;
    }
}

static void flush_range(void *address, size_t length) {
    uint8_t *at = (uint8_t *)address, *end = at + length;
    for (; at < end; at += 64)
        __asm__ volatile("clflush (%0)" : : "r"(at) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

void vid_notify(const char *msg) {
    static struct { uint8_t reserved[45]; char message[3075]; } req;
    memset(&req, 0, sizeof req);
    strncpy(req.message, msg, sizeof req.message - 1);
    (void)sceKernelSendNotificationRequest(0, &req, sizeof req, 0);
}

void vid_clear(uint32_t color) {
    /* El mosaico es una permutacion de los pixeles dentro de cada bloque:
     * llenar todos los bloques es llenar el cuadro entero. */
    uint32_t *p = (uint32_t *)g_frame[g_back];
    for (size_t i = 0; i < USED_BYTES / 4; i++) p[i] = color;
}

void vid_rect(int x, int y, int w, int h, uint32_t color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w <= 0 || h <= 0 || x >= VID_W || y >= VID_H) return;
    if (x + w > VID_W) w = VID_W - x;
    if (y + h > VID_H) h = VID_H - y;
    uint8_t *base = g_frame[g_back];
    for (int r = y; r < y + h; r++) {
        uint32_t yb = g_ybits[r], yk = g_yblk[r];
        for (int c = x; c < x + w; c++) {
            size_t off = ((size_t)(yk + g_xblk[c]) << 16) + (yb ^ g_xbits[c]);
            *(uint32_t *)(base + off) = color;
        }
    }
}

int vid_init(int *rc) {
    *rc = 0;
    build_tables();
    (void)sceSystemServiceHideSplashScreen();

    g_video = sceVideoOutOpen(0xff, 0, 0, NULL);
    if (g_video < 0) { *rc = g_video; return 1; }

    size_t pool = sceKernelGetDirectMemorySize();
    if (pool < MEMORY_BYTES) { *rc = (int)(pool >> 20); return 2; }

    int64_t phys = 0;
    int r = sceKernelAllocateDirectMemory(0, (int64_t)pool, MEMORY_BYTES, MEMORY_ALIGN,
                                          MEMORY_TYPE_WC, &phys);
    if (r < 0) { *rc = r; return 3; }

    void *mapped = NULL;
    r = sceKernelMapDirectMemory(&mapped, MEMORY_BYTES, MAP_PROT, 0, phys, MEMORY_ALIGN);
    if (r < 0) { *rc = r; return 4; }

    g_frame[0] = (uint8_t *)mapped;
    g_frame[1] = (uint8_t *)mapped + FRAME_BYTES;
    for (g_back = 0; g_back < 2; g_back++) vid_clear(VID_RGB(0x10, 0x14, 0x18));
    flush_range(mapped, MEMORY_BYTES);

    video_buffer_t buffers[2] = {
        { g_frame[0], NULL, NULL, NULL },
        { g_frame[1], NULL, NULL, NULL },
    };
    video_attribute_t attr;
    memset(&attr, 0, sizeof attr);
    (void)sceVideoOutSetFlipRate(g_video, 0);
    sceVideoOutSetBufferAttribute2(&attr, PIXFMT_RGBA8, 0, VID_W, VID_H, 0, 0, 0);
    r = sceVideoOutRegisterBuffers2(g_video, 0, 0, buffers, 2, &attr, 0, NULL);
    if (r < 0) { *rc = r; return 5; }
    r = sceVideoOutSubmitFlip(g_video, 0, 1, 1);
    if (r < 0) { *rc = r; return 6; }
    r = sceVideoOutWaitVblank(g_video);
    if (r < 0) { *rc = r; return 7; }

    g_displayed = 0;
    g_back = 1;
    return 0;
}

void vid_begin(void) {
    g_back = 1 - g_displayed;
}

/* FrameSubmission::present_next() de frame_submission.hpp: hasta 4 intentos
 * de flip, esperando el vblank despues de cada uno. */
int vid_end(void) {
    flush_range(g_frame[g_back], FRAME_BYTES);
    for (int attempt = 0; attempt < 4; attempt++) {
        int submitted = sceVideoOutSubmitFlip(g_video, g_back, 1, (int64_t)g_flip_arg) >= 0;
        if (sceVideoOutWaitVblank(g_video) < 0) return -1;
        if (submitted) {
            g_displayed = g_back;
            g_flip_arg++;
            return 0;
        }
    }
    return -1;
}

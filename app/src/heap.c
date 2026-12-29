/* Surround Test - memoria propia de la app en la consola.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Adaptado de src/runtime/app_heap.c de ProsperoLichess (el mismo de
 * ProsperoStore, ProsperoLight y ps5-homebrew-ui, que viene de ps5-opengl).
 * tools/build_native.sh enlaza con --wrap la familia de malloc, asi que todo lo
 * que pide la app (y SDL, libcurl y libc++) sale de un bloque fijo de 128 MiB.
 *
 * Una lista de YouTube pide de golpe varios MB seguidos, y en la plantilla un
 * 'new' que no consigue memoria termina en __builtin_trap(): la app se cierra.
 *
 * Cambio respecto del original: lo que no entra en el bloque se le pide al
 * malloc del sistema, en lugar de fallar. */
#ifdef __PROSPERO__

#include "heap.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *address, size_t size);
void __real_free(void *address);
int __real_posix_memalign(void **address, size_t alignment, size_t size);
size_t __real_malloc_usable_size(const void *address);

void *sceLibcMspaceCreate(const char *name, void *base, size_t size, unsigned flags);
void *sceLibcMspaceMalloc(void *mspace, size_t size);
void *sceLibcMspaceCalloc(void *mspace, size_t count, size_t size);
void *sceLibcMspaceRealloc(void *mspace, void *address, size_t size);
void sceLibcMspaceFree(void *mspace, void *address);
int sceLibcMspacePosixMemalign(void *mspace, void **address, size_t alignment, size_t size);
size_t sceLibcMspaceMallocUsableSize(const void *address);

/* Dura lo que dura el proceso: no se devuelve nunca. */
#define HEAP_SIZE (128u * 1024u * 1024u)

static atomic_int    g_state;       /* 0 sin crear, 1 creandose, 2 listo, -1 no se pudo */
static void         *g_base;
static void         *g_space;
static atomic_size_t g_live, g_peak, g_misses;

static int ready(void) {
    const int state = atomic_load_explicit(&g_state, memory_order_acquire);
    if (state) return state == 2;
    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_state, &expected, 1)) return expected == 2;
    void *base = mmap(NULL, HEAP_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    void *space = base != MAP_FAILED ? sceLibcMspaceCreate("SurroundTest", base, HEAP_SIZE, 0) : NULL;
    if (!space) {
        if (base != MAP_FAILED) munmap(base, HEAP_SIZE);
        atomic_store_explicit(&g_state, -1, memory_order_release);
        return 0;
    }
    g_base = base;
    g_space = space;
    atomic_store_explicit(&g_state, 2, memory_order_release);
    return 1;
}

static int owns(const void *p) {
    return atomic_load_explicit(&g_state, memory_order_acquire) == 2 &&
           (uintptr_t)p >= (uintptr_t)g_base && (uintptr_t)p - (uintptr_t)g_base < HEAP_SIZE;
}

static void grew(size_t n) {
    const size_t live = atomic_fetch_add_explicit(&g_live, n, memory_order_relaxed) + n;
    size_t peak = atomic_load_explicit(&g_peak, memory_order_relaxed);
    while (live > peak && !atomic_compare_exchange_weak_explicit(&g_peak, &peak, live, memory_order_relaxed, memory_order_relaxed)) { }
}

static void shrank(size_t n) { atomic_fetch_sub_explicit(&g_live, n, memory_order_relaxed); }
static void missed(void)     { atomic_fetch_add_explicit(&g_misses, 1, memory_order_relaxed); }

void *__wrap_malloc(size_t size) {
    if (ready()) {
        void *p = sceLibcMspaceMalloc(g_space, size);
        if (p) { grew(sceLibcMspaceMallocUsableSize(p)); return p; }
        missed();
    }
    return __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size) {
    if (ready()) {
        void *p = sceLibcMspaceCalloc(g_space, count, size);
        if (p) { grew(sceLibcMspaceMallocUsableSize(p)); return p; }
        missed();
    }
    return __real_calloc(count, size);
}

void __wrap_free(void *p) {
    if (!owns(p)) { __real_free(p); return; }
    shrank(sceLibcMspaceMallocUsableSize(p));
    sceLibcMspaceFree(g_space, p);
}

void *__wrap_realloc(void *p, size_t size) {
    if (!p) return __wrap_malloc(size);
    if (!owns(p)) return __real_realloc(p, size);
    const size_t before = sceLibcMspaceMallocUsableSize(p);
    void *q = sceLibcMspaceRealloc(g_space, p, size);
    if (q) {
        shrank(before);
        grew(sceLibcMspaceMallocUsableSize(q));
        return q;
    }
    if (!size) { shrank(before); return NULL; }     /* realloc(p, 0) libera */
    missed();
    q = __real_malloc(size);
    if (!q) return NULL;                            /* 'p' sigue valiendo */
    memcpy(q, p, before < size ? before : size);
    __wrap_free(p);
    return q;
}

int __wrap_posix_memalign(void **p, size_t alignment, size_t size) {
    if (ready()) {
        const int rc = sceLibcMspacePosixMemalign(g_space, p, alignment, size);
        if (rc == 0) {
            if (*p) grew(sceLibcMspaceMallocUsableSize(*p));
            return 0;
        }
        if (rc != ENOMEM) return rc;
        missed();
    }
    return __real_posix_memalign(p, alignment, size);
}

size_t __wrap_malloc_usable_size(const void *p) {
    return owns(p) ? sceLibcMspaceMallocUsableSize(p) : __real_malloc_usable_size(p);
}

void heap_stats(size_t *size, size_t *live, size_t *peak, size_t *misses) {
    *size = atomic_load(&g_state) == 2 ? HEAP_SIZE : 0;
    *live = atomic_load(&g_live);
    *peak = atomic_load(&g_peak);
    *misses = atomic_load(&g_misses);
}

#endif

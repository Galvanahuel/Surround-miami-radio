/* SPDX-License-Identifier: GPL-3.0-or-later. Solo para tests/main_test.c: lo minimo que main.c usa de la consola. */
#pragma once
#include <stddef.h>
#define CTL_KERN 1
#define KERN_PROC 14
#define KERN_PROC_PROC 8
int sysctl(const int *mib, unsigned n, void *out, size_t *len, const void *in, size_t inlen);

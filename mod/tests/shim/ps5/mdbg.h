/* SPDX-License-Identifier: GPL-3.0-or-later. Solo para tests/main_test.c: lo minimo que main.c usa de la consola. */
#pragma once
#include <sys/types.h>
#include <stdint.h>
int mdbg_copyout(int pid, intptr_t a, void *b, size_t n);
int mdbg_copyin(int pid, const void *b, intptr_t a, size_t n);

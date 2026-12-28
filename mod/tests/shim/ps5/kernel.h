/* SPDX-License-Identifier: GPL-3.0-or-later. Solo para tests/main_test.c: lo minimo que main.c usa de la consola. */
#pragma once
#include <sys/types.h>
#include <stdint.h>
int32_t kernel_proc_copyout(int pid, intptr_t kaddr, void *u, size_t n);
int32_t kernel_proc_copyin(int pid, const void *u, intptr_t kaddr, size_t n);
int32_t kernel_dynlib_handle(int pid, const char *name, uint32_t *h);
intptr_t kernel_dynlib_resolve(int pid, uint32_t h, const char *nid);
intptr_t kernel_dynlib_mapbase_addr(int pid, uint32_t h);
int kernel_get_vmem_protection(int pid, intptr_t a, size_t n);
int kernel_set_vmem_protection(int pid, intptr_t a, size_t n, int prot);

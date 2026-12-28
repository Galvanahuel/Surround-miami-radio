/* SPDX-License-Identifier: GPL-3.0-or-later. Solo para tests/main_test.c: lo minimo que main.c usa de la consola. */
#pragma once
#include <sys/time.h>
#include <sys/types.h>
struct kinfo_proc { int ki_structsize; pid_t ki_pid; char ki_comm[20]; char ki_stat; long ki_flag; struct timeval ki_start; };

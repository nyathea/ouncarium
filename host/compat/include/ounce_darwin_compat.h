/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Included ahead of every upstream source (-include). It holds the Darwin
 * names those sources take from headers that exist on the other hosts too. */
#pragma once
#ifndef __ASSEMBLER__
#include <ounce_host_counter.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/mman.h>
#include <pthread.h>
#include <mach/mach.h>
#ifndef MAP_ANON
#define MAP_ANON MAP_ANONYMOUS
#endif
/* Never passed: only sockets ask for it, and no upstream socket code is used. */
#ifndef F_SETNOSIGPIPE
#define F_SETNOSIGPIPE 73
#endif
/* Darwin's reusable pages: contents may go, the mapping stays. */
#ifndef MADV_FREE_REUSABLE
#define MADV_FREE_REUSABLE MADV_DONTNEED
#define MADV_FREE_REUSE MADV_NORMAL
#endif
#endif

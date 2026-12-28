/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
void sys_icache_invalidate(void *start, size_t length);
void sys_dcache_flush(void *start, size_t length);
#ifdef __cplusplus
}
#endif

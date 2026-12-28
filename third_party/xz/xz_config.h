/* SPDX-License-Identifier: 0BSD */
/* What the decoder needs outside of Linux. xz.h and the other files here are Linux 6.18's
 * lib/xz, unchanged. */
#ifndef XZ_CONFIG_H
#define XZ_CONFIG_H

/* The file's own checksums can be of a kind that this does not know. Who uses it compares
 * the SHA-256 of what comes out. */
#define XZ_DEC_ANY_CHECK
#define XZ_DEC_DYNALLOC

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "xz.h"

#define kmalloc(size, flags) malloc(size)
#define kfree(ptr) free(ptr)
#define vmalloc(size) malloc(size)
#define vfree(ptr) free(ptr)

#define memeq(a, b, size) (memcmp(a, b, size) == 0)
#define memzero(buf, size) memset(buf, 0, size)

#ifndef min
#	define min(x, y) ((x) < (y) ? (x) : (y))
#endif
#define min_t(type, x, y) min(x, y)

#ifndef fallthrough
#	define fallthrough __attribute__((__fallthrough__))
#endif
#ifndef __always_inline
#	define __always_inline inline __attribute__((__always_inline__))
#endif

static inline uint32_t get_unaligned_le32(const uint8_t *buf)
{
	uint32_t value;

	memcpy(&value, buf, sizeof(value));
	return value;
}
#define get_le32(p) get_unaligned_le32((const uint8_t *)(p))

#endif

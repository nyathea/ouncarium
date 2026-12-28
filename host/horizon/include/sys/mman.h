/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The part of mmap() that the engine uses, on Horizon (host_memory.cpp). */
#pragma once
#include <stddef.h>
#include <sys/types.h>
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define PROT_EXEC 4
#define MAP_SHARED 0x01
#define MAP_PRIVATE 0x02
#define MAP_FIXED 0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON MAP_ANONYMOUS
#define MAP_NORESERVE 0x4000
#define MAP_FAILED ((void *)-1)
#define MADV_NORMAL 0
#define MADV_WILLNEED 3
#define MADV_DONTNEED 4
/* Heap pages cannot go back to the system, so neither call does anything. */
#define MADV_FREE_REUSABLE 7
#define MADV_FREE_REUSE 8
#ifdef __cplusplus
extern "C" {
#endif
/* An anonymous mapping is heap memory. A fixed one must lie inside an earlier
 * mapping, which it clears. A shared mapping of a memory object (shm_open) is
 * the object's own memory, so all its mappings have one address. */
void *mmap(void *address, size_t length, int protection, int flags, int fd,
	off_t offset);
int munmap(void *address, size_t length);
int mprotect(void *address, size_t length, int protection);
int madvise(void *address, size_t length, int advice);
int mlock(const void *address, size_t length);
int munlock(const void *address, size_t length);
int shm_open(const char *name, int flags, mode_t mode);
int shm_unlink(const char *name);
#ifdef __cplusplus
}
#endif

/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Comes before every file of the receiver (tools/build-venus.sh). Its descriptors of
 * memory are not the system's: they stand for the counted blocks of
 * runtime/venus/memory.hpp, which Horizon can have too. */
#pragma once

#include "config.h"

#ifndef __ASSEMBLER__
#include <pthread.h>
#include <stdlib.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

int venus_dup(int fd);
int venus_close(int fd);
off_t venus_size(int fd);
void *venus_map(int fd, size_t size);
int venus_unmap(void *address, size_t size);
int venus_create_file(off_t size, const char *name);
int venus_create_other_file(off_t size, const char *name);
void venus_rest(unsigned nanoseconds);
/* The next thread that this one makes does no more than wait. */
void venus_thread_waits(void);

#ifdef __SWITCH__
/* newlib has it, but hides it. */
int pthread_mutex_timedlock(pthread_mutex_t *mutex, const struct timespec *until);
#endif

#ifdef __cplusplus
}
#endif

#ifdef VENUS_RECEIVER
#define os_dupfd_cloexec venus_dup
#define os_create_anonymous_file venus_create_file
#define os_create_unlinked_file venus_create_other_file
/* runtime/venus/door.cpp stands between the receiver and the driver. */
#define vkGetInstanceProcAddr venus_door
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_FAILED ((void *)-1)
#define mmap(address, size, protection, flags, fd, offset) venus_map(fd, size)
#define munmap(address, size) venus_unmap(address, size)
#define close(fd) venus_close(fd)
#define lseek(fd, offset, whence) venus_size(fd)
/* The host decides what its threads are worth. */
#define setpriority(which, who, priority) 0
#define clock_nanosleep(clock, flags, time, left) venus_rest((unsigned)(time)->tv_nsec)
#endif
#endif

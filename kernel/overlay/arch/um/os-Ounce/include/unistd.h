/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <sys/types.h>
ssize_t read(int fd, void *buffer, size_t length);
ssize_t write(int fd, const void *buffer, size_t length);
ssize_t pread(int fd, void *buffer, size_t length, long offset);
int close(int fd);
/* The host's files have no current directory that a disk could be looked up in. */
static inline char *getcwd(char *buffer, size_t size)
{
	(void)buffer;
	(void)size;
	return NULL;
}
static inline int chdir(const char *path) { (void)path; return -1; }
static inline int isatty(int fd) { (void)fd; return 0; }
static inline int setsid(void) { return -1; }
static inline int getpid(void) { return 1; }
static inline int tcsetpgrp(int fd, int group)
{
	(void)fd;
	(void)group;
	return -1;
}

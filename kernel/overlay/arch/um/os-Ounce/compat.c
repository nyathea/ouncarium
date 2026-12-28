// SPDX-License-Identifier: GPL-2.0
/* The few C library calls that the shared UML drivers and headers make. */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <unistd.h>
#include "internal.h"

int vscnprintf(char *buffer, size_t size, const char *format, va_list args);

/* Each CPU's carrier has its own, as errno is a thread's. */
int *ounce_errno(void)
{
	static int values[CONFIG_NR_CPUS + 1];
	unsigned long cpu = *ounce_thread_word();

	return &values[cpu <= CONFIG_NR_CPUS ? cpu : 0];
}

static long result(int value)
{
	if (value >= 0)
		return value;
	errno = -value;
	return -1;
}

ssize_t read(int fd, void *buffer, size_t length)
{
	return result(ounce_read_watched(fd, buffer, length));
}

ssize_t write(int fd, const void *buffer, size_t length)
{
	return result(ounce_write_watched(fd, buffer, length));
}

ssize_t pread(int fd, void *buffer, size_t length, long offset)
{
	return result(ounce_pread(fd, buffer, length,
				  (unsigned long long)offset));
}

int close(int fd)
{
	return (int)result(ounce_close(fd));
}

int open(const char *path, int flags, ...)
{
	int mode = 0;

	if (flags & O_CREAT) {
		va_list args;

		va_start(args, flags);
		mode = va_arg(args, int);
		va_end(args);
	}
	return (int)result(ounce_open(path, flags, mode));
}

int printf(const char *format, ...)
{
	char buffer[1024];
	va_list args;
	int length;

	va_start(args, format);
	length = vscnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	if (length > 0)
		ounce_console(buffer, (size_t)length);
	return length;
}

void exit(int status)
{
	ounce_exit(status);
}

/* um_arch.c asks where the C library's heap ends and then ignores it. */
void *sbrk(long increment)
{
	(void)increment;
	return NULL;
}

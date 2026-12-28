// SPDX-License-Identifier: GPL-2.0
/* Files and pipes of the host. */
#include <errno.h>
#include <fcntl.h>
#include "internal.h"

int os_open_file(const char *path, struct openflags flags, int mode)
{
	int host = flags.r && flags.w ? O_RDWR : flags.w ? O_WRONLY : O_RDONLY;

	if (flags.s)
		host |= O_SYNC;
	if (flags.c)
		host |= O_CREAT;
	if (flags.t)
		host |= O_TRUNC;
	if (flags.e)
		host |= O_EXCL;
	if (flags.a)
		host |= O_APPEND;
	return ounce_open(path, host, mode);
}

void os_close_file(int fd)
{
	(void)ounce_close(fd);
}

int os_read_file(int fd, void *buffer, int length)
{
	return ounce_read_watched(fd, buffer, (unsigned long)length);
}

int os_write_file(int fd, const void *buffer, int length)
{
	/* setup_physmem() copies the stub page into the backing file, which
	 * here is the page itself. */
	if (fd == OUNCE_RAM_FD)
		return length;
	return ounce_write_watched(fd, buffer, (unsigned long)length);
}

int os_seek_file(int fd, unsigned long long offset)
{
	(void)offset;
	return fd == OUNCE_RAM_FD ? 0 : -ESPIPE;
}

int os_pread_file(int fd, void *buffer, int length, unsigned long long offset)
{
	return ounce_pread(fd, buffer, (unsigned long)length, offset);
}

int os_pwrite_file(int fd, const void *buffer, int length,
		   unsigned long long offset)
{
	return ounce_pwrite(fd, buffer, (unsigned long)length, offset);
}

int os_sync_file(int fd)
{
	return ounce_sync(fd);
}

int os_file_size(const char *path, unsigned long long *size)
{
	int fd = ounce_open(path, O_RDONLY, 0);
	int error;

	if (fd < 0)
		return fd;
	error = ounce_size(fd, size);
	(void)ounce_close(fd);
	return error;
}

int os_error_is_would_block(int error)
{
	return error == EAGAIN;
}

int os_error_is_disconnect(int error)
{
	return error == EPIPE || error == ECONNRESET || error == EIO;
}

int os_pipe(int *fds, int stream, int close_on_exec)
{
	(void)stream;
	(void)close_on_exec;
	return ounce_pipe(fds);
}

int os_set_fd_block(int fd, int blocking)
{
	return ounce_nonblocking(fd, !blocking);
}

int os_set_fd_async(int fd)
{
	return ounce_nonblocking(fd, 1);
}

int os_clear_fd_async(int fd)
{
	(void)fd;
	return 0;
}

int os_set_exec_close(int fd)
{
	(void)fd;
	return 0;
}

int os_poll(unsigned int count, const int *fds)
{
	struct ounce_pollfd polls[8];
	unsigned int index;

	if (count > 8)
		return -EINVAL;
	for (index = 0; index < count; index++) {
		polls[index].fd = fds[index];
		polls[index].events = OUNCE_POLLIN;
		polls[index].revents = 0;
	}
	if (ounce_poll(polls, count, -1) < 0)
		return -EIO;
	for (index = 0; index < count; index++)
		if (polls[index].revents)
			return (int)index;
	return -EIO;
}

void os_flush_stdout(void)
{
}

int raw(int fd)
{
	(void)fd;
	return 0;
}

int os_stat_fd(int fd, struct uml_stat *status)
{
	(void)fd;
	(void)status;
	return -EOPNOTSUPP;
}

/* No two programs share a disk's file here. */
int os_lock_file(int fd, int exclusive)
{
	(void)fd;
	(void)exclusive;
	return 0;
}

/* Only a disk that is a copy-on-write layer asks for these. */
int os_stat_file(const char *path, struct uml_stat *status)
{
	(void)path;
	(void)status;
	return -EOPNOTSUPP;
}

int os_file_modtime(const char *path, long long *modtime)
{
	(void)path;
	(void)modtime;
	return -EOPNOTSUPP;
}

/* A disk's file keeps its size on the SD card, so nothing is ever given back.
 * The program turns discards off (ubd0t=). */
int os_falloc_punch(int fd, unsigned long long offset, int length)
{
	(void)fd;
	(void)offset;
	(void)length;
	return -EOPNOTSUPP;
}

int os_falloc_zeroes(int fd, unsigned long long offset, int length)
{
	(void)fd;
	(void)offset;
	(void)length;
	return -EOPNOTSUPP;
}

/* SPDX-License-Identifier: GPL-2.0 */
/* Between the disk driver (drivers/ubd_kern.c) and its host thread (disk.c). */
#ifndef __UM_OS_OUNCE_DISK_H
#define __UM_OS_OUNCE_DISK_H

enum {
	OUNCE_DISK_READ,
	OUNCE_DISK_WRITE,
	OUNCE_DISK_SYNC,
};

/* The same as struct ounce_piece. */
struct ounce_disk_piece {
	void *memory;
	unsigned long length;
};

struct ounce_disk_request {
	int operation;
	int fd;
	unsigned long long offset;
	const struct ounce_disk_piece *pieces;
	unsigned int count;
	/* Bytes moved, or a negative error. */
	int result;
	int done;
};

/* Starts the thread. Returns the descriptor that can be read after a request
 * is done, or a negative error. */
int ounce_disk_start(void);
void ounce_disk_submit(struct ounce_disk_request *request);
int ounce_disk_done(const struct ounce_disk_request *request);
void ounce_disk_stop(void);

#endif

// SPDX-License-Identifier: GPL-2.0
/*
 * The host thread that reads and writes the disks' files.
 *
 * An SD card takes milliseconds, and a CPU of the guest that waited for it in
 * the host would run nothing else meanwhile. So the driver hands a request over,
 * sleeps as a task of the kernel, and an interrupt wakes it. One request is
 * under way at a time.
 */
#include <errno.h>
#include <stddef.h>
#include "internal.h"
#include "ounce_disk.h"

static struct ounce_disk_request *handed_over;
static unsigned int changes;
static int stopping;
static unsigned long worker;
static int done_pipe[2] = { -1, -1 };

static void changed(void)
{
	__atomic_fetch_add(&changes, 1, __ATOMIC_SEQ_CST);
	ounce_wake(&changes, 1);
}

static void run_requests(void *unused)
{
	(void)unused;
	for (;;) {
		unsigned int seen = __atomic_load_n(&changes, __ATOMIC_SEQ_CST);
		struct ounce_disk_request *request =
			__atomic_exchange_n(&handed_over, NULL, __ATOMIC_ACQ_REL);
		char byte = 1;

		if (!request) {
			if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE))
				return;
			(void)ounce_wait(&changes, seen, OUNCE_FOREVER);
			continue;
		}
		request->result = request->operation == OUNCE_DISK_SYNC ?
			ounce_sync(request->fd) :
			ounce_transfer(request->fd,
				       request->operation == OUNCE_DISK_WRITE,
				       (const struct ounce_piece *)request->pieces,
				       request->count, request->offset);
		__atomic_store_n(&request->done, 1, __ATOMIC_RELEASE);
		/* A full pipe already holds an interrupt. */
		(void)ounce_write(done_pipe[1], &byte, 1);
	}
}

int ounce_disk_start(void)
{
	int error = ounce_pipe(done_pipe);

	if (error < 0)
		return error;
	(void)ounce_nonblocking(done_pipe[0], 1);
	(void)ounce_nonblocking(done_pipe[1], 1);
	error = ounce_thread_create(&worker, run_requests, NULL, "uml-disk", -1);
	return error < 0 ? error : done_pipe[0];
}

void ounce_disk_submit(struct ounce_disk_request *request)
{
	request->done = 0;
	__atomic_store_n(&handed_over, request, __ATOMIC_RELEASE);
	changed();
}

int ounce_disk_done(const struct ounce_disk_request *request)
{
	return __atomic_load_n(&request->done, __ATOMIC_ACQUIRE);
}

void ounce_disk_stop(void)
{
	if (!worker)
		return;
	__atomic_store_n(&stopping, 1, __ATOMIC_RELEASE);
	changed();
	(void)ounce_thread_join(worker);
	worker = 0;
}

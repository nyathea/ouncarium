// SPDX-License-Identifier: GPL-2.0
/*
 * Readiness of host descriptors, as interrupts of CPU0.
 *
 * One host thread polls the registered descriptors. When one is ready it stops
 * watching it, marks it, and wakes CPU0, which runs the handlers at its next
 * safe boundary. The drivers expect to hear of a change once, not for as long
 * as it lasts, so a descriptor is watched again only after a read took
 * something or found nothing, and for output after a write found no room.
 */
#include <errno.h>
#include <stddef.h>
#include <irq_user.h>
#include <kern_util.h>
#include <smp.h>
#include "internal.h"

#define MAX_WATCHED 64

struct watched {
	int fd;
	int events;
	void *data;
	/* The events to wait for, and the ones that came. */
	int armed;
	int triggered;
};

static struct watched watched[MAX_WATCHED];
static int watched_count;
static struct ounce_lock watched_lock;
static unsigned int any_ready;
static int stopping;
static int kick_pipe[2] = { -1, -1 };
static unsigned long poller;
static struct watched reported[MAX_WATCHED];

static void kick_poller(void)
{
	char byte = 1;

	/* A full pipe already holds a wake. */
	(void)ounce_write(kick_pipe[1], &byte, 1);
}

static void poll_descriptors(void *unused)
{
	static struct ounce_pollfd fds[MAX_WATCHED + 1];
	char bytes[64];

	(void)unused;
	for (;;) {
		unsigned int count = 1;
		int found = 0;
		int index;

		fds[0] = (struct ounce_pollfd){ kick_pipe[0], OUNCE_POLLIN, 0 };
		ounce_lock(&watched_lock);
		for (index = 0; index < watched_count; index++)
			if (watched[index].armed)
				fds[count++] = (struct ounce_pollfd){
					watched[index].fd,
					(short)watched[index].armed, 0 };
		ounce_unlock(&watched_lock);
		if (ounce_poll(fds, count, -1) < 0)
			continue;
		if (fds[0].revents)
			while (ounce_read(kick_pipe[0], bytes, sizeof(bytes)) > 0)
				;
		if (__atomic_load_n(&stopping, __ATOMIC_ACQUIRE))
			return;
		ounce_lock(&watched_lock);
		while (--count > 0) {
			if (!fds[count].revents)
				continue;
			for (index = 0; index < watched_count; index++)
				if (watched[index].fd == fds[count].fd) {
					watched[index].triggered |=
						fds[count].revents;
					watched[index].armed &=
						~fds[count].revents;
					if (fds[count].revents &
					    (OUNCE_POLLERR | OUNCE_POLLHUP))
						watched[index].armed = 0;
					found = 1;
				}
		}
		ounce_unlock(&watched_lock);
		if (found) {
			__atomic_store_n(&any_ready, 1, __ATOMIC_RELEASE);
			ounce_kick_cpu(0);
		}
	}
}

void ounce_irq_dispatch(struct uml_pt_regs *registers)
{
	if (uml_curr_cpu() == 0 &&
	    __atomic_exchange_n(&any_ready, 0, __ATOMIC_ACQUIRE))
		sigio_handler(0, NULL, registers, NULL);
}

static void watch_again(int fd, int event)
{
	int changed = 0;
	int index;

	ounce_lock(&watched_lock);
	for (index = 0; index < watched_count; index++)
		if (watched[index].fd == fd &&
		    (watched[index].events & event & ~watched[index].armed)) {
			watched[index].armed |= event;
			changed = 1;
		}
	ounce_unlock(&watched_lock);
	if (changed)
		kick_poller();
}

int ounce_read_watched(int fd, void *buffer, unsigned long length)
{
	int result = ounce_read(fd, buffer, length);

	/* Not at the end of the input, which is ready for ever. */
	if (result > 0 || result == -EAGAIN)
		watch_again(fd, OUNCE_POLLIN);
	return result;
}

int ounce_write_watched(int fd, const void *buffer, unsigned long length)
{
	int result = ounce_write(fd, buffer, length);

	if (result == -EAGAIN || (result >= 0 && (unsigned long)result < length))
		watch_again(fd, OUNCE_POLLOUT);
	return result;
}

int os_setup_epoll(void)
{
	int error = ounce_pipe(kick_pipe);

	if (error < 0)
		return error;
	(void)ounce_nonblocking(kick_pipe[0], 1);
	(void)ounce_nonblocking(kick_pipe[1], 1);
	return ounce_thread_create(&poller, poll_descriptors, NULL,
				   "uml-poll", -1);
}

void ounce_irq_stop(void)
{
	if (!poller)
		return;
	__atomic_store_n(&stopping, 1, __ATOMIC_RELEASE);
	kick_poller();
	(void)ounce_thread_join(poller);
	poller = 0;
}

int os_waiting_for_events_epoll(void)
{
	int count = 0;
	int index;

	ounce_lock(&watched_lock);
	for (index = 0; index < watched_count; index++)
		if (watched[index].triggered) {
			reported[count++] = watched[index];
			watched[index].triggered = 0;
		}
	ounce_unlock(&watched_lock);
	return count;
}

void *os_epoll_get_data_pointer(int index)
{
	return reported[index].data;
}

int os_epoll_triggered(int index, int events)
{
	/* A hangup is for whoever reads, so that it learns of the end. */
	if (reported[index].triggered & (OUNCE_POLLHUP | OUNCE_POLLERR))
		return events;
	return reported[index].triggered & events;
}

int os_event_mask(enum um_irq_type type)
{
	return type == IRQ_READ ? OUNCE_POLLIN : OUNCE_POLLOUT;
}

static int find(int fd)
{
	int index;

	for (index = 0; index < watched_count; index++)
		if (watched[index].fd == fd)
			return index;
	return -1;
}

int os_add_epoll_fd(int events, int fd, void *data)
{
	int error = 0;
	int index;

	ounce_lock(&watched_lock);
	index = find(fd);
	if (index < 0 && watched_count == MAX_WATCHED) {
		error = -ENOSPC;
	} else {
		if (index < 0)
			index = watched_count++;
		watched[index] = (struct watched){ fd, events, data,
						   events & OUNCE_POLLIN, 0 };
	}
	ounce_unlock(&watched_lock);
	kick_poller();
	return error;
}

int os_mod_epoll_fd(int events, int fd, void *data)
{
	return os_add_epoll_fd(events, fd, data);
}

int os_del_epoll_fd(int fd)
{
	int index;

	ounce_lock(&watched_lock);
	index = find(fd);
	if (index >= 0)
		watched[index] = watched[--watched_count];
	ounce_unlock(&watched_lock);
	kick_poller();
	return index < 0 ? -ENOENT : 0;
}

void os_set_ioignore(void)
{
}

void os_close_epoll_fd(void)
{
}

int darwin_irq_set_notification(int fd, int notify)
{
	(void)fd;
	(void)notify;
	return 0;
}

int os_irq_wake_pending(void)
{
	return __atomic_load_n(&any_ready, __ATOMIC_ACQUIRE) != 0;
}

void os_irq_wake_on_input_only(int fd)
{
	(void)fd;
}

int add_sigio_fd(int fd)
{
	(void)fd;
	return 0;
}

int ignore_sigio_fd(int fd)
{
	(void)fd;
	return 0;
}

void maybe_sigio_broken(int fd)
{
	(void)fd;
}

void sigio_broken(void)
{
}

int __add_sigio_fd(int fd)
{
	return add_sigio_fd(fd);
}

int __ignore_sigio_fd(int fd)
{
	return ignore_sigio_fd(fd);
}

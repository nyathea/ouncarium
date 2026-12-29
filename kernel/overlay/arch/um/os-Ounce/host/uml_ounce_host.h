/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What the kernel asks of the program that runs it, besides the guest engine
 * and software MMU (uml_darwin_*.h). Both sides compile this file. Numbers are
 * Linux's whatever the host's C library uses, and every int result is a value
 * or a negative Linux errno.
 *
 * The program maps the kernel's image and puts guest RAM directly after it,
 * before it calls main(). No page of either ever gets a second address.
 */
#ifndef UML_OUNCE_HOST_H
#define UML_OUNCE_HOST_H

#ifdef __cplusplus
extern "C" {
#endif

/* The descriptor that names guest RAM in darwin_uml_vm_map_generation(). */
#define OUNCE_RAM_FD 0x40000000
/* The same for the program's own memory, of which the guest sees what the graphics card
 * puts in its window. The window is a range of physical addresses above all RAM. */
#define OUNCE_WINDOW_FD 0x40000001
#define OUNCE_WINDOW_PHYS 0x1000000000ULL
#define OUNCE_FOREVER (~0ULL)

enum {
	OUNCE_POLLIN = 1,
	OUNCE_POLLOUT = 4,
	OUNCE_POLLERR = 8,
	OUNCE_POLLHUP = 16,
};

struct ounce_pollfd {
	int fd;
	short events;
	short revents;
};

/* Checks the length against what the program provided. */
int ounce_physmem(unsigned long long start, unsigned long long length);

/* Sleeps while *word is value; 0, or -ETIMEDOUT. It may wake for no reason. */
int ounce_wait(const unsigned int *word, unsigned int value,
	       unsigned long long timeout_ns);
void ounce_wake(const unsigned int *word, int count);

int ounce_thread_create(unsigned long *handle, void (*function)(void *),
			void *argument, const char *name, int cpu);
int ounce_thread_join(unsigned long handle);
/* A word of the calling thread's own, zero at first, at one fixed distance
 * from TPIDR_EL0 in every thread. */
unsigned long *ounce_thread_word(void);

unsigned long long ounce_monotonic_ns(void);
/* The rate of the CPU's counter if ounce_monotonic_ns() is ticks / rate * 1e9 +
 * ticks % rate * 1e9 / rate of it, else 0. */
unsigned long long ounce_counter_frequency(void);
unsigned long long ounce_realtime_ns(void);
int ounce_random(void *buffer, unsigned long length);
int ounce_cpu_count(void);
/* How often each CPU went round while it waited for another. The program may
 * read them at any time. */
struct ounce_spins {
	unsigned int all;
	unsigned int with_interrupts;
} __attribute__((aligned(64)));
void ounce_watch_spins(const struct ounce_spins *spins, int cpus);
/* The task that each CPU runs, and where its numbers and its name are in it. The
 * program only reads them. */
void ounce_watch_tasks(const void *const *tasks, unsigned long pid,
		       unsigned long group, unsigned long name);
void ounce_console(const void *text, unsigned long length);
void ounce_exit(int status) __attribute__((noreturn));
void ounce_abort(void) __attribute__((noreturn));

int ounce_open(const char *path, int flags, int mode);
int ounce_close(int fd);
int ounce_read(int fd, void *buffer, unsigned long length);
int ounce_write(int fd, const void *buffer, unsigned long length);
int ounce_pread(int fd, void *buffer, unsigned long length,
		unsigned long long offset);
int ounce_pwrite(int fd, const void *buffer, unsigned long length,
		 unsigned long long offset);
int ounce_sync(int fd);
int ounce_size(int fd, unsigned long long *size);
int ounce_pipe(int fds[2]);
int ounce_nonblocking(int fd, int nonblocking);
int ounce_poll(struct ounce_pollfd *fds, unsigned int count, int timeout_ms);

/* Moves the pieces of memory, in their order, from or to one place in a file.
 * Returns the bytes moved, which are fewer only at the end of the file. */
struct ounce_piece {
	void *memory;
	unsigned long length;
};
int ounce_transfer(int fd, int writing, const struct ounce_piece *pieces,
		   unsigned int count, unsigned long long offset);

/* A descriptor that can be read each time the user wants Linux to end. */
int ounce_power_button(void);

/* The program's virtio devices, from number 0 up. Everything a queue names is
 * in guest RAM, by its distance from the start of the kernel's image. */
struct ounce_device {
	unsigned int id;		/* VIRTIO_ID_* */
	unsigned int queues;
	unsigned int queue_entries;	/* of each queue, a power of two */
	unsigned long long features;
	unsigned long long window;	/* its size, or 0 for none */
	int interrupt;	/* a descriptor that can be read when it has news */
};
/* What is at this distance from the start of the window: OUNCE_WINDOW_FD with the place
 * in its memory, or a negative errno for nothing. */
int ounce_window(unsigned long long distance, unsigned long long *offset);
/* Its address for the kernel, or NULL. */
void *ounce_window_pointer(unsigned long long distance);
struct ounce_device_queue {
	unsigned long long descriptors, driver, device;
};
/* Returns -ENODEV when there is no such device. */
int ounce_device_describe(unsigned int index, struct ounce_device *device);
void ounce_device_config(unsigned int index, int writing, unsigned int offset,
			 void *bytes, unsigned int length);
/* Returns whether the configuration changed since the last call. */
int ounce_device_config_changed(unsigned int index);
int ounce_device_start(unsigned int index, unsigned long long features,
		       const struct ounce_device_queue *queues,
		       unsigned int count);
void ounce_device_notify(unsigned int index, unsigned int queue);
/* The device uses no memory of the guest's after this. */
void ounce_device_reset(unsigned int index);

/* The graphics card's timer says in `until` nanoseconds that a picture was shown. By how many
 * it should come later, to keep step with the real screen; less than 0 for earlier. */
long long ounce_screen_step(long long until);

/* RAM that Linux lends to the program outside, by its distance from the start of the kernel's
 * image, in whole 4 MiB. */
struct ounce_loan {
	unsigned long long start, bytes;
	unsigned long long least;	/* if there are not that many bytes */
	int back;	/* Linux gets this memory back */
};
/* How large the part of RAM is that Linux keeps free of what cannot be moved. */
unsigned long long ounce_lend_area(void);
/* A descriptor that can be read when there is a request, or -ENODEV. */
int ounce_lender(void);
/* The next request; 0 for none. Each that is not `back` gets an ounce_lend_done(), with 0
 * bytes when Linux has none. */
int ounce_lend_next(struct ounce_loan *loan);
void ounce_lend_done(unsigned long long start, unsigned long long bytes);

/* How much memory Linux has, in bytes. */
struct ounce_memory {
	unsigned long long all, available;	/* available: without taking any from a program */
	unsigned long long swap, swap_free;
};
void ounce_memory_is(const struct ounce_memory *now);

/* The code of apps that runs often, for the program to make faster code from it. Linux says
 * which files it is in, and reads them for the program. */
#define OUNCE_RAN_CODE 128
/* The addresses that the engine noted on this thread since the last call. */
unsigned int ounce_ran_code(unsigned long long *places, unsigned int most);
/* From here on `file` is this one, till Linux was asked to forget it. A library in it begins
 * at one of `starts`, the likely one first. */
void ounce_app_code_found(unsigned int file, const char *path,
			  const unsigned long long *starts, unsigned int count);
/* Code at this place of the file runs. */
void ounce_app_code_ran(unsigned int file, unsigned long long place);
enum {
	OUNCE_CODE_READ,	/* the bytes, or a negative errno */
	OUNCE_CODE_LOOK,	/* one of the below, with a process that uses it times 256 */
	OUNCE_CODE_FORGET,	/* 1, or 0 when a process has it again */
};
enum {
	OUNCE_CODE_UNUSED,	/* no process has it */
	OUNCE_CODE_BEHIND,	/* only apps that are not in use */
	OUNCE_CODE_USED,
};
struct ounce_code_request {
	int what;
	unsigned int file;
	unsigned long long at;
	void *into;
	unsigned long length;
};
/* A descriptor that can be read when there is a request. */
int ounce_app_code_reader(void);
/* The next request; 0 for none. Each gets an ounce_app_code_done(). */
int ounce_app_code_next(struct ounce_code_request *request);
void ounce_app_code_done(long long result);

#ifdef __cplusplus
}
#endif

#endif

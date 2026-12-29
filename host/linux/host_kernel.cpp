// SPDX-License-Identifier: GPL-2.0-or-later
/* The services of uml_ounce_host.h on the verification host. Linux's numbers
 * are the ones the kernel expects, so errno passes through. */
#include "runtime/kernel/run.hpp"
#include "host/port/marks.hpp"
#include "uml_ounce_host.h"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <iterator>
#include <linux/futex.h>
#include <memory>
#include <poll.h>
#include <pthread.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

namespace {

thread_local unsigned long thread_word;

struct Start final {
	void (*function)(void *);
	void *argument;
	int cpu;
};

void *run_thread(void *argument)
{
	const std::unique_ptr<Start> start{static_cast<Start *>(argument)};
	if (start->cpu >= 0 && start->cpu < static_cast<int>(std::size(ouncarium::marks)))
		ouncarium::own_mark = &ouncarium::marks[start->cpu];
	start->function(start->argument);
	return nullptr;
}

unsigned long long read_clock(clockid_t clock)
{
	timespec time;
	clock_gettime(clock, &time);
	return static_cast<unsigned long long>(time.tv_sec) * 1'000'000'000 +
		static_cast<unsigned long long>(time.tv_nsec);
}

template<typename Call>
int retried(Call &&call)
{
	for (;;) {
		const auto result = call();
		if (result >= 0)
			return static_cast<int>(result);
		if (errno != EINTR)
			return -errno;
	}
}

int power_button[2] = {-1, -1};

} // namespace

void ouncarium::press_power_button() noexcept
{
	(void)!write(power_button[1], "", 1);
}

extern "C" {

int ounce_wait(const unsigned int *word, unsigned int value,
	unsigned long long timeout_ns)
{
	timespec timeout{
		.tv_sec = static_cast<time_t>(timeout_ns / 1'000'000'000),
		.tv_nsec = static_cast<long>(timeout_ns % 1'000'000'000)};
	const auto result = syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, value,
		timeout_ns == OUNCE_FOREVER ? nullptr : &timeout, nullptr, 0);
	return result < 0 && errno == ETIMEDOUT ? -ETIMEDOUT : 0;
}

void ounce_wake(const unsigned int *word, int count)
{
	syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE, count, nullptr, nullptr, 0);
}

int ounce_thread_create(unsigned long *handle, void (*function)(void *),
	void *argument, const char *name, int cpu)
{
	auto start = std::make_unique<Start>(Start{function, argument, cpu});
	pthread_t thread;
	const int error = pthread_create(&thread, nullptr, run_thread, start.get());
	if (error != 0)
		return -error;
	(void)start.release();
	char text[16];
	std::snprintf(text, sizeof(text), cpu < 0 ? "%s" : "%s%d", name, cpu);
	(void)pthread_setname_np(thread, text);
	*handle = thread;
	return 0;
}

int ounce_thread_join(unsigned long handle)
{
	return -pthread_join(handle, nullptr);
}

unsigned long *ounce_thread_word(void)
{
	return &thread_word;
}

unsigned long long ounce_monotonic_ns(void)
{
	return read_clock(CLOCK_MONOTONIC);
}

unsigned long long ounce_counter_frequency(void) { return 0; }

unsigned long long ounce_realtime_ns(void)
{
	return read_clock(CLOCK_REALTIME);
}

int ounce_random(void *buffer, unsigned long length)
{
	return getrandom(buffer, length, 0) == static_cast<ssize_t>(length) ?
		0 : -EIO;
}

void ounce_watch_spins(const ounce_spins *, int) {}
void ounce_watch_tasks(const void *const *, unsigned long, unsigned long, unsigned long) {}

int ounce_cpu_count(void)
{
	return static_cast<int>(sysconf(_SC_NPROCESSORS_ONLN));
}

void ounce_console(const void *text, unsigned long length)
{
	(void)!write(STDERR_FILENO, text, length);
}

void ounce_exit(int status)
{
	_exit(status);
}

void ounce_abort(void)
{
	std::fprintf(stderr, "the kernel gave up\n");
	_exit(134);
}

int ounce_open(const char *path, int flags, int mode)
{
	return retried([&] { return open(path, flags | O_CLOEXEC, mode); });
}

int ounce_close(int fd)
{
	return close(fd) < 0 ? -errno : 0;
}

int ounce_read(int fd, void *buffer, unsigned long length)
{
	return retried([&] { return read(fd, buffer, length); });
}

int ounce_write(int fd, const void *buffer, unsigned long length)
{
	return retried([&] { return write(fd, buffer, length); });
}

int ounce_pread(int fd, void *buffer, unsigned long length,
	unsigned long long offset)
{
	return retried([&] {
		return pread(fd, buffer, length, static_cast<off_t>(offset));
	});
}

int ounce_pwrite(int fd, const void *buffer, unsigned long length,
	unsigned long long offset)
{
	return retried([&] {
		return pwrite(fd, buffer, length, static_cast<off_t>(offset));
	});
}

int ounce_transfer(int fd, int writing, const ounce_piece *pieces,
	unsigned int count, unsigned long long offset)
{
	iovec vectors[128];
	std::size_t wanted = 0;
	if (count > std::size(vectors))
		return -EINVAL;
	for (unsigned int index = 0; index < count; ++index) {
		vectors[index] = {pieces[index].memory, pieces[index].length};
		wanted += pieces[index].length;
	}
	const auto place = static_cast<off_t>(offset);
	const int moved = retried([&] {
		return writing != 0 ?
			pwritev(fd, vectors, static_cast<int>(count), place) :
			preadv(fd, vectors, static_cast<int>(count), place);
	});
	/* A regular file gives less only at its end. */
	return moved >= 0 && writing != 0 &&
		static_cast<std::size_t>(moved) != wanted ? -EIO : moved;
}

int ounce_power_button(void)
{
	if (power_button[0] < 0 && pipe2(power_button, O_CLOEXEC | O_NONBLOCK) < 0)
		return -errno;
	return power_button[0];
}

int ounce_sync(int fd)
{
	return retried([&] { return fdatasync(fd); });
}

int ounce_size(int fd, unsigned long long *size)
{
	struct stat status;
	if (fstat(fd, &status) != 0)
		return -errno;
	*size = static_cast<unsigned long long>(status.st_size);
	return 0;
}

int ounce_pipe(int fds[2])
{
	return pipe2(fds, O_CLOEXEC) < 0 ? -errno : 0;
}

int ounce_nonblocking(int fd, int nonblocking)
{
	const int flags = fcntl(fd, F_GETFL);
	if (flags < 0)
		return -errno;
	return fcntl(fd, F_SETFL, nonblocking != 0 ? flags | O_NONBLOCK :
			flags & ~O_NONBLOCK) < 0 ? -errno : 0;
}

int ounce_poll(struct ounce_pollfd *fds, unsigned int count, int timeout_ms)
{
	static_assert(sizeof(ounce_pollfd) == sizeof(pollfd));
	static_assert(OUNCE_POLLIN == POLLIN && OUNCE_POLLOUT == POLLOUT &&
		OUNCE_POLLERR == POLLERR && OUNCE_POLLHUP == POLLHUP);
	const int result = poll(reinterpret_cast<pollfd *>(fds), count, timeout_ms);
	return result < 0 ? -errno : result;
}

} // extern "C"

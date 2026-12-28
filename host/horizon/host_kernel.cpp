// SPDX-License-Identifier: GPL-2.0-or-later
/* The services of uml_ounce_host.h on Horizon. */
#include "kernel_console.hpp"
#include "kernel_files.hpp"
#include "host/port/marks.hpp"
#include "uml_ounce_host.h"

#include <atomic>
#include <bit>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <memory>
#include <pthread.h>

#include <switch.h>

namespace {

constexpr int timed_out = 110; /* Linux's ETIMEDOUT */

/* A thread keeps its core until it waits or one of a higher priority (a lower
 * number) wants it, so guest CPUs get a core each and what must run beside
 * them stands above them. */
constexpr u32 cpu_priority = 0x2C;
constexpr u32 helper_priority = 0x2B;

/* The engine runs on the kernel's own stacks, but a CPU's thread starts and
 * ends here, and the descriptor poller stays. */
constexpr std::size_t stack_bytes = 256 << 10;

thread_local unsigned long thread_word;

struct Start final {
	void (*function)(void *);
	void *argument;
	int cpu;
};

void *run_thread(void *argument)
{
	const std::unique_ptr<Start> start{static_cast<Start *>(argument)};
	if (start->cpu >= 0)
		ouncarium::become_guest_cpu(start->cpu);
	else
		(void)svcSetThreadPriority(CUR_THREAD_HANDLE, helper_priority);
	start->function(start->argument);
	return nullptr;
}

u64 core_mask()
{
	u64 mask = 0;
	if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
		mask = 1;
	return mask;
}

void (*kernel_ended)(const char *);

std::atomic<unsigned long> lost_wakes;

/* Only the CPU's own thread writes its entry. */
struct alignas(64) Asleep final {
	std::atomic<u64> ticks;
	std::atomic<u64> times;
	std::atomic<Handle> thread;
	std::atomic<bool> now;
};
Asleep asleep[ouncarium::most_cpus];
thread_local Asleep *own_sleep;
std::atomic<const ounce_spins *> spins;
std::atomic<int> spinning_cpus;
struct Tasks final {
	const void *const *of_cpu;
	unsigned long pid, group, name;
};
Tasks tasks;
std::atomic<bool> has_tasks;
std::atomic<u64> all_wakes;

[[noreturn]] void stop_for_good(const char *how)
{
	static int told;
	if (__atomic_exchange_n(&told, 1, __ATOMIC_ACQ_REL) == 0 &&
	    kernel_ended != nullptr)
		kernel_ended(how);
	for (;;)
		svcSleepThread(1'000'000'000);
}

} // namespace

namespace ouncarium {

unsigned long late_wakes() noexcept
{
	return lost_wakes.load(std::memory_order_relaxed);
}

void set_kernel_end(void (*ended)(const char *)) noexcept
{
	kernel_ended = ended;
}

CpuUse cpu_use(int cpu) noexcept
{
	if (cpu < 0 || cpu >= most_cpus)
		return {};
	const auto *const all = spins.load(std::memory_order_acquire);
	u64 ran = 0;
	const Handle thread = asleep[cpu].thread.load(std::memory_order_relaxed);
	if (thread != 0 && R_FAILED(svcGetInfo(&ran, InfoType_ThreadTickCount, thread, TickCountInfo_Total)))
		ran = 0;
	return {.asleep = static_cast<double>(asleep[cpu].ticks.load(std::memory_order_relaxed)) /
			static_cast<double>(armGetSystemTickFreq()),
		.ran = static_cast<double>(ran) / static_cast<double>(armGetSystemTickFreq()),
		.sleeps = asleep[cpu].times.load(std::memory_order_relaxed),
		.spins = all == nullptr || cpu >= spinning_cpus.load(std::memory_order_relaxed) ?
			0U : __atomic_load_n(&all[cpu].all, __ATOMIC_RELAXED)};
}

bool cpu_sleeps(int cpu) noexcept
{
	return cpu < 0 || cpu >= most_cpus || asleep[cpu].now.load(std::memory_order_relaxed);
}

bool cpu_runs(int cpu, Running &task) noexcept
{
	if (!has_tasks.load(std::memory_order_acquire))
		return false;
	const auto *const of = static_cast<const char *>(
		__atomic_load_n(&tasks.of_cpu[cpu], __ATOMIC_RELAXED));
	if (of == nullptr)
		return false;
	/* A task that has just ended leaves guest RAM behind, which stays readable. */
	std::memcpy(&task.thread, of + tasks.pid, sizeof(task.thread));
	std::memcpy(&task.process, of + tasks.group, sizeof(task.process));
	std::memcpy(task.name, of + tasks.name, sizeof(task.name));
	return true;
}

std::uint64_t wakes() noexcept
{
	return all_wakes.load(std::memory_order_relaxed);
}

void become_guest_cpu(int cpu) noexcept
{
	if (cpu >= 0 && cpu < most_cpus) {
		own_sleep = &asleep[cpu];
		own_mark = &marks[cpu];
		own_sleep->thread.store(threadGetCurHandle(), std::memory_order_relaxed);
	}
	u64 mask = core_mask();
	for (int skip = cpu % std::popcount(mask); skip > 0; --skip)
		mask &= mask - 1;
	const int core = std::countr_zero(mask);
	(void)svcSetThreadPriority(CUR_THREAD_HANDLE, cpu_priority);
	(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, u32{1} << core);
}

} // namespace ouncarium

extern "C" {

/* Everyone who waits looks again after a return, whatever the reason. So nobody sleeps
 * for longer than this at once, and a wake that gets lost costs a moment and not
 * the graphics card's first answer, without which Android has no picture. */
int ounce_wait(const unsigned int *word, unsigned int value,
	unsigned long long timeout_ns)
{
	constexpr unsigned long long longest = 20'000'000;
	const bool shortened = timeout_ns > longest;
	const u64 before = own_sleep == nullptr ? 0 : armGetSystemTick();
	if (own_sleep != nullptr)
		own_sleep->now.store(true, std::memory_order_relaxed);
	const Result rc = svcWaitForAddress(const_cast<unsigned int *>(word),
		ArbitrationType_WaitIfEqual, static_cast<s32>(value),
		static_cast<s64>(shortened ? longest : timeout_ns));
	if (auto *const own = own_sleep; own != nullptr) {
		own->now.store(false, std::memory_order_relaxed);
		own->ticks.store(own->ticks.load(std::memory_order_relaxed) +
			armGetSystemTick() - before, std::memory_order_relaxed);
		own->times.store(own->times.load(std::memory_order_relaxed) + 1,
			std::memory_order_relaxed);
	}
	if (R_VALUE(rc) != KERNELRESULT(TimedOut))
		return 0;
	/* The word changes before the wake, which may be on its way just now. */
	if (__atomic_load_n(word, __ATOMIC_SEQ_CST) != value)
		lost_wakes.fetch_add(1, std::memory_order_relaxed);
	return shortened ? 0 : -timed_out;
}

void ounce_watch_spins(const ounce_spins *of, int cpus)
{
	spinning_cpus.store(cpus, std::memory_order_relaxed);
	spins.store(of, std::memory_order_release);
}

void ounce_watch_tasks(const void *const *of_cpu, unsigned long pid,
	unsigned long group, unsigned long name)
{
	tasks = {of_cpu, pid, group, name};
	has_tasks.store(true, std::memory_order_release);
}

void ounce_wake(const unsigned int *word, int count)
{
	all_wakes.fetch_add(1, std::memory_order_relaxed);
	(void)svcSignalToAddress(const_cast<unsigned int *>(word),
		SignalType_Signal, 0, count);
}

int ounce_thread_create(unsigned long *handle, void (*function)(void *),
	void *argument, const char *, int cpu)
{
	auto start = std::make_unique<Start>(Start{function, argument, cpu});
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, stack_bytes);
	pthread_t thread;
	const int error =
		pthread_create(&thread, &attributes, run_thread, start.get());
	pthread_attr_destroy(&attributes);
	if (error != 0)
		return -EAGAIN;
	(void)start.release();
	*handle = (unsigned long)thread;
	return 0;
}

int ounce_thread_join(unsigned long handle)
{
	return pthread_join((pthread_t)handle, nullptr) != 0 ?
		-EINVAL : 0;
}

unsigned long *ounce_thread_word(void)
{
	return &thread_word;
}

unsigned long long ounce_monotonic_ns(void)
{
	const u64 ticks = armGetSystemTick();
	const u64 frequency = armGetSystemTickFreq();
	/* The product passes 64 bits after ten minutes. */
	return ticks / frequency * 1'000'000'000 +
		ticks % frequency * 1'000'000'000 / frequency;
}

unsigned long long ounce_counter_frequency(void)
{
	return armGetSystemTickFreq();
}

unsigned long long ounce_realtime_ns(void)
{
	timespec time{};
	clock_gettime(CLOCK_REALTIME, &time);
	return static_cast<unsigned long long>(time.tv_sec) * 1'000'000'000 +
		static_cast<unsigned long long>(time.tv_nsec);
}

int ounce_random(void *buffer, unsigned long length)
{
	randomGet(buffer, length);
	return 0;
}

int ounce_cpu_count(void)
{
	return std::popcount(core_mask());
}

void ounce_console(const void *text, unsigned long length)
{
	ouncarium::write_console(text, length);
}

void ounce_exit(int status)
{
	(void)status;
	stop_for_good("the kernel left before it was done");
}

void ounce_abort(void)
{
	stop_for_good("the kernel gave up");
}

int ounce_open(const char *path, int flags, int mode)
{
	return ouncarium::file_open(path, flags, mode);
}

int ounce_close(int fd)
{
	return ouncarium::file_close(fd);
}

int ounce_read(int fd, void *buffer, unsigned long length)
{
	return ouncarium::file_read(fd, buffer, length);
}

int ounce_write(int fd, const void *buffer, unsigned long length)
{
	return ouncarium::file_write(fd, buffer, length);
}

int ounce_pread(int fd, void *buffer, unsigned long length,
	unsigned long long offset)
{
	return ouncarium::file_pread(fd, buffer, length, offset);
}

int ounce_pwrite(int fd, const void *buffer, unsigned long length,
	unsigned long long offset)
{
	return ouncarium::file_pwrite(fd, buffer, length, offset);
}

int ounce_transfer(int fd, int writing, const struct ounce_piece *pieces,
	unsigned int count, unsigned long long offset)
{
	return ouncarium::file_transfer(fd, writing != 0, pieces, count, offset);
}

int ounce_power_button(void)
{
	return ouncarium::power_button();
}

int ounce_sync(int fd)
{
	return ouncarium::file_sync(fd);
}

int ounce_size(int fd, unsigned long long *size)
{
	return ouncarium::file_size(fd, size);
}

int ounce_pipe(int fds[2])
{
	return ouncarium::file_pipe(fds);
}

int ounce_nonblocking(int fd, int nonblocking)
{
	return ouncarium::file_nonblocking(fd, nonblocking != 0);
}

int ounce_poll(struct ounce_pollfd *fds, unsigned int count, int timeout_ms)
{
	return ouncarium::file_poll(fds, count, timeout_ms);
}

} // extern "C"

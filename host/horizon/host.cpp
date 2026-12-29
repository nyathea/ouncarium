// SPDX-License-Identifier: GPL-2.0-or-later
/* Locks, caches and thread setup on Horizon. */
#include <libkern/OSCacheControl.h>
#include <os/lock.h>

#include <pthread.h>
#include <signal.h>
#include <unistd.h>

#include <algorithm>
#include <bit>
#include <cstdio>
#include <new>
#include <utility>

#include <switch.h>

/* The thread pointer of libounce's TLS model (-mtp=soft). */
extern "C" void *__aarch64_read_tp(void);

static_assert(sizeof(Mutex) == sizeof(os_unfair_lock));

/* Clang reads the thread pointer from TPIDR_EL0; Horizon leaves that register
 * to the program and keeps libounce's thread pointer in the thread's TLS page.
 * Each thread that runs clang-compiled code copies it over first. */
extern "C" void ouncarium_thread_begin(void)
{
	void *const pointer = __aarch64_read_tp();
	asm volatile("msr tpidr_el0, %0" : : "r"(pointer));
}

namespace {

/* Before any other constructor, some of which use thread-local variables. */
[[gnu::constructor(101)]] void begin_main_thread()
{
	ouncarium_thread_begin();
}

struct Start final {
	void *(*entry)(void *);
	void *argument;
};

/* A thread of the GPU driver, of a device or of the kernel's helpers. On the core
 * of a busy guest CPU it would never have a turn, so it stands above those. It goes to
 * the last two cores, so that the first four guest CPUs are not held up at all. become_guest_cpu() takes a guest CPU's thread away again. */
void place_thread()
{
	constexpr u32 helper_priority = 0x2B;
	constexpr u32 quiet_cores = 4;
	static unsigned next;
	(void)svcSetThreadPriority(CUR_THREAD_HANDLE, helper_priority);
	u64 allowed = 0;
	if (R_FAILED(svcGetInfo(&allowed, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
		return;
	const u32 cores = static_cast<u32>(allowed) & ~((u32{1} << quiet_cores) - 1);
	if (cores == 0)
		return;
	u32 rest = cores;
	for (int skip = static_cast<int>(__atomic_fetch_add(&next, 1U, __ATOMIC_RELAXED)) %
			std::popcount(cores); skip > 0; --skip)
		rest &= rest - 1;
	(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, std::countr_zero(rest), cores);
}

void *begin_thread(void *data)
{
	ouncarium_thread_begin();
	place_thread();
	auto *start = static_cast<Start *>(data);
	const Start call = *start;
	delete start;
	return call.entry(call.argument);
}

} // namespace

extern "C" {

/* heap.c */
void ouncarium_describe_heap(char *text, size_t size);

int __real_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
	void *(*entry)(void *), void *argument);

/* For the next thread that this one makes (runtime/venus/include/port.h). */
static thread_local bool next_waits;
void venus_thread_waits(void)
{
	next_waits = true;
}

/* The link uses --wrap=pthread_create, which also covers std::thread. */
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attributes,
	void *(*entry)(void *), void *argument)
{
	/* The GPU driver compiles shaders on whichever thread draws, and libounce's
	 * usual 128 KiB are not for that. */
	constexpr std::size_t usual_stack = std::size_t{2} << 20;
	/* When there is no such piece of memory: better than no thread. */
	constexpr std::size_t least_stack = std::size_t{512} << 10;
	pthread_attr_t own;
	if (attributes != nullptr)
		own = *attributes;
	else
		(void)pthread_attr_init(&own);
	std::size_t stack = 0;
	(void)pthread_attr_getstacksize(&own, &stack);
	/* Each program with Vulkan has two threads that never draw. */
	const bool waits = std::exchange(next_waits, false);
	stack = waits ? std::size_t{128} << 10 : std::max(stack, usual_stack);
	auto *start = new (std::nothrow) Start{entry, argument};
	if (start == nullptr)
		return 12; /* ENOMEM */
	int result = 0;
	for (;; stack /= 2) {
		(void)pthread_attr_setstacksize(&own, stack);
		result = __real_pthread_create(thread, &own, begin_thread, start);
		if (result == 0 || stack / 2 < least_stack)
			break;
	}
	if (result != 0)
		delete start;
	if (result != 0 || (stack < usual_stack && !waits)) {
		static unsigned said;
		if (__atomic_fetch_add(&said, 1U, __ATOMIC_RELAXED) < 8) {
			char heap[400];
			ouncarium_describe_heap(heap, sizeof(heap));
			(void)std::fprintf(stderr, "a thread has %zu KiB for its stack (result %d); %s\n",
				result == 0 ? stack >> 10 : 0, result, heap);
		}
	}
	return result;
}

void os_unfair_lock_lock(os_unfair_lock_t lock)
{
	mutexLock(&lock->_os_unfair_lock_opaque);
}

bool os_unfair_lock_trylock(os_unfair_lock_t lock)
{
	return mutexTryLock(&lock->_os_unfair_lock_opaque);
}

void os_unfair_lock_unlock(os_unfair_lock_t lock)
{
	mutexUnlock(&lock->_os_unfair_lock_opaque);
}

void sys_icache_invalidate(void *start, size_t length)
{
	armICacheInvalidate(start, length);
}

void sys_dcache_flush(void *start, size_t length)
{
	armDCacheFlush(start, length);
}

int getpagesize(void)
{
	return 0x1000;
}

/* Horizon delivers no signals, so there is nothing to hold back. Mesa has the same
 * function. */
[[gnu::weak]] int pthread_sigmask(int, const sigset_t *, sigset_t *old)
{
	if (old != nullptr)
		sigemptyset(old);
	return 0;
}

} // extern "C"

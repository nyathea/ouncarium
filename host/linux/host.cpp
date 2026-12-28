// SPDX-License-Identifier: GPL-2.0-or-later
/* The verification host: arm64 Linux. */
#include <libkern/OSCacheControl.h>
#include <os/lock.h>

#include <atomic>
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

/* 0 free, 1 held, 2 held with waiters. */
std::atomic_ref<uint32_t> word(os_unfair_lock_t lock)
{
	return std::atomic_ref<uint32_t>{lock->_os_unfair_lock_opaque};
}

} // namespace

extern "C" {

void os_unfair_lock_lock(os_unfair_lock_t lock)
{
	auto state = word(lock);
	uint32_t expected = 0;
	if (state.compare_exchange_strong(expected, 1, std::memory_order_acquire))
		return;
	while (state.exchange(2, std::memory_order_acquire) != 0)
		syscall(SYS_futex, &lock->_os_unfair_lock_opaque,
			FUTEX_WAIT_PRIVATE, 2, nullptr, nullptr, 0);
}

bool os_unfair_lock_trylock(os_unfair_lock_t lock)
{
	uint32_t expected = 0;
	return word(lock).compare_exchange_strong(
		expected, 1, std::memory_order_acquire);
}

void os_unfair_lock_unlock(os_unfair_lock_t lock)
{
	if (word(lock).exchange(0, std::memory_order_release) == 2)
		syscall(SYS_futex, &lock->_os_unfair_lock_opaque,
			FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

void sys_icache_invalidate(void *start, size_t length)
{
	__builtin___clear_cache(static_cast<char *>(start),
		static_cast<char *>(start) + length);
}

void sys_dcache_flush(void *start, size_t length)
{
	sys_icache_invalidate(start, length);
}

} // extern "C"

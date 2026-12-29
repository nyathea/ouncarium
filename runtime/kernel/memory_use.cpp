// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/memory_use.hpp"

#include "uml_ounce_host.h"

#include <mutex>

namespace {
constinit std::mutex mutex;
constinit ouncarium::GuestMemoryUse use;
} // namespace

ouncarium::GuestMemoryUse ouncarium::guest_memory_use() noexcept
{
	const std::lock_guard lock{mutex};
	return use;
}

extern "C" void ounce_memory_is(const struct ounce_memory *now)
{
	const std::lock_guard lock{mutex};
	use = {.all = now->all, .available = now->available, .swap = now->swap,
		.swap_free = now->swap_free};
}

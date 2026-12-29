// SPDX-License-Identifier: GPL-2.0-or-later
/* How much memory the guest has left, as its Linux told last (the kernel's side is
 * arch/um/os-Ounce/memory.c). */
#pragma once

#include <cstdint>

namespace ouncarium {

struct GuestMemoryUse final {
	/* In bytes; all are 0 while Linux starts. */
	std::uint64_t all{}, available{}, swap{}, swap_free{};
};
/* On any thread. */
[[nodiscard]] GuestMemoryUse guest_memory_use() noexcept;

} // namespace ouncarium

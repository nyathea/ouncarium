// SPDX-License-Identifier: GPL-2.0-or-later
/* Memory that the guest's Vulkan programs share with others: with their own CPU code, with
 * each other and with the screen.
 *
 * Linux names such memory by file descriptors. Horizon has none for it, and needs none: all
 * of it is in this one process. A Block is that memory, and the numbers that virglrenderer
 * takes for descriptors are references to a Block. */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace ouncarium::venus {

struct Block final {
	/* How the program's own CPU sees it; null when it does not. */
	std::byte *pointer{};
	std::size_t size{};
	/* The driver's VkDeviceMemory, or 0 for ordinary memory. Every VkDevice may use it:
	 * the driver has one address space for all of them. */
	std::uint64_t memory{};
	std::uint32_t memory_type{};
	/* When nobody uses it any more. */
	std::function<void(Block &)> release;
	std::atomic<unsigned> users{1};
};

void hold(Block &block) noexcept;
void drop(Block &block) noexcept;

/* A new descriptor, which holds the block. */
[[nodiscard]] int describe(Block &block);
/* The block of a descriptor, held for the caller; null for a wrong one. */
[[nodiscard]] Block *described(int descriptor) noexcept;

/* The descriptors' functions for the receiver are in runtime/venus/include/port.h. */

/* Ordinary memory at an address that the guest can have too; null without any left. */
[[nodiscard]] Block *make_shared_memory(std::size_t size);

/* The memory that a guest can get by its number in the window (runtime/kernel/window.hpp). */
struct Figures final {
	std::size_t blocks{};
	std::size_t bytes{};
	std::size_t descriptors{};
};
[[nodiscard]] Figures figures() noexcept;

} // namespace ouncarium::venus

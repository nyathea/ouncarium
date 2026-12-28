// SPDX-License-Identifier: GPL-2.0-or-later
/* The program's own memory, as far as the guest may get to see parts of it: what its Vulkan
 * programs share with the GPU (runtime/kernel/window.hpp). */
#pragma once

#include <cstddef>

namespace ouncarium {

struct WindowMemory final {
	std::byte *base{};
	std::size_t size{};
	/* Names it for the engine: fstat() gives its size. */
	int descriptor{-1};
	/* Only memory from allocate_window_memory() is in it. Otherwise all of the heap is. */
	bool separate{};
};
/* The same each time. Without a base when the host has none. */
[[nodiscard]] const WindowMemory &window_memory();

} // namespace ouncarium

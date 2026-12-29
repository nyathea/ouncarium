// SPDX-License-Identifier: GPL-2.0-or-later
/* What stands between the receiver of the guest's Vulkan calls (virglrenderer's Venus) and
 * the driver.
 *
 * The receiver was written for Linux: it lends a program's memory to others as a dma-buf,
 * and takes theirs. OunceVK has nothing of the kind, and the test host's software driver not
 * what is needed either. The door says that the driver has it, and does it itself: all users
 * are in this process, on one GPU with one address space, so that the same VkDeviceMemory
 * serves all of them. Everything else goes straight to the driver. */
#pragma once

#include "runtime/venus/memory.hpp"

#include <array>

namespace ouncarium::venus {

/* The driver's vkGetInstanceProcAddr. Before the first context. */
void set_driver(void *get_instance_proc_addr) noexcept;

/* Memory that somebody else got from the driver (Zink), for the guest's Vulkan programs.
 * `release` runs when they are done with it. */
[[nodiscard]] Block *lend(std::uint64_t memory, std::uint32_t type, std::size_t size,
	std::function<void()> release);

/* Memory for a picture of a film, for the guest's Vulkan programs, where the CPU can write it.
 * The driver says how it wants the areas to lie: brightness, then pairs of both colours, or blue
 * and then red. No block when it cannot, or when no program has a device. */
struct Film final {
	struct Area final {
		std::size_t start{}, stride{};
	};
	Block *block{};
	std::array<Area, 3> areas{};
};
[[nodiscard]] Film lend_film(bool pairs, unsigned width, unsigned height);

struct DoorFigures final {
	unsigned devices{};
	unsigned devices_ever{};
	/* Programs whose windows Android draws with the one device for that. */
	unsigned windows{};
	std::uint64_t memory{};
	std::uint64_t shared_images{};
	std::uint64_t refused{};
};
[[nodiscard]] DoorFigures door_figures() noexcept;

} // namespace ouncarium::venus

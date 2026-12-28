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

namespace ouncarium::venus {

/* The driver's vkGetInstanceProcAddr. Before the first context. */
void set_driver(void *get_instance_proc_addr) noexcept;

/* Memory that somebody else got from the driver (Zink), for the guest's Vulkan programs.
 * `release` runs when they are done with it. */
[[nodiscard]] Block *lend(std::uint64_t memory, std::uint32_t type, std::size_t size,
	std::function<void()> release);

struct DoorFigures final {
	unsigned devices{};
	unsigned devices_ever{};
	std::uint64_t memory{};
	std::uint64_t shared_images{};
	std::uint64_t refused{};
};
[[nodiscard]] DoorFigures door_figures() noexcept;

} // namespace ouncarium::venus

// SPDX-License-Identifier: GPL-2.0-or-later
/* Carries out the guest's Vulkan calls: virglrenderer's Venus, on the driver that the
 * renderer has. */
#pragma once

#include "runtime/graphics/renderer.hpp"
#include "runtime/venus/memory.hpp"

namespace ouncarium::venus {

/* The memory of a resource that the renderer made, for these programs too: a new block, or
 * null when it cannot be. */
using Lend = std::function<Block *(std::uint32_t resource)>;

/* `get_instance_proc_addr` is the driver's. There is one at a time. */
[[nodiscard]] std::unique_ptr<graphics::VulkanPrograms> make_receiver(
	void *get_instance_proc_addr, Lend lend);

} // namespace ouncarium::venus

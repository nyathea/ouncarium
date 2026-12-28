// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>

namespace ouncarium {

/* Names the block that holds the guest's physical memory, once its descriptor
 * is registered (register_anonymous_shared_backing). */
[[nodiscard]] bool set_guest_ram(void *base, std::size_t size) noexcept;

/* The other block that the guest sees parts of (host/port/window_memory.hpp). Once. */
[[nodiscard]] bool set_window_memory(int descriptor, void *base, std::size_t size) noexcept;

} // namespace ouncarium

// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>

namespace ouncarium {

/* The executable memory this host has for the JIT, or 0. It is one region of
 * fixed size, and every executor's arenas come out of it. */
[[nodiscard]] std::size_t jit_memory_bytes() noexcept;

} // namespace ouncarium

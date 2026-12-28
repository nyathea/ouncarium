// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>

namespace ouncarium {

/* A descriptor that stands for memory the program has already: fstat() gives
 * its size, and mmap() its one address. Closing it leaves the memory alone.
 * Negative on failure. */
[[nodiscard]] int name_memory(void *data, std::size_t size) noexcept;

} // namespace ouncarium

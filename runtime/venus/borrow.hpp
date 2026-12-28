// SPDX-License-Identifier: GPL-2.0-or-later
/* The driver's side of runtime/kernel/lending.hpp. On the console the driver gets its memory
 * with malloc(), and tools/build-mesa.sh gives it other names for that: those of
 * borrow_horizon.cpp. */
#pragma once

#include <cstddef>

namespace ouncarium::venus {

/* From this size on memory is borrowed. Below it the driver puts several in one block, which
 * others use too. */
[[nodiscard]] std::size_t smallest_borrowed(bool visible) noexcept;
/* Whether memory that programs see too can be. Asks Linux for some the first time. */
[[nodiscard]] bool can_borrow_visible() noexcept;
/* While there is one, large blocks that the driver takes on this thread are borrowed ones, as
 * long as lending::take() has any. */
class Borrowing final {
public:
	Borrowing() noexcept;
	~Borrowing();
	Borrowing(const Borrowing &) = delete;
	Borrowing &operator=(const Borrowing &) = delete;
};

/* For the pictures and buffers of Android's own drawing. Call it before the driver is asked for
 * something of `bytes`, or of unknown size with 0, and as lending::prepare() without a lock. When
 * the heap has little left, or no block that large, Linux lends one. From then on the driver's
 * large blocks are borrowed ones, until the heap has room again. */
void find_room(std::size_t bytes) noexcept;

} // namespace ouncarium::venus

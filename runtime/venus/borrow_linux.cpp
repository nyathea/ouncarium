// SPDX-License-Identifier: GPL-2.0-or-later
/* The test host: its driver takes the memory that it is given (door.cpp). */
#include "runtime/venus/borrow.hpp"

namespace ouncarium::venus {

std::size_t smallest_borrowed(bool) noexcept
{
	return std::size_t{1} << 20;
}
bool can_borrow_visible() noexcept
{
	return true;
}
Borrowing::Borrowing() noexcept = default;
Borrowing::~Borrowing() = default;
void find_room(std::size_t) noexcept {}

} // namespace ouncarium::venus

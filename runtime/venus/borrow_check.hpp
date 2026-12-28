// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <functional>
#include <span>
#include <string>

namespace ouncarium::venus {

/* Whether the GPU can use memory of this kind that is not its driver's: fills it, and looks at
 * it. For lending the guest's free RAM to its programs' pictures. Whole pages; what is in them
 * is lost. */
bool check_borrowing(void *get_instance_proc_addr, std::span<std::byte> memory,
	const std::function<void(const std::string &)> &say);

} // namespace ouncarium::venus

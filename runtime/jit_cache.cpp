// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/jit_cache.hpp"

#include "cpu/arm64/jit/jit_cache_geometry.hpp"
#include "host/port/jit_memory.hpp"

#include <algorithm>

namespace ouncarium {

bool fit_jit_cache(unsigned executors, std::size_t most) noexcept
{
	namespace arm64 = uml::cpu::arm64;
	constexpr std::size_t step = std::size_t{1} << 20;
	if (executors == 0)
		return false;
	const std::size_t room = jit_memory_bytes() / executors;
	most = std::min(most, arm64::maximum_jit_cache_budget_per_executor);
	for (std::size_t each = most & ~(step - 1); each != 0; each -= step) {
		const auto geometry = arm64::derive_jit_cache_geometry(
			each * executors, executors, each);
		if (!geometry.valid())
			return false;
		if (geometry.executable_bytes() <= room)
			return arm64::set_jit_cache_budget(
				each * executors, executors, each);
	}
	return false;
}

} // namespace ouncarium

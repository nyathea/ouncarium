// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>

/* The places in programs that the JIT translates, as the guest CPUs' threads come across
 * them. What it translates has run often, so that is the code of an app that is worth
 * making ahead of time (runtime/kernel/app_code.hpp). Linux takes the places after each
 * run of the guest's code, and knows which files they are in. */
namespace ouncarium {

struct RanCode final {
	static constexpr unsigned most = 128;
	unsigned count{};
	std::uint64_t places[most]{};
};
inline constinit std::atomic<bool> noting_code{false};
inline constinit RanCode ran_code[8]{};
inline constinit std::atomic<unsigned> ran_code_taken{};
inline constinit thread_local RanCode *own_ran_code = nullptr;

inline void note_translated(std::uint64_t place) noexcept
{
	if (!noting_code.load(std::memory_order_relaxed))
		return;
	if (own_ran_code == nullptr) {
		const auto next = ran_code_taken.load(std::memory_order_relaxed) < 8 ?
			ran_code_taken.fetch_add(1, std::memory_order_relaxed) : 8;
		if (next >= 8)
			return;
		own_ran_code = &ran_code[next];
	}
	if (own_ran_code->count < RanCode::most)
		own_ran_code->places[own_ran_code->count++] = place;
}

} // namespace ouncarium

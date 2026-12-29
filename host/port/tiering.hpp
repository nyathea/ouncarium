// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ouncarium {

/* When the JIT engine translates (host/port/tiered_engine.cpp). A piece of code
 * is interpreted until the runs that begin at it have cost as much as this many
 * instructions. 0 translates everything at once and never interprets, as
 * upstream does. Set it before the first
 * guest entry. */
void set_compile_after(std::size_t instructions) noexcept;

/* What the JIT engine has run so far, on all CPUs together. */
struct EngineUse final {
	std::uint64_t interpreted; /* instructions */
	std::uint64_t translated;  /* instructions */
	/* In code made ahead of time: what it paid for, a little more than it ran. */
	std::uint64_t ahead;
	/* In guest code, with the time that translating takes. */
	double seconds;
};

[[nodiscard]] EngineUse engine_use() noexcept;

/* How often a guest CPU could not go on for want of memory. It waits, and tries again. Whoever
 * has memory that the program can do without gives it back when this grows. */
inline std::atomic<std::uint32_t> memory_shortages{0};

} // namespace ouncarium

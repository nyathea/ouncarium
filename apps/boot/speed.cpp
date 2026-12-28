// SPDX-License-Identifier: GPL-2.0-or-later
#include "speed.hpp"

#include <algorithm>
#include <numeric>
#include <utility>

#include <switch.h>

namespace {

double nanoseconds(u64 ticks)
{
	return static_cast<double>(ticks) * 1e9 /
		static_cast<double>(armGetSystemTickFreq());
}

} // namespace

Speed::Speed() : lines_(std::size_t{32} << 20 >> 6)
{
	/* Sattolo's shuffle makes a single cycle. */
	for (std::uint32_t index = 0; index < lines_.size(); ++index)
		lines_[index].next = index;
	std::uint64_t random = 0x9e37'79b9'7f4a'7c15;
	for (std::size_t index = lines_.size() - 1; index > 0; --index) {
		random ^= random << 13;
		random ^= random >> 7;
		random ^= random << 17;
		std::swap(lines_[index].next, lines_[random % index].next);
	}
}

double Speed::megahertz()
{
	/* Each add waits for the one before, so it takes one cycle. The best of
	 * some short runs is one that nothing interrupted. */
	constexpr std::uint64_t rounds = 4096, adds = 64;
	u64 best = ~u64{0};
	for (int run = 0; run < 5; ++run) {
		std::uint64_t left = rounds, sum = 0;
		const u64 start = armGetSystemTick();
		asm volatile("1:\n"
			     ".rept 64\n"
			     "add %1, %1, #1\n"
			     ".endr\n"
			     "subs %0, %0, #1\n"
			     "b.ne 1b\n"
			     : "+r"(left), "+r"(sum)
			     :
			     : "cc");
		best = std::min(best, armGetSystemTick() - start);
	}
	return static_cast<double>(rounds * adds) * 1e3 / nanoseconds(best);
}

double Speed::read_nanoseconds(const void *memory, std::size_t bytes)
{
	const auto *const words = static_cast<const std::uint64_t *>(memory);
	const std::size_t lines = bytes / 64;
	constexpr int reads = 16384;
	std::uint64_t random = 0x9e37'79b9'7f4a'7c15, nothing = 0;
	const u64 start = armGetSystemTick();
	for (int index = 0; index < reads; ++index) {
		random ^= random << 13;
		random ^= random >> 7;
		random ^= random << 17;
		/* The next address waits for this read, whatever it finds. */
		const std::uint64_t found = __atomic_load_n(
			&words[(random + nothing) % lines * 8], __ATOMIC_RELAXED);
		asm volatile("eor %0, %1, %1" : "=r"(nothing) : "r"(found));
	}
	return nanoseconds(armGetSystemTick() - start) / reads;
}

Speed::Measured Speed::measure()
{
	const double clock = megahertz();
	constexpr int reads = 16384;
	const u64 start = armGetSystemTick();
	for (int index = 0; index < reads; ++index)
		at_ = lines_[at_].next;
	const u64 took = armGetSystemTick() - start;
	asm volatile("" : : "r"(at_));
	return {clock, nanoseconds(took) / reads};
}

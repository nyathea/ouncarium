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

Speed::Overhead Speed::overhead()
{
	struct Entry final {
		std::uint64_t key, value, more[2];
	};
	alignas(64) Entry table[64]{};
	alignas(64) std::uint64_t words[8];
	/* Each word holds its own address: a chain that never leaves it. */
	for (auto &word : words)
		word = reinterpret_cast<std::uint64_t>(&word);
	const auto page = reinterpret_cast<std::uint64_t>(words) >> 12;
	table[page % 64].key = page;
	alignas(64) Entry branches[64]{};
	std::uint64_t scratch[2]{};
	constexpr std::uint64_t rounds = 2048;
	constexpr double each = rounds * 8;
	const double clock = megahertz();
	const auto cycles = [&](auto &&run) {
		u64 best = ~u64{0};
		for (int time = 0; time < 5; ++time) {
			const u64 start = armGetSystemTick();
			run();
			best = std::min(best, armGetSystemTick() - start);
		}
		return nanoseconds(best) * clock / 1e3 / each;
	};
	Overhead found{};
	found.read = cycles([&] {
		std::uint64_t left = rounds, at = words[0];
		asm volatile("1:\n"
			     ".rept 8\n"
			     "ldr %1, [%1]\n"
			     ".endr\n"
			     "subs %0, %0, #1\n"
			     "b.ne 1b\n"
			     : "+r"(left), "+r"(at)
			     :
			     : "cc", "memory");
	});
	found.checked_read = cycles([&] {
		std::uint64_t left = rounds, at = words[0];
		asm volatile("1:\n"
			     ".rept 8\n"
			     "add x9, %1, #7\n"
			     "ubfx x10, x9, #12, #6\n"
			     "add x10, %2, x10, lsl #5\n"
			     "ldp x9, x10, [x10]\n"
			     "eor x9, x9, %1, lsr #12\n"
			     "cbnz x9, 2f\n"
			     "ldr %1, [x10, %1]\n"
			     ".endr\n"
			     "2: subs %0, %0, #1\n"
			     "b.ne 1b\n"
			     : "+r"(left), "+r"(at)
			     : "r"(table)
			     : "x9", "x10", "cc", "memory");
	});
	found.read_alone = cycles([&] {
		std::uint64_t left = rounds;
		asm volatile("1:\n"
			     ".rept 8\n"
			     "ldr x11, [%1, #8]\n"
			     ".endr\n"
			     "subs %0, %0, #1\n"
			     "b.ne 1b\n"
			     : "+r"(left)
			     : "r"(words)
			     : "x11", "cc", "memory");
	});
	found.checked_read_alone = cycles([&] {
		std::uint64_t left = rounds;
		asm volatile("1:\n"
			     ".rept 8\n"
			     "add x12, %1, #8\n"
			     "add x9, x12, #7\n"
			     "ubfx x10, x9, #12, #6\n"
			     "add x10, %2, x10, lsl #5\n"
			     "ldp x9, x10, [x10]\n"
			     "eor x9, x9, x12, lsr #12\n"
			     "cbnz x9, 2f\n"
			     "ldr x11, [x10, x12]\n"
			     ".endr\n"
			     "2: subs %0, %0, #1\n"
			     "b.ne 1b\n"
			     : "+r"(left)
			     : "r"(words), "r"(table)
			     : "x9", "x10", "x11", "x12", "cc", "memory");
	});
	found.call = cycles([&] {
		std::uint64_t left = rounds;
		asm volatile("b 2f\n"
			     "1: ret\n"
			     "2:\n"
			     ".rept 8\n"
			     "bl 1b\n"
			     ".endr\n"
			     "subs %0, %0, #1\n"
			     "b.ne 2b\n"
			     : "+r"(left)
			     :
			     : "x30", "cc", "memory");
	});
	found.table_call = cycles([&] {
		std::uint64_t left = rounds;
		asm volatile("b 2f\n"
			     "3: stp x30, x30, [x9]\n"
			     "1: ubfx x10, x30, #2, #6\n"
			     "add x9, %1, x10, lsl #5\n"
			     "ldp x10, x11, [x9]\n"
			     "eor x10, x10, x30\n"
			     "cbnz x10, 3b\n"
			     "ldp x12, x10, [x9, #16]\n"
			     "stp x12, x10, [%2]\n"
			     "br x11\n"
			     "2:\n"
			     ".rept 8\n"
			     "bl 1b\n"
			     ".endr\n"
			     "subs %0, %0, #1\n"
			     "b.ne 2b\n"
			     : "+r"(left)
			     : "r"(branches), "r"(scratch)
			     : "x9", "x10", "x11", "x12", "x30", "cc", "memory");
	});
	return found;
}

void GpuLoad::sample()
{
	/* NVGPU_GPU_IOCTL_PMU_GET_GPU_LOAD: one number, in thousandths. */
	constexpr std::uint32_t get_load = 0x8004'4715;
	if (failure_ != 0)
		return;
	if (!open_) {
		failure_ = nvOpen(&file_, "/dev/nvhost-ctrl-gpu");
		if (failure_ != 0)
			return;
		open_ = true;
	}
	std::uint32_t load = 0;
	failure_ = nvIoctl(file_, get_load, &load);
	if (failure_ != 0) {
		close();
		return;
	}
	for (Samples &samples : samples_) {
		samples.sum += load;
		samples.most = std::max(samples.most, load);
		++samples.count;
	}
}

void GpuLoad::close()
{
	if (std::exchange(open_, false))
		(void)nvClose(file_);
}

std::optional<GpuLoad::Taken> GpuLoad::take(Reader reader)
{
	const Samples samples = std::exchange(samples_[static_cast<unsigned>(reader)], {});
	if (samples.count == 0)
		return std::nullopt;
	return Taken{static_cast<double>(samples.sum) / samples.count / 10, samples.most / 10.0};
}

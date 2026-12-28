// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

/* How fast the console is at the moment. Its clocks depend on the game, on the
 * dock and on what else the system decides, and a log says little without them. */
class Speed final {
public:
	Speed();

	struct Measured final {
		double megahertz;          /* of the core this runs on */
		double memory_nanoseconds; /* for one read from RAM */
	};
	/* Takes about five milliseconds. */
	[[nodiscard]] Measured measure();
	/* Only the first part, which takes one or two milliseconds. */
	[[nodiscard]] static double megahertz();
	/* For one read from anywhere in this memory, which stays as it is. Small pages
	 * make it slower. Takes a few milliseconds. */
	[[nodiscard]] static double read_nanoseconds(const void *memory, std::size_t bytes);

private:
	struct alignas(64) Line final {
		std::uint32_t next;
	};
	/* One way round through all lines, in no order that a CPU foresees. */
	std::vector<Line> lines_;
	std::uint32_t at_{};
};

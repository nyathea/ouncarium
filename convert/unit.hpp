// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <span>
#include <vector>

/* The code of one library made ahead of time, on the console itself.
 *
 * This is tools/aot/rewrite.py of Kernarium's tree in C++, for the functions that an app
 * uses. The plan of the registers, of the frame and of the checks is explained there, and
 * what comes out is the same, but for the table by which an address finds its code: here
 * only the pages with converted code have one. */
namespace ouncarium::convert {

/* Addresses in the library, as its file has them. */
struct Range final {
	std::uint32_t start;
	std::uint32_t end;
};

struct Input final {
	/* Of the pages with its code. */
	Range text;
	/* In order, none overlaps another. */
	std::span<const Range> functions;
	/* Their instructions, one function after the other. */
	std::span<const std::uint32_t> words;
};

/* A part of the table, and in it the place for the SHA-256 of the page. */
inline constexpr std::uint32_t part_hash = 64 * 20, part_size = part_hash + 32;

struct Unit final {
	std::vector<std::uint32_t> words;
	/* In bytes from the unit's start. The table is a word for each page of the text: where
	 * its part begins, counted from the table, or 0 for one without converted code. */
	std::uint32_t table_at{};
	/* The instructions that are left to the engine. */
	std::uint32_t steps{};
};

/* Throws std::exception where the library asks for more than the format has. `sizes` gets how
 * many words each instruction became, without its second code. */
[[nodiscard]] Unit make_unit(const Input &input, std::vector<std::uint32_t> *sizes = nullptr);

/* The code by which the program enters a blob. */
[[nodiscard]] std::vector<std::uint32_t> make_entrance();

} // namespace ouncarium::convert

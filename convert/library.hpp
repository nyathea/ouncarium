// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "convert/unit.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

/* A library in one of an app's files, and the file with the code made from it.
 *
 * Android has an app's libraries as they are in its package, so one may begin in the middle
 * of a file. Its functions are known from the table that it has for unwinding the stack.
 * What the file says is not trusted: at worst no code is made, or code that never runs,
 * because the engine compares each page before it uses what was made from it. */
namespace ouncarium::convert {

/* Reads from the app's file; false when not all of it is there. */
using Reader = std::function<bool(std::uint64_t at, std::span<std::byte> into)>;

class Library final {
public:
	/* The library that begins at `start` of the file and has code at `place` of it. */
	[[nodiscard]] static std::optional<Library> open(const Reader &read, std::uint64_t start,
		std::uint64_t place);

	/* Of the pages with code. */
	[[nodiscard]] const Range &text() const { return text_; }
	/* Its own name, or none. */
	[[nodiscard]] const std::string &name() const { return name_; }
	/* Is another for another library, but for one with the same beginning and size. */
	[[nodiscard]] const std::string &key() const { return key_; }
	[[nodiscard]] const std::array<std::uint8_t, 32> &first_page() const { return first_page_; }

	/* The address of what is at a place of the file, if that is code. */
	[[nodiscard]] std::optional<std::uint32_t> address_of(std::uint64_t place) const;
	/* The function that an address is in: up to the next one, or its page where there is
	 * none for long. */
	[[nodiscard]] Range function_of(std::uint32_t address) const;
	/* Reads code, by address. */
	[[nodiscard]] bool read(const Reader &read, std::uint32_t address,
		std::span<std::byte> into) const
	{
		return read(text_at_ + (address - text_.start), into);
	}
	[[nodiscard]] std::size_t bytes() const { return functions_.capacity() * 4; }

private:
	void find_functions(const Reader &read, std::uint64_t at, std::uint64_t bytes,
		std::uint64_t address);
	void find_name(const Reader &read, std::uint64_t start, std::span<const std::byte> headers);

	Range text_{};
	/* Where the code ends in its last page. */
	std::uint32_t end_{};
	std::uint64_t text_at_{};
	std::string name_, key_;
	std::array<std::uint8_t, 32> first_page_{};
	std::vector<std::uint32_t> functions_;
};

/* Takes the file with the code piece by piece; false when it could not. */
using Writer = std::function<bool(std::span<const std::byte>)>;

struct Made final {
	std::size_t instructions{}, bytes{}, pages{};
	std::uint32_t steps{};
};

/* Makes the code of some functions (in order, none twice). Throws std::exception; none is
 * made then. */
[[nodiscard]] Made make_file(const Library &library, std::span<const Range> functions,
	const Reader &read, const Writer &write);

/* What making a file takes at most for each instruction, with the file itself. */
inline constexpr std::size_t bytes_per_instruction = 120;

struct Functions final {
	/* None when the file is not whole or of another kind. */
	std::optional<std::vector<Range>> functions;
	/* An earlier version of this program made it: better code can be made now. */
	bool is_old{};
};
/* The functions in such a file. */
[[nodiscard]] Functions functions_in(std::span<const std::byte> file);

} // namespace ouncarium::convert

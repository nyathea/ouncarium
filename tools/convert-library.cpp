// SPDX-License-Identifier: GPL-2.0-or-later
/* convert-library INPUT OUTPUT [SIZES]: the code of one of Android's libraries, for
 * tools/convert-android.py, which writes the input and puts the outputs together. With
 * --entrance alone it writes the code by which the program enters the file.
 *
 * INPUT is five numbers of 32 bits (where the pages with code begin and end, how many functions,
 * instructions and pages there are), the functions, their instructions, the SHA-256 of each page
 * and the pages. OUTPUT is five numbers (words, where the table is, steps, pages, 0), the short
 * hash of each page and the words. SIZES gets how many words each instruction became. */
#include "convert/unit.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using namespace ouncarium::convert;

template <typename T>
std::vector<T> take(std::istream &from, std::size_t count)
{
	std::vector<T> values(count);
	if (!from.read(reinterpret_cast<char *>(values.data()),
		    static_cast<std::streamsize>(count * sizeof(T))))
		throw std::runtime_error{"the input is too short"};
	return values;
}

template <typename T>
void put(std::ostream &to, std::span<const T> values)
{
	to.write(reinterpret_cast<const char *>(values.data()),
		static_cast<std::streamsize>(values.size_bytes()));
}

/* CRC-32C, as digest_of() in convert/library.cpp has it from the CPU. */
std::uint32_t sum_of(std::uint32_t sum, std::span<const std::uint8_t> bytes)
{
	static const auto table = [] {
		std::array<std::uint32_t, 256> values{};
		for (std::uint32_t at = 0; at < 256; ++at) {
			values[at] = at;
			for (int bit = 0; bit < 8; ++bit)
				values[at] = values[at] >> 1 ^
					((values[at] & 1) != 0 ? 0x82f63b78U : 0U);
		}
		return values;
	}();
	for (const auto byte : bytes)
		sum = table[(sum ^ byte) & 255] ^ sum >> 8;
	return sum;
}

void convert(const char *input, const char *output, const char *sizes_file)
{
	std::ifstream in{input, std::ios::binary};
	const auto head = take<std::uint32_t>(in, 5);
	const auto functions = take<Range>(in, head[2]);
	const auto words = take<std::uint32_t>(in, head[3]);
	const auto hashes = take<std::array<std::uint8_t, 32>>(in, head[4]);
	const auto pages = take<std::array<std::uint8_t, 4096>>(in, head[4]);
	std::vector<std::uint32_t> sizes;
	auto unit = make_unit({{head[0], head[1]}, functions, words},
		sizes_file != nullptr ? &sizes : nullptr);
	std::vector<std::uint64_t> digests;
	const auto table = unit.table_at / 4;
	for (std::size_t at = 0; at < pages.size(); ++at) {
		const auto digest = std::uint64_t{sum_of(0x9e3779b9U, pages[at])} << 32 |
			sum_of(0, pages[at]);
		digests.push_back(digest != 0 ? digest : 1);
		if (const auto part = unit.words[table + at]; part != 0)
			std::memcpy(&unit.words[table + (part + part_hash) / 4], hashes[at].data(),
				hashes[at].size());
		else
			digests.back() = 0;
	}
	std::ofstream out{output, std::ios::binary};
	const std::array<std::uint32_t, 5> front{static_cast<std::uint32_t>(unit.words.size()),
		unit.table_at, unit.steps, head[4], 0};
	put(out, std::span<const std::uint32_t>{front});
	put(out, std::span<const std::uint64_t>{digests});
	put(out, std::span<const std::uint32_t>{unit.words});
	if (!out.flush())
		throw std::runtime_error{"the output cannot be written"};
	if (sizes_file != nullptr) {
		std::ofstream file{sizes_file, std::ios::binary};
		put(file, std::span<const std::uint32_t>{sizes});
	}
}

} // namespace

int main(int count, char **arguments)
{
	if (count == 2 && std::string_view{arguments[1]} == "--entrance") {
		const auto words = make_entrance();
		put(std::cout, std::span<const std::uint32_t>{words});
		return std::cout.flush() ? 0 : 1;
	}
	if (count != 3 && count != 4) {
		std::fputs("convert-library --entrance\nconvert-library INPUT OUTPUT [SIZES]\n", stderr);
		return 2;
	}
	try {
		convert(arguments[1], arguments[2], count == 4 ? arguments[3] : nullptr);
	} catch (const std::exception &wrong) {
		std::fprintf(stderr, "convert-library: %s: %s\n", arguments[1], wrong.what());
		return 1;
	}
	return 0;
}

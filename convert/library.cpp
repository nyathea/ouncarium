// SPDX-License-Identifier: GPL-2.0-or-later
#include "convert/library.hpp"

#include <CommonCrypto/CommonDigest.h>
#include <algorithm>
#include <arm_acle.h>
#include <bit>
#include <cstring>
#include <map>
#include <stdexcept>
#include <type_traits>

namespace ouncarium::convert {
namespace {

constexpr std::uint32_t page = 4096;
/* A longer one is likely to be code that no table names. */
constexpr std::uint32_t longest_function = 128U << 10;
constexpr std::uint32_t most_functions = 1U << 20;

/* The parts of an ELF file that matter here, as they lie in it. */
struct Head final {
	std::uint8_t ident[16];
	std::uint16_t type, machine;
	std::uint32_t version;
	std::uint64_t entry, segments, sections;
	std::uint32_t flags;
	std::uint16_t size, segment_size, segment_count, section_size, section_count, names;
};
struct Segment final {
	std::uint32_t type, flags;
	std::uint64_t offset, address, physical, file_bytes, memory_bytes, alignment;
};
struct Dynamic final {
	std::uint64_t tag, value;
};
static_assert(sizeof(Head) == 64 && sizeof(Segment) == 56 && sizeof(Dynamic) == 16);
constexpr std::uint32_t segment_load = 1, segment_dynamic = 2, segment_unwind = 0x6474e550;

template <typename T>
[[nodiscard]] T take(std::span<const std::byte> from, std::size_t at)
{
	static_assert(std::is_trivially_copyable_v<T>);
	T value{};
	if (at <= from.size() && sizeof(T) <= from.size() - at)
		std::memcpy(&value, from.data() + at, sizeof(T));
	return value;
}

template <typename T>
[[nodiscard]] std::span<std::byte> bytes_of(T &value)
{
	return std::as_writable_bytes(std::span{&value, 1});
}

/* The layout of aot_runtime.cpp. */
constexpr std::size_t head_size = 256, record_size = 256, enter_at = head_size + record_size;
constexpr char magic[8] = {'O', 'U', 'N', 'A', 'O', 'T', '3', '0'};
constexpr std::uint32_t blob_version = 5;
struct Slot final {
	std::uint64_t digest;
	std::uint32_t library, page;
};
/* Our own part of the head, where Android's code has the hash of its release. */
constexpr std::size_t own_at = 0x90;
struct Own final {
	char magic[4];
	/* Another one when the code changes for the same functions. */
	std::uint32_t version;
	std::uint32_t functions_at, functions;
	/* Of the whole file, with 0 here. */
	std::uint32_t sum;
};
constexpr char own_magic[4] = {'A', 'P', 'P', 'S'};
/* 3: the host's own store-exclusive. */
constexpr std::uint32_t own_version = 3;

[[nodiscard]] std::uint64_t digest_of(std::span<const std::byte, page> of)
{
	std::uint32_t low = 0, high = 0x9e3779b9U;
	for (std::size_t at = 0; at < page; at += 8) {
		std::uint64_t word;
		std::memcpy(&word, of.data() + at, sizeof(word));
		low = __crc32cd(low, word);
		high = __crc32cd(high, word);
	}
	const auto digest = std::uint64_t{high} << 32 | low;
	return digest != 0 ? digest : 1;
}

/* All that is summed is whole pieces of 8 bytes. */
[[nodiscard]] std::uint32_t sum_of(std::uint32_t sum, std::span<const std::byte> of)
{
	for (std::size_t at = 0; at + 8 <= of.size(); at += 8) {
		std::uint64_t word;
		std::memcpy(&word, of.data() + at, sizeof(word));
		sum = __crc32cd(sum, word);
	}
	return sum;
}

[[nodiscard]] constexpr std::size_t up(std::size_t value, std::size_t to)
{
	return (value + to - 1) / to * to;
}

} // namespace

std::optional<Library> Library::open(const Reader &read, std::uint64_t start,
	std::uint64_t place)
{
	std::vector<std::byte> first(page);
	if (!read(start, first))
		return {};
	const auto head = take<Head>(first, 0);
	constexpr std::uint8_t ident[]{0x7f, 'E', 'L', 'F', 2, 1, 1};
	constexpr std::uint16_t arm64 = 183;
	if (!std::equal(std::begin(ident), std::end(ident), head.ident) || head.machine != arm64 ||
	    head.segment_size != sizeof(Segment) || head.segment_count == 0 ||
	    head.segment_count > 64)
		return {};
	std::vector<std::byte> table(head.segment_count * sizeof(Segment));
	if (!read(start + head.segments, table))
		return {};
	const auto inside = place - start;
	Library library;
	std::uint64_t code_bytes = 0;
	for (std::size_t at = 0; at < table.size(); at += sizeof(Segment)) {
		const auto segment = take<Segment>(table, at);
		if (segment.type != segment_load || (segment.flags & 1) == 0 ||
		    inside < segment.offset || inside - segment.offset >= segment.file_bytes)
			continue;
		constexpr std::uint64_t most = 0xffff'0000;
		if (segment.address > most || segment.file_bytes > most - segment.address ||
		    segment.address % page != segment.offset % page)
			return {};
		const auto before = static_cast<std::uint32_t>(segment.address % page);
		library.text_.start = static_cast<std::uint32_t>(segment.address) - before;
		library.end_ = static_cast<std::uint32_t>(segment.address + segment.file_bytes) & ~3U;
		library.text_.end = static_cast<std::uint32_t>(up(library.end_, page));
		library.text_at_ = start + segment.offset - before;
		code_bytes = segment.file_bytes;
	}
	if (code_bytes == 0)
		return {};
	for (std::size_t at = 0; at < table.size(); at += sizeof(Segment)) {
		const auto segment = take<Segment>(table, at);
		if (segment.type == segment_unwind)
			library.find_functions(read, start + segment.offset, segment.file_bytes,
				segment.address);
	}
	library.find_name(read, start, table);
	CC_SHA256(first.data(), page, library.first_page_.data());
	constexpr char digits[] = "0123456789abcdef";
	for (std::size_t at = 0; at < 8; ++at) {
		library.key_ += digits[library.first_page_[at] >> 4];
		library.key_ += digits[library.first_page_[at] & 15];
	}
	library.key_ += '-' + std::to_string(code_bytes);
	return library;
}

/* The search table of .eh_frame_hdr: where each function starts, in order. */
void Library::find_functions(const Reader &read, std::uint64_t at, std::uint64_t bytes,
	std::uint64_t address)
{
	struct {
		std::uint8_t version, frames, count_kind, table_kind;
		std::int32_t place;
		std::uint32_t count;
	} head{};
	constexpr std::uint8_t number = 0x03, distance = 0x3b;
	if (bytes < sizeof(head) || !read(at, bytes_of(head)) || head.version != 1 ||
	    (head.frames & 0x0f) != 0x0b || head.count_kind != number ||
	    head.table_kind != distance || head.count > most_functions ||
	    head.count > (bytes - sizeof(head)) / 8)
		return;
	functions_.reserve(head.count);
	std::vector<std::int32_t> piece(std::min<std::size_t>(2 * head.count, 8192));
	for (std::uint32_t done = 0; done < head.count;) {
		const auto count = std::min<std::uint32_t>(head.count - done,
			static_cast<std::uint32_t>(piece.size() / 2));
		if (!read(at + sizeof(head) + std::uint64_t{done} * 8,
			    std::as_writable_bytes(std::span{piece}.first(2 * count)))) {
			functions_.clear();
			return;
		}
		for (std::uint32_t one = 0; one < count; ++one) {
			const auto start = static_cast<std::int64_t>(address) + piece[2 * one];
			if (start >= text_.start && start < end_ && start % 4 == 0 &&
			    (functions_.empty() || start > functions_.back()))
				functions_.push_back(static_cast<std::uint32_t>(start));
		}
		done += count;
	}
}

void Library::find_name(const Reader &read, std::uint64_t start,
	std::span<const std::byte> segments)
{
	/* By address, for what the dynamic section names. */
	const auto place_of = [&](std::uint64_t address) -> std::optional<std::uint64_t> {
		for (std::size_t at = 0; at < segments.size(); at += sizeof(Segment)) {
			const auto segment = take<Segment>(segments, at);
			if (segment.type == segment_load && address >= segment.address &&
			    address - segment.address < segment.file_bytes)
				return start + segment.offset + (address - segment.address);
		}
		return {};
	};
	for (std::size_t at = 0; at < segments.size(); at += sizeof(Segment)) {
		const auto segment = take<Segment>(segments, at);
		if (segment.type != segment_dynamic)
			continue;
		std::array<Dynamic, 64> entries{};
		const auto count = std::min<std::size_t>(entries.size(),
			segment.file_bytes / sizeof(Dynamic));
		if (!read(start + segment.offset,
			    std::as_writable_bytes(std::span{entries}.first(count))))
			return;
		std::optional<std::uint64_t> strings, name;
		for (const auto &entry : entries) {
			constexpr std::uint64_t string_table = 5, own_name = 14;
			if (entry.tag == string_table)
				strings = entry.value;
			else if (entry.tag == own_name)
				name = entry.value;
		}
		if (!strings || !name)
			return;
		const auto place = place_of(*strings + *name);
		std::array<char, 64> text{};
		if (!place || !read(*place, std::as_writable_bytes(std::span{text})))
			return;
		for (const char letter : text) {
			if (letter == 0)
				break;
			name_ += letter > ' ' && letter < 127 ? letter : '?';
		}
	}
}

std::optional<std::uint32_t> Library::address_of(std::uint64_t place) const
{
	if (place < text_at_ || place - text_at_ >= end_ - text_.start || place % 4 != 0)
		return {};
	return text_.start + static_cast<std::uint32_t>(place - text_at_);
}

Range Library::function_of(std::uint32_t address) const
{
	const auto next = std::upper_bound(functions_.begin(), functions_.end(), address);
	Range range{next == functions_.begin() ? text_.start : *std::prev(next),
		next == functions_.end() ? end_ : *next};
	if (range.end - range.start > longest_function) {
		const auto first = address / page * page;
		range = {std::max(range.start, first), std::min(range.end, first + page)};
	}
	return range;
}

Made make_file(const Library &library, std::span<const Range> functions, const Reader &read,
	const Writer &write)
{
	const auto text = library.text();
	struct Page final {
		std::uint32_t number;
		std::uint64_t digest;
		std::array<std::uint8_t, 32> hash;
	};
	std::vector<Page> pages;
	std::vector<std::uint32_t> words;
	std::size_t instructions = 0;
	for (const auto &function : functions)
		instructions += (function.end - function.start) / 4;
	words.reserve(instructions);
	alignas(8) std::array<std::byte, page> bytes;
	for (const auto &function : functions)
		for (auto at = function.start; at < function.end;) {
			const auto number = (at - text.start) / page;
			if (pages.empty() || pages.back().number != number) {
				if (!library.read(read, text.start + number * page, bytes))
					throw std::runtime_error{"the app's file cannot be read"};
				auto &one = pages.emplace_back(Page{number, digest_of(bytes), {}});
				CC_SHA256(bytes.data(), page, one.hash.data());
			}
			const auto end = std::min(function.end, text.start + (number + 1) * page);
			const auto count = (end - at) / 4;
			words.resize(words.size() + count);
			std::memcpy(&words[words.size() - count], bytes.data() + (at - text.start) % page,
				4 * count);
			at = end;
		}
	auto unit = make_unit({text, functions, words});
	words = {};
	const auto table = unit.table_at / 4;
	for (const auto &one : pages)
		std::memcpy(&unit.words[table + (unit.words[table + one.number] + part_hash) / 4],
			one.hash.data(), one.hash.size());

	const auto entrance = make_entrance();
	const auto unit_at = up(enter_at + 4 * entrance.size(), page);
	const auto hash_at = up(unit_at + 4 * unit.words.size(), page);
	std::size_t slots = 16;
	while (3 * slots < 5 * pages.size())
		slots *= 2;
	const auto functions_at = hash_at + sizeof(Slot) * slots;
	const auto size = up(functions_at + functions.size_bytes(), page);
	if (size > INT32_MAX)
		throw std::runtime_error{"the code is too long"};

	std::vector<std::byte> front(unit_at), back(size - hash_at);
	const auto put = [](std::vector<std::byte> &into, std::size_t at, const auto &value) {
		std::memcpy(into.data() + at, &value, sizeof(value));
	};
	const auto number = [&](std::size_t at, std::size_t value) {
		put(front, at, static_cast<std::uint32_t>(value));
	};
	put(front, 0, magic);
	number(8, blob_version);
	number(12, head_size);
	number(16, 1);
	number(20, head_size);
	number(24, enter_at);
	number(28, hash_at);
	number(32, slots);
	put(front, 0x30, std::array{'a', 'p', 'p'});
	Own own{.magic = {}, .version = own_version,
		.functions_at = static_cast<std::uint32_t>(functions_at),
		.functions = static_cast<std::uint32_t>(functions.size()), .sum = 0};
	std::memcpy(own.magic, own_magic, sizeof(own.magic));
	put(front, own_at, own);
	const auto record = head_size;
	std::memcpy(front.data() + record, library.name().data(),
		std::min<std::size_t>(library.name().size(), 95));
	put(front, record + 96, library.first_page());
	put(front, record + 152, std::uint64_t{text.start});
	put(front, record + 160, std::uint64_t{text.end});
	number(record + 168, unit_at + unit.table_at);
	number(record + 172, (text.end - text.start) / 4);
	number(record + 176, 1); /* The table has parts for some pages only. */
	number(record + 180, (text.end - text.start) / page);
	put(front, record + 184, std::uint64_t{text.end});
	number(record + 192, instructions);
	number(record + 196, unit.steps);
	number(record + 200, unit_at);
	number(record + 204, unit_at + unit.table_at);
	std::memcpy(front.data() + enter_at, entrance.data(), 4 * entrance.size());

	/* A page that is there twice does not say where it is. */
	std::map<std::uint64_t, unsigned> times;
	for (const auto &one : pages)
		++times[one.digest];
	for (const auto &one : pages) {
		if (times[one.digest] != 1)
			continue;
		auto slot = one.digest & (slots - 1);
		while (take<std::uint64_t>(back, sizeof(Slot) * slot) != 0)
			slot = (slot + 1) & (slots - 1);
		put(back, sizeof(Slot) * slot, Slot{one.digest, 0, one.number});
	}
	std::memcpy(back.data() + (functions_at - hash_at), functions.data(),
		functions.size_bytes());

	unit.words.resize((hash_at - unit_at) / 4);
	const auto middle = std::as_bytes(std::span{unit.words});
	own.sum = sum_of(sum_of(sum_of(0, front), middle), back);
	put(front, own_at, own);
	if (!write(front) || !write(middle) || !write(back))
		throw std::runtime_error{"the file cannot be written"};
	return {instructions, size, pages.size(), unit.steps};
}

Functions functions_in(std::span<const std::byte> file)
{
	const auto own = take<Own>(file, own_at);
	if (file.size() < enter_at || file.size() % page != 0 ||
	    std::memcmp(file.data(), magic, sizeof(magic)) != 0 ||
	    std::memcmp(own.magic, own_magic, sizeof(own_magic)) != 0 ||
	    own.version == 0 || own.version > own_version || own.functions_at > file.size() ||
	    own.functions > (file.size() - own.functions_at) / sizeof(Range))
		return {};
	std::array<std::byte, own_at + 24> front;
	std::memcpy(front.data(), file.data(), front.size());
	auto summed = own;
	summed.sum = 0;
	std::memcpy(front.data() + own_at, &summed, sizeof(summed));
	if (sum_of(sum_of(0, front), file.subspan(front.size())) != own.sum)
		return {};
	std::vector<Range> functions(own.functions);
	if (!functions.empty())
		std::memcpy(functions.data(), file.data() + own.functions_at,
			functions.size() * sizeof(Range));
	return {std::move(functions), own.version != own_version};
}

} // namespace ouncarium::convert

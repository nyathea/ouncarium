// SPDX-License-Identifier: GPL-2.0-or-later
#include "convert/decode.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <iterator>

namespace ouncarium::convert {
namespace {

/* Bits of a word that have to be so. */
struct Form final {
	std::uint32_t mask;
	std::uint32_t value;
};

/* An encoding: the words of these bits, but not those that also have one of `not_these`. */
struct Row final {
	std::uint32_t mask;
	std::uint32_t value;
	Kind kind;
	/* What the architecture leaves out of it, in reserved_forms. */
	std::uint8_t first_form;
	std::uint8_t forms;
	std::uint8_t conditions;
	Form not_these[3];
};

#include "a64_table.inc"

/* The rows by bits 28 to 21, each list in the order of the table. */
constexpr unsigned bucket_shift = 21, buckets = 256;

struct Index final {
	std::array<std::uint16_t, buckets + 1> first{};
	std::array<std::uint16_t, 24000> row{};
};

constexpr Index make_index()
{
	Index index;
	std::size_t count = 0;
	for (std::uint32_t bucket = 0; bucket < buckets; ++bucket) {
		index.first[bucket] = static_cast<std::uint16_t>(count);
		for (std::size_t row = 0; row < std::size(rows); ++row) {
			const auto mask = rows[row].mask >> bucket_shift & (buckets - 1);
			const auto value = rows[row].value >> bucket_shift & (buckets - 1);
			if ((bucket & mask) == value)
				index.row.at(count++) = static_cast<std::uint16_t>(row);
		}
	}
	index.first[buckets] = static_cast<std::uint16_t>(count);
	return index;
}

constinit const Index index = make_index();

/* Rules on the fields that the table does not have. */
bool is_reserved(Kind kind, std::uint32_t word) noexcept
{
	const bool wide = word >> 31 != 0;
	const auto field = [word](unsigned from, unsigned width) {
		return word >> from & ((1U << width) - 1);
	};
	const auto rn = field(5, 5), rt = field(0, 5), rt2 = field(10, 5);
	const bool vector = field(26, 1) != 0;
	switch (kind) {
	case Kind::bitfield:
		return field(29, 2) == 3 || field(22, 1) != word >> 31 ||
			(!wide && ((field(16, 6) | field(10, 6)) & 32) != 0);
	case Kind::extract:
		return field(22, 1) != word >> 31 || (!wide && field(15, 1) != 0);
	case Kind::movewide:
		return field(29, 2) == 1 || (!wide && field(22, 1) != 0);
	case Kind::addsub_shift:
		return field(22, 2) == 3 || (!wide && field(15, 1) != 0);
	case Kind::log_shift:
		return !wide && field(15, 1) != 0;
	case Kind::addsub_ext:
		return field(22, 2) != 0 || field(10, 3) > 4;
	case Kind::floatcmp:
		return field(3, 1) != 0 && field(16, 5) != 0;
	case Kind::log_imm: {
		const auto n = field(22, 1), ones = field(10, 6);
		if (!wide && n != 0)
			return true;
		const int length = std::bit_width((n << 6) | (~ones & 63U)) - 1;
		if (length < 1)
			return true;
		const auto levels = (1U << length) - 1;
		return (ones & levels) == levels;
	}
	case Kind::structures:
	case Kind::structures_post:
	case Kind::structure:
	case Kind::structure_post:
		return structure_bytes(kind, word) == 0;
	case Kind::pair:
	case Kind::pair_pre:
	case Kind::pair_post:
		if (word >> 30 == 3 || (field(22, 1) != 0 && rt == rt2))
			return true;
		return kind != Kind::pair && !vector && rn != 31 && (rn == rt || rn == rt2);
	case Kind::access_pre:
	case Kind::access_post:
	case Kind::access_register:
		if (!vector && word >> 30 == 3 && field(22, 2) == 2)
			return false;
		if (kind == Kind::access_register)
			return (field(13, 3) & 2) == 0;
		return !vector && rn != 31 && rn == rt;
	case Kind::memory_copy: {
		const auto form = copy_of(word);
		if (form == Copy::other)
			return false;
		const auto rs = field(16, 5);
		return word >> 30 != 0 || copy_stage(word) == 3 || rt == 31 || rn == 31 ||
			rt == rn || rs == rt || rs == rn || (form != Copy::set && rs == 31);
	}
	default:
		return false;
	}
}

} // namespace

Copy copy_of(std::uint32_t word) noexcept
{
	if ((word & 0x3fe00c00U) == 0x19c00400U)
		return Copy::set;
	if ((word & 0x3fe00c00U) == 0x1dc00400U)
		return Copy::other;
	if ((word & 0x3f200c00U) == 0x19000400U)
		return Copy::up;
	if ((word & 0x3f200c00U) == 0x1d000400U)
		return Copy::both_ways;
	return Copy::other;
}

unsigned copy_stage(std::uint32_t word) noexcept
{
	return word >> (copy_of(word) == Copy::set ? 14 : 22) & 3;
}

unsigned structure_bytes(Kind kind, std::uint32_t word) noexcept
{
	const bool full = (word >> 30 & 1) != 0;
	const auto size = word >> 10 & 3;
	if (kind == Kind::structures || kind == Kind::structures_post) {
		static constexpr std::array<std::uint8_t, 16> registers{
			4, 0, 4, 0, 3, 0, 3, 1, 2, 0, 2};
		const auto opcode = word >> 12 & 15;
		if ((opcode == 0 || opcode == 4 || opcode == 8) && size == 3 && !full)
			return 0;
		return registers[opcode] * (full ? 16U : 8U);
	}
	const auto opcode = word >> 13 & 7;
	auto scale = opcode >> 1;
	const auto elements = ((opcode & 1) << 1 | (word >> 21 & 1)) + 1;
	const bool s = (word >> 12 & 1) != 0;
	if (scale == 3) {
		if ((word >> 22 & 1) == 0 || s)
			return 0;
		scale = size;
	} else if (scale == 1 && (size & 1) != 0) {
		return 0;
	} else if (scale == 2) {
		if ((size & 2) != 0 || ((size & 1) != 0 && s))
			return 0;
		if ((size & 1) != 0)
			scale = 3;
	}
	return elements << scale;
}

Kind decode(std::uint32_t word) noexcept
{
	if ((word & 0xfffff01fU) == 0xd503201fU)
		return Kind::hint;
	if ((word & 0xfffff0ffU) == 0xd503305fU)
		return Kind::clear_exclusive;
	const auto bucket = word >> bucket_shift & (buckets - 1);
	for (auto at = index.first[bucket]; at != index.first[bucket + 1]; ++at) {
		const auto &row = rows[index.row[at]];
		if ((word & row.mask) != row.value)
			continue;
		bool other = false;
		for (unsigned i = 0; i < row.conditions; ++i)
			other |= (word & row.not_these[i].mask) == row.not_these[i].value;
		if (other)
			continue;
		if (row.kind == Kind::step)
			return Kind::step;
		for (unsigned i = 0; i < row.forms; ++i) {
			const auto &form = reserved_forms[row.first_form + i];
			if ((word & form.mask) == form.value)
				return Kind::reserved;
		}
		return is_reserved(row.kind, word) ? Kind::reserved : row.kind;
	}
	return Kind::step;
}

} // namespace ouncarium::convert

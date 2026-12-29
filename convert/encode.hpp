// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <stdexcept>

/* The arm64 instructions that converted code has beside the guest's own. As
 * tools/aot/asm.py in Kernarium's tree. */
namespace ouncarium::convert::a64 {

[[nodiscard]] constexpr std::uint32_t fit(std::uint64_t value, unsigned bits)
{
	if (value >> bits != 0)
		throw std::range_error{"a number does not fit its field"};
	return static_cast<std::uint32_t>(value);
}

[[nodiscard]] constexpr std::uint32_t fit_signed(std::int64_t value, unsigned bits)
{
	const auto limit = std::int64_t{1} << (bits - 1);
	if (value < -limit || value >= limit)
		throw std::range_error{"a distance does not fit its field"};
	return static_cast<std::uint32_t>(value) & ((1U << bits) - 1);
}

[[nodiscard]] constexpr std::uint32_t add_number(unsigned rd, unsigned rn,
	std::uint64_t number, bool subtract = false, bool shifted = false)
{
	return 0x91000000U | (subtract ? 1U << 30 : 0U) | (shifted ? 1U << 22 : 0U) |
		(fit(number, 12) << 10) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t move_number(unsigned rd, std::uint32_t number,
	unsigned half = 0)
{
	return 0xd2800000U | (half << 21) | (fit(number, 16) << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t move_number_w(unsigned rd, std::uint32_t number)
{
	return 0x52800000U | (fit(number, 16) << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t move_keep(unsigned rd, std::uint32_t number,
	unsigned half)
{
	return 0xf2800000U | (half << 21) | (fit(number, 16) << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t bits_move(unsigned rd, unsigned rn, unsigned r,
	unsigned s)
{
	return 0xd3400000U | (r << 16) | (s << 10) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t take_bits(unsigned rd, unsigned rn, unsigned from,
	unsigned width)
{
	return bits_move(rd, rn, from, from + width - 1);
}

[[nodiscard]] constexpr std::uint32_t shift_right(unsigned rd, unsigned rn, unsigned by)
{
	return bits_move(rd, rn, by, 63);
}

[[nodiscard]] constexpr std::uint32_t rotate_right(unsigned rd, unsigned rn, unsigned by)
{
	return 0x93c00000U | (rn << 16) | (by << 10) | (rn << 5) | rd;
}

/* `shift` is 0 for left and 1 for right. */
[[nodiscard]] constexpr std::uint32_t add(unsigned rd, unsigned rn, unsigned rm,
	unsigned by = 0, unsigned shift = 0)
{
	return 0x8b000000U | (shift << 22) | (rm << 16) | (by << 10) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t subtract(unsigned rd, unsigned rn, unsigned rm)
{
	return 0xcb000000U | (rm << 16) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t add_extended(unsigned rd, unsigned rn, unsigned rm,
	unsigned option, unsigned by)
{
	return 0x8b200000U | (rm << 16) | (option << 13) | (by << 10) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t exclusive_or(unsigned rd, unsigned rn, unsigned rm,
	unsigned right = 0)
{
	return 0xca000000U | (right != 0 ? 1U << 22 : 0U) | (rm << 16) | (right << 10) |
		(rn << 5) | rd;
}

/* The lowest `ones` bits. */
[[nodiscard]] constexpr std::uint32_t and_low(unsigned rd, unsigned rn, unsigned ones)
{
	return 0x92400000U | ((ones - 1) << 10) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t move(unsigned rd, unsigned rm)
{
	return 0xaa000000U | (rm << 16) | (31U << 5) | rd;
}

/* rd = `ones` low bits set. */
[[nodiscard]] constexpr std::uint32_t move_ones(unsigned rd, unsigned ones)
{
	return 0xb2400000U | ((ones - 1) << 10) | (31U << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t either(unsigned rd, unsigned rn, unsigned rm,
	unsigned left = 0)
{
	return 0xaa000000U | (rm << 16) | (left << 10) | (rn << 5) | rd;
}

[[nodiscard]] constexpr std::uint32_t compare(unsigned rn, unsigned rm)
{
	return 0xeb00001fU | (rm << 16) | (rn << 5);
}
/* CCMP with a number: the flags are `flags` when the condition is not met. */
[[nodiscard]] constexpr std::uint32_t compare_if(unsigned condition, unsigned rn,
	unsigned number, unsigned flags)
{
	return 0xfa400800U | (number << 16) | (condition << 12) | (rn << 5) | flags;
}
/* rd = the condition is met ? rn : rm */
[[nodiscard]] constexpr std::uint32_t select(unsigned rd, unsigned condition, unsigned rn,
	unsigned rm)
{
	return 0x9a800000U | (rm << 16) | (condition << 12) | (rn << 5) | rd;
}

/* Loads and stores of 1 << size bytes. */
[[nodiscard]] constexpr std::uint32_t access(unsigned rt, unsigned rn, std::uint64_t at,
	unsigned size, bool load)
{
	if ((at & ((std::uint64_t{1} << size) - 1)) != 0)
		throw std::range_error{"an offset is not a multiple of the size"};
	return (size << 30) | 0x39000000U | (load ? 1U << 22 : 0U) |
		(fit(at >> size, 12) << 10) | (rn << 5) | rt;
}

[[nodiscard]] constexpr std::uint32_t load_x(unsigned rt, unsigned rn, std::uint64_t at)
{
	return access(rt, rn, at, 3, true);
}
[[nodiscard]] constexpr std::uint32_t store_x(unsigned rt, unsigned rn, std::uint64_t at)
{
	return access(rt, rn, at, 3, false);
}
[[nodiscard]] constexpr std::uint32_t load_w(unsigned rt, unsigned rn, std::uint64_t at)
{
	return access(rt, rn, at, 2, true);
}
[[nodiscard]] constexpr std::uint32_t store_w(unsigned rt, unsigned rn, std::uint64_t at)
{
	return access(rt, rn, at, 2, false);
}
[[nodiscard]] constexpr std::uint32_t load_b(unsigned rt, unsigned rn, std::uint64_t at)
{
	return access(rt, rn, at, 0, true);
}
[[nodiscard]] constexpr std::uint32_t store_b(unsigned rt, unsigned rn, std::uint64_t at)
{
	return access(rt, rn, at, 0, false);
}

/* LDUR and STUR of 1 << size bytes. */
[[nodiscard]] constexpr std::uint32_t access_near(unsigned rt, unsigned rn, int at,
	unsigned size, bool load)
{
	return (size << 30) | 0x38000000U | (load ? 1U << 22 : 0U) |
		(fit_signed(at, 9) << 12) | (rn << 5) | rt;
}

/* LDUR of a word. */
[[nodiscard]] constexpr std::uint32_t load_w_near(unsigned rt, unsigned rn, int at)
{
	return 0xb8400000U | (fit_signed(at, 9) << 12) | (rn << 5) | rt;
}

/* LDRB Wt, [Xn, Xm] */
[[nodiscard]] constexpr std::uint32_t load_b_at(unsigned rt, unsigned rn, unsigned rm)
{
	return 0x38606800U | (rm << 16) | (rn << 5) | rt;
}

/* LDRSW */
[[nodiscard]] constexpr std::uint32_t load_signed_w(unsigned rt, unsigned rn, unsigned at)
{
	return 0xb9800000U | ((at >> 2) << 10) | (rn << 5) | rt;
}

/* LDRSW Xt, [Xn, Xm, LSL #2] */
[[nodiscard]] constexpr std::uint32_t load_signed_w_at(unsigned rt, unsigned rn, unsigned rm)
{
	return 0xb8a07800U | (rm << 16) | (rn << 5) | rt;
}

[[nodiscard]] constexpr std::uint32_t pair_x(unsigned rt, unsigned rt2, unsigned rn, int at,
	bool load)
{
	return 0xa9000000U | (load ? 1U << 22 : 0U) | (fit_signed(at >> 3, 7) << 15) |
		(rt2 << 10) | (rn << 5) | rt;
}
[[nodiscard]] constexpr std::uint32_t load_pair(unsigned rt, unsigned rt2, unsigned rn, int at)
{
	return pair_x(rt, rt2, rn, at, true);
}
[[nodiscard]] constexpr std::uint32_t store_pair(unsigned rt, unsigned rt2, unsigned rn, int at)
{
	return pair_x(rt, rt2, rn, at, false);
}

[[nodiscard]] constexpr std::uint32_t pair_q(unsigned rt, unsigned rt2, unsigned rn, int at,
	bool load)
{
	return 0xad000000U | (load ? 1U << 22 : 0U) | (fit_signed(at >> 4, 7) << 15) |
		(rt2 << 10) | (rn << 5) | rt;
}

[[nodiscard]] constexpr std::uint32_t pair_d(unsigned rt, unsigned rt2, unsigned rn, int at,
	bool load)
{
	return 0x6d000000U | (load ? 1U << 22 : 0U) | (fit_signed(at >> 3, 7) << 15) |
		(rt2 << 10) | (rn << 5) | rt;
}

inline constexpr std::uint32_t nzcv = 0xd53b4200U, fpcr = 0xd53b4400U, fpsr = 0xd53b4420U;

[[nodiscard]] constexpr std::uint32_t read_system(unsigned rt, std::uint32_t which)
{
	return which | rt;
}
[[nodiscard]] constexpr std::uint32_t write_system(std::uint32_t which, unsigned rt)
{
	return (which ^ 0x00200000U) | rt;
}

inline constexpr std::uint32_t give_back = 0xd65f03c0U; /* RET */
inline constexpr std::uint32_t nothing = 0xd503201fU;

[[nodiscard]] constexpr std::uint32_t call_register(unsigned rn)
{
	return 0xd63f0000U | (rn << 5);
}
[[nodiscard]] constexpr std::uint32_t jump_register(unsigned rn)
{
	return 0xd61f0000U | (rn << 5);
}
[[nodiscard]] constexpr std::uint32_t return_to(unsigned rn)
{
	return 0xd65f0000U | (rn << 5);
}

/* The distances of these are in words. */
[[nodiscard]] constexpr std::uint32_t branch(std::int64_t words, bool link = false)
{
	return (link ? 0x94000000U : 0x14000000U) | fit_signed(words, 26);
}
[[nodiscard]] constexpr std::uint32_t branch_if(unsigned condition, std::int64_t words)
{
	return 0x54000000U | (fit_signed(words, 19) << 5) | condition;
}
[[nodiscard]] constexpr std::uint32_t branch_zero(unsigned rt, std::int64_t words, bool wide,
	bool not_zero)
{
	return 0x34000000U | (wide ? 1U << 31 : 0U) | (not_zero ? 1U << 24 : 0U) |
		(fit_signed(words, 19) << 5) | rt;
}
[[nodiscard]] constexpr std::uint32_t branch_bit(unsigned rt, unsigned bit,
	std::int64_t words, bool set)
{
	return ((bit >> 5) << 31) | 0x36000000U | (set ? 1U << 24 : 0U) |
		((bit & 31) << 19) | (fit_signed(words, 14) << 5) | rt;
}

/* ADR, by bytes, and ADRP, by pages. */
[[nodiscard]] constexpr std::uint32_t near_address(unsigned rd, std::int64_t bytes)
{
	const auto field = static_cast<std::uint32_t>(bytes) & 0x1fffffU;
	return ((field & 3) << 29) | 0x10000000U | ((field >> 2) << 5) | rd;
}
[[nodiscard]] constexpr std::uint32_t page_address(unsigned rd, std::int64_t pages)
{
	return near_address(rd, pages) | (1U << 31);
}

} // namespace ouncarium::convert::a64

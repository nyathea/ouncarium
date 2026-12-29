// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace ouncarium::convert {

/* How the converter treats an instruction. The names of those that it copies are the
 * architecture's for their class. */
enum class Kind : std::uint8_t {
	/* The engine runs it. */
	step,
	access,
	access_post,
	access_pre,
	access_register,
	access_unscaled,
	address,
	address_page,
	addsub_carry,
	addsub_ext,
	addsub_imm,
	addsub_shift,
	atomic,
	barrier,
	bitfield,
	branch,
	call,
	call_register,
	compare_branch,
	condcmp_imm,
	condcmp_reg,
	condition_branch,
	condsel,
	dot,
	dp_1src,
	dp_2src,
	dp_3src,
	exclusive,
	extract,
	float2fix,
	float2int,
	floatcmp,
	insert,
	jump_register,
	literal,
	log_imm,
	log_shift,
	/* CPY, CPYF and SET, by which memcpy() and memset() do their work. */
	memory_copy,
	movewide,
	ordered,
	pair,
	pair_post,
	pair_pre,
	ret,
	structure,
	structure_post,
	structures,
	structures_post,
	system_call,
	system_register,
	test_branch,
	vector,
	/* These are not in the table. */
	hint,
	clear_exclusive,
	/* A reserved encoding, or registers that no such instruction may name: the guest
	 * gets a signal. The host must not run it, it would end the program. */
	reserved,
};

[[nodiscard]] Kind decode(std::uint32_t word) noexcept;

/* The forms of memory_copy: the first copies upwards only, the last one also writes tags. */
enum class Copy : std::uint8_t { up, both_ways, set, other };
[[nodiscard]] Copy copy_of(std::uint32_t word) noexcept;
/* Each comes as three instructions in a row: 0 to 2. */
[[nodiscard]] unsigned copy_stage(std::uint32_t word) noexcept;

/* The bytes that a load or store of vector structures moves, 0 for a reserved one. */
[[nodiscard]] unsigned structure_bytes(Kind kind, std::uint32_t word) noexcept;

} // namespace ouncarium::convert

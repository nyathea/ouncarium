// SPDX-License-Identifier: GPL-2.0-or-later
#include "convert/unit.hpp"

#include "convert/assembler.hpp"
#include "convert/encode.hpp"
#include "convert/plan.hpp"
#include "cpu/arm64/layout/assembly_offsets.h"

#include <algorithm>
#include <array>
#include <bit>
#include <initializer_list>
#include <map>
#include <set>
#include <span>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace ouncarium::convert {
namespace {

using namespace a64;

constexpr std::uint32_t frame_size = 0x130;
constexpr std::uint32_t slot_cpu = 0xa0, slot_bias = 0xa8, slot_pages = 0xb0,
	slot_budget = 0xb8, slot_table = 0xc0, slot_link = 0xc8, slot_branches = 0xd0;
/* What the program gives an entry (CrossTable in aot_runtime.hpp). */
constexpr std::uint32_t call_refill = 0, call_lookup = 8, call_copy = 16, call_cross = 24,
	call_branches = 32;
constexpr std::uint32_t cross_bias = 16, cross_pages = 24;
constexpr unsigned branch_bits = 10;
/* What the calls into the program save: x0 to x17, x30, NZCV and q0 to q31. */
constexpr std::uint32_t saved_size = 0x2a0;
/* And below that, for an access that crosses a page, x19 to x25 and x29. */
constexpr std::uint32_t crossing_size = 64;
/* What a branch to a register pays: about as much as runs up to the next one. */
constexpr std::uint32_t indirect_charge = 24;

/* Farther fields are too often in the page after their object's. */
constexpr std::int64_t near_field = 256;

enum : std::uint32_t { why_budget, why_branch, why_step, why_call };
constexpr std::uint32_t absolute = 0x100;

/* A table entry's group: a byte for each of 16 instructions, then where they count from. */
constexpr std::uint32_t group_words = 16, group_size = 20;
constexpr std::uint32_t group_reach = 254;
constexpr std::uint32_t groups_per_page = page_size / (4 * group_words);
/* What the layout before the last one may be wrong by. */
constexpr std::uint32_t group_slack = 8;
/* A function uses the way out of an earlier one when it is at most so far back. */
constexpr std::size_t shared_exit_reach = 192 * 1024;

constexpr std::array<std::uint8_t, 9> homeless{5, 6, 7, 14, 15, 18, 26, 27, 28};

constexpr std::uint32_t cpu_x(unsigned guest)
{
	return UML_GADGET_CPU_X0 + 8 * guest;
}

/* host_stack = the host address of the byte at SP when its page may be written, else
 * no_stack. Changes T0. */
void find_stack(Assembler &code)
{
	const auto done = code.new_label();
	code.word(take_bits(host_stack, host_sp, 12, 14));
	code.word(add(host_stack, host_tlb, host_stack, 5));
	code.word(load_pair(t0, host_stack, host_stack, 16));
	code.word(exclusive_or(t0, t0, host_sp, 12));
	code.word(add(host_stack, host_stack, host_sp));
	code.branch_zero(t0, done);
	code.word(move_number(host_stack, no_stack));
	code.here(done);
}

/* The general registers of the guest that have a home, one or two at a time. */
template <typename One, typename Two>
void each_register(std::initializer_list<unsigned> skipped, One one, Two two)
{
	const auto skip = [&](unsigned guest) {
		return slot_of(guest) != 0 ||
			std::find(skipped.begin(), skipped.end(), guest) != skipped.end();
	};
	for (unsigned guest = 0; guest <= 30; ++guest) {
		if (skip(guest))
			continue;
		if (guest < 30 && !skip(guest + 1)) {
			two(guest);
			++guest;
		} else {
			one(guest);
		}
	}
}

void save_state(Assembler &code)
{
	code.word(add_number(r31, r31, saved_size, true));
	for (unsigned at = 0; at < 18; at += 2)
		code.word(store_pair(at, at + 1, r31, static_cast<int>(8 * at)));
	code.word(store_x(30, r31, 0x90));
	code.word(read_system(9, nzcv));
	code.word(store_x(9, r31, 0x98));
	for (unsigned at = 0; at < 16; ++at)
		code.word(pair_q(2 * at, 2 * at + 1, r31, static_cast<int>(0xa0 + 32 * at),
			false));
}

void restore_state(Assembler &code)
{
	for (unsigned at = 0; at < 16; ++at)
		code.word(pair_q(2 * at, 2 * at + 1, r31, static_cast<int>(0xa0 + 32 * at),
			true));
	code.word(load_x(9, r31, 0x98));
	code.word(write_system(nzcv, 9));
	code.word(load_x(30, r31, 0x90));
	for (unsigned at = 0; at < 18; at += 2)
		code.word(load_pair(at, at + 1, r31, static_cast<int>(8 * at)));
	code.word(add_number(r31, r31, saved_size));
}

class Writer final {
public:
	Writer(const Input &input, std::vector<std::uint32_t> *sizes)
		: plan_{input}, table_base_{input.text.start}, table_end_{input.text.end},
		  sizes_{sizes}
	{
		code_.new_labels(3 * plan_.size());
		/* What it takes for each instruction, and for the rest. */
		code_.expect(7 * plan_.size() + 4096, 5 * plan_.size() / 4 + 256);
		entries_.reserve(plan_.size());
		for (auto &label : exits_)
			label = code_.new_label();
	}
	[[nodiscard]] Unit run();

private:
	enum Exit : unsigned {
		exit_budget, exit_branch, exit_step, exit_call, exit_branch_absolute,
		exit_budget_absolute, refill_failed, probe_refill, indirect, indirect_link,
		stack_changed, table, exits
	};

	/* Where the code of an instruction begins: behind the charge, with it, and its second
	 * code. */
	static Label inside(std::uint32_t site) { return 3 * site; }
	static Label charged(std::uint32_t site) { return 3 * site + 1; }
	static Label second(std::uint32_t site) { return 3 * site + 2; }
	[[nodiscard]] Label direct(std::uint32_t site) const
	{
		return plan_.site(site).charge != 0 ? charged(site) : inside(site);
	}
	[[nodiscard]] Label entry(std::uint32_t site) const
	{
		return plan_.site(site).inner ? second(site) : direct(site);
	}

	void write_exits();
	void write_jumps(bool link);
	void write_probes();
	void write_copies();
	void write_function(const Function &function);
	void write_second(const Function &function, const Range &region);
	void write_calls();
	void write_stubs();
	[[nodiscard]] std::set<std::uint32_t> far_groups() const;
	void write_rows(const std::set<std::uint32_t> &groups);
	/* With no words it only finds the groups that need a row after all. */
	std::set<std::uint32_t> fill_groups(std::vector<std::uint32_t> *words) const;
	[[nodiscard]] std::uint32_t group_of(std::uint32_t offset) const
	{
		return (offset - table_base_) / (4 * group_words);
	}
	/* In bytes from the table. */
	[[nodiscard]] std::uint32_t record_of(std::uint32_t group) const
	{
		return parts_[group / groups_per_page] + group % groups_per_page * group_size;
	}

	[[nodiscard]] Label go_to(std::int64_t target);
	[[nodiscard]] Label leave_to(std::int64_t target);
	void test_page(std::int64_t target);
	void test_page_in(unsigned pages, std::int64_t target);
	void exit_to(std::int64_t offset, Exit how);
	void add_base(unsigned to, unsigned from);
	void find_entry(unsigned off, unsigned table, unsigned page, Label none);

	/* These return whether the code goes on at the next instruction. */
	bool write_site();
	bool step();
	bool write_hint();
	bool write_copy(const Fields &fields);
	bool write_thread_pointer();
	bool write_branch();
	bool write_indirect();
	bool write_address();
	bool write_access();
	bool write_shared(const Access &access, const Fact &fact);
	bool write_structure();
	bool write_ordered();
	bool write_atomic();
	bool write_exclusive();
	bool write_copy_of_memory();

	void check_stack(const Fact &fact);
	void check_base(const Fact &fact, unsigned base);
	void probe(unsigned address, unsigned total, bool write, bool stack = false,
		bool within = false, bool whole = true);
	void probe_base(unsigned base, std::uint32_t reach, bool write, bool whole);
	void probe_aligned(unsigned base, unsigned bytes, bool write);
	void guard_stack();
	void new_stack();

	void word(std::uint32_t value) { code_.word(value); }
	void load_guest(unsigned host, unsigned guest)
	{
		word(load_x(host, r31, slot_of(guest)));
	}
	void store_guest(unsigned host, unsigned guest)
	{
		word(store_x(host, r31, slot_of(guest)));
	}
	/* The host register that has a guest's value: its own or `scratch`. */
	[[nodiscard]] unsigned value_of(unsigned guest, unsigned scratch)
	{
		if (slot_of(guest) == 0)
			return guest;
		load_guest(scratch, guest);
		return scratch;
	}
	void materialize(unsigned host, std::uint64_t address);
	/* The same when `host` has the library's place already. */
	void add_address(unsigned host, std::uint64_t address);
	void call(std::int64_t target);
	void add_offset(unsigned to, unsigned from, std::int64_t offset);

	Plan plan_;
	std::uint32_t table_base_, table_end_;
	std::vector<std::uint32_t> *sizes_;
	Assembler code_;
	std::array<Label, exits> exits_{};
	/* By whether it stores, the size and whether it is off SP. */
	std::map<std::tuple<bool, unsigned, bool>, Label> probes_;
	/* By the form, the registers of the destination, the count and the source. */
	std::map<std::tuple<Copy, unsigned, unsigned, unsigned>, Label> copies_;
	struct Entry final {
		std::uint32_t site;
		std::uint32_t offset;
	};
	std::vector<Entry> entries_;
	/* Where the table has each page's part. */
	std::vector<std::uint32_t> parts_;
	/* Ways out to a target, with their place. */
	std::unordered_map<std::int64_t, std::pair<Label, std::size_t>> ways_out_;
	std::map<std::uint32_t, Label> rows_;
	std::uint32_t steps_{};

	/* Of the function at hand: what follows its code. */
	std::map<std::int64_t, Label> no_budget_, to_other_page_, out_, misaligned_;
	/* Calls: where to, or the routine for one by a register. */
	struct Call final {
		Label stub;
		std::uint32_t site;
		std::uint32_t offset;
		std::int64_t target;
	};
	static constexpr std::int64_t by_register = INT64_MIN;
	std::vector<Call> calls_;
	std::vector<std::pair<std::uint32_t, Label>> stepping_;

	/* The instruction at hand. */
	std::uint32_t offset_{}, at_{}, word_{};
	bool second_{};
	std::size_t probe_place_{};
};

void Writer::exit_to(std::int64_t offset, Exit how)
{
	/* A branch may lead below the library's first byte or far above it. */
	if (offset < 0 || offset >> 32 != 0) {
		if (how != exit_branch)
			throw std::runtime_error{"a library is larger than 4 GiB"};
		materialize(t0, static_cast<std::uint64_t>(offset));
		code_.branch(exits_[exit_branch_absolute]);
		return;
	}
	word(move_number(t0, static_cast<std::uint32_t>(offset & 0xffff)));
	if (offset >> 16 != 0)
		word(move_keep(t0, static_cast<std::uint32_t>(offset >> 16), 1));
	code_.branch(exits_[how]);
}

/* A direct branch to a target: another page of the library may not be the one that this
 * code was made from, which is known only when it runs. */
Label Writer::go_to(std::int64_t target)
{
	const auto site = plan_.find(target);
	if (!site)
		return leave_to(target);
	/* What takes a check for granted is for those that made it. */
	if (second_ && plan_.site(*site).inner)
		return second(*site);
	if (target / page_size == offset_ / page_size)
		return direct(*site);
	const auto [found, is_new] = to_other_page_.try_emplace(target);
	if (is_new)
		found->second = code_.new_label();
	return found->second;
}

Label Writer::leave_to(std::int64_t target)
{
	const auto known = ways_out_.find(target);
	if (known != ways_out_.end() && code_.size() - known->second.second < shared_exit_reach)
		return known->second.first;
	const auto [found, is_new] = out_.try_emplace(target);
	if (is_new)
		found->second = code_.new_label();
	return found->second;
}

void Writer::test_page(std::int64_t target)
{
	word(load_x(t0, r31, slot_pages));
	test_page_in(t0, target);
}

/* `pages` has the address of the pages' states. Changes T0. */
void Writer::test_page_in(unsigned pages, std::int64_t target)
{
	auto page = static_cast<std::uint32_t>(target - table_base_) / page_size;
	if (page >= 4096) {
		word(add_number(t0, pages, page >> 12, false, true));
		pages = t0;
		page &= 0xfff;
	}
	word(load_b(t0, pages, page));
	code_.branch_zero(t0, leave_to(target), false);
}

/* host = the library's place + address. */
void Writer::materialize(unsigned host, std::uint64_t address)
{
	word(load_x(host, r31, slot_bias));
	add_address(host, address);
}

void Writer::add_address(unsigned host, std::uint64_t address)
{
	if (address >= 1U << 24) {
		const auto scratch = host != t1 ? t1 : t2;
		word(move_number(scratch, address & 0xffff));
		word(move_keep(scratch, address >> 16 & 0xffff, 1));
		if (address >> 32 != 0)
			word(move_keep(scratch, address >> 32 & 0xffff, 2));
		if (address >> 48 != 0)
			word(move_keep(scratch, address >> 48 & 0xffff, 3));
		word(add(host, host, scratch));
		return;
	}
	if ((address & 0xfff) != 0)
		word(add_number(host, host, address & 0xfff));
	if (address >> 12 != 0)
		word(add_number(host, host, address >> 12, false, true));
}

void Writer::add_offset(unsigned to, unsigned from, std::int64_t offset)
{
	const bool down = offset < 0;
	const auto size = static_cast<std::uint64_t>(down ? -offset : offset);
	const auto low = size & 0xfff, high = size >> 12;
	if (low != 0 || high == 0) {
		word(add_number(to, from, low, down));
		from = to;
	}
	if (high != 0)
		word(add_number(to, from, high, down, true));
}

/* --- checks of memory --- */

void Writer::check_stack(const Fact &fact)
{
	const auto away = second(at_);
	if (fact.high > 16) {
		/* no_stack is the last byte of a page. */
		word(and_low(t0, host_stack, 12));
		const auto to = fact.low < 0 ? t1 : t0;
		word(add_number(to, t0, static_cast<std::uint32_t>(fact.high - 1)));
		code_.branch_bit(to, 12, true, away);
	} else {
		code_.branch_bit(host_stack, 0, true, away);
		if (fact.low < 0)
			word(and_low(t0, host_stack, 12));
	}
	if (fact.low < 0) {
		word(add_number(t0, t0, static_cast<std::uint32_t>(-fact.low), true));
		code_.branch_bit(t0, 12, true, away);
	}
}

void Writer::check_base(const Fact &fact, unsigned guest)
{
	const auto base = value_of(guest, t0);
	auto first = base;
	if (fact.low != 0) {
		add_offset(t1, base, fact.low);
		first = t1;
	}
	word(take_bits(t2, first, 12, 14));
	word(add(t2, host_tlb, t2, 5));
	word(load_pair(t1, fact.host, t2, fact.write ? 16 : 0));
	word(add(fact.host, fact.host, base));
	auto last = base;
	if (fact.high != 1) {
		add_offset(t0, base, fact.high - 1);
		last = t0;
	}
	word(exclusive_or(t1, t1, last, 12));
	code_.branch_not_zero(t1, second(at_));
}

/* T2 = the host address of the bytes at `address`. `within` says that they cannot cross a
 * page. Unless `whole`, the first code leaves the distance from the guest's address there. */
void Writer::probe(unsigned address, unsigned total, bool write, bool stack, bool within,
	bool whole)
{
	if (second_) {
		if (address != t0)
			word(move(t0, address));
		const auto [found, is_new] = probes_.try_emplace({write, total, stack});
		if (is_new)
			found->second = code_.new_label();
		word(near_address(t1, 12));
		code_.branch(found->second);
		/* The instruction's place, and how much code follows it (write_second). */
		word(fit((offset_ - table_base_) / 4, 26));
		probe_place_ = code_.size() - 1;
		return;
	}
	probe_base(address, within ? 1 : total, write, whole);
}

/* T2 = the host address of the byte at `base`, or without `whole` the distance to it. The
 * `reach` bytes from there have to lie in its page. Changes T1, and T0 except for a `base`
 * there that is not `whole`. */
void Writer::probe_base(unsigned base, std::uint32_t reach, bool write, bool whole)
{
	/* The next page has another entry with another page's number, so one entry tells
	 * whether both ends are in its page. The CPU looks it up by the first byte, which is
	 * there earlier than the last. */
	const bool last_first = reach > 1 && base == t0 && !whole;
	if (last_first)
		word(add_number(t1, base, reach - 1));
	word(take_bits(t2, last_first ? t1 : base, 12, 14));
	word(add(t2, host_tlb, t2, 5));
	word(load_pair(t1, t2, t2, write ? 16 : 0));
	if (whole)
		word(add(t2, t2, base));
	auto other = base;
	if (reach > 1 && !last_first) {
		word(add_number(t0, base, reach - 1));
		other = t0;
	}
	word(exclusive_or(t1, t1, other, 12));
	code_.branch_not_zero(t1, second(at_));
}

/* For an access that has to be aligned: at another address the engine decides. */
void Writer::probe_aligned(unsigned base, unsigned bytes, bool write)
{
	const auto address = value_of(base, t0);
	if (bytes > 1) {
		word(take_bits(t1, address, 0,
			static_cast<unsigned>(std::bit_width(bytes)) - 1));
		if (second_) {
			stepping_.emplace_back(offset_, code_.new_label());
			code_.branch_not_zero(t1, stepping_.back().second);
		} else {
			code_.branch_not_zero(t1, second(at_));
		}
	}
	probe(address, bytes, write, false, true);
}

/* Converted code runs with an SP that is a multiple of 16: the engine checks every access
 * off another. */
void Writer::guard_stack()
{
	word(take_bits(t1, host_sp, 0, 4));
	const auto [found, is_new] = misaligned_.try_emplace(offset_);
	if (is_new)
		found->second = code_.new_label();
	code_.branch_not_zero(t1, found->second);
}

void Writer::new_stack()
{
	word(near_address(t1, 8));
	code_.branch(exits_[stack_changed]);
}

/* --- instructions --- */

bool Writer::step()
{
	exit_to(offset_, exit_step);
	if (!second_)
		++steps_;
	return false;
}

bool Writer::write_hint()
{
	if (word_ == strip_link) {
		/* Bit 55 fills the bits above an address of 47 bits. */
		word(0x93400000U | 55 << 16 | 55 << 10 | 30 << 5 | t0);
		word(0xb3400000U | 17 << 16 | 16 << 10 | t0 << 5 | 30);
	}
	return has_effect(word_) ? step() : true;
}

bool Writer::write_copy(const Fields &fields)
{
	const auto &fact = second_ ? Fact{} : plan_.fact(at_);
	const auto kind = plan_.site(at_).kind;
	const auto field = [&](unsigned from) { return word_ >> from & 31; };
	const auto is_stack = [&](const Fields::One &one) { return one.sp && field(one.from) == r31; };
	auto patched = word_;
	std::array<unsigned, 4> needed{};
	unsigned count = 0;
	bool writes_stack = false;
	for (unsigned i = 0; i < fields.count; ++i) {
		const auto &one = fields.one[i];
		const auto guest = field(one.from);
		if (is_stack(one)) {
			patched = (patched & ~(31U << one.from)) | host_sp << one.from;
			writes_stack |= one.from == 0;
		} else if (guest != r31 && slot_of(guest) != 0 &&
			   std::find(needed.begin(), needed.begin() + count, guest) ==
				   needed.begin() + count) {
			needed[count++] = guest;
		}
	}
	if (count > 3)
		return step();
	if (fact.what != Fact::What::none) {
		/* SP plus a number, where the check has seen where that leads. */
		if (fact.lead)
			check_stack(fact);
		word((patched & ~0x3ffU) | host_stack << 5 | host_stack);
	}
	/* MOVK, BFM and what puts a value into a part of a register. */
	const auto opc = word_ >> 29 & 3;
	const bool reads_result = kind == Kind::movewide ? opc == 3 :
		kind == Kind::bitfield ? opc == 1 :
		kind == Kind::dp_1src || kind == Kind::dp_2src || kind == Kind::insert ||
		kind == Kind::float2int || kind == Kind::float2fix ||
		kind == Kind::system_register;
	for (unsigned i = 0; i < count; ++i) {
		const auto host = t0 + i;
		bool read = reads_result;
		for (unsigned j = 0; j < fields.count; ++j) {
			const auto from = fields.one[j].from;
			if (is_stack(fields.one[j]) || field(from) != needed[i])
				continue;
			read |= from != 0;
			patched = (patched & ~(31U << from)) | host << from;
		}
		if (read)
			load_guest(host, needed[i]);
	}
	word(patched);
	for (unsigned i = 0; i < count; ++i)
		for (unsigned j = 0; j < fields.count; ++j)
			if (fields.one[j].from == 0 && field(0) == needed[i])
				store_guest(t0 + i, needed[i]);
	if (writes_stack && fact.what == Fact::What::none) {
		const auto amount = (word_ >> 10 & 0xfff) << ((word_ >> 22 & 1) != 0 ? 12 : 0);
		if (kind != Kind::addsub_imm || field(5) != r31 || amount % 16 != 0)
			guard_stack();
		new_stack();
	}
	return true;
}

bool Writer::write_thread_pointer()
{
	const auto rt = word_ & 31;
	word(load_x(t0, r31, slot_cpu));
	if ((word_ & 0x00200000U) == 0) {
		word(store_x(rt == r31 ? rt : value_of(rt, t1), t0, UML_GADGET_CPU_TLS));
	} else if (rt != r31) {
		const bool homeless_rt = slot_of(rt) != 0;
		word(load_x(homeless_rt ? t1 : rt, t0, UML_GADGET_CPU_TLS));
		if (homeless_rt)
			store_guest(t1, rt);
	}
	return true;
}

bool Writer::write_branch()
{
	const auto kind = plan_.site(at_).kind;
	if (kind == Kind::branch) {
		code_.branch(go_to(offset_ + distance(word_, 0, 26)));
		return false;
	}
	if (kind == Kind::call) {
		call(offset_ + distance(word_, 0, 26));
		return false;
	}
	if (kind == Kind::condition_branch) {
		code_.branch_if(word_ & 15, go_to(offset_ + distance(word_, 5, 19)));
		return true;
	}
	const auto guest = word_ & 31;
	const auto rt = guest == r31 ? guest : value_of(guest, t0);
	const bool set = (word_ >> 24 & 1) != 0;
	if (kind == Kind::test_branch) {
		code_.branch_bit(rt, (word_ >> 31) << 5 | (word_ >> 19 & 31), set,
			go_to(offset_ + distance(word_, 5, 14)));
		return true;
	}
	const auto to = go_to(offset_ + distance(word_, 5, 19));
	if (set)
		code_.branch_not_zero(rt, to, word_ >> 31 != 0);
	else
		code_.branch_zero(rt, to, word_ >> 31 != 0);
	return true;
}

/* The CPU foresees where a return leads when it saw the call: BL here, and RET in the routine
 * for returns. In between, a stub gives x30 the guest's address. */
void Writer::call(std::int64_t target)
{
	calls_.push_back({code_.new_label(), at_, offset_, target});
	code_.call(calls_.back().stub);
}

bool Writer::write_indirect()
{
	const auto rn = word_ >> 5 & 31;
	const bool is_call = plan_.site(at_).kind == Kind::call_register;
	/* Most go through x30, which has a routine of its own. */
	const bool link = rn == 30 && !is_call;
	if (rn != r31 && slot_of(rn) != 0)
		load_guest(t0, rn);
	else if (!link)
		word(move(t0, rn));
	if (is_call)
		call(by_register);
	else
		code_.branch(exits_[link ? indirect_link : indirect]);
	return false;
}

bool Writer::write_address()
{
	const auto field = static_cast<std::int64_t>((word_ >> 5 & 0x7ffff) << 2 | (word_ >> 29 & 3));
	const auto amount = field - ((field >> 20) << 21);
	const auto target = plan_.site(at_).kind == Kind::address_page ?
		(std::int64_t{offset_} & ~std::int64_t{0xfff}) + amount * 4096 :
		offset_ + amount;
	const auto rd = word_ & 31;
	if (rd == r31)
		return true;
	const bool homeless_rd = slot_of(rd) != 0;
	materialize(homeless_rd ? t0 : rd, static_cast<std::uint64_t>(target));
	if (homeless_rd)
		store_guest(t0, rd);
	return true;
}

/* An access whose page a check has seen: the guest's instruction off another register. */
bool Writer::write_shared(const Access &access, const Fact &fact)
{
	if (fact.lead && fact.what == Fact::What::stack)
		check_stack(fact);
	else if (fact.lead)
		check_base(fact, access.base);
	auto patched = (word_ & ~(31U << 5)) | std::uint32_t{fact.host} << 5;
	std::array<std::pair<unsigned, unsigned>, 2> borrowed{};
	unsigned count = 0;
	if (!access.vector) {
		for (const auto from : {0U, 10U}) {
			const auto guest = word_ >> from & 31;
			if ((from == 0 || access.pair) && guest != r31 && slot_of(guest) != 0) {
				patched = (patched & ~(31U << from)) | (t0 + count) << from;
				borrowed[count] = {t0 + count, guest};
				++count;
			}
		}
	}
	if (!access.load)
		for (unsigned i = 0; i < count; ++i)
			load_guest(borrowed[i].first, borrowed[i].second);
	word(patched);
	if (access.load)
		for (unsigned i = 0; i < count; ++i)
			store_guest(borrowed[i].first, borrowed[i].second);
	if (access.form != Access::Form::offset && access.offset != 0)
		add_offset(host_sp, host_sp, access.offset);
	return true;
}

bool Writer::write_access()
{
	const auto kind = plan_.site(at_).kind;
	const auto access = access_of(kind, word_);
	if (access.prefetch)
		return true;
	if (!second_ && plan_.fact(at_).what != Fact::What::none)
		return write_shared(access, plan_.fact(at_));
	using Form = Access::Form;
	const bool literal = access.form == Form::literal, index = access.form == Form::index;
	const bool stack = !literal && access.base == r31;
	const bool changes = access.form == Form::before || access.form == Form::after;
	const auto is_homeless = [](unsigned guest) { return guest != r31 && slot_of(guest) != 0; };
	const bool homeless_base = !literal && is_homeless(access.base);
	const bool homeless_rt = !access.vector && is_homeless(access.rt);
	const bool homeless_rt2 = access.pair && !access.vector && is_homeless(access.rt2);
	if (access.pair) {
		if (homeless_base && (homeless_rt || homeless_rt2) && changes)
			return step();
		if (homeless_rt && homeless_rt2 && access.rt == access.rt2)
			return step();
	}
	const auto base = stack ? host_sp : access.base;
	const std::int64_t offset = access.form == Form::after || literal || index ? 0 : access.offset;
	/* A stack access inside 16 bytes that begin at a multiple of 16 crosses no page. */
	const bool within = stack && !index && access.total > 1 &&
		(offset & 15) + access.total <= 16;
	/* A field near its object's start: the check is of the bytes from there to its end, and
	 * the guest's instruction keeps the offset. Where those cross a page, the second code
	 * has a closer look. */
	const bool keeps_offset = !second_ && access.form == Form::offset && offset > 0 &&
		offset <= near_field && access.total > 1 && !within;
	unsigned address = t0;
	if (keeps_offset) {
		probe_base(homeless_base ? value_of(access.base, t0) : base,
			static_cast<std::uint32_t>(offset) + access.total, !access.load, true);
	} else if (literal) {
		materialize(t0, static_cast<std::uint64_t>(offset_ + distance(word_, 5, 19)));
	} else {
		if (homeless_base)
			load_guest(t0, access.base);
		const auto host = homeless_base ? t0 : base;
		if (index) {
			const auto rm = word_ >> 16 & 31;
			const auto number = rm == r31 ? rm : value_of(rm, t1);
			const auto shift = (word_ >> 12 & 1) == 0 ? 0 :
				access.bytes == 16 ? 4 : word_ >> 30;
			word(add_extended(t0, host, number, word_ >> 13 & 7, shift));
		} else if (offset == 0) {
			address = host;
		} else {
			add_offset(t0, host, offset);
		}
	}
	if (!keeps_offset)
		probe(address, access.total, !access.load, stack, within, access.pair);
	if (access.pair) {
		const auto rt = homeless_rt ? t0 : access.rt;
		const auto rt2 = !homeless_rt2 ? access.rt2 : homeless_rt ? t1 : t0;
		if (!access.load) {
			if (homeless_rt)
				load_guest(rt, access.rt);
			if (homeless_rt2)
				load_guest(rt2, access.rt2);
		}
		const auto imm = keeps_offset ? word_ & 127U << 15 : 0U;
		word((word_ & (3U << 30 | 1U << 26 | 1U << 22)) | 5U << 27 | 2U << 23 | imm |
			rt2 << 10 | t2 << 5 | rt);
		if (access.load) {
			if (homeless_rt)
				store_guest(rt, access.rt);
			if (homeless_rt2)
				store_guest(rt2, access.rt2);
		}
	} else {
		const auto rt = homeless_rt ? t1 : access.rt;
		if (homeless_rt && !access.load)
			load_guest(t1, access.rt);
		/* A literal names its size in other bits. */
		auto what = word_ & (3U << 30 | 1U << 26 | 3U << 22);
		if (literal) {
			const auto form = word_ >> 30;
			what = access.vector ?
				(form == 2 ? 0U : form + 2) << 30 | 1U << 26 |
					(form == 2 ? 3U : 1U) << 22 :
				(form == 1 ? 3U : 2U) << 30 | (form == 2 ? 2U : 1U) << 22;
		}
		if (keeps_offset)
			word((word_ & ~0x3ffU) | t2 << 5 | rt);
		else
			word(what | 7U << 27 |
				(second_ ? 1U << 24 :
					   1U << 21 | address << 16 | 3U << 13 | 2U << 10) |
				t2 << 5 | rt);
		if (homeless_rt && access.load)
			store_guest(t1, access.rt);
	}
	if (!changes)
		return true;
	if (homeless_base) {
		load_guest(t0, access.base);
		add_offset(t0, t0, access.offset);
		store_guest(t0, access.base);
		return true;
	}
	add_offset(base, base, access.offset);
	if (stack) {
		if (access.offset % 16 != 0)
			guard_stack();
		new_stack();
	}
	return true;
}

/* Loads and stores of vector structures: the guest's instruction on the host address. */
bool Writer::write_structure()
{
	const auto kind = plan_.site(at_).kind;
	const auto base = word_ >> 5 & 31, rm = word_ >> 16 & 31;
	if (base == r31)
		return step();
	const auto total = structure_bytes(kind, word_);
	const bool homeless_base = slot_of(base) != 0;
	probe(value_of(base, t0), total, (word_ >> 22 & 1) == 0);
	word((word_ & ~(1U << 23 | 31U << 16 | 31U << 5)) | t2 << 5);
	if (kind != Kind::structure_post && kind != Kind::structures_post)
		return true;
	const auto amount = rm == r31 ? rm : value_of(rm, t1);
	const auto to = homeless_base ? t0 : base;
	if (homeless_base)
		load_guest(t0, base);
	if (rm == r31)
		add_offset(to, to, total);
	else
		word(add(to, to, amount));
	if (homeless_base)
		store_guest(t0, base);
	return true;
}

bool Writer::write_ordered()
{
	const bool load = is_ordered_load(word_);
	const auto rn = word_ >> 5 & 31, rt = word_ & 31;
	if ((!load && !is_ordered_store(word_)) || rn == r31)
		return step();
	probe_aligned(rn, 1U << (word_ >> 30), !load);
	const bool homeless_rt = rt != r31 && slot_of(rt) != 0;
	if (homeless_rt && !load)
		load_guest(t1, rt);
	word((word_ & ~0x3ffU) | t2 << 5 | (homeless_rt ? t1 : rt));
	if (homeless_rt && load)
		store_guest(t1, rt);
	return true;
}

/* The atomic operations and compare-and-swap of ARMv8.1: the host's own. */
bool Writer::write_atomic()
{
	const bool operation = (word_ & 0x3f200c00U) == 0x38200000U;
	const bool swap = (word_ & 0x3fa07c00U) == 0x08a07c00U;
	const auto rs = word_ >> 16 & 31, rn = word_ >> 5 & 31, rt = word_ & 31;
	if (operation ? (word_ >> 15 & 1) != 0 && (word_ >> 12 & 7) != 0 : !swap)
		return step();
	if (rn == r31)
		return step();
	probe_aligned(rn, 1U << (word_ >> 30), true);
	const auto is_homeless = [](unsigned guest) { return guest != r31 && slot_of(guest) != 0; };
	auto host_s = rs, host_t = rt;
	if (is_homeless(rs)) {
		host_s = t0;
		load_guest(t0, rs);
	}
	if (is_homeless(rt)) {
		host_t = rt == rs ? host_s : t1;
		if (rt != rs && !operation)
			load_guest(t1, rt);
	}
	word((word_ & ~(31U << 16 | 31U << 5 | 31U)) | host_s << 16 | t2 << 5 | host_t);
	if (operation) {
		if (is_homeless(rt))
			store_guest(host_t, rt);
	} else if (is_homeless(rs)) {
		store_guest(t0, rs);
	}
	return true;
}

/* The host's own, as in both engines. The code between them only loads, and stores to other
 * lines, so the host's monitor stays as the load left it. When the host refuses a store, the
 * guest is told so and does the pair again. The load notes the host address and the value, too:
 * after many refusals in a row the store is one compare-and-swap of that value, for a pair whose
 * monitor is lost at every try. That is not for every day. The value may have been away and be
 * back, which a store-exclusive sees and this does not: a list without locks breaks by it. It is
 * always an acquire: nothing that a lock guards was read before it. */
bool Writer::write_exclusive()
{
	const auto what = exclusive_of(word_);
	if (what == Exclusive::other)
		return step();
	const bool load = what == Exclusive::load;
	const auto rs = word_ >> 16 & 31, rn = word_ >> 5 & 31, rt = word_ & 31;
	probe_aligned(rn, 1U << (word_ >> 30), !load);
	const bool homeless_rt = rt != r31 && slot_of(rt) != 0;
	if (load) {
		const auto host = homeless_rt || rt == r31 ? t1 : rt;
		word((word_ & ~0x3ffU) | t2 << 5 | host);
		if (homeless_rt)
			store_guest(t1, rt);
		word(load_x(t0, r31, slot_cpu));
		word(store_x(t2, t0, UML_GADGET_CPU_EXCLUSIVE_KEY));
		word(store_x(host, t0, UML_GADGET_CPU_EXCLUSIVE_VALUE));
		return true;
	}
	const auto failed = code_.new_label(), refused = code_.new_label(),
		impatient = code_.new_label();
	word(load_x(t0, r31, slot_cpu));
	word(load_x(t1, t0, UML_GADGET_CPU_EXCLUSIVE_KEY));
	word(store_x(r31, t0, UML_GADGET_CPU_EXCLUSIVE_KEY));
	word(exclusive_or(t1, t1, t2));
	/* The interpreter's mark is no part of the address. */
	word(take_bits(t1, t1, 0, UML_GADGET_EXCLUSIVE_KEY_REENTERED_BIT));
	code_.branch_not_zero(t1, failed);
	if (homeless_rt)
		load_guest(t0, rt);
	word((word_ & 0xc0008000U) | 0x08007c00U | t1 << 16 | t2 << 5 | (homeless_rt ? t0 : rt));
	if (homeless_rt)
		word(load_x(t0, r31, slot_cpu));
	code_.branch_not_zero(t1, refused);
	word(store_w(r31, t0, UML_GADGET_CPU_EXCLUSIVE_LOSSES));
	code_.branch(failed);
	code_.here(refused);
	word(load_w(t1, t0, UML_GADGET_CPU_EXCLUSIVE_LOSSES));
	code_.branch_bit(t1, UML_GADGET_EXCLUSIVE_PATIENCE_BIT, true, impatient);
	word(add_number(t1, t1, 1));
	word(store_w(t1, t0, UML_GADGET_CPU_EXCLUSIVE_LOSSES));
	code_.branch(failed);
	code_.here(impatient);
	word(load_x(t1, t0, UML_GADGET_CPU_EXCLUSIVE_VALUE));
	if (homeless_rt)
		load_guest(t0, rt);
	word(0x08e07c00U | (word_ & 0xc0008000U) | t1 << 16 | t2 << 5 | (homeless_rt ? t0 : rt));
	word(load_x(t0, r31, slot_cpu));
	word(load_x(t0, t0, UML_GADGET_CPU_EXCLUSIVE_VALUE));
	word(exclusive_or(t1, t1, t0));
	code_.here(failed);
	/* CLZ: 64 zeros set bit 6 of their count, for a store that was made. */
	word(0xdac01000U | t1 << 5 | t1);
	word(shift_right(t1, t1, 6));
	if (rs != r31) {
		const bool homeless_rs = slot_of(rs) != 0;
		word(0xd2400000U | t1 << 5 | (homeless_rs ? t1 : rs));
		if (homeless_rs)
			store_guest(t1, rs);
	}
	return true;
}

/* Copies and fills of memory. The guest's CPU does all of it in the last of the three
 * instructions, as option B of the architecture has it: the first puts the registers and the
 * flags as that wants them, the second has nothing to do. */
bool Writer::write_copy_of_memory()
{
	const auto form = copy_of(word_);
	if (form == Copy::other)
		return step();
	const auto rd = word_ & 31, rn = word_ >> 5 & 31, rs = word_ >> 16 & 31;
	const auto stage = copy_stage(word_);
	if (stage == 2) {
		for (const auto guest : {rd, rn, rs})
			if (guest != r31 && slot_of(guest) != 0)
				return step();
		const auto [found, is_new] = copies_.try_emplace({form, rd, rn, rs});
		if (is_new)
			found->second = code_.new_label();
		const auto place = offset_ - table_base_;
		word(near_address(t0, place >> 16 != 0 ? 16 : 12));
		word(move_number(t1, place & 0xffff));
		if (place >> 16 != 0)
			word(move_keep(t1, place >> 16, 1));
		code_.branch(found->second);
		return true;
	}
	const bool both_ways = form == Copy::both_ways;
	std::array<unsigned, 3> host{rn, rd, rs};
	unsigned borrowed = r31;
	for (auto &one : std::span{host}.first(both_ways ? 3 : 1)) {
		if (slot_of(one) == 0)
			continue;
		if (borrowed != r31 && stage == 0)
			return step();
		borrowed = std::exchange(one, t1);
	}
	if (stage == 1)
		return true;
	enum : unsigned { not_equal = 1, lower = 3, not_higher = 9 };
	if (borrowed != r31)
		load_guest(t1, borrowed);
	const auto [count, to, from] = host;
	/* No more than the architecture lets one do. */
	word(move_ones(t0, both_ways ? 55 : 63));
	word(compare(count, t0));
	word(select(count, not_higher, count, t0));
	if (both_ways) {
		/* From the end when the destination begins inside the source. */
		word(and_low(t0, from, 56));
		word(and_low(t2, to, 56));
		word(subtract(t2, t2, t0));
		word(compare(t2, count));
		word(compare_if(lower, t2, 0, 4));
		word(add(t0, from, count));
		word(select(from, not_equal, t0, from));
		word(add(t0, to, count));
		word(select(to, not_equal, t0, to));
		word(move_number(t0, 0x2000, 1));
		word(move_number(t2, 0xa000, 1));
		word(select(t0, not_equal, t2, t0));
	} else {
		word(move_number(t0, 0x2000, 1));
	}
	word(write_system(nzcv, t0));
	if (borrowed != r31)
		store_guest(t1, borrowed);
	return true;
}

bool Writer::write_site()
{
	const auto kind = plan_.site(at_).kind;
	switch (kind) {
	case Kind::step:
	case Kind::reserved:
		return step();
	case Kind::hint:
		return write_hint();
	case Kind::branch:
	case Kind::call:
	case Kind::condition_branch:
	case Kind::compare_branch:
	case Kind::test_branch:
		return write_branch();
	case Kind::jump_register:
	case Kind::call_register:
	case Kind::ret:
		return write_indirect();
	case Kind::system_call:
		exit_to(std::int64_t{offset_} + 4, exit_call);
		return false;
	case Kind::address:
	case Kind::address_page:
		return write_address();
	case Kind::structure:
	case Kind::structure_post:
	case Kind::structures:
	case Kind::structures_post:
		return write_structure();
	case Kind::system_register:
		if (is_thread_pointer(word_))
			return write_thread_pointer();
		if ((word_ & 0xffdfffe0U) == 0xd51b4200U) {
			Fields fields;
			fields.one[0] = {0, false};
			fields.count = 1;
			return write_copy(fields);
		}
		return step();
	case Kind::barrier:
		word(word_);
		return true;
	case Kind::clear_exclusive:
		word(load_x(t0, r31, slot_cpu));
		word(store_x(r31, t0, UML_GADGET_CPU_EXCLUSIVE_KEY));
		return true;
	case Kind::exclusive:
		return write_exclusive();
	case Kind::ordered:
		return write_ordered();
	case Kind::atomic:
		return write_atomic();
	case Kind::memory_copy:
		return write_copy_of_memory();
	default:
		break;
	}
	if (is_access(kind))
		return write_access();
	const auto fields = fields_of(kind, word_);
	return fields.copied ? write_copy(fields) : step();
}

/* --- functions --- */

void Writer::write_function(const Function &function)
{
	no_budget_.clear();
	to_other_page_.clear();
	out_.clear();
	misaligned_.clear();
	stepping_.clear();
	calls_.clear();
	const auto count = (function.range.end - function.range.start) / 4;
	/* A computed jump may land anywhere in a function that has one. */
	bool computed = false;
	for (auto at = function.first; at < function.first + count; ++at)
		computed |= (plan_.site(at).word & 0xfffffc1fU) == 0xd61f0000U;
	bool goes_on = true;
	offset_ = function.range.start;
	for (at_ = function.first; at_ < function.first + count; ++at_, offset_ += 4) {
		const auto &site = plan_.site(at_);
		word_ = site.word;
		const auto before = code_.size();
		if (offset_ % page_size == 0 && at_ != function.first && goes_on)
			test_page(offset_);
		if (site.charge != 0) {
			code_.here(charged(at_));
			const auto [found, is_new] = no_budget_.try_emplace(offset_);
			if (is_new)
				found->second = code_.new_label();
			word(add_number(host_budget, host_budget, site.charge, true));
			code_.branch_bit(host_budget, 63, true, found->second);
		}
		if (!site.inner || site.target)
			code_.here(inside(at_));
		if (!site.inner || computed)
			entries_.push_back({at_, offset_});
		goes_on = write_site();
		if (sizes_ != nullptr)
			sizes_->push_back(static_cast<std::uint32_t>(code_.size() - before));
	}
	if (goes_on) {
		offset_ -= 4;
		code_.branch(go_to(function.range.end));
	}
	write_calls();
	for (const auto &region : function.regions)
		write_second(function, region);
	write_stubs();
}

/* Where the BL of the calls lead. */
void Writer::write_calls()
{
	for (const auto &[stub, from, offset, target] : calls_) {
		const auto before = code_.size();
		code_.here(stub);
		const auto next = std::uint64_t{offset} + 4;
		const auto site = target == by_register ? std::nullopt : plan_.find(target);
		if (!site || target / page_size == offset / page_size) {
			materialize(30, next);
			code_.branch(target == by_register ? exits_[indirect] :
				site ? direct(*site) : leave_to(target));
		} else {
			static_assert(slot_pages == slot_bias + 8);
			word(load_pair(30, t0, r31, slot_bias));
			add_address(30, next);
			test_page_in(t0, target);
			code_.branch(direct(*site));
		}
		if (sizes_ != nullptr)
			(*sizes_)[from] += static_cast<std::uint32_t>(code_.size() - before);
	}
}

/* The second code of the instructions of a region. */
void Writer::write_second(const Function &function, const Range &region)
{
	second_ = true;
	bool goes_on = true;
	at_ = function.first + (region.start - function.range.start) / 4;
	for (offset_ = region.start; offset_ <= region.end; offset_ += 4, ++at_) {
		word_ = plan_.site(at_).word;
		code_.here(second(at_));
		probe_place_ = 0;
		goes_on = write_site();
		if (probe_place_ != 0)
			code_.at(probe_place_) |= fit(code_.size() - probe_place_ - 1, 6) << 26;
	}
	if (goes_on) {
		offset_ -= 4;
		code_.branch(go_to(std::int64_t{region.end} + 4));
	}
	second_ = false;
}

void Writer::write_stubs()
{
	for (const auto &[target, label] : to_other_page_) {
		code_.here(label);
		test_page(target);
		code_.branch(direct(*plan_.find(target)));
	}
	for (const auto &[offset, label] : stepping_) {
		code_.here(label);
		exit_to(offset, exit_step);
	}
	for (const auto &[offset, label] : no_budget_) {
		code_.here(label);
		exit_to(offset, exit_budget);
	}
	for (const auto &[offset, label] : misaligned_) {
		code_.here(label);
		exit_to(offset + 4, exit_branch);
	}
	for (const auto &[target, label] : out_) {
		code_.here(label);
		ways_out_[target] = {label, code_.size()};
		exit_to(target, exit_branch);
	}
}

/* --- the routines of a unit --- */

/* to = from + where the text begins. */
void Writer::add_base(unsigned to, unsigned from)
{
	const auto pages = table_base_ / page_size;
	if (pages < 4096) {
		word(add_number(to, from, pages, false, true));
	} else {
		word(move_number(to, table_base_ & 0xffff));
		word(move_keep(to, table_base_ >> 16, 1));
		word(add(to, to, from));
	}
}

/* page = the code of the instruction at byte `off` of the text, or go to `none`. */
void Writer::find_entry(unsigned off, unsigned base, unsigned page, Label none)
{
	code_.address(base, exits_[table]);
	word(shift_right(page, off, 12));
	word(load_signed_w_at(page, base, page));
	word(add(base, base, page));
	word(take_bits(page, off, 6, 6));
	word(take_bits(off, off, 2, 4));
	word(add(page, page, page, 2));
	word(add(base, base, page, 2));
	word(load_b_at(off, base, off));
	word(load_signed_w(page, base, group_words));
	code_.branch_zero(off, none, false);
	word(add(page, base, page));
	word(add(page, page, off, 2));
}

void Writer::write_exits()
{
	const auto common = code_.new_label();
	const auto leave = [&](Exit exit, std::uint32_t why) {
		code_.here(exits_[exit]);
		word(move_number(t1, why));
		code_.branch(common);
	};
	leave(exit_budget, why_budget);
	leave(exit_branch, why_branch);
	leave(exit_step, why_step);
	leave(exit_call, why_call);
	leave(exit_branch_absolute, why_branch | absolute);
	leave(exit_budget_absolute, why_budget | absolute);

	code_.here(common);
	word(load_x(t2, r31, slot_cpu));
	each_register({},
		[&](unsigned guest) { word(store_x(guest, t2, cpu_x(guest))); },
		[&](unsigned guest) {
			word(store_pair(guest, guest + 1, t2, static_cast<int>(cpu_x(guest))));
		});
	for (const auto guest : homeless) {
		word(load_x(host_tlb, r31, slot_of(guest)));
		word(store_x(host_tlb, t2, cpu_x(guest)));
	}
	word(store_x(host_sp, t2, UML_GADGET_CPU_SP));
	word(read_system(host_tlb, nzcv));
	word(store_w(host_tlb, t2, UML_GADGET_CPU_NZCV));
	word(load_x(host_tlb, r31, slot_bias));
	const auto relative = code_.new_label(), place = code_.new_label();
	code_.branch_bit(t1, 8, false, relative);
	code_.branch(place);
	code_.here(relative);
	word(add(t0, t0, host_tlb));
	code_.here(place);
	word(store_x(t0, t2, UML_GADGET_CPU_PC));
	for (unsigned at = 0; at < 16; ++at)
		word(pair_q(2 * at, 2 * at + 1, t2, static_cast<int>(UML_GADGET_CPU_V0 + 32 * at),
			false));
	word(take_bits(0, t1, 0, 8));
	word(load_x(host_tlb, r31, slot_budget));
	word(subtract(1, host_tlb, host_budget));
	for (unsigned at = 0; at < 4; ++at)
		word(pair_d(8 + 2 * at, 9 + 2 * at, r31, static_cast<int>(0x60 + 16 * at), true));
	word(load_pair(29, 30, r31, 0));
	for (unsigned at = 0; at < 5; ++at)
		word(load_pair(19 + 2 * at, 20 + 2 * at, r31, static_cast<int>(16 + 16 * at)));
	word(add_number(r31, r31, frame_size));
	word(give_back);

	/* T1 = the place of an instruction for the engine, in bytes from the text's start. */
	code_.here(exits_[refill_failed]);
	add_base(t0, t1);
	code_.branch(exits_[exit_step]);

	/* A miss of the second code: T0 = the address of the last byte, T2 = the code of the
	 * access, T1 = where to look again. The program answers 1 when it filled the entry, 2
	 * when the access crosses a page and 0 when the engine has to run the instruction. */
	const auto failed = code_.new_label(), crossing = code_.new_label();
	code_.here(exits_[probe_refill]);
	save_state(code_);
	word(load_x(9, r31, saved_size + slot_table));
	word(load_x(9, 9, call_refill));
	word(move(0, host_tlb));
	word(move(1, t0));
	word(move(2, t2));
	word(call_register(9));
	word(0xf100081fU); /* CMP X0, #2 */
	code_.branch_if(0, crossing);
	word(move(t2, 0));
	restore_state(code_);
	code_.branch_zero(t2, failed);
	word(jump_register(t1));
	code_.here(failed);
	word(load_x(t1, r31, slot_link));
	word(load_w_near(t1, t1, -4));
	word(bits_move(t1, t1, 62, 25));
	code_.branch(exits_[refill_failed]);

	/* The program does an access that crosses a page, on the saved registers. */
	const auto crossing_registers = [&](bool load) {
		constexpr unsigned pairs[4][2]{{19, 20}, {21, 22}, {23, 24}, {25, 29}};
		for (unsigned at = 0; at < 4; ++at)
			word(pair_x(pairs[at][0], pairs[at][1], r31, static_cast<int>(16 * at), load));
	};
	code_.here(crossing);
	word(add_number(r31, r31, crossing_size, true));
	crossing_registers(false);
	word(load_x(4, r31, crossing_size + saved_size + slot_link));
	word(load_w_near(4, 4, -4));
	word(bits_move(4, 4, 62, 25));
	word(load_x(3, r31, crossing_size + saved_size + slot_bias));
	word(add(3, 3, 4));
	add_base(4, 3);
	word(move(3, 4));
	word(load_x(0, r31, crossing_size + 8 * host_tlb));
	word(move(1, t0));
	word(move(2, t2));
	word(add_number(4, r31, 0));
	word(load_x(9, r31, crossing_size + saved_size + slot_table));
	word(load_x(9, 9, call_cross));
	word(call_register(9));
	word(move(t2, 0));
	crossing_registers(true);
	word(add_number(r31, r31, crossing_size));
	restore_state(code_);
	code_.branch_zero(t2, failed);
	find_stack(code_);
	word(load_x(t1, r31, slot_link));
	word(load_w_near(t0, t1, -4));
	word(shift_right(t0, t0, 26));
	word(add(t1, t1, t0, 2));
	word(jump_register(t1));

	write_jumps(false);
	write_jumps(true);
}

/* A branch to T0, or with `link` to x30, which ends in the RET that the CPU foresees. A target
 * that was branched to before is in the cache with all that its library needs. */
void Writer::write_jumps(bool link)
{
	const auto target = link ? 30 : t0;
	const auto jump = [&](unsigned to) { word(link ? return_to(to) : jump_register(to)); };
	const auto unknown = code_.new_label(), elsewhere = code_.new_label();
	const auto no_entry = code_.new_label(), no_budget = code_.new_label();
	code_.here(exits_[link ? indirect_link : indirect]);
	word(add_number(host_budget, host_budget, indirect_charge, true));
	code_.branch_bit(host_budget, 63, true, no_budget);
	word(load_x(t1, r31, slot_branches));
	word(take_bits(t2, target, 2, branch_bits));
	word(add(t1, t1, t2, 5));
	word(load_pair(t2, host_base, t1, 0));
	word(exclusive_or(t2, t2, target));
	code_.branch_not_zero(t2, unknown);
	word(load_pair(t0, t2, t1, 16));
	word(store_pair(t0, t2, r31, slot_bias));
	jump(host_base);

	code_.here(no_budget);
	if (link)
		word(move(t0, 30));
	code_.branch(exits_[exit_budget_absolute]);

	code_.here(unknown);
	if (link)
		word(move(t0, 30));
	word(load_x(t1, r31, slot_bias));
	word(subtract(t1, t0, t1));
	const auto pages = table_base_ / page_size;
	if (pages != 0 && pages < 4096) {
		word(add_number(t1, t1, pages, true, true));
	} else if (pages != 0) {
		word(move_number(t2, table_base_ & 0xffff));
		word(move_keep(t2, table_base_ >> 16, 1));
		word(subtract(t1, t1, t2));
	}
	const auto span = table_end_ - table_base_;
	word(rotate_right(t2, t1, 2));
	word(shift_right(t2, t2, static_cast<unsigned>(std::bit_width(span - 1)) - 2));
	code_.branch_not_zero(t2, elsewhere);
	if (span / page_size < 4096) {
		word(add_number(t2, t1, span / page_size, true, true));
	} else {
		word(move_number(t2, span & 0xffff));
		word(move_keep(t2, span >> 16, 1));
		word(subtract(t2, t1, t2));
	}
	code_.branch_bit(t2, 63, false, elsewhere);
	/* The target's page has to be the one that the code was made from. */
	word(load_x(t2, r31, slot_pages));
	word(add(t2, t2, t1, 12, 1));
	word(load_b(t2, t2, 0));
	code_.branch_zero(t2, exits_[exit_branch_absolute], false);
	word(store_x(t0, r31, slot_link));
	find_entry(t1, t0, t2, no_entry);
	/* From a row (write_rows()) on to the code itself: that is where the CPU expects a
	 * return to lead. */
	const auto is_code = code_.new_label();
	word(load_w(t0, t2, 0));
	word(shift_right(t1, t0, 26));
	word(0xd2400000U | t1 << 5 | t1); /* EOR T1, T1, #1 */
	word(0xd27e0000U | t1 << 5 | t1); /* EOR T1, T1, #4 */
	code_.branch_not_zero(t1, is_code);
	word(0x937e6400U | t0 << 5 | t0); /* SBFIZ T0, T0, #2, #26 */
	word(add(t2, t2, t0));
	code_.here(is_code);
	word(load_x(t0, r31, slot_link));
	word(load_x(t1, r31, slot_branches));
	word(take_bits(host_base, t0, 2, branch_bits));
	word(add(t1, t1, host_base, 5));
	word(store_pair(t0, t2, t1, 0));
	word(load_pair(t0, host_base, r31, slot_bias));
	word(store_pair(t0, host_base, t1, 16));
	jump(t2);
	code_.here(no_entry);
	word(load_x(t0, r31, slot_link));
	code_.branch(exits_[exit_branch_absolute]);

	/* To another library: the program may know its code. */
	code_.here(elsewhere);
	save_state(code_);
	word(load_x(0, r31, saved_size + slot_table));
	word(load_x(9, 0, call_lookup));
	word(move(1, t0));
	word(call_register(9));
	word(move(t2, 0));
	word(move(t1, 1));
	restore_state(code_);
	code_.branch_zero(t2, exits_[exit_branch_absolute]);
	word(load_x(t0, t1, cross_bias));
	word(store_x(t0, r31, slot_bias));
	word(load_x(t0, t1, cross_pages));
	word(store_x(t0, r31, slot_pages));
	jump(t2);
}

/* What the second code probes through: T0 = the guest's address, T1 = where to go on, with
 * the instruction's place in the word before it. T2 = the host's address. */
void Writer::write_probes()
{
	code_.here(exits_[stack_changed]);
	find_stack(code_);
	word(jump_register(t1));
	for (const auto &[what, label] : probes_) {
		const auto [write, total, stack] = what;
		const auto again = code_.new_label(), missed = code_.new_label();
		code_.here(label);
		word(store_x(t1, r31, slot_link));
		if (!stack)
			word(take_bits(t0, t0, 0, 56));
		code_.here(again);
		auto last = t0;
		if (total > 1) {
			word(add_number(t2, t0, total - 1));
			last = t2;
		}
		word(take_bits(t2, last, 12, 14));
		word(add(t2, host_tlb, t2, 5));
		word(load_pair(t1, t2, t2, write ? 16 : 0));
		word(exclusive_or(t1, t1, t0, 12));
		code_.branch_not_zero(t1, missed);
		word(add(t2, t2, t0));
		if (stack) {
			/* It is in use here: find its page again. */
			const auto known = code_.new_label();
			code_.branch_bit(host_stack, 0, false, known);
			find_stack(code_);
			code_.here(known);
		}
		word(load_x(t1, r31, slot_link));
		word(jump_register(t1));
		code_.here(missed);
		if (total > 1)
			word(add_number(t0, t0, total - 1));
		word(move_number(t2, (write ? 1U : 0U) | total << 8));
		word(near_address(t1, 8));
		code_.branch(exits_[probe_refill]);
		if (total > 1)
			word(add_number(t0, t0, total - 1, true));
		code_.branch(again);
	}
}

/* The last stage of a copy or fill, with T0 = where to go on and T1 = the instruction's place.
 * It does up to 64 bytes of one page to one page, upwards. All is loaded before the first store,
 * so the two may overlap. The program does what is longer, crosses a page or has no entry in
 * the TLB. */
void Writer::write_copies()
{
	for (const auto &[what, label] : copies_) {
		const auto [form, to, count, from] = what;
		const bool copies = form != Copy::set;
		std::array<unsigned, 4> scratch{};
		std::size_t found = 0;
		for (unsigned host = 9; found < scratch.size(); ++host)
			if (host != to && host != count && host != from && slot_of(host) == 0)
				scratch.at(found++) = host;
		const auto [source, target, c, value] = scratch;
		const auto done = code_.new_label(), back = code_.new_label();
		const auto give_up = code_.new_label(), by_program = code_.new_label();
		const auto fails = code_.new_label();
		const auto put_back = [&] {
			word(load_pair(source, target, r31, 0));
			word(load_pair(c, value, r31, 16));
			word(add_number(r31, r31, 32));
		};
		/* pointer = the host address of the bytes at `address`. */
		const auto locate = [&](unsigned pointer, unsigned address, int entry_at) {
			word(take_bits(pointer, address, 0, 56));
			word(and_low(t2, pointer, 12));
			word(add(t2, t2, count));
			word(add_number(t2, t2, 1, true));
			word(shift_right(t2, t2, 12));
			code_.branch_not_zero(t2, give_up);
			word(take_bits(c, pointer, 12, 14));
			word(add(c, host_tlb, c, 5));
			word(load_pair(value, c, c, entry_at));
			word(exclusive_or(value, value, pointer, 12));
			code_.branch_not_zero(value, give_up);
			word(add(pointer, c, pointer));
		};
		enum : unsigned { lower = 3, negative = 4 };
		code_.here(label);
		code_.branch_zero(count, back);
		code_.branch_if(lower, by_program);
		if (form == Copy::both_ways)
			code_.branch_if(negative, by_program);
		word(add_number(t2, count, 1, true));
		word(shift_right(t2, t2, 6));
		code_.branch_not_zero(t2, by_program);
		word(add_number(r31, r31, 32, true));
		word(store_pair(source, target, r31, 0));
		word(store_pair(c, value, r31, 16));
		if (copies)
			locate(source, from, 0);
		locate(target, to, 16);
		if (!copies && from == r31) {
			word(move_number(value, 0));
		} else if (!copies) {
			word(and_low(value, from, 8));
			for (const auto amount : {8U, 16U, 32U})
				word(either(value, value, value, amount));
		}
		word(add_number(c, count, 1, true));
		/* The first and the last piece of a size: 1 or 2 bytes, 3 or 4, 5 to 8, 9 to
		 * 16, 17 to 32 and 33 to 64. */
		std::array<Label, 6> sizes{};
		for (unsigned at = 5; at > 0; --at) {
			sizes[at] = code_.new_label();
			code_.branch_bit(c, at, true, sizes[at]);
		}
		for (unsigned size = 0; size < 4; ++size) {
			if (size != 0)
				code_.here(sizes[size]);
			const auto last = -(1 << size);
			word(add(t2, target, count));
			if (copies) {
				word(access(value, source, 0, size, true));
				word(add(c, source, count));
				word(access_near(c, c, last, size, true));
			}
			word(access(value, target, 0, size, false));
			word(access_near(copies ? c : value, t2, last, size, false));
			code_.branch(done);
		}
		code_.here(sizes[4]);
		word(add(t2, target, count));
		if (copies) {
			word(add_number(r31, r31, 32, true));
			word(pair_q(30, 31, r31, 0, false));
			word(0x3dc00000U | source << 5 | 30); /* LDR Q30 */
			word(add(c, source, count));
			word(0x3cdf0000U | c << 5 | 31); /* LDUR Q31, [c, #-16] */
			word(0x3d800000U | target << 5 | 30);
			word(0x3c9f0000U | t2 << 5 | 31);
			word(pair_q(30, 31, r31, 0, true));
			word(add_number(r31, r31, 32));
		} else {
			word(store_pair(value, value, target, 0));
			word(store_pair(value, value, t2, -16));
		}
		code_.branch(done);
		code_.here(sizes[5]);
		word(add(t2, target, count));
		if (copies) {
			word(add_number(r31, r31, 64, true));
			word(pair_q(28, 29, r31, 0, false));
			word(pair_q(30, 31, r31, 32, false));
			word(pair_q(28, 29, source, 0, true));
			word(add(c, source, count));
			word(pair_q(30, 31, c, -32, true));
			word(pair_q(28, 29, target, 0, false));
			word(pair_q(30, 31, t2, -32, false));
			word(pair_q(28, 29, r31, 0, true));
			word(pair_q(30, 31, r31, 32, true));
			word(add_number(r31, r31, 64));
		} else {
			word(store_pair(value, value, target, 0));
			word(store_pair(value, value, target, 16));
			word(store_pair(value, value, t2, -32));
			word(store_pair(value, value, t2, -16));
		}
		code_.here(done);
		word(add(to, to, count));
		if (copies)
			word(add(from, from, count));
		word(move_number(count, 0));
		put_back();
		code_.here(back);
		word(jump_register(t0));

		code_.here(give_up);
		put_back();
		/* The program gets the registers and the flags and gives the registers back. It
		 * answers 1 when all is done, else the engine has to run what is left. */
		code_.here(by_program);
		word(add_number(r31, r31, 32, true));
		word(store_pair(to, count, r31, 0));
		word(store_x(from, r31, 16));
		save_state(code_);
		word(store_x(9, r31, saved_size + 24));
		word(load_x(0, r31, saved_size + 32 + slot_cpu));
		word(move(1, host_tlb));
		word(add_number(2, r31, saved_size));
		word(move_number(3, static_cast<std::uint32_t>(form)));
		word(load_x(9, r31, saved_size + 32 + slot_table));
		word(load_x(9, 9, call_copy));
		word(call_register(9));
		word(move(t2, 0));
		restore_state(code_);
		word(load_pair(to, count, r31, 0));
		if (from != r31)
			word(load_x(from, r31, 16));
		word(add_number(r31, r31, 32));
		word(add_number(t2, t2, 1, true));
		code_.branch_not_zero(t2, fails);
		word(jump_register(t0));
		code_.here(fails);
		code_.branch(exits_[refill_failed]);
	}
}

/* --- the table --- */

/* The table begins with a word for each page of the text: where its part is, counted from
 * the table, or 0 for a page without converted code. A part is a record for each group of 16
 * instructions (a byte for each, the distance of its code from the group's anchor in words,
 * 0 for one without; then the anchor, relative to the record) and room for the SHA-256 of
 * the page. The anchor is one word before the first of them. Where a byte does not reach
 * the last, it leads to a row of branches instead. */

std::set<std::uint32_t> Writer::far_groups() const
{
	std::map<std::uint32_t, std::pair<std::size_t, std::size_t>> reach;
	for (const auto &one : entries_) {
		const auto place = code_.place(entry(one.site));
		const auto [found, is_new] = reach.try_emplace(group_of(one.offset), place, place);
		if (!is_new) {
			found->second.first = std::min(found->second.first, place);
			found->second.second = std::max(found->second.second, place);
		}
	}
	std::set<std::uint32_t> far;
	for (const auto &[group, range] : reach)
		if (range.second - range.first > group_reach - group_slack)
			far.insert(group);
	return far;
}

void Writer::write_rows(const std::set<std::uint32_t> &groups)
{
	auto next = entries_.begin();
	for (const auto group : groups) {
		const auto [found, is_new] = rows_.try_emplace(group);
		if (!is_new)
			continue;
		found->second = code_.new_label();
		code_.here(found->second);
		const auto start = table_base_ + 4 * group_words * group;
		next = std::lower_bound(entries_.begin(), entries_.end(), start,
			[](const Entry &one, std::uint32_t offset) { return one.offset < offset; });
		for (std::uint32_t at = 0; at < group_words; ++at) {
			if (next != entries_.end() && next->offset == start + 4 * at)
				code_.branch(entry(next++->site));
			else
				word(0);
		}
	}
}

std::set<std::uint32_t> Writer::fill_groups(std::vector<std::uint32_t> *words) const
{
	std::set<std::uint32_t> far;
	const auto table_at = code_.address_of(exits_[table]);
	for (auto first = entries_.begin(); first != entries_.end();) {
		const auto group = group_of(first->offset);
		std::array<std::size_t, group_words> places{};
		std::size_t low = SIZE_MAX, high = 0;
		for (; first != entries_.end() && group_of(first->offset) == group; ++first) {
			const auto place = code_.address_of(entry(first->site)) / 4;
			places[(first->offset - table_base_) / 4 % group_words] = place;
			low = std::min(low, place);
			high = std::max(high, place);
		}
		const auto row = rows_.find(group);
		if (row == rows_.end() && high - low > group_reach) {
			far.insert(group);
			continue;
		}
		if (words == nullptr)
			continue;
		const auto record = (table_at + record_of(group)) / 4;
		auto anchor = low - 1;
		if (row != rows_.end()) {
			anchor = code_.address_of(row->second) / 4 - 1;
			for (std::uint32_t at = 0; at < group_words; ++at)
				if (places[at] != 0)
					places[at] = anchor + at + 1;
		}
		for (std::uint32_t at = 0; at < group_words; ++at)
			if (places[at] != 0)
				(*words)[record + at / 4] |=
					static_cast<std::uint32_t>(places[at] - anchor) << 8 * (at % 4);
		(*words)[record + group_words / 4] = static_cast<std::uint32_t>(
			4 * (static_cast<std::int64_t>(anchor) - static_cast<std::int64_t>(record)));
	}
	return far;
}

Unit Writer::run()
{
	write_exits();
	for (const auto &function : plan_.functions())
		write_function(function);
	write_probes();
	write_copies();
	const auto table_start = code_.size();
	code_.here(exits_[table]);
	Unit unit;
	parts_.resize((table_end_ - table_base_) / page_size);
	std::uint32_t size = 4 * static_cast<std::uint32_t>(parts_.size());
	for (const auto &one : entries_) {
		auto &part = parts_[(one.offset - table_base_) / page_size];
		if (part == 0) {
			part = size;
			size += part_size;
		}
	}
	code_.words(size / 4);
	std::copy(parts_.begin(), parts_.end(), &code_.at(table_start));
	auto far = far_groups();
	for (;;) {
		write_rows(far);
		code_.settle();
		far = fill_groups(nullptr);
		if (far.empty())
			break;
	}
	unit.words = code_.resolve();
	(void)fill_groups(&unit.words);
	unit.table_at = static_cast<std::uint32_t>(code_.address_of(exits_[table]));
	unit.steps = steps_;
	return unit;
}

} // namespace

Unit make_unit(const Input &input, std::vector<std::uint32_t> *sizes)
{
	return Writer{input, sizes}.run();
}

std::vector<std::uint32_t> make_entrance()
{
	Assembler code;
	const auto word = [&](std::uint32_t value) { code.word(value); };
	/* X0 = the CPU, X1 = the TLB, X2 = the library's place, X3 = the code, X4 = the
	 * budget, X5 = the table of what it may call, X6 = the states of the pages. */
	word(add_number(r31, r31, frame_size, true));
	word(store_pair(29, 30, r31, 0));
	for (unsigned at = 0; at < 5; ++at)
		word(store_pair(19 + 2 * at, 20 + 2 * at, r31, static_cast<int>(16 + 16 * at)));
	for (unsigned at = 0; at < 4; ++at)
		word(pair_d(8 + 2 * at, 9 + 2 * at, r31, static_cast<int>(0x60 + 16 * at), false));
	word(store_x(0, r31, slot_cpu));
	word(store_x(2, r31, slot_bias));
	word(store_x(4, r31, slot_budget));
	word(store_x(5, r31, slot_table));
	word(store_x(6, r31, slot_pages));
	word(load_x(9, 5, call_branches));
	word(store_x(9, r31, slot_branches));
	word(move(t0, 3));
	word(move(16, 0));
	/* The guest's floating-point environment, when it is not there yet. */
	const auto enter = code.new_label(), done = code.new_label();
	word(load_b(9, 16, UML_GADGET_CPU_FP_ACTIVE));
	code.branch_zero(9, enter, false);
	code.branch(done);
	code.here(enter);
	word(read_system(10, fpcr));
	word(read_system(11, fpsr));
	word(store_x(10, 16, UML_GADGET_CPU_HOST_FPCR));
	word(store_x(11, 16, UML_GADGET_CPU_HOST_FPSR));
	word(move_number_w(9, 1));
	word(store_b(9, 16, UML_GADGET_CPU_FP_ACTIVE));
	word(load_w(9, 16, UML_GADGET_CPU_FPCR));
	word(move_number_w(10, UML_ARM64_FPCR_TRAP_ENABLES));
	word(0x2a0a0129U); /* ORR W9, W9, W10 */
	word(0x4a0a0129U); /* EOR W9, W9, W10 */
	word(write_system(fpcr, 9));
	word(load_w(9, 16, UML_GADGET_CPU_FPSR));
	word(write_system(fpsr, 9));
	code.here(done);
	for (unsigned at = 0; at < 16; ++at)
		word(pair_q(2 * at, 2 * at + 1, 16, static_cast<int>(UML_GADGET_CPU_V0 + 32 * at),
			true));
	word(load_w(9, 16, UML_GADGET_CPU_NZCV));
	word(write_system(nzcv, 9));
	for (const auto guest : homeless) {
		word(load_x(9, 16, cpu_x(guest)));
		word(store_x(9, r31, slot_of(guest)));
	}
	word(move(host_tlb, 1));
	word(move(host_budget, 4));
	word(load_x(host_sp, 16, UML_GADGET_CPU_SP));
	word(move(9, t0));
	find_stack(code);
	word(move(t0, 9));
	each_register({16},
		[&](unsigned guest) { word(load_x(guest, 16, cpu_x(guest))); },
		[&](unsigned guest) {
			word(load_pair(guest, guest + 1, 16, static_cast<int>(cpu_x(guest))));
		});
	word(load_x(16, 16, cpu_x(16)));
	word(jump_register(t0));
	code.settle();
	return code.resolve();
}

} // namespace ouncarium::convert

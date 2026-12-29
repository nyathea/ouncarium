// SPDX-License-Identifier: GPL-2.0-or-later
#include "convert/assembler.hpp"

#include "convert/encode.hpp"

#include <algorithm>
#include <initializer_list>
#include <stdexcept>
#include <utility>

namespace ouncarium::convert {

Label Assembler::new_label()
{
	places_.push_back(-1);
	return static_cast<Label>(places_.size() - 1);
}

void Assembler::here(Label label)
{
	if (places_[label] >= 0)
		throw std::logic_error{"a place has two addresses"};
	places_[label] = static_cast<std::int32_t>(words_.size());
}

std::size_t Assembler::place(Label label) const
{
	if (places_[label] < 0)
		throw std::logic_error{"a branch leads nowhere"};
	return static_cast<std::size_t>(places_[label]);
}

void Assembler::refer(Kind kind, Label to, unsigned rt, unsigned detail, bool wide, bool set)
{
	references_.push_back({static_cast<std::uint32_t>(words_.size()), to, kind, wide, set,
		false, static_cast<std::uint8_t>(rt), static_cast<std::uint8_t>(detail)});
	words_.push_back(0);
}

void Assembler::branch(Label to)
{
	refer(Kind::branch, to);
}

void Assembler::call(Label to)
{
	refer(Kind::branch, to, 0, 0, false, true);
}

void Assembler::branch_if(unsigned condition, Label to)
{
	refer(Kind::condition, to, 0, condition);
}

void Assembler::branch_zero(unsigned rt, Label to, bool wide)
{
	refer(Kind::zero, to, rt, 0, wide, false);
}

void Assembler::branch_not_zero(unsigned rt, Label to, bool wide)
{
	refer(Kind::zero, to, rt, 0, wide, true);
}

void Assembler::branch_bit(unsigned rt, unsigned bit, bool set, Label to)
{
	refer(Kind::bit, to, rt, bit, false, set);
}

void Assembler::address(unsigned rd, Label of)
{
	refer(Kind::address, of, rd);
	words_.push_back(0);
}

std::size_t Assembler::with_growth(std::size_t index) const
{
	return index + static_cast<std::size_t>(
		std::lower_bound(grown_.begin(), grown_.end(), index) - grown_.begin());
}

std::size_t Assembler::address_of(Label label) const
{
	return 4 * with_growth(place(label));
}

void Assembler::settle()
{
	for (bool again = true; again;) {
		again = false;
		std::vector<std::uint32_t> more;
		for (auto &reference : references_) {
			if (reference.grown || reference.kind == Kind::branch ||
			    reference.kind == Kind::address)
				continue;
			const auto distance = 4 * (static_cast<std::int64_t>(
				with_growth(place(reference.to))) -
				static_cast<std::int64_t>(with_growth(reference.at)));
			const auto reach = std::int64_t{1} <<
				(reference.kind == Kind::bit ? 15 : 20);
			if (distance < -reach || distance >= reach) {
				reference.grown = true;
				more.push_back(reference.at);
				again = true;
			}
		}
		const auto middle = static_cast<std::ptrdiff_t>(grown_.size());
		grown_.insert(grown_.end(), more.begin(), more.end());
		std::inplace_merge(grown_.begin(), grown_.begin() + middle, grown_.end());
	}
}

std::vector<std::uint32_t> Assembler::resolve()
{
	/* From the end, as the words move up to make room. */
	auto end = words_.size();
	words_.resize(end + grown_.size());
	auto growth = grown_.size();
	const auto put = [&](std::size_t place, std::initializer_list<std::uint32_t> words) {
		std::copy(words.begin(), words.end(),
			words_.begin() + static_cast<std::ptrdiff_t>(place));
	};
	for (auto one = references_.rbegin(); one != references_.rend(); ++one) {
		const auto &reference = *one;
		const auto after = reference.at + (reference.kind == Kind::address ? 2U : 1U);
		if (growth != 0)
			std::copy_backward(words_.begin() + after,
				words_.begin() + static_cast<std::ptrdiff_t>(end),
				words_.begin() + static_cast<std::ptrdiff_t>(end + growth));
		end = reference.at;
		if (reference.grown)
			--growth;
		const auto at = reference.at + growth;
		const auto from = static_cast<std::int64_t>(at);
		const auto to = static_cast<std::int64_t>(with_growth(place(reference.to)));
		const auto words = to - from;
		switch (reference.kind) {
		case Kind::branch:
			put(at, {a64::branch(words, reference.set)});
			break;
		case Kind::address:
			put(at, {a64::page_address(reference.rt, (to >> 10) - (from >> 10)),
				a64::add_number(reference.rt, reference.rt,
					static_cast<std::uint64_t>(4 * to) & 0xfff)});
			break;
		case Kind::condition:
			if (!reference.grown)
				put(at, {a64::branch_if(reference.detail, words)});
			else if (reference.detail >= 14) /* Always. It has no opposite. */
				put(at, {a64::branch(words), a64::nothing});
			else
				put(at, {a64::branch_if(reference.detail ^ 1U, 2),
					a64::branch(words - 1)});
			break;
		case Kind::zero:
			if (!reference.grown)
				put(at, {a64::branch_zero(reference.rt, words, reference.wide,
					reference.set)});
			else
				put(at, {a64::branch_zero(reference.rt, 2, reference.wide,
						!reference.set),
					a64::branch(words - 1)});
			break;
		case Kind::bit:
			if (!reference.grown)
				put(at, {a64::branch_bit(reference.rt, reference.detail, words,
					reference.set)});
			else
				put(at, {a64::branch_bit(reference.rt, reference.detail, 2,
						!reference.set),
					a64::branch(words - 1)});
			break;
		}
	}
	return std::move(words_);
}

} // namespace ouncarium::convert

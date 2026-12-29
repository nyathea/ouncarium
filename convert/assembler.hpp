// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

/* Words and the places they lead to. A conditional branch that does not reach becomes the
 * opposite one over a plain branch. */
namespace ouncarium::convert {

using Label = std::uint32_t;

class Assembler final {
public:
	[[nodiscard]] Label new_label();
	void new_labels(std::size_t count) { places_.resize(places_.size() + count, -1); }
	/* The next word is that place. */
	void here(Label label);
	[[nodiscard]] bool is_placed(Label label) const { return places_[label] >= 0; }
	/* In words, without those that branches grow by. */
	[[nodiscard]] std::size_t size() const { return words_.size(); }
	[[nodiscard]] std::size_t place(Label label) const;

	void word(std::uint32_t value) { words_.push_back(value); }
	/* Room for that many, or for more words it takes twice as much. */
	void expect(std::size_t words, std::size_t branches)
	{
		words_.reserve(words);
		references_.reserve(branches);
	}
	void words(std::size_t count) { words_.resize(words_.size() + count); }
	[[nodiscard]] std::uint32_t &at(std::size_t index) { return words_[index]; }

	void branch(Label to);
	void call(Label to);
	void branch_if(unsigned condition, Label to);
	void branch_zero(unsigned rt, Label to, bool wide = true);
	void branch_not_zero(unsigned rt, Label to, bool wide = true);
	void branch_bit(unsigned rt, unsigned bit, bool set, Label to);
	/* Two words. */
	void address(unsigned rd, Label of);

	/* Finds the branches that do not reach. More words may follow, and then again this. */
	void settle();
	/* The end: all words, after settle(). */
	[[nodiscard]] std::vector<std::uint32_t> resolve();
	/* In bytes, after settle(). */
	[[nodiscard]] std::size_t address_of(Label label) const;

private:
	enum class Kind : std::uint8_t { branch, condition, zero, bit, address };
	struct Reference final {
		std::uint32_t at;
		Label to;
		Kind kind : 3;
		bool wide : 1;
		bool set : 1;
		/* It needs two words. */
		bool grown : 1;
		std::uint8_t rt;
		/* A condition or the number of a bit. */
		std::uint8_t detail;
	};
	static_assert(sizeof(Reference) == 12);
	void refer(Kind kind, Label to, unsigned rt = 0, unsigned detail = 0,
		bool wide = false, bool set = false);
	[[nodiscard]] std::size_t with_growth(std::size_t index) const;

	std::vector<std::uint32_t> words_;
	std::vector<std::int32_t> places_;
	std::vector<Reference> references_;
	/* The branches that grew, in order. */
	std::vector<std::uint32_t> grown_;
};

} // namespace ouncarium::convert

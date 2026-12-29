// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "convert/decode.hpp"
#include "convert/unit.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

/* What the converter decides before it writes a word of code: where the budget is charged,
 * and which accesses to memory share one check of their page. */
namespace ouncarium::convert {

inline constexpr std::uint32_t page_size = 4096;

/* Where the guest's registers are while converted code runs. Those that compiled code uses
 * least live in the frame and give their host registers away. */
inline constexpr unsigned host_sp = 5, host_tlb = 6, host_budget = 7;
/* The host address of the byte at SP, or no_stack, and of two bases that accesses share. The
 * second one's register is not saved for a call into the program: no check holds after one. */
inline constexpr unsigned host_stack = 14, host_base = 15, host_base2 = 18;
inline constexpr unsigned t0 = 26, t1 = 27, t2 = 28;
inline constexpr std::uint32_t no_stack = 0xfff;
/* The register number for SP or the zero register. */
inline constexpr unsigned r31 = 31;

/* The place in the frame of a register that lives there, or 0. */
[[nodiscard]] constexpr std::uint32_t slot_of(unsigned guest)
{
	switch (guest) {
	case 5: return 0xe0;
	case 6: return 0xe8;
	case 7: return 0xf0;
	case 14: return 0xf8;
	case 15: return 0x100;
	case 18: return 0x108;
	case 26: return 0x110;
	case 27: return 0x118;
	case 28: return 0x120;
	default: return 0;
	}
}

/* What an instruction takes for granted, because one before it has checked it (`lead` is
 * the one that checks): that the bytes from `low` to `high` around SP lie in the page that
 * host_stack points into, or that host_base is the host address of its base register. */
struct Fact final {
	enum class What : std::uint8_t { none, stack, base };
	What what{};
	bool lead{};
	bool write{};
	/* The register with the host address. */
	std::uint8_t host{};
	std::int32_t low{};
	std::int32_t high{};
};

struct Site final {
	std::uint32_t word{};
	std::uint16_t charge{};
	Kind kind{};
	/* A direct branch leads here. */
	bool target : 1 {};
	/* It exists a second time, in code that takes nothing for granted. */
	bool twin : 1 {};
	/* Only its second code can be entered. */
	bool inner : 1 {};
};

struct Function final {
	Range range;
	/* The number of its first instruction. */
	std::uint32_t first;
	/* The instructions that exist twice, by offset, first and last. */
	std::vector<Range> regions;
};

/* The 26, 19 or 14 bits of a branch's distance, in bytes. */
[[nodiscard]] constexpr std::int64_t distance(std::uint32_t word, unsigned from, unsigned bits)
{
	const auto field = static_cast<std::int64_t>(word >> from & ((1U << bits) - 1));
	return 4 * (field - ((field >> (bits - 1)) << bits));
}

/* The registers of the general kind that an instruction names in these fields: at bit 0, 5,
 * 10 or 16. `sp` says that 31 means SP there. */
struct Fields final {
	struct One final {
		std::uint8_t from;
		bool sp;
	};
	One one[4]{};
	unsigned count{};
	/* The instruction runs as it is, with other registers. */
	bool copied{};
};
[[nodiscard]] Fields fields_of(Kind kind, std::uint32_t word);

/* A plain access: how its address is made and what it moves. */
struct Access final {
	enum class Form : std::uint8_t { offset, before, after, index, literal };
	Form form{};
	bool pair{}, vector{}, load{}, prefetch{};
	/* Of one register and of all. */
	unsigned bytes{}, total{};
	unsigned base{}, rt{}, rt2{};
	std::int32_t offset{};
};
[[nodiscard]] Access access_of(Kind kind, std::uint32_t word);
[[nodiscard]] bool is_access(Kind kind);

/* The three kinds of exclusive accesses. */
enum class Exclusive : std::uint8_t { other, load, store };
[[nodiscard]] Exclusive exclusive_of(std::uint32_t word);

[[nodiscard]] constexpr bool is_ordered_load(std::uint32_t word)
{
	return (word & 0x3ffffc00U) == 0x08dffc00U;
}
[[nodiscard]] constexpr bool is_ordered_store(std::uint32_t word)
{
	return (word & 0x3ffffc00U) == 0x089ffc00U;
}
[[nodiscard]] constexpr bool is_thread_pointer(std::uint32_t word)
{
	return (word & 0xffdfffe0U) == 0xd51bd040U;
}
/* XPACLRI, and the hints that the engine gives an effect. */
inline constexpr std::uint32_t strip_link = 0xd50320ffU;
[[nodiscard]] constexpr bool has_effect(std::uint32_t hint)
{
	const auto number = hint >> 5 & 0x7f;
	return number == 1 || number == 6 || number == 20 || number == 22;
}

class Plan final {
public:
	explicit Plan(const Input &input);

	[[nodiscard]] const Range &text() const { return text_; }
	[[nodiscard]] std::span<const Function> functions() const { return functions_; }
	[[nodiscard]] std::size_t size() const { return sites_.size(); }
	[[nodiscard]] const Site &site(std::uint32_t at) const { return sites_[at]; }
	[[nodiscard]] const Fact &fact(std::uint32_t at) const { return facts_[at]; }
	/* The number of the instruction at an offset, if it is one of these. */
	[[nodiscard]] std::optional<std::uint32_t> find(std::int64_t offset) const;

private:
	struct Effect final {
		enum class What : std::uint8_t { ends, stack, access, probe, branch, other };
		What what{};
		std::uint8_t base{};
		bool load{};
		std::int32_t at{}, bytes{}, change{};
		/* The registers it writes, r31 for SP. */
		std::uint32_t writes{};
		/* It copies this register to the one that it writes. */
		std::uint8_t copies{31};
	};
	static constexpr std::uint32_t nowhere = 0xffffffff;
	struct Step final {
		std::uint32_t site;
		std::uint32_t block;
		/* The first step that branches here, or nowhere. */
		std::uint32_t origin;
		Effect effect;
	};
	struct Member final {
		std::uint32_t at;
		std::uint32_t block;
		std::int32_t low, high;
		bool load;
		std::uint32_t site;
	};
	/* Accesses off one address. */
	using Group = std::vector<Member>;
	using Spans = std::vector<std::pair<std::uint32_t, std::uint32_t>>;

	void plan_charges();
	[[nodiscard]] std::vector<std::uint32_t> find_cycles(
		const std::vector<std::uint32_t> &targets) const;
	[[nodiscard]] static Effect effect_of(const Site &site);
	void plan_function(Function &function);
	void plan_stretch(const std::vector<Step> &stretch, Function &function);
	void plan_stack(const std::vector<Step> &stretch, Spans &spans);
	void plan_bases(const std::vector<Step> &stretch, Spans &spans);
	[[nodiscard]] std::vector<Group> give_base(std::vector<Group> groups, unsigned host,
		const std::vector<Step> &stretch, Spans &spans);

	Range text_;
	std::vector<Function> functions_;
	std::vector<Site> sites_;
	std::vector<Fact> facts_;
	/* While it plans: the first instruction that branches to each, if all that do come before
	 * it in its function. */
	std::vector<std::uint32_t> origins_;
};

} // namespace ouncarium::convert

// SPDX-License-Identifier: GPL-2.0-or-later
#include "convert/plan.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <stdexcept>

namespace ouncarium::convert {
namespace {

/* A charge pays for at most this much. The budget only decides how soon a CPU looks for an
 * interrupt; every cycle has to pay, but not exactly. */
constexpr std::uint32_t most_charge = 256;
/* The most bytes that one check covers, and the most instructions between two that use it. */
constexpr std::int32_t fact_span = 2048;
constexpr std::uint32_t fact_gap = 12;

constexpr std::uint32_t bit_of(unsigned guest)
{
	return 1U << guest;
}
constexpr std::uint32_t no_zero(std::uint32_t registers)
{
	return registers & ~bit_of(r31);
}

} // namespace

Fields fields_of(Kind kind, std::uint32_t word)
{
	const auto these = [](std::initializer_list<Fields::One> list) {
		Fields fields;
		fields.copied = true;
		for (const auto &one : list)
			fields.one[fields.count++] = one;
		return fields;
	};
	const bool sets_flags = (word >> 29 & 1) != 0;
	const auto conversion = word >> 16 & 7;
	switch (kind) {
	case Kind::addsub_imm:
		return these({{0, !sets_flags}, {5, true}});
	case Kind::addsub_ext:
		return these({{0, !sets_flags}, {5, true}, {16, false}});
	case Kind::addsub_shift:
	case Kind::addsub_carry:
	case Kind::log_shift:
	case Kind::condsel:
	case Kind::extract:
	case Kind::dp_2src:
		return these({{0, false}, {5, false}, {16, false}});
	case Kind::log_imm:
		return these({{0, (word >> 29 & 3) != 3}, {5, false}});
	case Kind::movewide:
		return these({{0, false}});
	case Kind::bitfield:
	case Kind::dp_1src:
		return these({{0, false}, {5, false}});
	case Kind::condcmp_reg:
		return these({{5, false}, {16, false}});
	case Kind::condcmp_imm:
		return these({{5, false}});
	case Kind::dp_3src:
		return these({{0, false}, {5, false}, {10, false}, {16, false}});
	case Kind::float2int:
		return conversion == 2 || conversion == 3 || conversion == 7 ?
			these({{5, false}}) : these({{0, false}});
	case Kind::float2fix:
		return conversion == 2 || conversion == 3 ? these({{5, false}}) :
			these({{0, false}});
	case Kind::dot:
		/* Another size is reserved. */
		return (word >> 22 & 3) == 2 ? these({}) : Fields{};
	case Kind::insert:
		if ((word >> 29 & 1) == 0) {
			const auto form = word >> 11 & 15;
			if (form == 1 || form == 3)
				return these({{5, false}});
			if (form == 5 || form == 7)
				return these({{0, false}});
		}
		return these({});
	case Kind::floatcmp:
	case Kind::vector:
		return these({});
	default:
		return {};
	}
}

bool is_access(Kind kind)
{
	switch (kind) {
	case Kind::access:
	case Kind::access_post:
	case Kind::access_pre:
	case Kind::access_register:
	case Kind::access_unscaled:
	case Kind::literal:
	case Kind::pair:
	case Kind::pair_post:
	case Kind::pair_pre:
		return true;
	default:
		return false;
	}
}

Access access_of(Kind kind, std::uint32_t word)
{
	Access access;
	const auto top = word >> 30, middle = word >> 22 & 3;
	access.vector = (word >> 26 & 1) != 0;
	access.base = word >> 5 & 31;
	access.rt = word & 31;
	switch (kind) {
	case Kind::literal:
		access.form = Access::Form::literal;
		access.load = true;
		access.prefetch = !access.vector && top == 3;
		access.bytes = access.vector ? 4U << top : top == 1 ? 8 : 4;
		access.total = access.bytes;
		return access;
	case Kind::pair:
	case Kind::pair_post:
	case Kind::pair_pre: {
		access.pair = true;
		access.load = (middle & 1) != 0;
		access.rt2 = word >> 10 & 31;
		access.bytes = access.vector ? 4U << top : top == 2 ? 8 : 4;
		access.total = 2 * access.bytes;
		const auto field = static_cast<std::int32_t>(word >> 15 & 0x7f);
		access.offset = (field - ((field & 64) << 1)) *
			static_cast<std::int32_t>(access.bytes);
		access.form = kind == Kind::pair ? Access::Form::offset :
			kind == Kind::pair_pre ? Access::Form::before : Access::Form::after;
		return access;
	}
	default:
		break;
	}
	access.prefetch = !access.vector && top == 3 && middle == 2;
	access.bytes = access.vector && top == 0 && middle >= 2 ? 16 : 1U << top;
	access.total = access.bytes;
	access.load = access.vector ? (middle & 1) != 0 : middle != 0;
	if (kind == Kind::access) {
		access.offset = static_cast<std::int32_t>((word >> 10 & 0xfff) * access.bytes);
	} else if (kind == Kind::access_register) {
		access.form = Access::Form::index;
	} else {
		const auto field = static_cast<std::int32_t>(word >> 12 & 0x1ff);
		access.offset = field - ((field & 256) << 1);
		access.form = kind == Kind::access_pre ? Access::Form::before :
			kind == Kind::access_post ? Access::Form::after : Access::Form::offset;
	}
	return access;
}

Exclusive exclusive_of(std::uint32_t word)
{
	const auto rs = word >> 16 & 31, rn = word >> 5 & 31, rt = word & 31;
	if (rn == r31)
		return Exclusive::other;
	if ((word & 0x3fff7c00U) == 0x085f7c00U)
		return Exclusive::load;
	if ((word & 0x3fe07c00U) == 0x08007c00U && (rs == r31 || (rs != rn && rs != rt)))
		return Exclusive::store;
	return Exclusive::other;
}

Plan::Plan(const Input &input) : text_{input.text}
{
	if (text_.start % page_size != 0 || text_.end % page_size != 0)
		throw std::runtime_error{"the text is not whole pages"};
	std::uint32_t first = 0, last = text_.start;
	functions_.reserve(input.functions.size());
	for (const auto &range : input.functions) {
		if (range.start < last || range.end <= range.start || range.end > text_.end ||
		    range.start % 4 != 0 || range.end % 4 != 0)
			throw std::runtime_error{"a function is not where one can be"};
		functions_.push_back({range, first, {}});
		first += (range.end - range.start) / 4;
		last = range.end;
	}
	if (first != input.words.size())
		throw std::runtime_error{"the functions have other instructions"};
	sites_.resize(first);
	for (std::uint32_t at = 0; at < first; ++at) {
		sites_[at].word = input.words[at];
		sites_[at].kind = decode(input.words[at]);
	}
	facts_.resize(first);
	plan_charges();
	for (auto &function : functions_)
		plan_function(function);
}

std::optional<std::uint32_t> Plan::find(std::int64_t offset) const
{
	auto after = std::upper_bound(functions_.begin(), functions_.end(), offset,
		[](std::int64_t place, const Function &function) {
			return place < function.range.start;
		});
	if (after == functions_.begin())
		return {};
	const auto &function = *--after;
	if (offset >= function.range.end || offset % 4 != 0)
		return {};
	return function.first + static_cast<std::uint32_t>(offset - function.range.start) / 4;
}

/* A charge point pays in advance for the longest run of instructions to the next one. Every
 * cycle has one: they are the starts of functions, what a branch leads back to and what is
 * called. An indirect branch pays for itself. */
void Plan::plan_charges()
{
	enum class Flow : std::uint8_t { next, both, jump, call, away };
	const auto flow_of = [](Kind kind) {
		switch (kind) {
		case Kind::branch:
			return Flow::jump;
		case Kind::call:
			return Flow::call;
		case Kind::condition_branch:
		case Kind::compare_branch:
		case Kind::test_branch:
			return Flow::both;
		case Kind::jump_register:
		case Kind::call_register:
		case Kind::ret:
			return Flow::away;
		default:
			return Flow::next;
		}
	};
	const auto target_of = [this](std::uint32_t site, std::int64_t offset)
		-> std::optional<std::uint32_t> {
		const auto word = sites_[site].word;
		switch (sites_[site].kind) {
		case Kind::branch:
		case Kind::call:
			return find(offset + distance(word, 0, 26));
		case Kind::condition_branch:
		case Kind::compare_branch:
			return find(offset + distance(word, 5, 19));
		case Kind::test_branch:
			return find(offset + distance(word, 5, 14));
		default:
			return {};
		}
	};
	constexpr std::uint32_t nowhere = 0xffffffff;
	std::vector<std::uint32_t> targets(sites_.size(), nowhere);
	std::vector<bool> points(sites_.size());
	for (const auto &function : functions_) {
		points[function.first] = true;
		auto offset = function.range.start;
		for (auto at = function.first; offset < function.range.end; ++at, offset += 4) {
			const auto target = target_of(at, offset);
			if (!target)
				continue;
			targets[at] = *target;
			sites_[*target].target = true;
			if (sites_[at].kind == Kind::call || *target <= at)
				points[*target] = true;
		}
	}
	std::vector<std::uint32_t> run(sites_.size());
	for (auto function = functions_.rbegin(); function != functions_.rend(); ++function) {
		const auto count = (function->range.end - function->range.start) / 4;
		const bool goes_on = function != functions_.rbegin() &&
			std::prev(function)->range.start == function->range.end;
		for (auto at = function->first + count; at-- > function->first;) {
			const auto flow = flow_of(sites_[at].kind);
			std::uint32_t longest = 0;
			if ((flow == Flow::next || flow == Flow::both) &&
			    (at + 1 < function->first + count || goes_on) && !points[at + 1])
				longest = run[at + 1];
			if ((flow == Flow::jump || flow == Flow::both) && targets[at] != nowhere &&
			    targets[at] > at && !points[targets[at]])
				longest = std::max(longest, run[targets[at]]);
			run[at] = 1 + longest;
		}
	}
	for (std::uint32_t at = 0; at < sites_.size(); ++at)
		if (points[at])
			sites_[at].charge =
				static_cast<std::uint16_t>(std::min(run[at], most_charge));
}

/* What the plan has to know of an instruction. */
Plan::Effect Plan::effect_of(const Site &site)
{
	using What = Effect::What;
	const auto word = site.word;
	const auto rd = word & 31, rn = word >> 5 & 31, rs = word >> 16 & 31;
	const auto simple = [](What what, std::uint32_t writes = 0) {
		Effect effect;
		effect.what = what;
		effect.writes = writes;
		return effect;
	};
	switch (site.kind) {
	case Kind::hint:
		if (word == strip_link)
			return simple(What::other, bit_of(30));
		return simple(has_effect(word) ? What::ends : What::other);
	case Kind::condition_branch:
	case Kind::compare_branch:
	case Kind::test_branch:
		return simple(What::branch);
	case Kind::address:
	case Kind::address_page:
		return simple(What::other, no_zero(bit_of(rd)));
	case Kind::structures:
	case Kind::structures_post:
	case Kind::structure:
	case Kind::structure_post:
		return rn == r31 ? Effect{} : simple(What::probe, bit_of(rn));
	case Kind::system_register:
		if (!is_thread_pointer(word))
			return {};
		return simple(What::other,
			(word & 0x00200000U) != 0 ? no_zero(bit_of(rd)) : 0);
	case Kind::barrier:
	case Kind::clear_exclusive:
		return simple(What::other);
	case Kind::exclusive:
		switch (exclusive_of(word)) {
		case Exclusive::load:
			return simple(What::probe, no_zero(bit_of(rd)));
		case Exclusive::store:
			return simple(What::probe, no_zero(bit_of(rs)));
		case Exclusive::other:
			break;
		}
		return {};
	case Kind::ordered:
		if (rn == r31 || !(is_ordered_load(word) || is_ordered_store(word)))
			return {};
		return simple(What::probe, is_ordered_load(word) ? no_zero(bit_of(rd)) : 0);
	case Kind::atomic:
		return simple(What::probe, no_zero(bit_of(rd) | bit_of(rs)));
	default:
		break;
	}
	if (is_access(site.kind)) {
		const auto access = access_of(site.kind, word);
		if (access.form == Access::Form::literal)
			return simple(What::probe, access.vector || access.prefetch ? 0 :
				no_zero(bit_of(rd)));
		if (access.prefetch)
			return simple(What::other);
		std::uint32_t writes = 0;
		if (access.load && !access.vector)
			writes = no_zero(bit_of(access.rt) |
				(access.pair ? bit_of(access.rt2) : 0));
		if (access.form == Access::Form::index)
			return simple(What::probe, writes);
		auto effect = simple(What::access, writes);
		effect.base = static_cast<std::uint8_t>(access.base);
		effect.load = access.load;
		effect.at = access.form == Access::Form::after ? 0 : access.offset;
		effect.bytes = static_cast<std::int32_t>(access.total);
		if (access.form != Access::Form::offset) {
			effect.change = access.offset;
			effect.writes |= bit_of(access.base);
		}
		return effect;
	}
	const auto fields = fields_of(site.kind, word);
	if (!fields.copied)
		return {};
	auto effect = simple(What::other);
	for (unsigned i = 0; i < fields.count; ++i)
		if (fields.one[i].from == 0)
			effect.writes |= fields.one[i].sp ? bit_of(rd) : no_zero(bit_of(rd));
	if (site.kind == Kind::addsub_imm && (effect.writes & bit_of(r31)) != 0 && rn == r31) {
		const auto amount = static_cast<std::int32_t>(
			(word >> 10 & 0xfff) << ((word >> 22 & 1) != 0 ? 12 : 0));
		effect.what = What::stack;
		effect.change = (word >> 30 & 1) != 0 ? -amount : amount;
	}
	return effect;
}

/* Most accesses of compiled code go to the stack or to a few fields of one object. A
 * stretch of code that is entered only at its start checks the page once. What the accesses
 * after that rely on does not hold where the stretch is entered in its middle or the check
 * fails, so every instruction from the check to its last user exists twice: the second code
 * takes nothing for granted. */
void Plan::plan_function(Function &function)
{
	std::vector<Step> stretch;
	std::uint32_t block = 0;
	const auto close = [&] {
		plan_stretch(stretch, function);
		stretch.clear();
		block = 0;
	};
	auto offset = function.range.start;
	for (auto at = function.first; offset < function.range.end; ++at, offset += 4) {
		const auto &site = sites_[at];
		if (site.target || site.charge != 0 || offset % page_size == 0)
			close();
		const auto effect = effect_of(site);
		if (effect.what == Effect::What::ends) {
			close();
			continue;
		}
		stretch.push_back({at, block, effect});
		if (effect.what == Effect::What::branch)
			++block;
	}
	close();
}

void Plan::plan_stretch(const std::vector<Step> &stretch, Function &function)
{
	if (stretch.empty())
		return;
	Spans spans;
	plan_stack(stretch, spans);
	plan_bases(stretch, spans);
	/* An access that no check covers makes its own. */
	for (std::uint32_t at = 0; at < stretch.size(); ++at)
		if ((stretch[at].effect.what == Effect::What::access ||
		     stretch[at].effect.what == Effect::What::probe) &&
		    facts_[stretch[at].site].what == Fact::What::none)
			spans.emplace_back(at, at);
	std::sort(spans.begin(), spans.end());
	const auto offset_of = [&](std::uint32_t site) {
		return function.range.start + 4 * (site - function.first);
	};
	for (std::size_t at = 0; at < spans.size();) {
		auto [first, last] = spans[at++];
		while (at < spans.size() && spans[at].first <= last)
			last = std::max(last, spans[at++].second);
		for (auto site = stretch[first].site; site <= stretch[last].site; ++site) {
			sites_[site].twin = true;
			sites_[site].inner = sites_[site].inner || site != stretch[first].site;
		}
		function.regions.push_back({offset_of(stretch[first].site),
			offset_of(stretch[last].site)});
	}
}

void Plan::plan_stack(const std::vector<Step> &stretch, Spans &spans)
{
	bool open = false;
	std::uint32_t lead = 0, last = 0;
	std::int32_t low = 0, high = 0, moved = 0;
	const auto close = [&] {
		if (open) {
			auto &fact = facts_[stretch[lead].site];
			fact.lead = true;
			fact.low = low;
			fact.high = high;
			spans.emplace_back(lead, last);
		}
		open = false;
	};
	for (std::uint32_t at = 0; at < stretch.size(); ++at) {
		const auto &effect = stretch[at].effect;
		std::int32_t first = 0, end = 0;
		if (effect.what == Effect::What::stack) {
			first = effect.change;
			end = effect.change + 1;
		} else if (effect.what == Effect::What::access && effect.base == r31) {
			first = std::min(effect.at, effect.change);
			end = std::max(effect.at + effect.bytes, effect.change + 1);
		} else {
			if ((effect.writes & bit_of(r31)) != 0)
				close();
			continue;
		}
		if (effect.change % 16 != 0 || end - first > fact_span ||
		    std::abs(first) > fact_span || end > fact_span) {
			if (effect.change != 0)
				close();
			continue;
		}
		if (open && (at - last > fact_gap ||
			    std::max(high, moved + end) - std::min(low, moved + first) >
				    fact_span))
			close();
		if (!open) {
			open = true;
			lead = at;
			low = first;
			high = end;
			moved = 0;
		}
		low = std::min(low, moved + first);
		high = std::max(high, moved + end);
		moved += effect.change;
		last = at;
		facts_[stretch[at].site] = {Fact::What::stack};
	}
	close();
}

void Plan::plan_bases(const std::vector<Step> &stretch, Spans &spans)
{
	std::vector<Group> groups;
	std::array<std::vector<Member>, 32> open;
	const auto close = [&](unsigned base) {
		auto &members = open[base];
		/* A store after a branch may never run, and its page may be one that is only
		 * read. */
		const bool write = std::any_of(members.begin(), members.end(),
			[&](const Member &member) {
				return !member.load && member.block == members.front().block;
			});
		if (!write)
			std::erase_if(members, [](const Member &member) { return !member.load; });
		if (members.size() > 1)
			groups.push_back({write, std::move(members)});
		members.clear();
	};
	for (std::uint32_t at = 0; at < stretch.size(); ++at) {
		const auto &effect = stretch[at].effect;
		if (effect.what == Effect::What::access && effect.base != r31 &&
		    effect.change == 0) {
			auto &members = open[effect.base];
			const Member member{at, stretch[at].block, effect.at,
				effect.at + effect.bytes, effect.load, stretch[at].site};
			if (!members.empty()) {
				auto low = member.low, high = member.high;
				for (const auto &other : members) {
					low = std::min(low, other.low);
					high = std::max(high, other.high);
				}
				if (at - members.back().at > fact_gap || high - low > fact_span)
					close(effect.base);
			}
			if (std::abs(member.low) <= fact_span * 2 - 32)
				members.push_back(member);
		}
		for (unsigned guest = 0; guest < r31; ++guest)
			if ((effect.writes & bit_of(guest)) != 0 && !open[guest].empty())
				close(guest);
	}
	for (unsigned guest = 0; guest < r31; ++guest)
		if (!open[guest].empty())
			close(guest);
	give_bases(std::move(groups), spans);
}

/* host_base serves one group at a time: the longest first. */
void Plan::give_bases(std::vector<Group> groups, Spans &spans)
{
	Spans taken;
	while (!groups.empty()) {
		const auto best = std::min_element(groups.begin(), groups.end(),
			[](const Group &a, const Group &b) {
				if (a.members.size() != b.members.size())
					return a.members.size() > b.members.size();
				return a.members.front().at < b.members.front().at;
			});
		const auto group = std::move(*best);
		groups.erase(best);
		std::vector<std::vector<Member>> pieces(1);
		for (const auto &member : group.members) {
			const bool inside = std::any_of(taken.begin(), taken.end(),
				[&](const auto &span) {
					return span.first <= member.at && member.at <= span.second;
				});
			if (inside || (!pieces.back().empty() &&
				    std::any_of(taken.begin(), taken.end(), [&](const auto &span) {
					    return pieces.back().back().at < span.first &&
						    span.first < member.at;
				    })))
				pieces.emplace_back();
			if (!inside)
				pieces.back().push_back(member);
		}
		std::erase_if(pieces, [](const auto &piece) { return piece.size() < 2; });
		if (pieces.size() != 1 || pieces[0].size() != group.members.size()) {
			for (auto &piece : pieces) {
				const bool stores = std::any_of(piece.begin(), piece.end(),
					[&](const Member &member) {
						return !member.load &&
							member.block == piece.front().block;
					});
				if (!stores)
					std::erase_if(piece,
						[](const Member &member) { return !member.load; });
				if (piece.size() > 1)
					groups.push_back({stores, std::move(piece)});
			}
			continue;
		}
		const auto &members = group.members;
		Fact lead{Fact::What::base, true, group.write, members[0].low, members[0].high};
		for (const auto &member : members) {
			lead.low = std::min(lead.low, member.low);
			lead.high = std::max(lead.high, member.high);
			facts_[member.site] = {Fact::What::base};
		}
		facts_[members[0].site] = lead;
		taken.emplace_back(members.front().at, members.back().at);
	}
	spans.insert(spans.end(), taken.begin(), taken.end());
}

} // namespace ouncarium::convert

// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/beat.hpp"

#include "uml_ounce_host.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <utility>

namespace ouncarium::beat {
namespace {

using Time = unsigned long long;
constexpr double ms = 1e6;

/* Televisions have 59.94 Hz too. */
constexpr double usual_period = 1e9 / 60, period_range = 0.03 * ms;
/* What is further off than this is another beat: the console went into the dock, or slept. */
constexpr double stranger = 2 * ms;
/* Pictures of Android's that are only watched at first, for the log to compare with. */
constexpr unsigned watched_only = 250;
/* How far ahead of the refresh Android's beat is, or behind it: Android has its picture ready
 * some time before its beat. The less, the sooner a picture is seen. So it gets less till one
 * comes too late, then more, and stays there for a while. A program that draws less often than
 * the screen shows is late by itself, and no lead helps it. */
constexpr double first_lead = 5 * ms, least_lead = -6 * ms, most_lead = 8 * ms;
/* No step of the timer is longer: Android takes that for the clock's usual unrest. */
constexpr double most_step = 0.1 * ms;
/* So many pictures at every refresh, and a late one after them is worth more lead. */
constexpr unsigned steady_enough = 3;

struct Counts final {
	unsigned shown{}, after_one{}, after_two{}, after_more{}, late{};
	double waited{};
	unsigned steps{};
	double off{};
};

struct State final {
	std::mutex mutex;

	/* The picture on the screen, or on its way there. */
	bool has_picture{};
	std::uint32_t counter{};
	std::uint64_t end{};
	/* The one before leaves when that one gets on the screen. */
	bool waits{};
	std::uint64_t before_end{};
	Time given{}, not_yet{};

	/* One refresh, and the time to the next. */
	bool known{};
	Time refresh{};
	double period{usual_period};
	unsigned strangers{};
	Time last_shown{};

	bool android{}, follows{};
	unsigned watched{};
	double lead{first_lead}, enough{least_lead};
	/* How far ahead it really is, from minus half a refresh to half a one. */
	double ahead{};
	bool was_late{};
	/* Pictures in a row that came one refresh after the last. */
	unsigned steady{};
	Time lead_changed{}, enough_changed{};

	Counts counts;
	std::string ready;
};

State &state()
{
	[[clang::no_destroy]] static State made;
	return made;
}

/* For readings of the many counters that are not this one. */
constexpr std::uint64_t nothing = ~std::uint64_t{};
std::atomic<std::uint64_t> awaited{nothing};

double between(Time from, Time to)
{
	return static_cast<double>(static_cast<long long>(to - from));
}

Time later(Time time, double by)
{
	return time + static_cast<Time>(std::llround(by));
}

/* A picture got on the screen after `from` and not after `to`. False when that does not say
 * at which refresh. */
bool learn(State &all, Time from, Time to)
{
	const Time middle = from + (to - from) / 2;
	const bool narrow = between(from, to) < 3 * ms;
	if (!all.known) {
		if (narrow) {
			all.refresh = middle;
			all.known = true;
			all.last_shown = 0;
		}
		return false;
	}
	/* The first refresh after `from`, and how far the picture's is from the nearest. */
	const Time next = later(all.refresh,
		std::ceil(between(all.refresh, from) / all.period) * all.period);
	double error = 0;
	Time place = next;
	if (between(next, to) >= 0) {
		if (between(next, to) >= all.period)
			return false;
	} else {
		const double early = between(to, next), late = all.period - between(from, next);
		error = early < late ? -early : late;
		if (late <= early)
			place = later(next, -all.period);
	}
	if (std::abs(error) > stranger) {
		if (++all.strangers == 3 && narrow) {
			all.refresh = middle;
			all.last_shown = 0;
		}
		if (all.strangers >= 3)
			all.strangers = 0;
		return false;
	}
	all.strangers = 0;
	all.refresh = later(place, error / 2);
	all.period = std::clamp(all.period + error / 200, usual_period - period_range,
		usual_period + period_range);
	return true;
}

void change_lead(State &all, bool too_late, Time now)
{
	/* It is still on its way there. */
	if (std::abs(std::remainder(all.lead - all.ahead, all.period)) > 1 * ms)
		return;
	const double since = between(all.lead_changed, now);
	if (too_late && since > 250 * ms) {
		all.lead = all.enough = std::min(all.lead + 1 * ms, most_lead);
		all.enough_changed = all.lead_changed = now;
		return;
	}
	if (between(all.enough_changed, now) > 10'000 * ms) {
		all.enough = std::max(all.enough - 0.5 * ms, least_lead);
		all.enough_changed = now;
	}
	if (since > 2'000 * ms && all.lead > all.enough) {
		all.lead = std::max(all.lead - 0.25 * ms, all.enough);
		all.lead_changed = now;
	}
}

void shown(State &all, Time from, Time to)
{
	if (!learn(all, from, to))
		return;
	auto &counts = all.counts;
	const double waited = between(all.given, all.refresh);
	/* It was ready before a tick of Android's, and is meant for the refresh that belongs to that
	 * tick. After a late one the next have to wait for it, till Android leaves one out. */
	const bool late = waited > all.period + all.ahead;
	const bool first_late = !std::exchange(all.was_late, late) && late;
	++counts.shown;
	counts.waited += waited;
	counts.late += late ? 1U : 0U;
	const bool was_steady = all.steady >= steady_enough;
	if (all.last_shown != 0) {
		const auto refreshes = std::llround(between(all.last_shown, all.refresh) / all.period);
		/* After longer there was nothing to draw. */
		all.steady = refreshes <= 1 ? all.steady + 1 : 0;
		if (refreshes <= 1)
			++counts.after_one;
		else if (refreshes == 2)
			++counts.after_two;
		else if (refreshes < 10)
			++counts.after_more;
	}
	all.last_shown = all.refresh;
	if (all.follows)
		change_lead(all, first_late && was_steady, to);
	else if (all.android)
		++all.watched;
}

std::string line(const State &all)
{
	const auto &counts = all.counts;
	if (counts.shown == 0)
		return {};
	char text[320], beat[96] = "Android's beat is its own";
	if (all.follows)
		(void)std::snprintf(beat, sizeof(beat), "Android's beat is %+.1f ms ahead, %.2f ms off",
			all.lead / ms, counts.steps == 0 ? 0 : counts.off / counts.steps / ms);
	(void)std::snprintf(text, sizeof(text), "screen: %.3f Hz; %u pictures, one refresh after "
		"the last %u, two %u, more %u; too late for a refresh %u; %.1f ms till it is seen; %s\n",
		1e9 / all.period, counts.shown, counts.after_one, counts.after_two, counts.after_more,
		counts.late, counts.waited / counts.shown / ms, beat);
	return text;
}

/* How much later than planned the timer's next tick should come. */
double step(State &all, double until, Time now)
{
	if (!all.android) {
		all.android = true;
		all.counts = {};
	}
	if (!all.known)
		return 0;
	all.ahead = -std::remainder(between(all.refresh, now) + until, all.period);
	if (!all.follows && all.watched < watched_only)
		return 0;
	if (!all.follows) {
		all.ready += line(all);
		all.counts = {};
		all.follows = true;
		all.lead_changed = all.enough_changed = now;
	}
	const double off = std::remainder(all.lead - all.ahead, all.period);
	++all.counts.steps;
	all.counts.off += std::abs(off);
	return -std::clamp(off / 16, -most_step, most_step);
}

} // namespace

void picture(std::uint32_t counter, std::uint64_t end, unsigned long long now)
{
	auto &all = state();
	const std::lock_guard lock{all.mutex};
	all.waits = all.has_picture && all.counter == counter && end > all.end;
	all.before_end = all.end;
	all.given = all.not_yet = now;
	all.has_picture = true;
	all.counter = counter;
	all.end = end;
	awaited.store(all.waits ? counter : nothing, std::memory_order_relaxed);
}

bool waits_for(std::uint32_t counter) noexcept
{
	return awaited.load(std::memory_order_relaxed) == counter;
}

void reading(std::uint32_t counter, std::uint64_t value, unsigned long long before,
	unsigned long long after)
{
	auto &all = state();
	const std::lock_guard lock{all.mutex};
	/* One that began before the picture was there says nothing about it. */
	if (!all.waits || counter != all.counter || before < all.given)
		return;
	if (value < all.before_end) {
		all.not_yet = std::max(all.not_yet, before);
		return;
	}
	all.waits = false;
	awaited.store(nothing, std::memory_order_relaxed);
	if (after > all.not_yet)
		shown(all, all.not_yet, after);
}

std::string describe()
{
	auto &all = state();
	const std::lock_guard lock{all.mutex};
	auto text = std::exchange(all.ready, {}) + line(all);
	all.counts = {};
	return text;
}

} // namespace ouncarium::beat

extern "C" long long ounce_screen_step(long long until)
{
	auto &all = ouncarium::beat::state();
	const std::lock_guard lock{all.mutex};
	return std::llround(ouncarium::beat::step(all, static_cast<double>(until),
		ounce_monotonic_ns()));
}

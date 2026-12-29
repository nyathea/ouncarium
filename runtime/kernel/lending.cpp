// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/lending.hpp"

#include "uml_ounce_host.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>

namespace ouncarium::lending {
namespace {

constexpr std::size_t grain = std::size_t{64} << 10;
/* What the driver usually asks for. */
constexpr std::size_t usual_block = std::size_t{16} << 20;
/* A running program often wants what it gave back again, and Linux may take seconds to clear as
 * much once more. So of blocks of the usual size this much stays, once there is so much more than
 * that. */
constexpr std::size_t kept_while_used = std::size_t{64} << 20, too_much = std::size_t{32} << 20;
/* Until settle() finds that nobody took any for so long. Then one block stays. */
constexpr unsigned long long idle_ns = 60'000'000'000;
/* Who asks again so soon is loading, and wants more. */
constexpr unsigned long long loading_ns = 2'000'000'000;
constexpr auto longest_wait = std::chrono::seconds{3};
/* After Linux had none. */
constexpr unsigned long long pause_ns = 1'000'000'000;

struct State final {
	std::mutex mutex;
	std::condition_variable answered;
	std::span<std::byte> ram;
	std::size_t area{};
	int interrupt[2]{-1, -1};
	bool stopped{};
	std::deque<ounce_loan> requests;
	/* Requests that Linux has not answered. */
	unsigned open{};
	unsigned long long refused_at{}, taken_at{}, asked_at{};
	std::size_t most_kept{};
	/* By their distance from the start of RAM: where each begins, and its size. */
	std::map<std::size_t, std::size_t> free, used;
	std::size_t lent{}, most_lent{}, free_bytes{};
	unsigned loans{}, refusals{}, waits{};
	double longest{}, sum{};
};

State &state()
{
	[[clang::no_destroy]] static State made;
	return made;
}

constexpr std::size_t up(std::size_t bytes, std::size_t to)
{
	return (bytes + to - 1) / to * to;
}

void wake_linux(State &all)
{
	const char byte = 1;
	(void)ounce_write(all.interrupt[1], &byte, 1);
}

void add_free(State &all, std::size_t start, std::size_t bytes)
{
	all.free_bytes += bytes;
	auto entry = all.free.emplace(start, bytes).first;
	if (const auto next = std::next(entry);
	    next != all.free.end() && start + bytes == next->first) {
		entry->second += next->second;
		all.free.erase(next);
	}
	if (entry != all.free.begin())
		if (const auto before = std::prev(entry); before->first + before->second == start) {
			before->second += entry->second;
			all.free.erase(entry);
		}
}

/* What is free in blocks of the usual size. */
std::size_t in_blocks(const State &all)
{
	std::size_t sum = 0;
	for (const auto &[start, bytes] : all.free)
		sum += bytes / usual_block * usual_block;
	return sum;
}

/* Gives Linux whole pieces back, but for blocks of the usual size up to `keep` bytes. What is free
 * in smaller parts between used memory goes back only with `parts`. */
void trim(State &all, std::size_t keep, bool parts)
{
	bool any = false;
	for (auto entry = all.free.begin(); entry != all.free.end();) {
		const auto [start, bytes] = *entry;
		const std::size_t stays = std::min(bytes / usual_block * usual_block, keep);
		const std::size_t first = up(start + stays, piece), end = (start + bytes) / piece * piece;
		keep -= stays;
		if (first >= end || (bytes < usual_block && !parts)) {
			++entry;
			continue;
		}
		const std::size_t back = end - first;
		entry = all.free.erase(entry);
		all.free_bytes -= back;
		all.lent -= back;
		if (first > start)
			all.free.emplace(start, first - start);
		if (first + back < start + bytes)
			entry = all.free.emplace(first + back, start + bytes - first - back).first;
		all.requests.push_back({.start = first, .bytes = back, .least = 0, .back = 1});
		any = true;
	}
	if (any)
		wake_linux(all);
}

bool may_ask(const State &all, std::size_t bytes)
{
	return all.open == 0 && !all.stopped && all.interrupt[1] >= 0 && bytes <= all.area &&
		(all.refused_at == 0 || ounce_monotonic_ns() - all.refused_at >= pause_ns);
}

void ask(State &all, std::size_t bytes, std::size_t least)
{
	const auto now = ounce_monotonic_ns();
	const bool is_loading = all.asked_at != 0 && now - all.asked_at < loading_ns;
	const std::size_t more = !is_loading ? 0 :
		std::clamp(all.lent / 2 / piece * piece, 4 * piece, 16 * piece);
	all.asked_at = now;
	all.requests.push_back({.start = 0, .bytes = std::max(more, bytes), .least = least,
		.back = 0});
	++all.open;
	wake_linux(all);
}

bool has(const State &all, std::size_t bytes, bool one_block)
{
	std::size_t pieces = 0;
	for (const auto &[start, size] : all.free) {
		if (one_block && size >= bytes)
			return true;
		const std::size_t first = up(start, piece), end = (start + size) / piece * piece;
		pieces += end > first ? end - first : 0;
	}
	return !one_block && pieces >= bytes;
}

} // namespace

void allow(std::size_t bytes) noexcept
{
	state().area = bytes / piece * piece;
}

void set_ram(std::span<std::byte> ram) noexcept
{
	state().ram = ram;
}

void stop() noexcept
{
	State &all = state();
	const std::lock_guard lock{all.mutex};
	all.stopped = true;
	all.answered.notify_all();
}

bool prepare(std::size_t bytes, bool one_block)
{
	State &all = state();
	bytes = one_block ? up(bytes, grain) : up(bytes, piece);
	std::unique_lock lock{all.mutex};
	all.most_kept = kept_while_used;
	const auto start = ounce_monotonic_ns();
	const auto deadline = std::chrono::steady_clock::now() + longest_wait;
	while (!has(all, bytes, one_block)) {
		if (all.interrupt[1] < 0 || all.stopped || bytes > all.area ||
		    (all.refused_at != 0 && ounce_monotonic_ns() - all.refused_at < pause_ns))
			return false;
		if (all.open == 0) {
			const std::size_t least = one_block ? up(bytes, piece) : piece;
			ask(all, one_block || bytes <= all.free_bytes ? least :
				up(bytes - all.free_bytes, piece), least);
		}
		if (all.answered.wait_until(lock, deadline) == std::cv_status::timeout &&
		    !has(all, bytes, one_block)) {
			(void)std::fprintf(stderr, "lending: Linux does not answer\n");
			all.refused_at = ounce_monotonic_ns();
			return false;
		}
	}
	const double time = static_cast<double>(ounce_monotonic_ns() - start) / 1e6;
	all.waits += time >= 1 ? 1 : 0;
	all.longest = std::max(all.longest, time);
	all.sum += time;
	return true;
}

void expect(std::size_t bytes) noexcept
{
	State &all = state();
	bytes = up(bytes, piece);
	const std::lock_guard lock{all.mutex};
	all.most_kept = kept_while_used;
	if (!has(all, bytes, true) && may_ask(all, bytes))
		ask(all, bytes, bytes);
}

std::byte *take(std::size_t bytes) noexcept
{
	State &all = state();
	bytes = up(bytes, grain);
	const std::lock_guard lock{all.mutex};
	/* The smallest that is large enough: large ones are rare. */
	auto best = all.free.end();
	for (auto entry = all.free.begin(); entry != all.free.end(); ++entry)
		if (entry->second >= bytes && (best == all.free.end() || entry->second < best->second))
			best = entry;
	if (bytes == 0 || best == all.free.end())
		return nullptr;
	all.taken_at = ounce_monotonic_ns();
	const auto [start, room] = *best;
	all.free.erase(best);
	if (room > bytes)
		all.free.emplace(start + bytes, room - bytes);
	all.free_bytes -= bytes;
	all.used.emplace(start, bytes);
	/* The last block of the usual size is gone. Linux may take seconds to clear the next while
	 * it writes much to the disk, so it begins now, and not when a picture waits for it. */
	if (all.most_kept != 0 && may_ask(all, all.lent + usual_block) && !has(all, usual_block, true))
		ask(all, usual_block, usual_block);
	return all.ram.data() + start;
}

bool give(void *memory) noexcept
{
	State &all = state();
	const auto distance = distance_in_ram(memory, 1);
	if (distance < 0)
		return false;
	const std::lock_guard lock{all.mutex};
	const auto entry = all.used.find(static_cast<std::size_t>(distance));
	if (entry == all.used.end())
		return false;
	const std::size_t bytes = entry->second;
	all.used.erase(entry);
	add_free(all, static_cast<std::size_t>(distance), bytes);
	if (all.most_kept == 0)
		trim(all, 0, true);
	else if (in_blocks(all) > all.most_kept + too_much)
		trim(all, all.most_kept, false);
	return true;
}

bool is_lent(const void *memory) noexcept
{
	State &all = state();
	const auto distance = distance_in_ram(memory, 1);
	if (distance < 0)
		return false;
	const auto place = static_cast<std::size_t>(distance);
	const std::lock_guard lock{all.mutex};
	auto entry = all.used.upper_bound(place);
	return entry != all.used.begin() && place - std::prev(entry)->first < std::prev(entry)->second;
}

std::int64_t distance_in_ram(const void *memory, std::size_t bytes) noexcept
{
	const auto ram = state().ram;
	const auto start = reinterpret_cast<std::uintptr_t>(ram.data());
	const auto place = reinterpret_cast<std::uintptr_t>(memory);
	if (ram.empty() || place < start || place - start >= ram.size() ||
	    bytes > ram.size() - (place - start))
		return -1;
	return static_cast<std::int64_t>(place - start);
}

void return_all() noexcept
{
	State &all = state();
	const std::lock_guard lock{all.mutex};
	all.most_kept = 0;
	trim(all, 0, true);
}

void settle() noexcept
{
	State &all = state();
	const std::lock_guard lock{all.mutex};
	if (all.free_bytes > usual_block && all.open == 0 &&
	    ounce_monotonic_ns() - all.taken_at >= idle_ns)
		trim(all, usual_block, true);
}

bool in_use() noexcept
{
	State &all = state();
	const std::lock_guard lock{all.mutex};
	return !all.used.empty();
}

std::size_t lent() noexcept
{
	State &all = state();
	const std::lock_guard lock{all.mutex};
	return all.lent;
}

std::string describe()
{
	State &all = state();
	const std::lock_guard lock{all.mutex};
	if (all.loans == 0 && all.refusals == 0)
		return {};
	char text[220];
	(void)std::snprintf(text, sizeof(text),
		"lending: %zu MiB of Linux's RAM are with the GPU, %zu of them free; %zu at the most, "
		"%u loans, %u refused, waited %u times, %.0f ms in all, %.0f at the longest",
		all.lent >> 20, all.free_bytes >> 20, all.most_lent >> 20, all.loans, all.refusals,
		all.waits, all.sum, all.longest);
	return text;
}

} // namespace ouncarium::lending

extern "C" {

unsigned long long ounce_lend_area(void)
{
	return ouncarium::lending::state().area;
}

int ounce_lender(void)
{
	auto &all = ouncarium::lending::state();
	const std::lock_guard lock{all.mutex};
	if (const int error = ounce_pipe(all.interrupt); error < 0)
		return error;
	(void)ounce_nonblocking(all.interrupt[0], 1);
	(void)ounce_nonblocking(all.interrupt[1], 1);
	return all.interrupt[0];
}

int ounce_lend_next(struct ounce_loan *loan)
{
	auto &all = ouncarium::lending::state();
	const std::lock_guard lock{all.mutex};
	if (all.requests.empty())
		return 0;
	*loan = all.requests.front();
	all.requests.pop_front();
	return 1;
}

void ounce_lend_done(unsigned long long start, unsigned long long bytes)
{
	auto &all = ouncarium::lending::state();
	const std::lock_guard lock{all.mutex};
	--all.open;
	if (bytes == 0) {
		++all.refusals;
		all.refused_at = ounce_monotonic_ns();
	} else {
		++all.loans;
		all.refused_at = 0;
		all.lent += bytes;
		all.most_lent = std::max(all.most_lent, all.lent);
		ouncarium::lending::add_free(all, start, bytes);
	}
	all.answered.notify_all();
}

} // extern "C"

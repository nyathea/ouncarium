// SPDX-License-Identifier: GPL-2.0-or-later
/* Translated code on its way to where it can run.
 *
 * On the console, making code executable is a request to another process, and it
 * takes as long as the guest needs for some ten thousand instructions. So the
 * JIT does not wait for it: it hands the code to a thread of its own, which
 * sends all that has come up in one request, and the guest goes on in the
 * interpreter (tiered_engine.cpp) until the code is there.
 *
 * Everything is sent in the order in which it was handed over, and always as the
 * staging buffer has it at that moment. So whoever writes to the staging buffer
 * must hand the place over afterwards, and may run what is there once its ticket
 * is done. */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <span>

namespace ouncarium::code {

struct Range final {
	std::uint64_t offset;
	std::uint64_t size;
};

/* The number of a hand-over. 0 is always done. */
using Ticket = std::uint64_t;

/* What one executor has handed over and not waited for. */
struct Account final {
	/* The last code or link of it. */
	Ticket last{};
	/* The last word that must be in place before any more of the executor's
	 * code runs: a link that was taken back. */
	Ticket barrier{};
	/* Up to where this executor's thread has seen all that is done. */
	Ticket seen{};
};

/* While it lives, what this thread writes is handed over and not waited for. */
class Later final {
public:
	explicit Later(Account *account) noexcept;
	~Later();
	Later(const Later &) = delete;
	Later &operator=(const Later &) = delete;

private:
	Account *before_;
};

/* Sends the ranges to where they can run; the host's part. */
using Send = void (*)(std::span<const Range> ranges);

/* Code at `offset` of the staging buffer is new. A `link` is a branch to other
 * code of the same executor, in a place whose old content is as correct. */
void hand_over(
	std::uint64_t offset, std::size_t size, bool link, Send send) noexcept;

namespace detail {
extern std::atomic<Ticket> done;
void wait(Ticket ticket) noexcept;
} // namespace detail

/* Whether the executor's thread may run what the ticket stands for. */
[[nodiscard]] inline bool ready(Account &account, Ticket ticket) noexcept
{
	if (ticket <= account.seen) [[likely]]
		return true;
	const auto done = detail::done.load(std::memory_order_acquire);
	if (ticket > done)
		return false;
	/* The instructions were made visible by another core. */
	asm volatile("isb");
	account.seen = done;
	return true;
}

inline void settle(Account &account, Ticket ticket) noexcept
{
	if (ready(account, ticket)) [[likely]]
		return;
	detail::wait(ticket);
	(void)ready(account, ticket);
}

/* Sends what is left and ends the thread. The next hand-over that need not be
 * waited for starts another. No executor may be running. */
void stop() noexcept;

struct Use final {
	std::uint64_t waits;
	std::uint64_t wait_nanoseconds;
	/* What went to the host in the background, and what was in it. */
	std::uint64_t requests;
	std::uint64_t codes;
	std::uint64_t links;
};
[[nodiscard]] Use use() noexcept;

} // namespace ouncarium::code

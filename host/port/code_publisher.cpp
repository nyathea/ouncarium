// SPDX-License-Identifier: GPL-2.0-or-later
#include "host/port/code_publisher.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace ouncarium::code {

namespace detail {
std::atomic<Ticket> done;
} // namespace detail

namespace {

/* For one request. Those who wait for the first of it wait for all of it. */
constexpr std::size_t most_ranges = 256;
/* Links alone are worth no request at once: the code runs without them. */
constexpr auto links_wait = std::chrono::milliseconds{1};
constexpr std::size_t enough_links = 64;
/* From one request to the next, unless a CPU waits for it. */
constexpr std::chrono::milliseconds pace{5};

std::atomic<std::uint64_t> requests;
std::atomic<std::uint64_t> codes;
std::atomic<std::uint64_t> links;

std::atomic<std::uint64_t> waits;
std::atomic<std::uint64_t> wait_nanoseconds;

thread_local Account *current;

class Publisher final {
public:
	[[nodiscard]] bool started() const noexcept
	{
		return started_.load(std::memory_order_acquire);
	}

	Ticket add(Range range, bool urgent, Send send)
	{
		std::unique_lock lock{mutex_};
		if (!started()) {
			send_ = send;
			ending_ = false;
			thread_ = std::thread{[this] { run(); }};
			started_.store(true, std::memory_order_release);
		}
		waiting_.push_back(range);
		(urgent ? codes : links).fetch_add(1, std::memory_order_relaxed);
		const bool was_urgent = urgent_;
		urgent_ = urgent_ || urgent || waiting_.size() >= enough_links;
		const auto ticket = ++handed_over_;
		/* It looks again by itself after a request. */
		const bool wake = asleep_ && (waiting_.size() == 1 ||
			urgent_ != was_urgent || waiting_.size() == most_ranges);
		lock.unlock();
		if (wake)
			work_.notify_one();
		return ticket;
	}

	void wait(Ticket ticket)
	{
		std::unique_lock lock{mutex_};
		if (detail::done.load(std::memory_order_relaxed) < ticket &&
		    needed_ < ticket) {
			needed_ = ticket;
			work_.notify_one();
		}
		++sleepers_;
		finished_.wait(lock, [&] {
			return detail::done.load(std::memory_order_relaxed) >= ticket;
		});
		--sleepers_;
	}

	void stop()
	{
		if (!started())
			return;
		{
			const std::lock_guard lock{mutex_};
			ending_ = true;
		}
		work_.notify_one();
		thread_.join();
		started_.store(false, std::memory_order_release);
	}

private:
	void run()
	{
		using Clock = std::chrono::steady_clock;
		std::array<Range, most_ranges> now;
		Clock::time_point sent{};
		std::unique_lock lock{mutex_};
		for (;;) {
			asleep_ = true;
			work_.wait(lock, [&] { return !waiting_.empty() || ending_; });
			const auto first = Clock::now();
			while (!ending_ && waiting_.size() < most_ranges &&
				needed_ <= detail::done.load(std::memory_order_relaxed)) {
				Clock::time_point due = sent + pace;
				if (!urgent_)
					due = std::max<Clock::time_point>(due, first + links_wait);
				if (Clock::now() >= due)
					break;
				(void)work_.wait_until(lock, due);
			}
			asleep_ = false;
			if (waiting_.empty())
				return;
			const auto count = std::min(waiting_.size(), now.size());
			std::copy_n(waiting_.begin(), count, now.begin());
			waiting_.erase(waiting_.begin(),
				waiting_.begin() + static_cast<std::ptrdiff_t>(count));
			/* The rest may hold code, and says so no more. */
			urgent_ = !waiting_.empty();
			lock.unlock();
			sent = Clock::now();
			send_({now.data(), count});
			requests.fetch_add(1, std::memory_order_relaxed);
			lock.lock();
			detail::done.fetch_add(count, std::memory_order_release);
			if (sleepers_ != 0)
				finished_.notify_all();
		}
	}

	std::mutex mutex_;
	std::condition_variable work_;
	std::condition_variable finished_;
	std::vector<Range> waiting_;
	std::thread thread_;
	std::atomic<bool> started_{};
	Send send_{};
	Ticket handed_over_{};
	/* The last one that a CPU waits, or waited, for. */
	Ticket needed_{};
	unsigned sleepers_{};
	bool urgent_{};
	bool asleep_{};
	bool ending_{};
};

[[nodiscard]] Publisher &publisher() noexcept
{
	[[clang::no_destroy]] static Publisher instance;
	return instance;
}

} // namespace

namespace detail {

void wait(Ticket ticket) noexcept
{
	const auto start = std::chrono::steady_clock::now();
	publisher().wait(ticket);
	waits.fetch_add(1, std::memory_order_relaxed);
	wait_nanoseconds.fetch_add(
		static_cast<std::uint64_t>(std::chrono::nanoseconds{
			std::chrono::steady_clock::now() - start}.count()),
		std::memory_order_relaxed);
}

} // namespace detail

Later::Later(Account *account) noexcept : before_{current}
{
	current = account;
}

Later::~Later()
{
	current = before_;
}

void hand_over(
	std::uint64_t offset, std::size_t size, bool link, Send send) noexcept
{
	const Range range{offset, size};
	if (current == nullptr) {
		/* Once there is a queue, nothing may overtake it: an old request for
		 * the same place would put back what was there. */
		if (publisher().started())
			detail::wait(publisher().add(range, true, send));
		else
			send({&range, 1});
		asm volatile("isb");
		return;
	}
	const auto ticket = publisher().add(range, !link, send);
	current->last = ticket;
	if (size == sizeof(std::uint32_t) && !link)
		current->barrier = ticket;
}

void stop() noexcept
{
	publisher().stop();
}

Use use() noexcept
{
	return {.waits = waits.load(std::memory_order_relaxed),
		.wait_nanoseconds = wait_nanoseconds.load(std::memory_order_relaxed),
		.requests = requests.load(std::memory_order_relaxed),
		.codes = codes.load(std::memory_order_relaxed),
		.links = links.load(std::memory_order_relaxed)};
}

} // namespace ouncarium::code

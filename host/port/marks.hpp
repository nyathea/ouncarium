// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstdint>

/* What each guest CPU's thread is busy with, for the profile (apps/boot/profile.hpp). The
 * console does not let a program read its own threads' registers, so they say it. */
namespace ouncarium {

enum class Doing : std::uint8_t {
	kernel,       /* Linux, and all that it calls */
	engine,       /* the engine, between the others */
	ahead,        /* code made ahead of time */
	translated,   /* the JIT's code */
	interpreting,
	building,     /* the interpreter's form of new code */
	translating,  /* the JIT's */
	links,        /* taking links between translated code back */
	finding,      /* where code made ahead of time goes on */
	binding,      /* which such code a page of a program is */
	refilling,    /* an address that code made ahead of time did not have at hand */
	mapping,      /* the kernel's changes to what is mapped */
	dispatching,  /* from one piece of the JIT's code to the next */
	atomics,      /* the atomic instructions that the JIT's code does not do itself */
	count,
};

/* How often something came up, for the log. */
enum class Count : std::uint8_t {
	dispatches,  /* of the engine, to any code */
	changes,     /* from the interpreter's side to the JIT and back */
	atomics,     /* as Doing::atomics */
	tables_kept, /* changes to another program whose table of addresses was still there */
	tables_new,  /* and to one that has to fill it again */
	thrown_away, /* all of the JIT's code on one CPU, for want of room */
	impatient,   /* returns to the engine while store-exclusives go by the value */
	count,
};

struct alignas(64) Mark final {
	std::atomic<Doing> doing{};
	/* Only the CPU's own thread writes them. */
	std::atomic<std::uint64_t> counts[static_cast<unsigned>(Count::count)]{};
};
inline constinit Mark marks[8]{};
inline constinit thread_local Mark *own_mark = nullptr;

/* Why the engine could not go on with a program, for the log. */
inline constinit thread_local const char *trouble = nullptr;

inline void count(Count what) noexcept
{
	if (own_mark == nullptr)
		return;
	auto &counter = own_mark->counts[static_cast<unsigned>(what)];
	counter.store(counter.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
}

/* On all CPUs together. */
[[nodiscard]] inline std::uint64_t counted(Count what) noexcept
{
	std::uint64_t sum = 0;
	for (const auto &mark : marks)
		sum += mark.counts[static_cast<unsigned>(what)].load(std::memory_order_relaxed);
	return sum;
}

class Now final {
public:
	explicit Now(Doing doing) noexcept
		: mark_{own_mark}
	{
		if (mark_ == nullptr)
			return;
		before_ = mark_->doing.load(std::memory_order_relaxed);
		mark_->doing.store(doing, std::memory_order_relaxed);
	}
	~Now()
	{
		if (mark_ != nullptr)
			mark_->doing.store(before_, std::memory_order_relaxed);
	}
	Now(const Now &) = delete;
	Now &operator=(const Now &) = delete;

private:
	Mark *mark_;
	Doing before_{};
};

} // namespace ouncarium

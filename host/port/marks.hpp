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
	count,
};

struct alignas(64) Mark final {
	std::atomic<Doing> doing{};
};
inline constinit Mark marks[8]{};
inline constinit thread_local Mark *own_mark = nullptr;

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

// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "runtime/devices/touchscreen.hpp"

#include <atomic>
#include <thread>

#include <switch.h>

/* What the numbers of a touch go up to. */
struct TouchRange final {
	u32 width{1280};
	u32 height{720};

	/* No touch is outside of the screen, so then it has more pixels. */
	void fit(const HidTouchState &touch) noexcept;
	[[nodiscard]] ouncarium::devices::Touch of(const HidTouchState &touch) const noexcept;
};

/* Gives the guest what is on the screen, on a thread of its own and several times for
 * each picture. Read once for each picture, a finger that moves all the time is now
 * and then not a step further when Android draws the next one, and the picture stands
 * still for a moment. */
class TouchReader final {
public:
	TouchReader(ouncarium::devices::Touchscreen &screen, TouchRange range);
	~TouchReader();
	TouchReader(const TouchReader &) = delete;
	TouchReader &operator=(const TouchReader &) = delete;

	/* While something covers the guest's picture, nobody means it. */
	void set_covered(bool covered) noexcept;

	/* How long fingers were on the screen since the last call, in seconds, and how
	 * often the system had something new about them then. */
	struct Use final {
		double seconds{};
		unsigned samples{};
	};
	[[nodiscard]] Use take_use() noexcept;

private:
	void read();

	ouncarium::devices::Touchscreen &screen_;
	TouchRange range_;
	std::atomic<bool> covered_{true};
	std::atomic<bool> stopping_{};
	std::atomic<u64> touched_ticks_{};
	std::atomic<unsigned> samples_{};
	std::thread thread_;
};

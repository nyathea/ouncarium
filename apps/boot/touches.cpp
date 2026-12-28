// SPDX-License-Identifier: GPL-2.0-or-later
#include "touches.hpp"

#include <algorithm>
#include <vector>

void TouchRange::fit(const HidTouchState &touch) noexcept
{
	if (touch.x >= width || touch.y >= height) {
		width = 1920;
		height = 1080;
	}
}

ouncarium::devices::Touch TouchRange::of(const HidTouchState &touch) const noexcept
{
	const auto part = [](u32 of, u32 whole) {
		return static_cast<std::uint16_t>(
			std::min(of, whole - 1) * ouncarium::devices::touch_range / (whole - 1));
	};
	return {touch.finger_id, part(touch.x, width), part(touch.y, height)};
}

TouchReader::TouchReader(ouncarium::devices::Touchscreen &screen, TouchRange range)
	: screen_{screen}, range_{range}, thread_{[this] { read(); }}
{
}

TouchReader::~TouchReader()
{
	stopping_.store(true, std::memory_order_relaxed);
	thread_.join();
}

void TouchReader::set_covered(bool covered) noexcept
{
	covered_.store(covered, std::memory_order_relaxed);
}

TouchReader::Use TouchReader::take_use() noexcept
{
	return {static_cast<double>(touched_ticks_.exchange(0, std::memory_order_relaxed)) /
			static_cast<double>(armGetSystemTickFreq()),
		samples_.exchange(0, std::memory_order_relaxed)};
}

void TouchReader::read()
{
	constexpr s64 pause = 4'000'000;
	std::vector<ouncarium::devices::Touch> touches;
	u64 last_sample = 0, before = armGetSystemTick();
	while (!stopping_.load(std::memory_order_relaxed)) {
		HidTouchScreenState state{};
		touches.clear();
		if (!covered_.load(std::memory_order_relaxed) &&
		    hidGetTouchScreenStates(&state, 1) != 0)
			for (s32 index = 0; index < state.count; ++index) {
				range_.fit(state.touches[index]);
				touches.push_back(range_.of(state.touches[index]));
			}
		const u64 now = armGetSystemTick();
		if (!touches.empty()) {
			touched_ticks_.fetch_add(now - before, std::memory_order_relaxed);
			if (state.sampling_number != last_sample)
				samples_.fetch_add(1, std::memory_order_relaxed);
			last_sample = state.sampling_number;
		}
		before = now;
		screen_.touch(touches);
		svcSleepThread(pause);
	}
}

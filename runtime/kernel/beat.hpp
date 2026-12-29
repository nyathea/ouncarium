// SPDX-License-Identifier: GPL-2.0-or-later
/* Android's beat and the real screen's. The guest's graphics card has no screen: a timer in
 * Linux says 60 times a second that a picture was shown, and Android draws by that. When that
 * timer and the screen are not in step, pictures come just too late for a refresh and the one
 * before stays. So the timer follows the screen here, a little ahead of it.
 *
 * The console has no signal for its refresh. But a picture leaves the screen when the next one
 * takes its place, and that is at a refresh: a counter says so, which the driver reads about
 * each millisecond while it waits. screen_horizon.cpp passes on what the driver gets to know. */
#pragma once

#include <cstdint>
#include <string>

namespace ouncarium::beat {

/* All times are ounce_monotonic_ns(). On any thread. */

/* The driver gave the console a picture at `now`. It has left the screen when `counter` is at
 * `end`. */
void picture(std::uint32_t counter, std::uint64_t end, unsigned long long now);
/* Whether anybody waits for this counter. */
[[nodiscard]] bool waits_for(std::uint32_t counter) noexcept;
/* The counter had this value at some time between the two. */
void reading(std::uint32_t counter, std::uint64_t value, unsigned long long before,
	unsigned long long after);

/* Lines for the log about the time since the last call; empty when no picture was shown. */
[[nodiscard]] std::string describe();

} // namespace ouncarium::beat

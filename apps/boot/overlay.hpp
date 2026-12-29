// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "clocks.hpp"
#include "runtime/devices/gpu.hpp"
#include "runtime/devices/network.hpp"
#include "runtime/kernel/run.hpp"
#include "runtime/terminal/meters.hpp"
#include "speed.hpp"

#include <array>
#include <optional>

#include <switch.h>

#include "host/horizon/kernel_console.hpp"

/* Shows over Android's picture how it runs, with new numbers once a second. While it is off
 * it costs nothing. The thread that draws the program's own picture has it. */
class PerformanceOverlay final {
public:
	struct Sources final {
		ouncarium::graphics::Renderer &renderer;
		Clocks &clocks;
		GpuLoad &gpu;
		/* May be null. */
		ouncarium::devices::Gpu *card;
		ouncarium::devices::Network *network;
		unsigned cpus;
	};
	explicit PerformanceOverlay(const Sources &sources) : from_{sources} {}

	void set_on(bool on);
	[[nodiscard]] bool is_on() const noexcept { return on_; }
	/* Often. */
	void frame();

private:
	/* From here on the numbers count. */
	void begin();
	[[nodiscard]] ouncarium::Meters measure(double seconds);

	const Sources from_;
	bool on_{};
	u64 since_{}, next_{}, next_battery_{};
	std::uint64_t pictures_{}, received_{}, sent_{};
	std::array<double, ouncarium::most_cpus> asleep_{};
	std::optional<unsigned> battery_;
	bool charging_{};
	ouncarium::MetersPicture picture_;
};

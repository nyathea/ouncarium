// SPDX-License-Identifier: GPL-2.0-or-later
#include "overlay.hpp"
#include "battery.hpp"
#include "runtime/kernel/lending.hpp"
#include "runtime/kernel/memory_use.hpp"

#include <algorithm>
#include <utility>

namespace {

/* Of its dots on the screen's: easy to read in the hand, and a fifth of the screen wide. */
constexpr float size = 0.75F;

} // namespace

void PerformanceOverlay::set_on(bool on)
{
	if (on == on_)
		return;
	on_ = on;
	if (!on) {
		from_.renderer.set_overlay(nullptr, size);
		picture_ = {};
		return;
	}
	begin();
	/* The first numbers are of a short time, so that something is there at once. */
	next_ = since_ + armGetSystemTickFreq() / 4;
	next_battery_ = 0;
}

void PerformanceOverlay::begin()
{
	since_ = armGetSystemTick();
	pictures_ = from_.renderer.pictures();
	for (unsigned cpu = 0; cpu < from_.cpus; ++cpu)
		asleep_[cpu] = ouncarium::cpu_use(static_cast<int>(cpu)).asleep;
	if (from_.network != nullptr) {
		const auto use = from_.network->use();
		received_ = use.bytes_in;
		sent_ = use.bytes_out;
	}
	if (from_.card != nullptr)
		(void)from_.card->take_use(ouncarium::devices::Gpu::Reader::overlay);
	(void)from_.gpu.take(GpuLoad::Reader::overlay);
}

ouncarium::Meters PerformanceOverlay::measure(double seconds)
{
	ouncarium::Meters now;
	now.pictures = static_cast<double>(from_.renderer.pictures() - pictures_) / seconds;
	if (from_.card != nullptr)
		now.longest_gap = from_.card->take_use(ouncarium::devices::Gpu::Reader::overlay).longest_gap;
	for (unsigned cpu = 0; cpu < from_.cpus; ++cpu)
		now.cpus.push_back(100 - 100 * (ouncarium::cpu_use(static_cast<int>(cpu)).asleep -
			asleep_[cpu]) / seconds);
	if (const auto load = from_.gpu.take(GpuLoad::Reader::overlay))
		now.gpu = load->average;
	const auto rates = from_.clocks.shown();
	now.cpu_rate = rates.cpu;
	now.gpu_rate = rates.gpu;
	now.ram_rate = rates.ram;
	now.degrees = rates.degrees;
	const auto guest = ouncarium::guest_memory_use();
	now.ram = guest.all;
	now.ram_available = guest.available;
	now.swap = guest.swap;
	now.swap_free = guest.swap_free;
	now.free = heapGetFreeSize();
	now.lent = ouncarium::lending::lent();
	if (from_.network != nullptr) {
		const auto use = from_.network->use();
		now.received = static_cast<double>(use.bytes_in - received_) / seconds;
		now.sent = static_cast<double>(use.bytes_out - sent_) / seconds;
	}
	now.battery = battery_;
	now.charging = charging_;
	return now;
}

void PerformanceOverlay::frame()
{
	from_.renderer.update_overlay();
	const u64 now = armGetSystemTick();
	if (!on_ || now < next_)
		return;
	if (now >= next_battery_) {
		next_battery_ = now + 10 * armGetSystemTickFreq();
		const auto battery = read_battery();
		battery_ = battery.present ? std::optional{static_cast<unsigned>(battery.percent)} : std::nullopt;
		charging_ = battery.charging;
	}
	picture_.draw(measure(static_cast<double>(now - since_) / static_cast<double>(armGetSystemTickFreq())));
	begin();
	next_ = now + armGetSystemTickFreq();
	const ouncarium::graphics::Picture picture{static_cast<unsigned>(picture_.width()),
		static_cast<unsigned>(picture_.height()), static_cast<std::size_t>(picture_.width()) * 4,
		reinterpret_cast<const std::byte *>(picture_.pixels())};
	from_.renderer.set_overlay(&picture, size);
}

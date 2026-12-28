// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/touchscreen.hpp"

#include <algorithm>
#include <cstring>
#include <string_view>

namespace ouncarium::devices {
namespace {

namespace input = uml::input::virtio::protocol;

constexpr unsigned queue_entries = 64;
/* More than a hand can do while the guest is busy. */
constexpr std::size_t most_waiting = 64;

struct Axis final {
	std::uint16_t code;
	std::uint32_t maximum;
};
constexpr Axis axes[] = {
	{input::absoluteMtSlot, input::touchscreenContactCount - 1},
	{input::absoluteMtPositionX, touch_range},
	{input::absoluteMtPositionY, touch_range},
	{input::absoluteMtTrackingId, input::touchscreenTrackingIdMaximum},
};

void put_text(input::InputConfig &config, std::string_view text)
{
	std::ranges::copy(text, config.value.string.begin());
	config.size = static_cast<std::uint8_t>(text.size());
}

void put_bit(input::InputConfig &config, unsigned bit)
{
	config.value.bitmap[bit / 8] |= static_cast<std::uint8_t>(1U << bit % 8);
	config.size = std::max(config.size, static_cast<std::uint8_t>(bit / 8 + 1));
}

bool same_fingers(std::span<const Touch> one, std::span<const Touch> other)
{
	return std::ranges::equal(one, other, {}, &Touch::finger, &Touch::finger);
}

} // namespace

Touchscreen::Touchscreen()
	: Device{input::deviceId, input::queueCount, queue_entries, 0}
{
}

void Touchscreen::touch(std::span<const Touch> fingers)
{
	{
		const std::lock_guard lock{mutex_};
		if (std::ranges::equal(fingers, latest_))
			return;
		const bool only_moved = same_fingers(fingers, latest_);
		latest_.assign(fingers.begin(), fingers.end());
		if (!waiting_.empty() &&
		    ((only_moved && only_moved_) || waiting_.size() == most_waiting)) {
			waiting_.back() = latest_;
		} else {
			waiting_.push_back(latest_);
			only_moved_ = only_moved;
		}
	}
	wake();
}

void Touchscreen::report(const Fingers &fingers)
{
	const auto add = [this](std::uint16_t type, std::uint16_t code, std::int32_t value) {
		events_.push_back({type, code, value});
	};
	const auto place = [&](const Slot &slot) {
		add(input::eventAbsolute, input::absoluteMtPositionX, slot.touch.x);
		add(input::eventAbsolute, input::absoluteMtPositionY, slot.touch.y);
	};
	const auto select = [&](const Slot &slot) {
		add(input::eventAbsolute, input::absoluteMtSlot,
			static_cast<std::int32_t>(&slot - slots_.data()));
	};
	add(input::eventKey, input::buttonTouch, !fingers.empty());
	/* First who left, whose slots others can have. */
	for (auto &slot : slots_) {
		if (!slot.used || std::ranges::find(fingers, slot.touch.finger, &Touch::finger) !=
				fingers.end())
			continue;
		slot.used = false;
		select(slot);
		add(input::eventAbsolute, input::absoluteMtTrackingId, -1);
	}
	for (const auto &touch : fingers) {
		auto slot = std::ranges::find_if(slots_, [&](const Slot &one) {
			return one.used && one.touch.finger == touch.finger;
		});
		const bool is_new = slot == slots_.end();
		if (is_new)
			slot = std::ranges::find(slots_, false, &Slot::used);
		if (slot == slots_.end() || (!is_new && slot->touch == touch))
			continue;
		*slot = {true, touch};
		select(*slot);
		if (is_new) {
			add(input::eventAbsolute, input::absoluteMtTrackingId, next_id_);
			next_id_ = (next_id_ + 1) % (input::touchscreenTrackingIdMaximum + 1);
		}
		place(*slot);
	}
	add(input::eventSynchronize, input::synchronizeReport, 0);
}

void Touchscreen::send()
{
	for (;;) {
		while (!events_.empty()) {
			if (room_.empty())
				return;
			const auto written =
				room_.front().write(0, std::as_bytes(std::span{&events_.front(), 1}));
			complete(room_.front(), written);
			room_.pop_front();
			events_.pop_front();
		}
		Fingers next;
		{
			const std::lock_guard lock{mutex_};
			if (waiting_.empty())
				return;
			next = std::move(waiting_.front());
			waiting_.pop_front();
		}
		report(next);
	}
}

void Touchscreen::handle(Request &&request)
{
	/* The other queue is for the lights of a keyboard. */
	if (request.queue != input::eventQueue) {
		complete(request, 0);
		return;
	}
	room_.push_back(std::move(request));
	send();
}

void Touchscreen::run()
{
	send();
}

void Touchscreen::reset()
{
	const std::lock_guard lock{mutex_};
	waiting_.clear();
	latest_.clear();
	slots_ = {};
	events_.clear();
	room_.clear();
	selected_ = {};
}

void Touchscreen::write_config(std::size_t offset, std::span<const std::byte> bytes)
{
	if (offset < selected_.size())
		std::memcpy(selected_.data() + offset, bytes.data(),
			std::min(bytes.size(), selected_.size() - offset));
}

void Touchscreen::read_config(std::size_t offset, std::span<std::byte> bytes)
{
	input::InputConfig config{};
	config.select = selected_[0];
	config.subselect = selected_[1];
	switch (config.select) {
	case input::configIdName:
		put_text(config, "ouncarium touchscreen");
		break;
	case input::configIdSerial:
		put_text(config, "ouncarium-touch-0");
		break;
	case input::configIdDeviceIds:
		/* Android's image knows Kernarium's touchscreen by these. */
		config.value.ids = {.bus = input::busVirtual, .vendor = 0x1af4,
			.product = 1, .version = 1};
		config.size = sizeof(config.value.ids);
		break;
	case input::configPropertyBits:
		if (config.subselect == 0)
			put_bit(config, input::propertyDirect);
		break;
	case input::configEventBits:
		if (config.subselect == input::eventKey)
			put_bit(config, input::buttonTouch);
		if (config.subselect == input::eventAbsolute)
			for (const auto axis : axes)
				put_bit(config, axis.code);
		break;
	case input::configAbsoluteInfo:
		for (const auto axis : axes)
			if (axis.code == config.subselect) {
				config.value.absolute = {.minimum = 0, .maximum = axis.maximum,
					.fuzz = 0, .flat = 0, .resolution = 0};
				config.size = sizeof(config.value.absolute);
			}
		break;
	default:
		break;
	}
	std::ranges::fill(bytes, std::byte{});
	if (offset < sizeof(config))
		std::memcpy(bytes.data(), reinterpret_cast<const std::byte *>(&config) + offset,
			std::min(bytes.size(), sizeof(config) - offset));
}

} // namespace ouncarium::devices

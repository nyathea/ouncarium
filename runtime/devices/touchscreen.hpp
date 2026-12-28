// SPDX-License-Identifier: GPL-2.0-or-later
/* The guest's touchscreen: a virtio input device that has up to ten fingers on it,
 * each in a slot of its own (Linux's multi-touch protocol B). */
#pragma once

#include "runtime/devices/virtio.hpp"

#include "device/input/virtio/protocol.hpp"

#include <array>
#include <deque>

namespace ouncarium::devices {

/* From 0 to touch_range over the whole screen, whatever size that has. */
constexpr std::uint16_t touch_range = 32767;
struct Touch final {
	/* The same for as long as the finger stays on the screen. */
	std::uint32_t finger{};
	std::uint16_t x{};
	std::uint16_t y{};
	bool operator==(const Touch &) const = default;
};

class Touchscreen final : public Device {
public:
	Touchscreen();
	/* All fingers that are on the screen now. Usable on any thread. No finger is
	 * missed, but one that moves faster than the guest looks skips places. */
	void touch(std::span<const Touch> fingers);

private:
	using Event = uml::input::virtio::protocol::InputEvent;
	using Fingers = std::vector<Touch>;
	struct Slot final {
		bool used{};
		Touch touch;
	};

	void handle(Request &&request) override;
	void run() override;
	void reset() override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;
	void write_config(std::size_t offset, std::span<const std::byte> bytes) override;
	/* What tells the guest that these fingers are there now. */
	void report(const Fingers &fingers);
	void send();

	/* What the guest asks for in the configuration. */
	std::array<std::uint8_t, 2> selected_{};

	std::mutex mutex_;
	std::deque<Fingers> waiting_;
	Fingers latest_;
	/* The last that waits has the fingers of the one before, only elsewhere. */
	bool only_moved_{};

	/* The device's thread has these. */
	std::array<Slot, uml::input::virtio::protocol::touchscreenContactCount> slots_{};
	std::int32_t next_id_{};
	std::deque<Event> events_;
	/* The guest's room for events, one in each. */
	std::deque<Request> room_;
};

} // namespace ouncarium::devices

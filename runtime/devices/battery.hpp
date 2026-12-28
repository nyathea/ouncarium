// SPDX-License-Identifier: GPL-2.0-or-later
/* The console's battery, for the guest. Its driver asks every five seconds. Android's
 * rules know the battery as the second device, so add it after the graphics card. */
#pragma once

#include "runtime/devices/virtio.hpp"

#include <functional>

namespace ouncarium::devices {

struct BatteryState final {
	/* Without one the guest shows none. */
	bool present{};
	unsigned percent{};
	/* A charger is there, and it charges. */
	bool powered{}, charging{};
	bool operator==(const BatteryState &) const = default;
};

class Battery final : public Device {
public:
	/* `read` runs on the device's thread. */
	explicit Battery(std::function<BatteryState()> read);

private:
	void handle(Request &&request) override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;

	const std::function<BatteryState()> read_;
};

} // namespace ouncarium::devices

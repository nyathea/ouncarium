// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/battery.hpp"

#include "device/battery/protocol.hpp"

#include <algorithm>

namespace ouncarium::devices {

namespace protocol = uml::battery::protocol;

Battery::Battery(std::function<BatteryState()> read)
	: Device{protocol::deviceId, protocol::queueCount, 16, 0}, read_{std::move(read)}
{
}

void Battery::read_config(std::size_t, std::span<std::byte> bytes)
{
	std::ranges::fill(bytes, std::byte{});
}

void Battery::handle(Request &&request)
{
	protocol::Request question{};
	if (request.input_bytes() != sizeof(question) ||
	    request.read(0, std::as_writable_bytes(std::span{&question, 1})) != sizeof(question) ||
	    question.version != protocol::version) {
		complete(request, 0);
		return;
	}
	const BatteryState now = read_();
	using enum protocol::ChargeStatus;
	const protocol::State answer{
		.version = protocol::version,
		.percentage = static_cast<std::uint8_t>(std::min(now.percent, 100U)),
		.status = !now.powered ? discharging : now.percent >= 100 ? full :
			now.charging ? charging : notCharging,
		.present = now.present,
		.externalPower = now.powered};
	complete(request, request.write(0, std::as_bytes(std::span{&answer, 1})));
}

} // namespace ouncarium::devices

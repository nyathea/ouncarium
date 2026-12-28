// SPDX-License-Identifier: GPL-2.0-or-later
/* The guest's network card, and the network behind it: 10.0.2.0/24 with a
 * router at 10.0.2.2 that hands out addresses from 10.0.2.15 up. What is behind the
 * router is runtime/network/router.hpp; without it, all it answers is ARP and DHCP. */
#pragma once

#include "runtime/devices/virtio.hpp"
#include "runtime/network/router.hpp"

#include <array>
#include <deque>
#include <functional>
#include <optional>
#include <string>

namespace ouncarium::devices {

using HardwareAddress = std::array<std::uint8_t, 6>;

class Network final : public Device {
public:
	explicit Network(HardwareAddress address);
	/* With the world behind it; the calls are for the router's thread. */
	Network(HardwareAddress address, std::function<network::Outside()> outside,
		std::optional<network::Door> door = {});
	/* These are for any thread, and do nothing without a router. */
	void open_door() noexcept;
	[[nodiscard]] network::RouterUse use() const noexcept;

private:
	void handle(Request &&request) override;
	void run() override;
	void reset() override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;

	void answer_arp(std::span<const std::uint8_t> frame);
	void answer_dhcp(std::span<const std::uint8_t> frame);
	/* False if the guest has no room for it. */
	bool send(std::span<const std::uint8_t> frame);
	/* What came from the router. */
	void deliver();
	/* The last number of the address that the card has or gets, 0 if none is
	 * left. A card may have asked for one. */
	std::uint8_t lease(const HardwareAddress &card, std::uint8_t wanted);

	const HardwareAddress address_;
	/* By last number, from first_lease up. */
	std::vector<HardwareAddress> leases_;
	/* Who has which address, by its last number. */
	std::array<HardwareAddress, 256> cards_;
	std::deque<Request> room_;

	/* From the router's thread: IP packets with space for a frame's header. */
	std::mutex mutex_;
	std::deque<std::string> packets_;
	std::atomic<std::size_t> waiting_{0};
	/* The last, because its thread uses the others. */
	std::unique_ptr<network::Router> router_;
};

} // namespace ouncarium::devices

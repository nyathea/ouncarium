// SPDX-License-Identifier: GPL-2.0-or-later
/* A direct line between the guest and this program (virtio's "vsock"). Nothing else can
 * reach it from outside, and Android's own rules keep its apps away from it. This side
 * calls, one call at a time; calls from the guest are refused. */
#pragma once

#include "runtime/devices/virtio.hpp"

#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace ouncarium::devices {

class Socket final : public Device {
public:
	Socket();
	/* For one thread that is not the guest's. Each returns when it is done, when the
	 * other side hangs up, or at `until`, a time of ounce_monotonic_ns(). */
	bool call(std::uint32_t port, unsigned long long until);
	bool send(std::string_view bytes, unsigned long long until);
	/* Exactly `length` bytes. */
	std::optional<std::string> receive(std::size_t length, unsigned long long until);
	void hang_up();

private:
	enum class State { idle, calling, talking, over };
	struct Header;

	void handle(Request &&request) override;
	void run() override;
	void reset() override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;
	void take_packet(const Header &header, std::string_view data);
	/* Both with the mutex. */
	void put(std::uint16_t operation, std::uint32_t from, std::uint32_t to,
		std::string_view data = {}, std::uint32_t flags = 0);
	void put(std::uint16_t operation, std::string_view data = {}, std::uint32_t flags = 0);
	void deliver();
	template<typename Condition>
	bool await(std::unique_lock<std::mutex> &lock, unsigned long long until,
		Condition condition);
	void announce();

	std::mutex mutex_;
	/* Steps with each change, for await(). */
	unsigned changes_{};
	State state_{State::idle};
	std::uint32_t own_port_{1023}, port_{};
	std::string received_;
	std::deque<std::string> outgoing_;
	/* How many bytes each side has sent and taken, modulo 2^32. */
	std::uint32_t sent_{}, taken_{}, their_room_{}, they_took_{};
	/* The device's thread only. */
	std::deque<Request> room_;
};

} // namespace ouncarium::devices

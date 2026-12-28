// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/socket.hpp"

#include "uml_ounce_host.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace ouncarium::devices {
namespace {

constexpr unsigned device_id = 19, queue_entries = 128;
constexpr unsigned to_guest = 0, from_guest = 1;
constexpr std::uint64_t host_number = 2, guest_number = 3;
constexpr std::uint16_t stream = 1;
constexpr std::uint16_t request = 1, response = 2, refuse = 3, shut_down = 4, data_follows = 5,
	room_is = 6, ask_room = 7;
constexpr std::uint32_t both_ways = 3;
/* What the guest may send before this side has taken it, and the size of a packet that
 * fits each of its buffers. */
constexpr std::uint32_t own_room = 1U << 18U;
constexpr std::size_t largest_part = 2048;

} // namespace

struct Socket::Header final {
	std::uint64_t from_machine, to_machine;
	std::uint32_t from, to, length;
	std::uint16_t type, operation;
	std::uint32_t flags, room, taken;
};

template<typename Condition>
bool Socket::await(std::unique_lock<std::mutex> &lock, unsigned long long until,
	Condition condition)
{
	while (!condition()) {
		const auto now = ounce_monotonic_ns();
		if (now >= until)
			return false;
		const auto seen = __atomic_load_n(&changes_, __ATOMIC_SEQ_CST);
		lock.unlock();
		(void)ounce_wait(&changes_, seen, until - now);
		lock.lock();
	}
	return true;
}

void Socket::announce()
{
	(void)__atomic_fetch_add(&changes_, 1U, __ATOMIC_SEQ_CST);
	ounce_wake(&changes_, 1);
}

Socket::Socket() : Device{device_id, 3, queue_entries, 0} {}

void Socket::read_config(std::size_t offset, std::span<std::byte> bytes)
{
	std::ranges::fill(bytes, std::byte{});
	if (offset < sizeof(guest_number))
		std::memcpy(bytes.data(), reinterpret_cast<const std::byte *>(&guest_number) + offset,
			std::min(bytes.size(), sizeof(guest_number) - offset));
}

void Socket::put(std::uint16_t operation, std::uint32_t from, std::uint32_t to,
	std::string_view data, std::uint32_t flags)
{
	const Header header{host_number, guest_number, from, to,
		static_cast<std::uint32_t>(data.size()), stream, operation, flags, own_room, taken_};
	constexpr std::size_t header_bytes = 44;
	static_assert(offsetof(Header, taken) + 4 == header_bytes);
	std::string packet{reinterpret_cast<const char *>(&header), header_bytes};
	packet += data;
	outgoing_.push_back(std::move(packet));
}

void Socket::put(std::uint16_t operation, std::string_view data, std::uint32_t flags)
{
	put(operation, own_port_, port_, data, flags);
}

bool Socket::call(std::uint32_t port, unsigned long long until)
{
	std::unique_lock lock{mutex_};
	/* A new number, so nothing of an old call is taken for this one's. */
	++own_port_;
	port_ = port;
	received_.clear();
	sent_ = taken_ = their_room_ = they_took_ = 0;
	state_ = State::calling;
	put(request);
	wake();
	const bool answered = await(lock, until,
		[this] { return state_ != State::calling; });
	if (!answered)
		state_ = State::over;
	return state_ == State::talking;
}

bool Socket::send(std::string_view bytes, unsigned long long until)
{
	std::unique_lock lock{mutex_};
	while (!bytes.empty()) {
		const auto free = [this] { return their_room_ - (sent_ - they_took_); };
		if (!await(lock, until,
			    [&] { return state_ != State::talking || free() != 0; }) ||
		    state_ != State::talking)
			return false;
		const auto part = bytes.substr(0, std::min<std::size_t>(free(), largest_part));
		sent_ += static_cast<std::uint32_t>(part.size());
		put(data_follows, part);
		bytes.remove_prefix(part.size());
		wake();
	}
	return true;
}

std::optional<std::string> Socket::receive(std::size_t length, unsigned long long until)
{
	std::string bytes;
	std::unique_lock lock{mutex_};
	while (bytes.size() < length) {
		if (!await(lock, until,
			    [this] { return !received_.empty() || state_ != State::talking; }) ||
		    received_.empty())
			return std::nullopt;
		const auto part = std::min(received_.size(), length - bytes.size());
		bytes.append(received_, 0, part);
		received_.erase(0, part);
		taken_ += static_cast<std::uint32_t>(part);
		if (state_ == State::talking) {
			put(room_is);
			wake();
		}
	}
	return bytes;
}

void Socket::hang_up()
{
	const std::lock_guard lock{mutex_};
	if (state_ == State::talking) {
		put(shut_down, {}, both_ways);
		wake();
	}
	state_ = State::over;
}

void Socket::take_packet(const Header &header, std::string_view data)
{
	const std::lock_guard lock{mutex_};
	const bool ours = header.from == port_ && header.to == own_port_ &&
		header.type == stream && (state_ == State::calling || state_ == State::talking);
	if (!ours) {
		if (header.operation != refuse)
			put(refuse, header.to, header.from);
		return;
	}
	their_room_ = header.room;
	they_took_ = header.taken;
	switch (header.operation) {
	case response:
		state_ = State::talking;
		break;
	case refuse:
		state_ = State::over;
		break;
	case shut_down:
		put(refuse);
		state_ = State::over;
		break;
	case data_follows:
		/* More than there was room for is no guest's. */
		if (received_.size() + data.size() <= own_room)
			received_ += data;
		break;
	case ask_room:
		put(room_is);
		break;
	default:
		break;
	}
	announce();
}

void Socket::deliver()
{
	const std::lock_guard lock{mutex_};
	while (!outgoing_.empty() && !room_.empty()) {
		const auto written =
			room_.front().write(0, std::as_bytes(std::span{outgoing_.front()}));
		complete(room_.front(), written);
		room_.pop_front();
		outgoing_.pop_front();
	}
}

void Socket::handle(Request &&request)
{
	if (request.queue == to_guest) {
		room_.push_back(std::move(request));
	} else if (request.queue == from_guest) {
		constexpr std::size_t header_bytes = 44;
		Header header{};
		std::string data;
		const bool whole = request.read(0, std::as_writable_bytes(std::span{&header, 1})
			.first(header_bytes)) == header_bytes && header.length <= own_room;
		if (whole) {
			data.resize(header.length);
			data.resize(request.read(header_bytes,
				std::as_writable_bytes(std::span{data})));
		}
		complete(request, 0);
		if (whole)
			take_packet(header, data);
	}
	/* The third queue is for events, and there are none. */
	deliver();
}

void Socket::run()
{
	deliver();
}

void Socket::reset()
{
	const std::lock_guard lock{mutex_};
	state_ = State::over;
	outgoing_.clear();
	room_.clear();
	announce();
}

} // namespace ouncarium::devices

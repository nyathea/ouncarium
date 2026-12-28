// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/network/router.hpp"

#include "uml_ounce_host.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

namespace ouncarium::network {
namespace {

using Time = unsigned long long;
constexpr Time millisecond = 1'000'000, second = 1000 * millisecond;
constexpr std::uint8_t icmp = 1, tcp = 6, udp = 17;
constexpr std::size_t ip_bytes = 20, tcp_bytes = 20, udp_bytes = 8;
constexpr std::size_t largest_packet = 1500;
constexpr std::uint8_t fin = 1, syn = 2, rst = 4, push = 8, ack = 16;
/* The system has few sockets for one program. */
constexpr std::size_t most_connections = 160, most_exchanges = 64;
/* What one connection holds in each direction. */
constexpr std::size_t most_held = 256U << 10U;
constexpr unsigned own_scale = 4;
constexpr std::size_t most_waiting = 4096;
/* Nothing gets lost on the way to the guest, but it can be slow to answer. */
constexpr Time first_wait = second;
constexpr unsigned most_tries = 9;
constexpr Time names_life = 15 * second, exchange_life = 90 * second,
	half_closed_life = 120 * second, outside_life = 5 * second, door_wait = 5 * second;
constexpr std::size_t most_peers = 64;

std::uint16_t word(std::span<const std::uint8_t> bytes, std::size_t at)
{
	return static_cast<std::uint16_t>(bytes[at] << 8U | bytes[at + 1]);
}
std::uint32_t double_word(std::span<const std::uint8_t> bytes, std::size_t at)
{
	return static_cast<std::uint32_t>(word(bytes, at)) << 16U | word(bytes, at + 2);
}
void put_word(std::span<std::uint8_t> bytes, std::size_t at, std::size_t value)
{
	bytes[at] = static_cast<std::uint8_t>(value >> 8U);
	bytes[at + 1] = static_cast<std::uint8_t>(value);
}
void put_double_word(std::span<std::uint8_t> bytes, std::size_t at, std::uint32_t value)
{
	put_word(bytes, at, value >> 16U);
	put_word(bytes, at + 2, value & 0xffffU);
}

std::uint64_t sum_of(std::span<const std::uint8_t> bytes, std::uint64_t sum = 0)
{
	std::size_t at = 0;
	for (; at + 2 <= bytes.size(); at += 2)
		sum += word(bytes, at);
	if (at < bytes.size())
		sum += static_cast<std::uint64_t>(bytes[at]) << 8U;
	return sum;
}
std::uint16_t checksum(std::uint64_t sum)
{
	while (sum > 0xffff)
		sum = (sum & 0xffffU) + (sum >> 16U);
	return static_cast<std::uint16_t>(~sum);
}

/* Sequence numbers go round. */
std::int32_t after(std::uint32_t a, std::uint32_t b) { return static_cast<std::int32_t>(a - b); }

sockaddr_in place(Address address, std::uint16_t port)
{
	sockaddr_in where{};
	where.sin_family = AF_INET;
	where.sin_addr.s_addr = htonl(address);
	where.sin_port = htons(port);
	return where;
}

bool do_not_block(int file)
{
	/* The console can set it, but not always read it. */
	const int flags = fcntl(file, F_GETFL, 0);
	return fcntl(file, F_SETFL, (flags < 0 ? 0 : flags) | O_NONBLOCK) == 0;
}

bool only_later() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }

class File final {
public:
	File() = default;
	explicit File(int number) : number_{number} {}
	File(File &&other) noexcept : number_{std::exchange(other.number_, -1)} {}
	File &operator=(File &&other) noexcept
	{
		std::swap(number_, other.number_);
		return *this;
	}
	~File()
	{
		if (number_ >= 0)
			(void)close(number_);
	}
	[[nodiscard]] int get() const { return number_; }

private:
	int number_{-1};
};

/* Bytes that leave at the front. */
class Held final {
public:
	[[nodiscard]] std::size_t size() const { return bytes_.size() - start_; }
	[[nodiscard]] const char *data() const { return bytes_.data() + start_; }
	void add(std::string_view more) { bytes_ += more; }
	void drop(std::size_t count)
	{
		start_ += count;
		if (start_ == bytes_.size() || start_ > most_held / 2) {
			bytes_.erase(0, start_);
			start_ = 0;
		}
	}

private:
	std::string bytes_;
	std::size_t start_{};
};

struct Ends final {
	Address guest;
	std::uint16_t guest_port;
	Address other;
	std::uint16_t other_port;
	auto operator<=>(const Ends &) const = default;
};

struct Connection final {
	/* The other side is called, or the guest is told of its answer; or the guest is called. */
	enum class State { connecting, answering, calling, open } state{State::connecting};
	File file;
	/* From the guest. `edge` is the end of the room that the guest was told of. */
	std::uint32_t expected{}, edge{};
	Held to_host;
	bool guest_ended{}, told_host{};
	/* To the guest. The bytes held start at `unacknowledged`; `next` is what is sent next,
	 * and `furthest` where it has been. */
	std::uint32_t unacknowledged{}, next{}, furthest{};
	Held to_guest;
	bool host_ended{}, end_acknowledged{};
	std::uint32_t room{};
	unsigned scale{}, repeats{}, tries{};
	bool scales{}, owes{};
	std::size_t part{536};
	Time due{}, last{};

	[[nodiscard]] std::uint32_t data_end() const
	{
		return unacknowledged + static_cast<std::uint32_t>(to_guest.size());
	}
};

struct Exchange final {
	File file;
	/* Only names were asked for, and through our own address for it. */
	bool only_names{true}, asked_names{};
	Address names{};
	/* Only who was asked may answer. */
	std::vector<Address> peers;
	Time last{};
};

struct Segment final {
	Ends ends;
	std::uint32_t sequence, acknowledged;
	std::uint8_t flags;
	std::uint16_t room;
	std::span<const std::uint8_t> options, data;
};

} // namespace

struct Router::Inside final {
	explicit Inside(Calls given) : calls{std::move(given)}
	{
		make_bell();
		if (ounce_thread_create(&thread, [](void *self) {
			    static_cast<Inside *>(self)->run();
		    }, this, "router", -1) < 0)
			thread = 0;
	}
	~Inside()
	{
		stopping.store(true);
		ring();
		if (thread != 0)
			(void)ounce_thread_join(thread);
	}

	/* A socket that this program sends to itself, since poll() only knows sockets. Where
	 * that does not work, poll() never waits long. */
	void make_bell()
	{
		File hears{socket(AF_INET, SOCK_DGRAM, 0)}, rings{socket(AF_INET, SOCK_DGRAM, 0)};
		auto where = place(INADDR_LOOPBACK, 0);
		socklen_t length = sizeof(where);
		if (hears.get() < 0 || rings.get() < 0 ||
		    bind(hears.get(), reinterpret_cast<sockaddr *>(&where), sizeof(where)) != 0 ||
		    getsockname(hears.get(), reinterpret_cast<sockaddr *>(&where), &length) != 0 ||
		    connect(rings.get(), reinterpret_cast<sockaddr *>(&where), sizeof(where)) != 0 ||
		    !do_not_block(hears.get()) || !do_not_block(rings.get()) ||
		    ::send(rings.get(), "", 1, MSG_NOSIGNAL | MSG_DONTWAIT) != 1)
			return;
		pollfd heard{hears.get(), POLLIN, 0};
		char byte;
		if (poll(&heard, 1, 200) != 1 || recv(hears.get(), &byte, 1, MSG_DONTWAIT) != 1)
			return;
		bell = std::move(hears);
		button = std::move(rings);
	}
	void ring() noexcept
	{
		/* One ring is enough. */
		if (button.get() >= 0 && asleep.exchange(false))
			(void)!::send(button.get(), "", 1, MSG_NOSIGNAL | MSG_DONTWAIT);
	}

	/* --- packets for the guest --- */

	void send_ip(std::uint8_t protocol, Address from, Address to,
		std::span<const std::uint8_t> payload)
	{
		constexpr std::size_t most = (largest_packet - ip_bytes) & ~std::size_t{7};
		const auto number = packet_number++;
		std::size_t at = 0;
		do {
			const bool all = at == 0 && payload.size() <= largest_packet - ip_bytes;
			const auto count = all ? payload.size() : std::min(most, payload.size() - at);
			const bool more = at + count < payload.size();
			std::string packet(ip_bytes + count, '\0');
			const std::span bytes{reinterpret_cast<std::uint8_t *>(packet.data()),
				packet.size()};
			bytes[0] = 0x45;
			put_word(bytes, 2, packet.size());
			put_word(bytes, 4, number);
			put_word(bytes, 6, (more ? 0x2000U : 0U) | at / 8);
			bytes[8] = 64;
			bytes[9] = protocol;
			put_double_word(bytes, 12, from);
			put_double_word(bytes, 16, to);
			put_word(bytes, 10, checksum(sum_of(bytes.first(ip_bytes))));
			std::ranges::copy(payload.subspan(at, count), packet.begin() + ip_bytes);
			calls.to_guest(std::move(packet));
			at += count;
		} while (at < payload.size());
	}
	static std::uint64_t pseudo_sum(Address from, Address to, std::uint8_t protocol,
		std::size_t length)
	{
		return (from >> 16U) + (from & 0xffffU) + (to >> 16U) + (to & 0xffffU) + protocol +
			length;
	}
	void send_tcp(const Ends &ends, std::uint32_t sequence, std::uint32_t acknowledged,
		std::uint8_t flags, std::size_t room, std::string_view data = {},
		std::span<const std::uint8_t> options = {})
	{
		std::array<std::uint8_t, largest_packet - ip_bytes> buffer{};
		const auto header = tcp_bytes + options.size();
		const auto bytes = std::span{buffer}.first(header + data.size());
		put_word(bytes, 0, ends.other_port);
		put_word(bytes, 2, ends.guest_port);
		put_double_word(bytes, 4, sequence);
		put_double_word(bytes, 8, acknowledged);
		bytes[12] = static_cast<std::uint8_t>(header / 4 << 4U);
		bytes[13] = flags;
		put_word(bytes, 14, std::min<std::size_t>(room, 0xffff));
		std::ranges::copy(options, bytes.begin() + tcp_bytes);
		std::ranges::copy(data, bytes.begin() + static_cast<std::ptrdiff_t>(header));
		put_word(bytes, 16, checksum(sum_of(bytes,
			pseudo_sum(ends.other, ends.guest, tcp, bytes.size()))));
		send_ip(tcp, ends.other, ends.guest, bytes);
	}
	/* The answer to a segment that belongs to nothing. */
	void refuse(const Segment &segment)
	{
		if ((segment.flags & rst) != 0)
			return;
		if ((segment.flags & ack) != 0)
			send_tcp(segment.ends, segment.acknowledged, 0, rst, 0);
		else
			send_tcp(segment.ends, 0,
				segment.sequence + static_cast<std::uint32_t>(segment.data.size()) +
					((segment.flags & syn) != 0) + ((segment.flags & fin) != 0),
				rst | ack, 0);
	}

	/* --- where the guest may go --- */

	const Outside &outside()
	{
		if (outside_until <= now) {
			known_outside = calls.outside();
			outside_until = now + outside_life;
		}
		return known_outside;
	}
	/* The real address for one that the guest uses, or 0 if it leads nowhere. */
	Address resolve(Address wanted, std::uint16_t port)
	{
		if (wanted == names_address)
			return port == 53 ? outside().names : 0;
		const auto first = wanted >> 24U;
		if (first == 0 || first == 127 || first >= 224 ||
		    wanted >> 8U == router_address >> 8U || wanted == outside().own)
			return 0;
		return wanted;
	}

	/* --- TCP --- */

	using Connections = std::map<Ends, Connection>;

	static std::size_t own_room(const Connection &one)
	{
		return most_held - std::min(most_held, one.to_host.size());
	}
	/* With what the guest is told of the room. */
	void send_segment(const Ends &ends, Connection &one, std::uint32_t sequence,
		std::uint8_t flags, std::string_view data = {})
	{
		const auto scale = one.scales ? own_scale : 0U;
		const auto room = std::min<std::size_t>(own_room(one) >> scale, 0xffff);
		one.edge = one.expected + static_cast<std::uint32_t>(room << scale);
		one.owes = false;
		send_tcp(ends, sequence, one.expected, flags | ack, room, data);
	}
	void answer(const Ends &ends, Connection &one)
	{
		/* The largest part, and the scale if the guest has one. */
		const std::array<std::uint8_t, 8> options{2, 4, 1460 >> 8, 1460 & 0xff, 1, 3, 3, own_scale};
		one.edge = one.expected + 0xffff;
		send_tcp(ends, one.unacknowledged - 1, one.expected, syn | ack, 0xffff, {},
			std::span{options}.first(one.scales ? 8 : 4));
		one.due = now + (first_wait << one.tries);
	}
	void begin(const Segment &segment)
	{
		const auto where = resolve(segment.ends.other, segment.ends.other_port);
		if (where == 0 || segment.ends.other_port == 0 ||
		    connections.size() >= most_connections) {
			++failed;
			refuse(segment);
			return;
		}
		File file{socket(AF_INET, SOCK_STREAM, 0)};
		if (file.get() < 0 || !do_not_block(file.get())) {
			++failed;
			refuse(segment);
			return;
		}
		const int one = 1;
		(void)setsockopt(file.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		const auto to = place(where, segment.ends.other_port);
		if (connect(file.get(), reinterpret_cast<const sockaddr *>(&to), sizeof(to)) != 0 &&
		    errno != EINPROGRESS && !only_later()) {
			++failed;
			refuse(segment);
			return;
		}
		Connection connection;
		connection.file = std::move(file);
		connection.expected = segment.sequence + 1;
		connection.unacknowledged = connection.next = connection.furthest =
			static_cast<std::uint32_t>(random());
		read_options(segment, connection);
		connections.insert_or_assign(segment.ends, std::move(connection));
	}
	/* Of a segment that begins a connection. */
	void read_options(const Segment &segment, Connection &connection)
	{
		connection.room = segment.room;
		connection.last = now;
		for (std::size_t at = 0; at < segment.options.size();) {
			const auto kind = segment.options[at];
			if (kind == 0)
				break;
			if (kind == 1) {
				++at;
				continue;
			}
			if (at + 2 > segment.options.size() || segment.options[at + 1] < 2 ||
			    at + segment.options[at + 1] > segment.options.size())
				break;
			if (kind == 2 && segment.options[at + 1] == 4)
				connection.part = std::clamp<std::size_t>(word(segment.options, at + 2),
					64, largest_packet - ip_bytes - tcp_bytes);
			if (kind == 3 && segment.options[at + 1] == 3) {
				connection.scales = true;
				connection.scale = std::min<unsigned>(segment.options[at + 2], 14);
			}
			at += segment.options[at + 1];
		}
	}
	void call_guest(const Ends &ends, Connection &one)
	{
		const std::array<std::uint8_t, 8> options{2, 4, 1460 >> 8, 1460 & 0xff, 1, 3, 3, own_scale};
		send_tcp(ends, one.unacknowledged - 1, 0, syn, 0xffff, {}, options);
		one.due = now + (first_wait << one.tries);
	}
	/* The guest's answer to that. Whether it still lives. */
	bool take_answer(const Segment &segment, Connection &one)
	{
		if ((segment.flags & ack) != 0 && segment.acknowledged != one.unacknowledged) {
			refuse(segment);
			return true;
		}
		if ((segment.flags & rst) != 0)
			return (segment.flags & ack) == 0;
		if ((segment.flags & (syn | ack)) != (syn | ack))
			return true;
		one.expected = one.edge = segment.sequence + 1;
		read_options(segment, one);
		one.state = Connection::State::open;
		one.due = 0;
		one.tries = 0;
		one.owes = true;
		++connected;
		return true;
	}
	void hold_door()
	{
		if (!calls.door || !guest_is_ready.load() || door.get() >= 0 || door_due > now)
			return;
		door_due = now + door_wait;
		File file{socket(AF_INET, SOCK_STREAM, 0)};
		const int one = 1;
		const auto where = place(INADDR_ANY, calls.door->port);
		if (file.get() < 0 || !do_not_block(file.get()))
			return;
		(void)setsockopt(file.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		if (bind(file.get(), reinterpret_cast<const sockaddr *>(&where), sizeof(where)) != 0 ||
		    listen(file.get(), 4) != 0)
			return;
		door = std::move(file);
		door_is_open.store(true);
	}
	void look_at_door()
	{
		/* The console's library writes the address even if nobody wants it. */
		sockaddr_in who{};
		socklen_t length = sizeof(who);
		File file{accept(door.get(), reinterpret_cast<sockaddr *>(&who), &length)};
		if (file.get() < 0) {
			/* The console was asleep, or its network went away. */
			if (!only_later() && errno != ECONNABORTED) {
				door = File{};
				door_is_open.store(false);
			}
			return;
		}
		if (connections.size() >= most_connections || !do_not_block(file.get()))
			return;
		const int one = 1;
		(void)setsockopt(file.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
		Ends ends{calls.door->guest, calls.door->guest_port, router_address, 0};
		do {
			door_port = door_port < 50000 ? door_port + 1 : 20000;
			ends.other_port = static_cast<std::uint16_t>(door_port);
		} while (connections.contains(ends));
		Connection connection;
		connection.state = Connection::State::calling;
		connection.file = std::move(file);
		connection.unacknowledged = connection.next = connection.furthest =
			static_cast<std::uint32_t>(random());
		connection.last = now;
		call_guest(ends, connection);
		connections.insert_or_assign(ends, std::move(connection));
	}
	/* The other side learns that it did not end as it should. */
	static void break_off(Connection &one)
	{
		const linger now_and_hard{1, 0};
		(void)setsockopt(one.file.get(), SOL_SOCKET, SO_LINGER, &now_and_hard,
			sizeof(now_and_hard));
	}
	/* Whether it still lives. */
	bool take_segment(const Segment &segment, Connection &one)
	{
		one.last = now;
		if (one.state == Connection::State::calling)
			return take_answer(segment, one);
		if ((segment.flags & rst) != 0) {
			if (one.state == Connection::State::connecting ||
			    after(segment.sequence, one.expected) >= 0) {
				break_off(one);
				return false;
			}
			return true;
		}
		if ((segment.flags & syn) != 0) {
			if ((segment.flags & ack) != 0) {
				one.owes = true;
				return true;
			}
			if (segment.sequence + 1 == one.expected) {
				/* The same again. */
				if (one.state == Connection::State::answering)
					answer(segment.ends, one);
				return true;
			}
			break_off(one);
			return false;
		}
		if (one.state == Connection::State::connecting || (segment.flags & ack) == 0)
			return true;
		if (one.state == Connection::State::answering) {
			if (segment.acknowledged != one.unacknowledged) {
				refuse(segment);
				break_off(one);
				return false;
			}
			one.state = Connection::State::open;
			one.due = 0;
			one.tries = 0;
		}
		take_acknowledgement(segment, one);
		take_data(segment, one);
		return true;
	}
	void take_acknowledgement(const Segment &segment, Connection &one)
	{
		const auto room = static_cast<std::uint32_t>(segment.room) << one.scale;
		const auto newly = after(segment.acknowledged, one.unacknowledged);
		if (newly > 0 && after(segment.acknowledged, one.furthest) <= 0) {
			const auto held = one.to_guest.size();
			one.to_guest.drop(std::min<std::size_t>(static_cast<std::size_t>(newly), held));
			/* Only the end comes after all that is held. */
			if (static_cast<std::size_t>(newly) > held)
				one.end_acknowledged = true;
			one.unacknowledged = segment.acknowledged;
			if (after(one.next, one.unacknowledged) < 0)
				one.next = one.unacknowledged;
			one.repeats = one.tries = 0;
			one.due = one.unacknowledged == one.furthest ? 0 : now + first_wait;
		} else if (newly == 0 && segment.data.empty() && room == one.room &&
			   one.next != one.unacknowledged && ++one.repeats == 3) {
			/* The guest has lost one, and says so with each that follows. */
			one.next = one.unacknowledged;
		}
		if (newly >= 0)
			one.room = room;
	}
	void take_data(const Segment &segment, Connection &one)
	{
		auto data = segment.data;
		const bool ends = (segment.flags & fin) != 0;
		if (data.empty() && !ends) {
			/* Such as a question whether anyone is there. */
			if (segment.sequence != one.expected)
				one.owes = true;
			return;
		}
		one.owes = true;
		const auto early = after(one.expected, segment.sequence);
		if (early < 0 || static_cast<std::size_t>(early) > data.size() || one.guest_ended)
			return;
		data = data.subspan(static_cast<std::size_t>(early));
		const auto taken = std::min(data.size(), own_room(one));
		if (taken != 0) {
			one.to_host.add({reinterpret_cast<const char *>(data.data()), taken});
			one.expected += static_cast<std::uint32_t>(taken);
			bytes_out += taken;
		}
		if (ends && taken == data.size()) {
			++one.expected;
			one.guest_ended = true;
		}
	}
	/* Gives the other side what is held for it. False if it does not take it. */
	bool give_host(Connection &one)
	{
		if (one.state == Connection::State::connecting)
			return true;
		while (one.to_host.size() != 0) {
			const auto count = ::send(one.file.get(), one.to_host.data(), one.to_host.size(),
				MSG_NOSIGNAL | MSG_DONTWAIT);
			if (count < 0)
				return only_later();
			one.to_host.drop(static_cast<std::size_t>(count));
		}
		if (one.guest_ended && !std::exchange(one.told_host, true))
			(void)shutdown(one.file.get(), SHUT_WR);
		return true;
	}
	/* Takes what the other side sent. False if the connection broke. */
	bool take_from_host(Connection &one)
	{
		while (!one.host_ended && one.to_guest.size() < most_held) {
			const auto count = recv(one.file.get(), buffer.data(),
				std::min(buffer.size(), most_held - one.to_guest.size()), MSG_DONTWAIT);
			if (count < 0)
				return only_later();
			if (count == 0)
				one.host_ended = true;
			one.to_guest.add({buffer.data(), static_cast<std::size_t>(count)});
			bytes_in += static_cast<std::uint64_t>(count);
			if (static_cast<std::size_t>(count) < buffer.size())
				break;
		}
		return true;
	}
	/* Sends what the guest has room for. */
	void give_guest(const Ends &ends, Connection &one)
	{
		if (one.state != Connection::State::open)
			return;
		const auto limit = one.unacknowledged + one.room;
		while (after(one.data_end(), one.next) > 0 && after(limit, one.next) > 0) {
			const auto left = static_cast<std::size_t>(after(one.data_end(), one.next));
			const auto count = std::min({left, one.part,
				static_cast<std::size_t>(after(limit, one.next))});
			const auto offset = one.next - one.unacknowledged;
			send_segment(ends, one, one.next, count == left ? push : 0,
				{one.to_guest.data() + offset, count});
			one.next += static_cast<std::uint32_t>(count);
		}
		if (one.host_ended && !one.end_acknowledged && one.next == one.data_end()) {
			send_segment(ends, one, one.next, fin);
			++one.next;
		}
		if (after(one.next, one.furthest) > 0)
			one.furthest = one.next;
		const bool waits = one.next != one.unacknowledged || one.to_guest.size() != 0;
		if (waits && one.due == 0)
			one.due = now + first_wait;
		/* Room that the guest does not know of. */
		if (!one.guest_ended && after(one.expected + static_cast<std::uint32_t>(own_room(one)),
				one.edge) >= static_cast<std::int32_t>(most_held / 4))
			one.owes = true;
		if (one.owes)
			send_segment(ends, one, one.next, 0);
	}
	/* The guest did not answer in time. Whether to go on. */
	bool is_late(const Ends &ends, Connection &one)
	{
		if (++one.tries > most_tries)
			return false;
		if (one.state == Connection::State::answering) {
			answer(ends, one);
			return true;
		}
		if (one.state == Connection::State::calling) {
			call_guest(ends, one);
			return true;
		}
		one.due = now + (first_wait << std::min(one.tries, 6U));
		one.repeats = 0;
		if (one.room == 0 && one.to_guest.size() != 0) {
			/* It is alive, but full; one byte asks whether it still is. */
			if (one.next == one.unacknowledged || one.next == one.unacknowledged + 1) {
				send_segment(ends, one, one.unacknowledged, 0, {one.to_guest.data(), 1});
				one.next = one.unacknowledged + 1;
				if (after(one.next, one.furthest) > 0)
					one.furthest = one.next;
				one.tries = std::min(one.tries, 6U);
				return true;
			}
		}
		one.next = one.unacknowledged;
		return true;
	}
	[[nodiscard]] static bool is_over(const Connection &one)
	{
		return one.guest_ended && one.told_host && one.host_ended && one.end_acknowledged;
	}
	void take_tcp(const Ends &ends, std::span<const std::uint8_t> bytes)
	{
		if (bytes.size() < tcp_bytes)
			return;
		const std::size_t header = static_cast<std::size_t>(bytes[12] >> 4U) * 4;
		if (header < tcp_bytes || header > bytes.size())
			return;
		const Segment segment{ends, double_word(bytes, 4), double_word(bytes, 8), bytes[13],
			word(bytes, 14), bytes.subspan(tcp_bytes, header - tcp_bytes),
			bytes.subspan(header)};
		const bool is_new = (segment.flags & (syn | ack | rst | fin)) == syn;
		const auto found = connections.find(ends);
		if (found != connections.end()) {
			if (take_segment(segment, found->second))
				return;
			connections.erase(found);
			if (!is_new)
				return;
		}
		if (is_new)
			begin(segment);
		else
			refuse(segment);
	}

	/* --- UDP --- */

	void take_udp(const Ends &ends, std::span<const std::uint8_t> bytes)
	{
		if (bytes.size() < udp_bytes)
			return;
		const std::size_t length = word(bytes, 4);
		const auto where = resolve(ends.other, ends.other_port);
		if (length < udp_bytes || length > bytes.size() || where == 0 || ends.other_port == 0)
			return;
		const auto data = bytes.subspan(udp_bytes, length - udp_bytes);
		const std::pair key{ends.guest, ends.guest_port};
		auto found = exchanges.find(key);
		if (found == exchanges.end()) {
			if (exchanges.size() >= most_exchanges)
				exchanges.erase(std::ranges::min_element(exchanges, {},
					[](const auto &one) { return one.second.last; }));
			Exchange exchange;
			exchange.file = File{socket(AF_INET, SOCK_DGRAM, 0)};
			if (exchange.file.get() < 0 || !do_not_block(exchange.file.get()))
				return;
			found = exchanges.emplace(key, std::move(exchange)).first;
		}
		auto &exchange = found->second;
		exchange.last = now;
		if (ends.other == names_address) {
			exchange.asked_names = true;
			exchange.names = where;
		} else if (ends.other_port != 53) {
			exchange.only_names = false;
		}
		if (std::ranges::find(exchange.peers, where) == exchange.peers.end()) {
			if (exchange.peers.size() >= most_peers)
				exchange.peers.erase(exchange.peers.begin());
			exchange.peers.push_back(where);
		}
		const auto to = place(where, ends.other_port);
		(void)!sendto(exchange.file.get(), data.data(), data.size(), MSG_NOSIGNAL | MSG_DONTWAIT,
			reinterpret_cast<const sockaddr *>(&to), sizeof(to));
		bytes_out += data.size();
	}
	/* Whether its socket still works. */
	bool answer_udp(const std::pair<Address, std::uint16_t> &guest, Exchange &exchange)
	{
		for (int count = 0; count < 32; ++count) {
			sockaddr_in who{};
			socklen_t length = sizeof(who);
			const auto got = recvfrom(exchange.file.get(), buffer.data() + udp_bytes,
				buffer.size() - udp_bytes, MSG_DONTWAIT, reinterpret_cast<sockaddr *>(&who), &length);
			if (got < 0)
				return only_later() || errno == ECONNREFUSED;
			if (std::ranges::find(exchange.peers, ntohl(who.sin_addr.s_addr)) ==
			    exchange.peers.end())
				continue;
			exchange.last = now;
			bytes_in += static_cast<std::uint64_t>(got);
			auto from = ntohl(who.sin_addr.s_addr);
			const auto port = ntohs(who.sin_port);
			if (exchange.asked_names && from == exchange.names && port == 53)
				from = names_address;
			const std::span bytes{reinterpret_cast<std::uint8_t *>(buffer.data()),
				udp_bytes + static_cast<std::size_t>(got)};
			if (bytes.size() > 0xffff - ip_bytes)
				continue;
			put_word(bytes, 0, port);
			put_word(bytes, 2, guest.second);
			put_word(bytes, 4, bytes.size());
			put_word(bytes, 6, 0);
			const auto sum = checksum(sum_of(bytes,
				pseudo_sum(from, guest.first, udp, bytes.size())));
			/* 0 would say that there is none. */
			put_word(bytes, 6, sum == 0 ? 0xffff : sum);
			send_ip(udp, from, guest.first, bytes);
		}
		return true;
	}

	/* --- all of it --- */

	void take_packet(std::string &packet)
	{
		const std::span all{reinterpret_cast<std::uint8_t *>(packet.data()), packet.size()};
		if (all.size() < ip_bytes || all[0] >> 4U != 4)
			return;
		const std::size_t header = (all[0] & 15U) * 4U, length = word(all, 2);
		/* Parts of a packet are left out; the guest makes none that it need not. */
		if (header < ip_bytes || length < header || length > all.size() ||
		    (word(all, 6) & 0x3fffU) != 0)
			return;
		const auto payload = all.subspan(header, length - header);
		const auto from = double_word(all, 12), to = double_word(all, 16);
		if (from >> 8U != router_address >> 8U)
			return;
		if (all[9] == icmp) {
			/* Whether the router is there; who is outside cannot be asked. */
			if (payload.size() < 8 || payload[0] != 8 ||
			    (to != router_address && to != names_address))
				return;
			payload[0] = 0;
			put_word(payload, 2, 0);
			put_word(payload, 2, checksum(sum_of(payload)));
			send_ip(icmp, to, from, payload);
			return;
		}
		if (payload.size() < 4 || (all[9] != tcp && all[9] != udp))
			return;
		const Ends ends{from, word(payload, 0), to, word(payload, 2)};
		if (all[9] == tcp)
			take_tcp(ends, payload);
		else
			take_udp(ends, payload);
	}

	/* What poll() said of a connection. Whether it still lives. */
	bool look_at(const Ends &ends, Connection &one, short events)
	{
		if (one.state == Connection::State::connecting) {
			if (events == 0)
				return true;
			int error = 0;
			socklen_t length = sizeof(error);
			if (getsockopt(one.file.get(), SOL_SOCKET, SO_ERROR, &error, &length) != 0 ||
			    error != 0 || (events & POLLOUT) == 0) {
				++failed;
				send_tcp(ends, 0, one.expected, rst | ack, 0);
				return false;
			}
			++connected;
			/* Its own first number comes before the first byte. */
			++one.unacknowledged;
			one.next = one.furthest = one.unacknowledged;
			one.state = Connection::State::answering;
			answer(ends, one);
			return true;
		}
		const bool reads = (events & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) != 0;
		return !reads || take_from_host(one);
	}

	void run()
	{
		std::vector<pollfd> files;
		std::vector<Connections::iterator> polled;
		std::vector<std::map<std::pair<Address, std::uint16_t>, Exchange>::iterator> polled_udp;
		std::deque<std::string> packets;
		while (!stopping.load()) {
			now = ounce_monotonic_ns();
			{
				const std::lock_guard lock{mutex};
				packets.swap(waiting);
			}
			for (auto &packet : packets)
				take_packet(packet);
			packets.clear();

			const bool full = calls.is_full(), ready = guest_is_ready.load();
			Time next = now + 10 * second;
			hold_door();
			files.assign(1, {bell.get(), POLLIN, 0});
			polled.clear();
			polled_udp.clear();
			for (auto at = connections.begin(); at != connections.end();) {
				auto &one = at->second;
				bool lives = give_host(one);
				if (lives && one.due != 0 && one.due <= now)
					lives = is_late(at->first, one);
				if (lives && !full)
					give_guest(at->first, one);
				/* One side has ended, and the other says nothing any more. */
				if (lives && (one.guest_ended || one.end_acknowledged) &&
				    now - one.last > half_closed_life)
					lives = false;
				if (!lives) {
					send_tcp(at->first, one.next, one.expected, rst | ack, 0);
					break_off(one);
				}
				if (!lives || is_over(one)) {
					at = connections.erase(at);
					continue;
				}
				short events = 0;
				if (one.state == Connection::State::connecting || one.to_host.size() != 0)
					events |= POLLOUT;
				if (one.state == Connection::State::open && !one.host_ended && !full &&
				    one.to_guest.size() < most_held / 2)
					events |= POLLIN;
				if (one.due != 0)
					next = std::min(next, one.due);
				if (events != 0) {
					files.push_back({one.file.get(), events, 0});
					polled.push_back(at);
				}
				++at;
			}
			for (auto at = exchanges.begin(); at != exchanges.end();) {
				if (now - at->second.last >
				    (at->second.only_names ? names_life : exchange_life)) {
					at = exchanges.erase(at);
					continue;
				}
				if (!full) {
					files.push_back({at->second.file.get(), POLLIN, 0});
					polled_udp.push_back(at);
				}
				++at;
			}
			count_connections.store(static_cast<unsigned>(connections.size()));
			count_exchanges.store(static_cast<unsigned>(exchanges.size()));

			/* Without a bell somebody has to look. */
			const bool deaf = bell.get() < 0;
			const std::size_t first_connection = 1;
			const auto door_place = files.size();
			if (door.get() >= 0)
				files.push_back({door.get(), POLLIN, 0});
			else if (calls.door && guest_is_ready.load())
				next = std::min(next, door_due);
			if (deaf)
				next = std::min(next, now + (files.size() > 1 ? 2 : 10) * millisecond);
			int milliseconds = static_cast<int>((next - now) / millisecond) + 1;
			asleep.store(true);
			{
				const std::lock_guard lock{mutex};
				if (!waiting.empty() || stopping.load() || ready != guest_is_ready.load() ||
				    (full && !calls.is_full()))
					milliseconds = 0;
			}
			auto *const first = files.data() + deaf;
			const int found = poll(first, files.size() - deaf, milliseconds);
			asleep.store(false);
			now = ounce_monotonic_ns();
			if (found <= 0) {
				/* Should poll() itself not work, this must not spin. */
				if (found < 0 && !only_later())
					std::this_thread::sleep_for(std::chrono::milliseconds{5});
				continue;
			}
			if (files[0].revents != 0) {
				char bytes[64];
				while (recv(bell.get(), bytes, sizeof(bytes), MSG_DONTWAIT) > 0) {
				}
				/* From now on it looks by itself. */
				if (!only_later())
					bell = File{};
			}
			if (door_place < files.size() && files[door_place].revents != 0)
				look_at_door();
			for (std::size_t index = 0; index < polled.size(); ++index) {
				const auto at = polled[index];
				if (!look_at(at->first, at->second, files[first_connection + index].revents)) {
					if (at->second.state != Connection::State::connecting)
						send_tcp(at->first, at->second.next, at->second.expected,
							rst | ack, 0);
					connections.erase(at);
				}
			}
			for (std::size_t index = 0; index < polled_udp.size(); ++index)
				if (files[first_connection + polled.size() + index].revents != 0 &&
				    !answer_udp(polled_udp[index]->first, polled_udp[index]->second))
					exchanges.erase(polled_udp[index]);
		}
	}

	const Calls calls;
	std::mutex mutex;
	std::deque<std::string> waiting;
	std::atomic<bool> stopping{false}, asleep{false}, guest_is_ready{false};
	File bell, button;
	std::atomic<unsigned> count_connections{0}, count_exchanges{0};
	std::atomic<bool> door_is_open{false};
	std::atomic<std::uint64_t> connected{0}, failed{0}, bytes_in{0}, bytes_out{0};

	/* The thread's own. */
	Time now{ounce_monotonic_ns()}, outside_until{}, door_due{};
	File door;
	unsigned door_port{20000};
	Outside known_outside;
	std::minstd_rand random{static_cast<unsigned>(now)};
	std::uint16_t packet_number{};
	std::vector<char> buffer = std::vector<char>(64U << 10U);
	Connections connections;
	std::map<std::pair<Address, std::uint16_t>, Exchange> exchanges;
	unsigned long thread{};
};

Router::Router(Calls calls) : inside_{std::make_unique<Inside>(std::move(calls))} {}

Router::~Router() = default;

void Router::from_guest(std::span<const std::uint8_t> packet)
{
	{
		const std::lock_guard lock{inside_->mutex};
		/* As any router does with more than it can take. */
		if (inside_->waiting.size() >= most_waiting)
			return;
		inside_->waiting.emplace_back(reinterpret_cast<const char *>(packet.data()),
			packet.size());
	}
	inside_->ring();
}

void Router::open_door() noexcept
{
	inside_->guest_is_ready.store(true);
	inside_->ring();
}

void Router::look() noexcept
{
	inside_->ring();
}

RouterUse Router::use() const noexcept
{
	return {inside_->count_connections.load(), inside_->count_exchanges.load(),
		inside_->door_is_open.load(),
		inside_->connected.load(), inside_->failed.load(), inside_->bytes_in.load(),
		inside_->bytes_out.load()};
}

} // namespace ouncarium::network

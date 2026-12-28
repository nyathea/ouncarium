// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/network.hpp"

#include <algorithm>
#include <cstring>

namespace ouncarium::devices {
namespace {

/* Queue 1 is the one that sends. */
constexpr unsigned device_id = 1, receive = 0, queue_entries = 256;
/* Not VIRTIO_NET_F_STATUS, which would say that the cable is in: Linux then looks for that
 * in the background after it has switched the card on, and drops what is sent before.
 * Without it the cable is always in. */
constexpr std::uint64_t feature_mac = 1ULL << 5U;
/* virtio_net_hdr_v1, all of it 0 but the count of buffers. */
constexpr std::size_t header_bytes = 12, header_buffers = 10;
constexpr std::size_t largest_frame = 1514;

constexpr std::size_t ethernet_bytes = 14, ip_bytes = 20, udp_bytes = 8;
constexpr std::size_t arp_bytes = 28;
/* A BOOTP record up to its options, and the options' four first bytes. */
constexpr std::size_t bootp_bytes = 236, options_start = bootp_bytes + 4;
constexpr std::array<std::uint8_t, 4> options_mark{99, 130, 83, 99};
constexpr std::uint8_t option_mask = 1, option_router = 3, option_names = 6,
	option_wanted = 50, option_time = 51, option_type = 53, option_server = 54,
	option_end = 255;
constexpr std::uint8_t dhcp_discover = 1, dhcp_offer = 2, dhcp_request = 3,
	dhcp_accept = 5, dhcp_refuse = 6;

constexpr HardwareAddress router_card{0x52, 0x55, 10, 0, 2, 2};
constexpr std::array<std::uint8_t, 4> router{10, 0, 2, 2}, name_server{10, 0, 2, 3},
	mask{255, 255, 255, 0};
/* More than this and the router waits; more than that is lost. */
constexpr std::size_t many_packets = 256, most_packets = 8192;
constexpr std::uint8_t first_lease = 15, last_lease = 254;

std::uint16_t word(std::span<const std::uint8_t> bytes, std::size_t at)
{
	return static_cast<std::uint16_t>(bytes[at] << 8U | bytes[at + 1]);
}

void put_word(std::span<std::uint8_t> bytes, std::size_t at, std::size_t value)
{
	bytes[at] = static_cast<std::uint8_t>(value >> 8U);
	bytes[at + 1] = static_cast<std::uint8_t>(value);
}

void put(std::span<std::uint8_t> bytes, std::size_t at, std::span<const std::uint8_t> value)
{
	std::ranges::copy(value, bytes.begin() + static_cast<std::ptrdiff_t>(at));
}

std::uint16_t ip_checksum(std::span<const std::uint8_t> bytes)
{
	std::uint32_t sum = 0;
	for (std::size_t at = 0; at < bytes.size(); at += 2)
		sum += word(bytes, at);
	while (sum > 0xffff)
		sum = (sum & 0xffffU) + (sum >> 16U);
	return static_cast<std::uint16_t>(~sum);
}

bool is_for_dhcp(std::span<const std::uint8_t> frame)
{
	return frame.size() >= ethernet_bytes + ip_bytes + udp_bytes &&
		frame[ethernet_bytes] == 0x45 && frame[ethernet_bytes + 9] == 17 &&
		word(frame, ethernet_bytes + ip_bytes + 2) == 67;
}

/* The bytes of a DHCP option, or none. */
std::span<const std::uint8_t> option(std::span<const std::uint8_t> options, std::uint8_t code)
{
	for (std::size_t at = 0; at < options.size() && options[at] != option_end;) {
		if (options[at] == 0) {
			++at;
			continue;
		}
		if (at + 2 > options.size() || at + 2 + options[at + 1] > options.size())
			break;
		if (options[at] == code)
			return options.subspan(at + 2, options[at + 1]);
		at += 2 + options[at + 1];
	}
	return {};
}

} // namespace

Network::Network(HardwareAddress address)
	: Device{device_id, 2, queue_entries, feature_mac}, address_{address}
{
	cards_.fill(address);
}

Network::Network(HardwareAddress address, std::function<network::Outside()> outside,
	std::optional<network::Door> door)
	: Network{address}
{
	router_ = std::make_unique<network::Router>(network::Router::Calls{
		.outside = std::move(outside),
		.to_guest = [this](std::string packet) {
			{
				const std::lock_guard lock{mutex_};
				if (packets_.size() >= most_packets)
					return;
				packets_.push_back(std::move(packet));
				waiting_.store(packets_.size());
			}
			wake();
		},
		.is_full = [this] { return waiting_.load() >= many_packets; },
		.door = door});
}

void Network::open_door() noexcept
{
	if (router_ != nullptr)
		router_->open_door();
}

network::RouterUse Network::use() const noexcept
{
	return router_ == nullptr ? network::RouterUse{} : router_->use();
}

void Network::reset()
{
	leases_.clear();
	cards_.fill(address_);
	room_.clear();
	const std::lock_guard lock{mutex_};
	packets_.clear();
	waiting_.store(0);
}

void Network::read_config(std::size_t offset, std::span<std::byte> bytes)
{
	const auto &config = address_;
	std::ranges::fill(bytes, std::byte{});
	if (offset < config.size())
		std::memcpy(bytes.data(), config.data() + offset,
			std::min(bytes.size(), config.size() - offset));
}

bool Network::send(std::span<const std::uint8_t> frame)
{
	Request room;
	if (!room_.empty()) {
		room = std::move(room_.front());
		room_.pop_front();
	} else if (!take(receive, room)) {
		return false;
	}
	std::array<std::uint8_t, header_bytes> header{};
	header[header_buffers] = 1;
	const auto written = room.write(0, std::as_bytes(std::span{header}));
	complete(room, written + room.write(written, std::as_bytes(frame)));
	return true;
}

void Network::deliver()
{
	for (;;) {
		std::string packet;
		{
			const std::lock_guard lock{mutex_};
			if (packets_.empty())
				return;
			packet = std::move(packets_.front());
			packets_.pop_front();
		}
		std::array<std::uint8_t, largest_frame> bytes;
		const std::span frame{bytes.data(),
			std::min(bytes.size(), ethernet_bytes + packet.size())};
		std::memcpy(bytes.data() + ethernet_bytes, packet.data(), frame.size() - ethernet_bytes);
		put(frame, 0, cards_[frame[ethernet_bytes + 19]]);
		put(frame, 6, router_card);
		put_word(frame, 12, 0x0800);
		const bool sent = send(frame);
		std::size_t left;
		{
			const std::lock_guard lock{mutex_};
			if (!sent)
				packets_.push_front(std::move(packet));
			left = packets_.size();
			waiting_.store(left);
		}
		if (!sent)
			return;
		if (left == many_packets - 1)
			router_->look();
	}
}

void Network::run()
{
	deliver();
}

void Network::handle(Request &&request)
{
	if (request.queue == receive) {
		room_.push_back(std::move(request));
		deliver();
		return;
	}
	std::array<std::uint8_t, header_bytes + largest_frame> bytes;
	const auto size = request.read(0, std::as_writable_bytes(std::span{bytes}));
	complete(request, 0);
	if (size < header_bytes + ethernet_bytes)
		return;
	const std::span<const std::uint8_t> frame{bytes.data() + header_bytes, size - header_bytes};
	switch (word(frame, 12)) {
	case 0x0806:
		answer_arp(frame);
		break;
	case 0x0800:
		if (frame.size() < ethernet_bytes + ip_bytes)
			break;
		if (std::ranges::equal(frame.subspan(ethernet_bytes + 12, 3), std::span{router}.first(3)))
			std::ranges::copy(frame.subspan(6, 6), cards_[frame[ethernet_bytes + 15]].begin());
		if (is_for_dhcp(frame))
			answer_dhcp(frame);
		else if (router_ != nullptr)
			router_->from_guest(frame.subspan(ethernet_bytes));
		break;
	default:
		break;
	}
}

void Network::answer_arp(std::span<const std::uint8_t> frame)
{
	if (frame.size() < ethernet_bytes + arp_bytes)
		return;
	const auto arp = frame.subspan(ethernet_bytes, arp_bytes);
	const auto wanted = arp.subspan(24, 4);
	if (std::ranges::equal(arp.subspan(14, 3), std::span{router}.first(3)))
		std::ranges::copy(arp.subspan(8, 6), cards_[arp[17]].begin());
	if (word(arp, 6) != 1 ||
	    !(std::ranges::equal(wanted, router) || std::ranges::equal(wanted, name_server)))
		return;
	std::array<std::uint8_t, ethernet_bytes + arp_bytes> reply;
	std::ranges::copy(frame.first(reply.size()), reply.begin());
	put(reply, 0, arp.subspan(8, 6));
	put(reply, 6, router_card);
	const auto body = std::span{reply}.subspan(ethernet_bytes);
	put_word(body, 6, 2);
	put(body, 8, router_card);
	put(body, 14, wanted);
	put(body, 18, arp.subspan(8, 10));
	(void)send(reply);
}

std::uint8_t Network::lease(const HardwareAddress &card, std::uint8_t wanted)
{
	const HardwareAddress nobody{};
	if (const auto had = std::ranges::find(leases_, card); had != leases_.end())
		return static_cast<std::uint8_t>(first_lease + (had - leases_.begin()));
	auto index = static_cast<std::size_t>(wanted - first_lease);
	if (wanted < first_lease || wanted > last_lease ||
	    (index < leases_.size() && leases_[index] != nobody))
		index = static_cast<std::size_t>(
			std::ranges::find(leases_, nobody) - leases_.begin());
	if (index > last_lease - first_lease)
		return 0;
	if (index >= leases_.size())
		leases_.resize(index + 1, nobody);
	leases_[index] = card;
	return static_cast<std::uint8_t>(first_lease + index);
}

void Network::answer_dhcp(std::span<const std::uint8_t> frame)
{
	/* Only whole datagrams with a plain header, which DHCP clients send. */
	constexpr std::size_t before = ethernet_bytes + ip_bytes + udp_bytes;
	if (frame.size() < before + options_start)
		return;
	const auto asked = frame.subspan(before);
	const auto options = asked.subspan(options_start);
	const auto type = option(options, option_type);
	if (asked[0] != 1 || type.empty() ||
	    !std::ranges::equal(asked.subspan(bootp_bytes, 4), options_mark) ||
	    (type[0] != dhcp_discover && type[0] != dhcp_request))
		return;
	HardwareAddress card;
	std::ranges::copy(asked.subspan(28, card.size()), card.begin());
	/* The address it wants, or already has. */
	auto wanted = option(options, option_wanted);
	if (wanted.size() != 4)
		wanted = asked.subspan(12, 4);
	const bool inside = std::ranges::equal(wanted.first(3), std::span{router}.first(3));
	const auto number = lease(card, inside ? wanted[3] : 0);
	if (number == 0)
		return;

	std::array<std::uint8_t, before + options_start + 64> reply{};
	const std::span bytes{reply};
	put(bytes, 0, card);
	put(bytes, 6, router_card);
	put_word(bytes, 12, 0x0800);
	const auto ip = bytes.subspan(ethernet_bytes);
	ip[0] = 0x45;
	put_word(ip, 2, ip.size());
	ip[8] = 64;
	ip[9] = 17;
	put(ip, 12, router);
	const std::array<std::uint8_t, 4> given{router[0], router[1], router[2], number};
	/* A client without an address yet may ask for a broadcast. */
	if ((asked[10] & 0x80U) != 0)
		std::ranges::fill(ip.subspan(16, 4), 255);
	else
		put(ip, 16, given);
	put_word(ip, 10, ip_checksum(ip.first(ip_bytes)));
	const auto udp = ip.subspan(ip_bytes);
	put_word(udp, 0, 67);
	put_word(udp, 2, 68);
	put_word(udp, 4, udp.size());
	const auto answer = udp.subspan(udp_bytes);
	put(answer, 0, asked.first(12));
	answer[0] = 2;
	put(answer, 16, given);
	put(answer, 20, router);
	put(answer, 28, asked.subspan(28, 16));
	put(answer, bootp_bytes, options_mark);

	std::size_t at = options_start;
	const auto add = [&](std::uint8_t code, std::span<const std::uint8_t> value) {
		answer[at] = code;
		answer[at + 1] = static_cast<std::uint8_t>(value.size());
		put(answer, at + 2, value);
		at += 2 + value.size();
	};
	const bool refused = type[0] == dhcp_request && inside && wanted[3] != number;
	const std::array<std::uint8_t, 1> kind{type[0] == dhcp_discover ? dhcp_offer :
		refused ? dhcp_refuse : dhcp_accept};
	const std::array<std::uint8_t, 4> day{0, 1, 0x51, 0x80};
	add(option_type, kind);
	add(option_server, router);
	if (!refused) {
		add(option_time, day);
		add(option_mask, mask);
		add(option_router, router);
		add(option_names, name_server);
	}
	answer[at] = option_end;
	(void)send(reply);
}

} // namespace ouncarium::devices

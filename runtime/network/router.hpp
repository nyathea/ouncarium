// SPDX-License-Identifier: GPL-2.0-or-later
/* What is behind the guest's network card: a router that ends each TCP connection and
 * UDP exchange of the guest's, and makes it again with a socket of this program's. So the
 * guest needs no address outside, and nobody outside can call it, except
 * at a Door. It reaches whatever the console reaches, but not the console itself. */
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace ouncarium::network {

/* The first byte of an address is the highest here. */
using Address = std::uint32_t;
constexpr Address address(unsigned a, unsigned b, unsigned c, unsigned d)
{
	return a << 24U | b << 16U | c << 8U | d;
}
/* The guest's side of it. */
constexpr Address router_address = address(10, 0, 2, 2), names_address = address(10, 0, 2, 3);

/* 0 is an address that is not there. */
struct Outside final {
	/* Who answers what the guest asks of names_address. */
	Address names{};
	/* This machine, which the guest must not reach. */
	Address own{};
};

/* Who calls this port of the console is put through to the guest. */
struct Door final {
	std::uint16_t port{};
	Address guest{};
	std::uint16_t guest_port{};
};

struct RouterUse final {
	/* Now. */
	unsigned connections{}, exchanges{};
	bool door_is_open{};
	/* Since the start. */
	std::uint64_t connected{}, failed{}, bytes_in{}, bytes_out{};
};

class Router final {
public:
	/* All run on the router's thread. `to_guest` takes whole IP packets, `is_full` says
	 * that the guest has many yet to take. */
	struct Calls final {
		std::function<Outside()> outside;
		std::function<void(std::string packet)> to_guest;
		std::function<bool()> is_full;
		std::optional<Door> door{};
	};

	explicit Router(Calls calls);
	~Router();
	Router(const Router &) = delete;
	Router &operator=(const Router &) = delete;

	/* These may be used on any thread. */
	void from_guest(std::span<const std::uint8_t> packet);
	/* The guest is ready for who comes through the door; until then it is shut. */
	void open_door() noexcept;
	/* The guest is not full any more. */
	void look() noexcept;
	[[nodiscard]] RouterUse use() const noexcept;

private:
	struct Inside;
	const std::unique_ptr<Inside> inside_;
};

} // namespace ouncarium::network

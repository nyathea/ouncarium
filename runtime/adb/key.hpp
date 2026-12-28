// SPDX-License-Identifier: GPL-2.0-or-later
/* An RSA key of 2048 bits for one start of the guest. It is made in memory and never
 * written anywhere. */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

namespace ouncarium::adb {

using Number = std::array<std::uint64_t, 32>;
using Random = std::function<void(std::span<std::byte>)>;

class Key final {
public:
	explicit Key(const Random &random);
	~Key();
	Key(const Key &) = delete;
	Key &operator=(const Key &) = delete;
	/* As adb writes public keys. */
	[[nodiscard]] std::string public_text() const;
	/* RSASSA-PKCS1-v1_5; adb has its 20 random bytes in the place of a SHA-1. */
	[[nodiscard]] std::string sign(std::span<const std::byte, 20> token) const;

private:
	Number modulus_{}, exponent_{};
};

} // namespace ouncarium::adb

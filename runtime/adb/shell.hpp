// SPDX-License-Identifier: GPL-2.0-or-later
/* Runs one command in Android as "adb shell" does, over any line to its adbd. */
#pragma once

#include "runtime/adb/key.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace ouncarium::adb {

/* Where adbd listens. */
constexpr std::uint32_t port = 5555;

/* A call to adbd that has been answered. */
class Line {
public:
	virtual ~Line() = default;
	virtual bool send(std::string_view bytes) = 0;
	/* Exactly `length` bytes. */
	virtual std::optional<std::string> receive(std::size_t length) = 0;
};

/* What the command printed, or nothing if it could not run to its end. */
std::optional<std::string> run(Line &line, const Key &key, std::string_view command);

} // namespace ouncarium::adb

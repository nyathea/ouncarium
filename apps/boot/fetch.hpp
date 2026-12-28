// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "unpack.hpp"

#include <atomic>
#include <functional>
#include <string>

/* A download over https, in one piece whatever the connection does: when it breaks,
 * the next one goes on at the same place. */
struct Fetch final {
	enum class End { whole, refused, missing, failed };

	std::string url;
	/* May refuse, when it has all that it wants or something is wrong with it. */
	Sink sink;
	const std::atomic<bool> &cancel;
	/* Lines for the log. */
	std::function<void(const std::string &)> log;

	[[nodiscard]] End run();
};

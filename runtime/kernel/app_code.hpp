// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

/* Code of apps made ahead of time, by the program itself.
 *
 * Android's own libraries have such code from the start (host/port/ahead_code.hpp). What
 * apps bring along is not known before, so it runs the slow way the first time. The engine
 * notes what of it runs often (host/port/ran_code.hpp), Linux says which library that is
 * (os-Ounce/app_code.c), and a thread here makes code of it while a CPU has nothing better
 * to do (convert/library.hpp). The next time the app is opened, the engine has it. */
namespace ouncarium::app_code {

struct Options final {
	/* Where the files with the code are. */
	std::string folder;
	/* What all of this takes at most. Without an app it takes next to nothing. */
	std::size_t memory{std::size_t{64} << 20};
	/* The same while code is made, which is a matter of seconds. */
	std::size_t while_making{std::size_t{128} << 20};
	/* How much memory the whole program has left. When that is little, this one gives the
	 * code back that takes the most. Without it there is always enough. */
	std::function<std::size_t()> left;
	/* Gets lines for the log, from another thread. */
	std::function<void(std::string_view)> tell;
};

/* Needs Android's code to be there. */
void start(Options options);
/* Linux does not run any more, or its last request will not be answered. */
void stop();

} // namespace ouncarium::app_code

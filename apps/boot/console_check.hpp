// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <functional>
#include <string>

/* Finds out what the console allows this program and others: numbers of the program itself, the
 * signed rights of the system's programs, the memory of its menus, memory on request, and
 * whether the program gets to know of a fault. Nothing on the console changes. If a
 * fault is not passed on, the last part ends the program with a crash report.
 *
 * `log` has each line on the SD card before it returns. `show` says how far it is, and false
 * when it shall stop. The rights go to the file `rights_file` for tools/rights.py.
 * Returns the result in a few words. */
[[nodiscard]] std::string check_console(const std::function<void(const std::string &)> &log,
	const std::function<bool(const std::string &)> &show, const char *rights_file);

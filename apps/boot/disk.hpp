// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <string>

/* Whether a file is at `path`. Only a whole disk ever gets its name. */
[[nodiscard]] bool has_disk(const std::string &path);

/* Makes the disk that a recipe of get-android.py describes, which
 * writes only the few places that matter. Returns what went wrong, or nothing. */
[[nodiscard]] std::string make_disk_from(const std::string &recipe,
	const std::string &path);

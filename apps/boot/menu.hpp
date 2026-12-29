// SPDX-License-Identifier: GPL-2.0-or-later
/* A page of the program's menu, which looks like a boot loader's: a title, a box with the
 * entries, and below it what the buttons do. Nothing here is of Horizon. */
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

struct Menu final {
	struct Entry final {
		std::string name;
		/* What it is set to. */
		std::string value{};
		/* Shown below the box while it is the chosen one. */
		std::string help{};
		/* Left and right change it too. */
		bool is_switch{};
	};

	std::string title;
	/* In the box, above the entries. */
	std::vector<std::string> text{};
	std::vector<Entry> entries{};
	std::vector<std::string> keys{};
	std::size_t at{};
	/* Until the chosen entry starts by itself. */
	std::optional<unsigned> seconds{};

	/* False when it is at the end already. */
	bool move(int by) noexcept;
	/* For a terminal of this size. It takes all of it. */
	[[nodiscard]] std::string draw(int rows, int columns) const;
};

/* "[#####.....]", all of `width` characters. */
[[nodiscard]] std::string progress_bar(double part, int width);

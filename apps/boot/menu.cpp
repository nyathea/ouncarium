// SPDX-License-Identifier: GPL-2.0-or-later
#include "menu.hpp"

#include <algorithm>
#include <string_view>
#include <utility>

namespace {

/* Lines below the box. */
constexpr int below = 9;
constexpr int first_line = 4;
constexpr int indent = 6;
constexpr int name_width = 40;

bool begins_character(char byte)
{
	return (static_cast<unsigned char>(byte) & 0xc0) != 0x80;
}

int width_of(std::string_view text)
{
	return static_cast<int>(std::ranges::count_if(text, begins_character));
}

/* Exactly so wide. */
std::string fit(std::string_view text, int width)
{
	std::string line;
	int used = 0;
	for (const char byte : text) {
		if (begins_character(byte) && ++used > width)
			break;
		line += byte;
	}
	line.append(static_cast<std::size_t>(std::max(0, width - used)), ' ');
	return line;
}

std::vector<std::string> wrap(std::string_view text, int width)
{
	std::vector<std::string> lines(1);
	while (!text.empty()) {
		const auto word = text.substr(0, text.find(' '));
		text.remove_prefix(std::min(word.size() + 1, text.size()));
		auto &line = lines.back();
		if (!line.empty() && width_of(line) + 1 + width_of(word) > width)
			lines.emplace_back(word);
		else
			line += (line.empty() ? "" : " ") + std::string{word};
	}
	return lines;
}

std::string repeat(std::string_view what, int times)
{
	std::string text;
	for (int index = 0; index < times; ++index)
		text += what;
	return text;
}

} // namespace

bool Menu::move(int by) noexcept
{
	if (entries.empty())
		return false;
	const auto last = static_cast<std::ptrdiff_t>(entries.size()) - 1;
	const auto next = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(at) + by, 0, last);
	return std::exchange(at, static_cast<std::size_t>(next)) != static_cast<std::size_t>(next);
}

std::string Menu::draw(int rows, int columns) const
{
	/* The text goes to its place without line feeds, so that nothing moves up. */
	std::string all = "\x1b[?25l\x1b[m\x1b[H\x1b[J";
	const auto put = [&all](int row, int column, const std::string &what) {
		all += "\x1b[" + std::to_string(row) + ";" + std::to_string(column) + "H" + what;
	};
	put(2, std::max(1, (columns - width_of(title)) / 2 + 1), title);

	const int inside = columns - 4;
	const int last_line = rows - below;
	put(first_line, 2, "┌" + repeat("─", inside) + "┐");
	for (int row = first_line + 1; row < last_line; ++row) {
		put(row, 2, "│");
		put(row, columns - 1, "│");
	}
	put(last_line, 2, "└" + repeat("─", inside) + "┘");

	int row = first_line + 1;
	for (const auto &paragraph : text)
		for (const auto &line : wrap(paragraph, inside - 4)) {
			if (row >= last_line)
				break;
			put(row++, 5, line);
		}
	if (!text.empty() && !entries.empty())
		++row;

	/* As many as fit, with the chosen one among them. */
	const int count = static_cast<int>(entries.size()), chosen = static_cast<int>(at);
	const int fits = std::max(1, last_line - row);
	const int first = std::clamp(chosen - fits + 1, 0, std::max(0, count - fits));
	for (int index = first; index < std::min(count, first + fits); ++index) {
		const auto &entry = entries[static_cast<std::size_t>(index)];
		const auto line = fit((index == chosen ? "*" : " ") +
			(entry.value.empty() ? entry.name : fit(entry.name, name_width) + entry.value), inside);
		put(row + index - first, 3, index == chosen ? "\x1b[7m" + line + "\x1b[m" : line);
	}
	if (first > 0)
		put(row, columns, "▲");
	if (first + fits < count)
		put(last_line - 1, columns, "▼");

	row = last_line + 2;
	const auto tell = [&](const std::string &what) {
		for (const auto &line : wrap(what, columns - 2 * indent))
			if (row <= rows)
				put(row++, indent + 1, line);
	};
	for (const auto &line : keys)
		tell(line);
	if (at < entries.size() && !entries[at].help.empty()) {
		++row;
		tell(entries[at].help);
	}
	if (seconds) {
		++row;
		tell("The highlighted entry will be started automatically in " + std::to_string(*seconds) + "s.");
	}
	return all;
}

std::string progress_bar(double part, int width)
{
	const int inside = std::max(0, width - 2);
	const int full = std::clamp(static_cast<int>(part * inside), 0, inside);
	return "[" + std::string(static_cast<std::size_t>(full), '#') +
		std::string(static_cast<std::size_t>(inside - full), '.') + "]";
}

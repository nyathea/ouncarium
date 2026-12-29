// SPDX-License-Identifier: GPL-2.0-or-later
#include "screen.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

namespace ouncarium {

namespace {

#include "font.inc"

constexpr std::uint32_t rgb(std::uint32_t value)
{
	return 0xff000000 | (value & 0xff) << 16 | (value & 0xff00) |
		(value >> 16 & 0xff);
}

/* As a boot loader's, and Linux's after it. */
constexpr std::uint32_t background = rgb(0x000000);
constexpr std::uint32_t foreground = rgb(0xa8a8a8);
constexpr std::uint32_t help_colour = rgb(0x8a939c);

/* Blue and red are lighter than usual, which are hard to read on black. */
constexpr std::uint32_t first_colours[16] = {
	rgb(0x000000), rgb(0xd25050), rgb(0x55b955), rgb(0xc8a03c),
	rgb(0x5082e0), rgb(0xb45fc8), rgb(0x3cb4be), rgb(0xc8c8c8),
	rgb(0x707880), rgb(0xff7878), rgb(0x82e682), rgb(0xffd75f),
	rgb(0x82aaff), rgb(0xe696ff), rgb(0x78e6f0), rgb(0xffffff),
};

std::uint32_t colour_of(std::uint16_t index)
{
	if (index == default_foreground)
		return foreground;
	if (index == default_background || index > 255)
		return background;
	if (index < 16)
		return first_colours[index];
	if (index >= 232)
		return rgb(static_cast<std::uint32_t>(8 + 10 * (index - 232)) * 0x10101);
	const auto level = [](int value) {
		return static_cast<std::uint32_t>(value == 0 ? 0 : 55 + 40 * value);
	};
	const int cube = index - 16;
	return rgb(level(cube / 36) << 16 | level(cube / 6 % 6) << 8 | level(cube % 6));
}

std::uint32_t mix(std::uint32_t one, std::uint32_t other)
{
	return ((one >> 1) & 0x7f7f7f) + ((other >> 1) & 0x7f7f7f) | 0xff000000;
}

} // namespace

const std::uint16_t *glyph_rows(char32_t character)
{
	const auto *const found = std::lower_bound(std::begin(font_characters),
		std::end(font_characters), character,
		[](const auto &entry, char32_t value) { return entry.character < value; });
	const bool known = found != std::end(font_characters) &&
		found->character == character;
	/* A full block in half tone for what the font lacks. */
	return font_rows[known ? found->glyph : character == 0 ? ' ' : 0xb1];
}

Screen::Screen(int width, int height)
	: width_{width}, height_{height}, rows_{(height - 16) / cell_height},
	  columns_{width / cell_width},
	  pixels_(static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
		  background),
	  /* A character that no cell has, so that all are drawn. */
	  cells_(static_cast<std::size_t>(rows_) * static_cast<std::size_t>(columns_),
		  Cell{.character = 0xffffffff})
{
	changed(0, height);
}

void Screen::changed(int first, int last) noexcept
{
	if (changed_.first == changed_.last)
		changed_ = {first, last};
	else
		changed_ = {std::min(changed_.first, first), std::max(changed_.last, last)};
}

void Screen::fill(int left, int top, int width, int height, std::uint32_t colour)
{
	for (int y = top; y < top + height; ++y)
		std::fill_n(pixels_.begin() + static_cast<std::ptrdiff_t>(y) * width_ + left,
			width, colour);
}

void Screen::glyph(int left, int top, char32_t character, std::uint32_t ink,
	std::uint32_t paper, bool bold, bool underlined)
{
	const std::uint16_t *const rows = glyph_rows(character);
	for (int y = 0; y < cell_height; ++y) {
		unsigned bits = rows[y];
		if (bold)
			bits |= bits >> 1;
		if (underlined && (y == 28 || y == 29))
			bits = 0xffff;
		std::uint32_t *const line = pixels_.data() +
			static_cast<std::ptrdiff_t>(top + y) * width_ + left;
		for (int x = 0; x < cell_width; ++x)
			line[x] = (bits >> (15 - x) & 1) != 0 ? ink : paper;
	}
}

void Screen::draw_cell(int row, int column, const Cell &cell)
{
	std::uint16_t index = cell.foreground;
	if (cell.bold && index < 8)
		index = static_cast<std::uint16_t>(index + 8);
	std::uint32_t ink = colour_of(index), paper = colour_of(cell.background);
	if (cell.reversed)
		std::swap(ink, paper);
	if (cell.dim)
		ink = mix(ink, paper);
	glyph(column * cell_width, row * cell_height, cell.character, ink, paper,
		cell.bold, cell.underlined);
}

/* In half the size, where the screen has no room for a line of the terminal. */
void Screen::draw_help()
{
	const int top = rows_ * cell_height + (height_ - rows_ * cell_height - 16) / 2;
	fill(0, rows_ * cell_height, width_, height_ - rows_ * cell_height, background);
	int left = 8;
	for (const char character : help_) {
		if (left + 8 > width_)
			break;
		const std::uint16_t *const rows =
			glyph_rows(static_cast<unsigned char>(character));
		for (int y = 0; y < 16; ++y)
			for (int x = 0; x < 8; ++x) {
				const int shift = 14 - 2 * x;
				const int dots = ((rows[2 * y] >> shift & 1) +
					(rows[2 * y] >> (shift + 1) & 1) +
					(rows[2 * y + 1] >> shift & 1) +
					(rows[2 * y + 1] >> (shift + 1) & 1));
				if (dots != 0)
					pixels_[static_cast<std::size_t>((top + y) * width_ +
						left + x)] = dots > 1 ? help_colour :
						mix(help_colour, background);
			}
		left += 8;
	}
	help_shown_ = help_;
	changed(rows_ * cell_height, height_);
}

Screen::Changed Screen::draw(const Terminal &terminal, int back)
{
	const int rows = std::min(rows_, terminal.rows());
	const int columns = std::min(columns_, terminal.columns());
	const int first = -std::min(back, terminal.history_lines());

	for (int row = 0; row < rows; ++row) {
		const auto &line = terminal.row(row + first);
		for (int column = 0; column < columns; ++column) {
			Cell cell = line[static_cast<std::size_t>(column)];
			if (terminal.cursor_visible() && row + first == terminal.cursor_row() &&
			    column == terminal.cursor_column())
				cell.reversed = !cell.reversed;
			Cell &before = cells_[static_cast<std::size_t>(row * columns_ + column)];
			if (cell == before)
				continue;
			before = cell;
			draw_cell(row, column, cell);
			changed(row * cell_height, (row + 1) * cell_height);
		}
	}
	if (help_ != help_shown_)
		draw_help();
	return std::exchange(changed_, {});
}

} // namespace ouncarium

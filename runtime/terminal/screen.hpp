// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "terminal.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ouncarium {

/* A character's 32 rows of 16 dots, whose leftmost one is the highest bit. */
[[nodiscard]] const std::uint16_t *glyph_rows(char32_t character);

/* A picture of a terminal, with a line of help below. It draws
 * what has changed only. Pixels are 0xAABBGGRR. */
class Screen final {
public:
	static constexpr int cell_width = 16;
	static constexpr int cell_height = 32;

	Screen(int width, int height);

	/* The terminal that fits. */
	[[nodiscard]] int rows() const noexcept { return rows_; }
	[[nodiscard]] int columns() const noexcept { return columns_; }

	void set_help(std::string_view help) { help_ = help; }

	/* The rows of pixels that are new, from first to before last. */
	struct Changed final {
		int first;
		int last;
	};
	/* `back` is how many lines above its end the terminal is shown. */
	Changed draw(const Terminal &terminal, int back);

	[[nodiscard]] int width() const noexcept { return width_; }
	[[nodiscard]] int height() const noexcept { return height_; }
	[[nodiscard]] const std::uint32_t *row(int y) const noexcept
	{
		return pixels_.data() + static_cast<std::size_t>(y) *
			static_cast<std::size_t>(width_);
	}

private:
	void changed(int first, int last) noexcept;
	void fill(int left, int top, int width, int height, std::uint32_t colour);
	void glyph(int left, int top, char32_t character, std::uint32_t foreground,
		std::uint32_t background, bool bold, bool underlined);
	void draw_cell(int row, int column, const Cell &cell);
	void draw_help();

	const int width_;
	const int height_;
	const int rows_;
	const int columns_;
	std::vector<std::uint32_t> pixels_;
	Changed changed_{};
	/* What the picture shows. */
	std::vector<Cell> cells_;
	std::string help_;
	std::string help_shown_;
};

} // namespace ouncarium

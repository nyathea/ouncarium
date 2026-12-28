// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string_view>
#include <vector>

namespace ouncarium {

/* 0 to 255 are the usual palette's. */
constexpr std::uint16_t default_foreground = 256;
constexpr std::uint16_t default_background = 257;

struct Cell final {
	char32_t character{U' '};
	std::uint16_t foreground{default_foreground};
	std::uint16_t background{default_background};
	bool bold{};
	bool dim{};
	bool underlined{};
	bool reversed{};

	bool operator==(const Cell &) const = default;
};

/* A text terminal of the type that programs call "linux", which is what the
 * screen of a Linux PC without a desktop is. It knows nothing of pixels. */
class Terminal final {
public:
	Terminal(int rows, int columns, std::size_t history = 2000);

	void write(std::string_view text);

	/* A line feed also returns to the first column, for text that no
	 * terminal driver has prepared. */
	void set_line_feed_returns(bool returns) noexcept { feed_returns_ = returns; }

	[[nodiscard]] int rows() const noexcept { return rows_; }
	[[nodiscard]] int columns() const noexcept { return columns_; }
	/* Row 0 is the top one. Negative rows are lines that have left the
	 * screen, down to -history_lines(). */
	[[nodiscard]] const std::vector<Cell> &row(int index) const;
	[[nodiscard]] int history_lines() const noexcept
	{
		return static_cast<int>(history_.size());
	}

	[[nodiscard]] int cursor_row() const noexcept { return cursor_.row; }
	[[nodiscard]] int cursor_column() const noexcept { return cursor_.column; }
	[[nodiscard]] bool cursor_visible() const noexcept { return cursor_visible_; }

private:
	enum class State { text, escape, sequence, string, string_escape, charset };
	struct Cursor final {
		int row{};
		int column{};
		Cell style{};
		bool lines[2]{};
		int charset{};
	};
	using Rows = std::vector<std::vector<Cell>>;

	void reset();
	void byte(unsigned char value);
	void character(char32_t value);
	void control(unsigned char value);
	void escape(unsigned char value);
	void sequence(unsigned char final);
	void style();
	void mode(bool on);
	void put(char32_t value);
	void line_feed();
	void reverse_line_feed();
	void scroll_up(int from, int count);
	void scroll_down(int from, int count);
	void erase(int row, int from, int to);
	void erase_rows(int from, int to);
	void move(int row, int column);
	void other_screen(bool on);
	[[nodiscard]] Cell blank() const;
	[[nodiscard]] int number(std::size_t index, int otherwise) const;

	const int rows_;
	const int columns_;
	const std::size_t most_history_;
	Rows screen_;
	Rows main_screen_;
	bool on_other_screen_{};
	std::deque<std::vector<Cell>> history_;
	Cursor cursor_;
	Cursor saved_;
	Cursor main_cursor_;
	int top_{};
	int bottom_{};
	bool wraps_next_{};
	bool wraps_{true};
	bool inserts_{};
	bool origin_{};
	bool cursor_visible_{true};
	bool feed_returns_{};
	std::vector<bool> tabs_;

	State state_{State::text};
	std::vector<int> numbers_;
	char private_{};
	int charset_wanted_{};
	/* A UTF-8 character under way. */
	char32_t partial_{};
	int missing_{};
	char32_t least_{};
};

} // namespace ouncarium

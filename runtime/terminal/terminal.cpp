// SPDX-License-Identifier: GPL-2.0-or-later
#include "terminal.hpp"

#include <algorithm>
#include <utility>

namespace ouncarium {

namespace {

/* VT100's line drawing set, from '`' to '~'. */
constexpr char32_t line_drawing[] =
	U"\u25c6\u2592\u2409\u240c\u240d\u240a\u00b0\u00b1\u2424\u240b\u2518\u2510"
	U"\u250c\u2514\u253c\u23ba\u23bb\u2500\u23bc\u23bd\u251c\u2524\u2534\u252c"
	U"\u2502\u2264\u2265\u03c0\u2260\u00a3\u00b7";

bool combines(char32_t value)
{
	return (value >= 0x300 && value <= 0x36f) || value == 0x200b ||
		value == 0x200d || (value >= 0xfe00 && value <= 0xfe0f);
}

/* Characters that programs count as two columns. */
bool is_wide(char32_t value)
{
	return value >= 0x1100 && (value <= 0x115f ||
		(value >= 0x2e80 && value <= 0xa4cf && value != 0x303f) ||
		(value >= 0xac00 && value <= 0xd7a3) ||
		(value >= 0xf900 && value <= 0xfaff) ||
		(value >= 0xfe30 && value <= 0xfe6f) ||
		(value >= 0xff00 && value <= 0xff60) ||
		(value >= 0xffe0 && value <= 0xffe6) ||
		(value >= 0x1f300 && value <= 0x1faff) ||
		(value >= 0x20000 && value <= 0x3fffd));
}

/* The palette's nearest to a colour of 24 bits. */
std::uint16_t nearest(int red, int green, int blue)
{
	const auto level = [](int value) {
		return value < 48 ? 0 : value < 115 ? 1 : (value - 35) / 40;
	};
	const auto value_of = [](int index) {
		return index == 0 ? 0 : 55 + 40 * index;
	};
	const auto distance = [&](int r, int g, int b) {
		return (r - red) * (r - red) + (g - green) * (g - green) +
			(b - blue) * (b - blue);
	};
	const int r = level(red), g = level(green), b = level(blue);
	const int grey = std::clamp(((red + green + blue) / 3 - 3) / 10, 0, 23);
	const int shade = 8 + 10 * grey;
	return static_cast<std::uint16_t>(
		distance(shade, shade, shade) <
				distance(value_of(r), value_of(g), value_of(b)) ?
			232 + grey : 16 + 36 * r + 6 * g + b);
}

} // namespace

Terminal::Terminal(int rows, int columns, std::size_t history)
	: rows_{std::max(rows, 2)}, columns_{std::max(columns, 2)},
	  most_history_{history}
{
	reset();
}

void Terminal::reset()
{
	screen_.assign(static_cast<std::size_t>(rows_),
		std::vector<Cell>(static_cast<std::size_t>(columns_)));
	on_other_screen_ = false;
	cursor_ = saved_ = {};
	top_ = 0;
	bottom_ = rows_ - 1;
	wraps_next_ = inserts_ = origin_ = false;
	wraps_ = cursor_visible_ = true;
	tabs_.assign(static_cast<std::size_t>(columns_), false);
	for (std::size_t column = 8; column < tabs_.size(); column += 8)
		tabs_[column] = true;
}

const std::vector<Cell> &Terminal::row(int index) const
{
	if (index >= 0)
		return screen_[static_cast<std::size_t>(std::min(index, rows_ - 1))];
	const int back = std::min(-index, history_lines());
	return back == 0 ? screen_[0] : history_[history_.size() -
		static_cast<std::size_t>(back)];
}

void Terminal::write(std::string_view text)
{
	for (const char value : text)
		byte(static_cast<unsigned char>(value));
}

void Terminal::byte(unsigned char value)
{
	/* Strings end with BEL or ESC \, whatever is in them. */
	if (state_ == State::string || state_ == State::string_escape) {
		if (value == 7 || (state_ == State::string_escape && value == '\\'))
			state_ = State::text;
		else
			state_ = value == 27 ? State::string_escape : State::string;
		return;
	}
	if (value < 32 || value == 127) {
		missing_ = 0;
		control(value);
		return;
	}
	switch (state_) {
	case State::text:
		if (value < 0x80) {
			missing_ = 0;
			character(value);
		} else if (value < 0xc0) {
			if (missing_ == 0) {
				character(0xfffd);
				break;
			}
			partial_ = partial_ << 6 | (value & 0x3f);
			if (--missing_ == 0)
				character(partial_ < least_ || partial_ > 0x10ffff ||
						(partial_ >> 11) == 0x1b ?
					0xfffd : partial_);
		} else {
			missing_ = value < 0xe0 ? 1 : value < 0xf0 ? 2 : 3;
			partial_ = value & (0x3f >> missing_);
			least_ = missing_ == 1 ? 0x80 : missing_ == 2 ? 0x800 : 0x10000;
		}
		break;
	case State::escape:
		escape(value);
		break;
	case State::charset:
		cursor_.lines[charset_wanted_] = value == '0';
		state_ = State::text;
		break;
	case State::sequence:
		if (value >= '0' && value <= '9') {
			if (numbers_.empty())
				numbers_.push_back(0);
			int &last = numbers_.back();
			last = std::min(std::max(last, 0) * 10 + (value - '0'), 9999);
		} else if (value == ';' || value == ':') {
			if (numbers_.empty())
				numbers_.push_back(-1);
			if (numbers_.size() < 32)
				numbers_.push_back(-1);
		} else if (value == '[' && numbers_.empty() && private_ == 0) {
			/* The Linux console's own function keys, not for us. */
			private_ = '[';
		} else if (value >= '<' && value <= '?') {
			private_ = static_cast<char>(value);
		} else if (value < '@') {
			private_ = '!'; /* A kind of sequence that nothing here has. */
		} else {
			state_ = State::text;
			sequence(value);
		}
		break;
	case State::string:
	case State::string_escape:
		break;
	}
}

void Terminal::control(unsigned char value)
{
	switch (value) {
	case 8:
		wraps_next_ = false;
		cursor_.column = std::max(cursor_.column - 1, 0);
		break;
	case 9:
		wraps_next_ = false;
		do
			++cursor_.column;
		while (cursor_.column < columns_ - 1 &&
			!tabs_[static_cast<std::size_t>(cursor_.column)]);
		cursor_.column = std::min(cursor_.column, columns_ - 1);
		break;
	case 10:
	case 11:
	case 12:
		if (feed_returns_)
			cursor_.column = 0;
		line_feed();
		break;
	case 13:
		wraps_next_ = false;
		cursor_.column = 0;
		break;
	case 14:
		cursor_.charset = 1;
		break;
	case 15:
		cursor_.charset = 0;
		break;
	case 24:
	case 26:
		state_ = State::text;
		break;
	case 27:
		state_ = State::escape;
		break;
	default:
		break;
	}
}

void Terminal::escape(unsigned char value)
{
	state_ = State::text;
	switch (value) {
	case '[':
		numbers_.clear();
		private_ = 0;
		state_ = State::sequence;
		break;
	case ']':
	case 'P':
	case 'X':
	case '^':
	case '_':
		state_ = State::string;
		break;
	case '(':
	case ')':
		charset_wanted_ = value == ')' ? 1 : 0;
		state_ = State::charset;
		break;
	case '%':
	case '#':
	case ' ':
	case '*':
	case '+':
		/* One more byte, which nothing here depends on. */
		charset_wanted_ = 1;
		state_ = State::charset;
		break;
	case '7':
		saved_ = cursor_;
		break;
	case '8':
		cursor_ = saved_;
		wraps_next_ = false;
		break;
	case 'D':
		line_feed();
		break;
	case 'E':
		cursor_.column = 0;
		line_feed();
		break;
	case 'M':
		reverse_line_feed();
		break;
	case 'H':
		tabs_[static_cast<std::size_t>(cursor_.column)] = true;
		break;
	case 'c':
		reset();
		break;
	default:
		break;
	}
}

int Terminal::number(std::size_t index, int otherwise) const
{
	return index < numbers_.size() && numbers_[index] > 0 ?
		numbers_[index] : otherwise;
}

void Terminal::sequence(unsigned char final)
{
	if (private_ == '?') {
		if (final == 'h' || final == 'l')
			mode(final == 'h');
		return;
	}
	if (private_ != 0)
		return;
	const int count = number(0, 1);
	const int row = cursor_.row, column = cursor_.column;
	const int line = origin_ ? top_ : 0;
	/* Relative moves stop at the scrolling region's edge when they start
	 * inside it. */
	const int highest = row >= top_ ? top_ : 0;
	const int lowest = row <= bottom_ ? bottom_ : rows_ - 1;
	switch (final) {
	case '@': {
		auto &cells = screen_[static_cast<std::size_t>(row)];
		const int shifted = std::min(count, columns_ - column);
		std::move_backward(cells.begin() + column, cells.end() - shifted,
			cells.end());
		erase(row, column, column + shifted);
		break;
	}
	case 'A':
		move(std::max(row - count, highest), column);
		break;
	case 'B':
	case 'e':
		move(std::min(row + count, lowest), column);
		break;
	case 'C':
	case 'a':
		move(row, column + count);
		break;
	case 'D':
		move(row, column - count);
		break;
	case 'E':
		move(std::min(row + count, lowest), 0);
		break;
	case 'F':
		move(std::max(row - count, highest), 0);
		break;
	case 'G':
	case '`':
		move(row, count - 1);
		break;
	case 'H':
	case 'f':
		move(line + count - 1, number(1, 1) - 1);
		break;
	case 'd':
		move(line + count - 1, column);
		break;
	case 'I':
		for (int index = 0; index < count && cursor_.column < columns_ - 1; ++index)
			control(9);
		break;
	case 'Z':
		wraps_next_ = false;
		for (int index = 0; index < count && cursor_.column > 0; ++index)
			do
				--cursor_.column;
			while (cursor_.column > 0 &&
				!tabs_[static_cast<std::size_t>(cursor_.column)]);
		break;
	case 'J':
		wraps_next_ = false;
		switch (number(0, 0)) {
		case 0:
			erase(row, column, columns_);
			erase_rows(row + 1, rows_);
			break;
		case 1:
			erase_rows(0, row);
			erase(row, 0, column + 1);
			break;
		case 2:
			erase_rows(0, rows_);
			break;
		case 3:
			history_.clear();
			break;
		default:
			break;
		}
		break;
	case 'K':
		wraps_next_ = false;
		switch (number(0, 0)) {
		case 0:
			erase(row, column, columns_);
			break;
		case 1:
			erase(row, 0, column + 1);
			break;
		case 2:
			erase(row, 0, columns_);
			break;
		default:
			break;
		}
		break;
	case 'L':
		if (row >= top_ && row <= bottom_)
			scroll_down(row, count);
		break;
	case 'M':
		if (row >= top_ && row <= bottom_)
			scroll_up(row, count);
		break;
	case 'S':
		scroll_up(top_, count);
		break;
	case 'T':
		scroll_down(top_, count);
		break;
	case 'P': {
		auto &cells = screen_[static_cast<std::size_t>(row)];
		const int shifted = std::min(count, columns_ - column);
		std::move(cells.begin() + column + shifted, cells.end(),
			cells.begin() + column);
		erase(row, columns_ - shifted, columns_);
		break;
	}
	case 'X':
		erase(row, column, std::min(column + count, columns_));
		break;
	case 'b': {
		if (column == 0)
			break;
		const char32_t again =
			screen_[static_cast<std::size_t>(row)]
			       [static_cast<std::size_t>(column - (wraps_next_ ? 0 : 1))]
				       .character;
		for (int index = 0; index < std::min(count, rows_ * columns_); ++index)
			put(again);
		break;
	}
	case 'g':
		if (number(0, 0) == 3)
			tabs_.assign(tabs_.size(), false);
		else
			tabs_[static_cast<std::size_t>(column)] = false;
		break;
	case 'h':
	case 'l':
		for (const int which : numbers_) {
			if (which == 4)
				inserts_ = final == 'h';
			if (which == 20)
				feed_returns_ = final == 'h';
		}
		break;
	case 'm':
		style();
		break;
	case 'r': {
		const int first = count - 1;
		const int last = std::min(number(1, rows_), rows_) - 1;
		if (first < last) {
			top_ = first;
			bottom_ = last;
			move(origin_ ? top_ : 0, 0);
		}
		break;
	}
	case 's':
		saved_ = cursor_;
		break;
	case 'u':
		cursor_ = saved_;
		wraps_next_ = false;
		break;
	default:
		break;
	}
}

void Terminal::mode(bool on)
{
	for (const int which : numbers_)
		switch (which) {
		case 6:
			origin_ = on;
			move(on ? top_ : 0, 0);
			break;
		case 7:
			wraps_ = on;
			wraps_next_ = false;
			break;
		case 25:
			cursor_visible_ = on;
			break;
		case 47:
		case 1047:
		case 1049:
			other_screen(on);
			break;
		default:
			break;
		}
}

void Terminal::other_screen(bool on)
{
	if (on == on_other_screen_)
		return;
	on_other_screen_ = on;
	if (on) {
		main_screen_ = screen_;
		main_cursor_ = cursor_;
		erase_rows(0, rows_);
	} else {
		screen_ = std::move(main_screen_);
		cursor_ = main_cursor_;
	}
	wraps_next_ = false;
}

void Terminal::style()
{
	Cell &style = cursor_.style;
	const auto colour = [&](std::size_t &index) -> int {
		if (number(index + 1, 0) == 5 && index + 2 < numbers_.size()) {
			const int value = number(index + 2, 0);
			index += 2;
			return std::min(value, 255);
		}
		if (number(index + 1, 0) == 2 && index + 4 < numbers_.size()) {
			const int value = nearest(std::min(number(index + 2, 0), 255),
				std::min(number(index + 3, 0), 255),
				std::min(number(index + 4, 0), 255));
			index += 4;
			return value;
		}
		index = numbers_.size();
		return -1;
	};
	if (numbers_.empty())
		numbers_.push_back(0);
	for (std::size_t index = 0; index < numbers_.size(); ++index) {
		const int value = std::max(numbers_[index], 0);
		switch (value) {
		case 0: {
			const char32_t space = U' ';
			style = {};
			style.character = space;
			break;
		}
		case 1:
			style.bold = true;
			break;
		case 2:
			style.dim = true;
			break;
		case 4:
			style.underlined = true;
			break;
		case 7:
			style.reversed = true;
			break;
		case 21:
		case 22:
			style.bold = style.dim = false;
			break;
		case 24:
			style.underlined = false;
			break;
		case 27:
			style.reversed = false;
			break;
		case 38:
			if (const int found = colour(index); found >= 0)
				style.foreground = static_cast<std::uint16_t>(found);
			break;
		case 48:
			if (const int found = colour(index); found >= 0)
				style.background = static_cast<std::uint16_t>(found);
			break;
		case 39:
			style.foreground = default_foreground;
			break;
		case 49:
			style.background = default_background;
			break;
		default:
			if (value >= 30 && value <= 37)
				style.foreground = static_cast<std::uint16_t>(value - 30);
			else if (value >= 40 && value <= 47)
				style.background = static_cast<std::uint16_t>(value - 40);
			else if (value >= 90 && value <= 97)
				style.foreground = static_cast<std::uint16_t>(value - 82);
			else if (value >= 100 && value <= 107)
				style.background = static_cast<std::uint16_t>(value - 92);
			break;
		}
	}
}

/* What erased places look like: this kind of terminal keeps the background. */
Cell Terminal::blank() const
{
	Cell cell;
	cell.background = cursor_.style.background;
	return cell;
}

void Terminal::erase(int row, int from, int to)
{
	auto &cells = screen_[static_cast<std::size_t>(row)];
	std::fill(cells.begin() + std::clamp(from, 0, columns_),
		cells.begin() + std::clamp(to, 0, columns_), blank());
}

void Terminal::erase_rows(int from, int to)
{
	for (int row = from; row < to; ++row)
		erase(row, 0, columns_);
}

void Terminal::move(int row, int column)
{
	wraps_next_ = false;
	cursor_.row = std::clamp(row, origin_ ? top_ : 0,
		origin_ ? bottom_ : rows_ - 1);
	cursor_.column = std::clamp(column, 0, columns_ - 1);
}

void Terminal::scroll_up(int from, int count)
{
	count = std::min(count, bottom_ - from + 1);
	const auto first = screen_.begin() + from;
	/* Only what leaves at the top of the whole screen is worth keeping. */
	if (from == 0 && bottom_ == rows_ - 1 && !on_other_screen_)
		for (int index = 0; index < count && most_history_ > 0; ++index) {
			if (history_.size() == most_history_)
				history_.pop_front();
			history_.push_back(screen_[static_cast<std::size_t>(index)]);
		}
	std::rotate(first, first + count, screen_.begin() + bottom_ + 1);
	erase_rows(bottom_ + 1 - count, bottom_ + 1);
}

void Terminal::scroll_down(int from, int count)
{
	count = std::min(count, bottom_ - from + 1);
	std::rotate(screen_.begin() + from, screen_.begin() + bottom_ + 1 - count,
		screen_.begin() + bottom_ + 1);
	erase_rows(from, from + count);
}

void Terminal::line_feed()
{
	wraps_next_ = false;
	if (cursor_.row == bottom_)
		scroll_up(top_, 1);
	else if (cursor_.row < rows_ - 1)
		++cursor_.row;
}

void Terminal::reverse_line_feed()
{
	wraps_next_ = false;
	if (cursor_.row == top_)
		scroll_down(top_, 1);
	else if (cursor_.row > 0)
		--cursor_.row;
}

void Terminal::character(char32_t value)
{
	if (combines(value))
		return;
	if (cursor_.lines[cursor_.charset] && value >= '`' && value <= '~')
		value = line_drawing[value - '`'];
	put(value);
	if (is_wide(value))
		put(U' ');
}

void Terminal::put(char32_t value)
{
	if (wraps_next_ && wraps_) {
		cursor_.column = 0;
		line_feed();
	}
	auto &cells = screen_[static_cast<std::size_t>(cursor_.row)];
	if (inserts_)
		std::move_backward(cells.begin() + cursor_.column, cells.end() - 1,
			cells.end());
	Cell &cell = cells[static_cast<std::size_t>(cursor_.column)];
	cell = cursor_.style;
	cell.character = value;
	if (cursor_.column < columns_ - 1)
		++cursor_.column;
	else
		wraps_next_ = true;
}

} // namespace ouncarium

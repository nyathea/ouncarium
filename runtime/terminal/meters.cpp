// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/terminal/meters.hpp"
#include "runtime/terminal/screen.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <numeric>
#include <string>

namespace ouncarium {
namespace {

constexpr int cell = Screen::cell_width, line = Screen::cell_height;
constexpr int edge = 12;
/* Where each part of a line begins, and how many characters there are. */
constexpr int value_column = 5, bar_column = 10, detail_column = 19, columns = 30;
constexpr int bar_width = 8 * cell, bar_height = 20;

constexpr std::uint32_t paper = 0xb8000000, groove = 0xc0404040;
constexpr std::uint32_t ink = 0xffffffff, dim = 0xffc4b8b0;
constexpr std::uint32_t good = 0xff82e682, high = 0xff5fd7ff, full = 0xff7878ff;

std::uint32_t colour_of_load(double percent)
{
	return percent >= 90 ? full : percent >= 70 ? high : good;
}

[[gnu::format(printf, 1, 2)]] std::string text(const char *format, ...)
{
	char made[64];
	va_list arguments;
	va_start(arguments, format);
	(void)std::vsnprintf(made, sizeof(made), format, arguments);
	va_end(arguments);
	return made;
}

double part(std::uint64_t all, std::uint64_t left)
{
	return all == 0 ? 0 : 100 * (1 - static_cast<double>(std::min(left, all)) /
		static_cast<double>(all));
}

std::string of(std::uint64_t all, std::uint64_t left)
{
	constexpr double gibibyte = 1U << 30U;
	return text("%.1f/%.1f GB", static_cast<double>(all - std::min(left, all)) / gibibyte,
		static_cast<double>(all) / gibibyte);
}

std::string megahertz(double rate)
{
	return rate == 0 ? std::string{} : text("%.0f MHz", rate);
}

} // namespace

int MetersPicture::width() const noexcept
{
	return columns * cell + 2 * edge;
}

void MetersPicture::fill(int left, int top, int width, int height, std::uint32_t colour)
{
	for (int y = top; y < top + height; ++y)
		std::fill_n(pixels_.begin() + y * this->width() + left, width, colour);
}

void MetersPicture::write(int column, int top, std::string_view text, std::uint32_t colour)
{
	for (std::size_t at = 0; at < text.size() && column < columns; ++at, ++column) {
		char32_t character = static_cast<unsigned char>(text[at]);
		/* The degree sign is the only one that takes two bytes. */
		if (character == 0xc2 && at + 1 < text.size())
			character = static_cast<unsigned char>(text[++at]);
		const std::uint16_t *const rows = glyph_rows(character);
		for (int y = 0; y < line; ++y)
			for (int x = 0; x < cell; ++x)
				if ((rows[y] >> (cell - 1 - x) & 1) != 0)
					pixels_[static_cast<std::size_t>((top + y) * width() + edge +
						column * cell + x)] = colour;
	}
}

void MetersPicture::load(int top, std::string_view name, double percent)
{
	write(0, top, name, dim);
	write(value_column, top, text("%3.0f%%", percent), colour_of_load(percent));
}

void MetersPicture::bar(int top, double percent)
{
	const int left = edge + bar_column * cell, over = top + (line - bar_height) / 2;
	const int long_ = static_cast<int>(std::clamp(percent, 0.0, 100.0) * bar_width / 100);
	fill(left, over, bar_width, bar_height, groove);
	fill(left, over, long_, bar_height, colour_of_load(percent));
}

void MetersPicture::draw(const Meters &now)
{
	constexpr std::uint64_t mebibyte = 1U << 20U;
	const bool has_swap = now.swap != 0, has_network = now.received.has_value();
	const int lines = 5 + (has_swap ? 1 : 0) + (has_network ? 1 : 0) +
		(now.degrees != 0 ? 1 : 0) + (now.battery ? 1 : 0);
	height_ = lines * line + 2 * edge;
	pixels_.assign(static_cast<std::size_t>(width()) * static_cast<std::size_t>(height_), paper);
	int top = edge;

	write(0, top, "FPS", dim);
	write(value_column, top, text("%3.0f", now.pictures), ink);
	if (now.longest_gap != 0)
		write(bar_column, top, text("longest %.0f ms", now.longest_gap),
			now.longest_gap > 150 ? full : now.longest_gap > 50 ? high : dim);
	top += line;

	/* Each CPU has a bar that stands. */
	const auto count = static_cast<int>(now.cpus.size());
	load(top, "CPU", count == 0 ? 0 : std::accumulate(now.cpus.begin(), now.cpus.end(), 0.0) / count);
	for (int cpu = 0; cpu < count; ++cpu) {
		const int step = bar_width / count, tall = line - 6;
		const double percent = std::clamp(now.cpus[static_cast<std::size_t>(cpu)], 0.0, 100.0);
		const int high_ = static_cast<int>(percent * tall / 100);
		const int left = edge + bar_column * cell + cpu * step;
		fill(left, top + 3, step - 4, tall, groove);
		fill(left, top + 3 + tall - high_, step - 4, high_, colour_of_load(percent));
	}
	write(detail_column, top, megahertz(now.cpu_rate), ink);
	top += line;

	if (now.gpu) {
		load(top, "GPU", *now.gpu);
		bar(top, *now.gpu);
	} else {
		write(0, top, "GPU", dim);
	}
	write(detail_column, top, megahertz(now.gpu_rate), ink);
	top += line;

	load(top, "RAM", part(now.ram, now.ram_available));
	bar(top, part(now.ram, now.ram_available));
	write(detail_column, top, of(now.ram, now.ram_available), ink);
	top += line;

	if (has_swap) {
		load(top, "SWAP", part(now.swap, now.swap_free));
		bar(top, part(now.swap, now.swap_free));
		write(detail_column, top, of(now.swap, now.swap_free), ink);
		top += line;
	}

	/* The program's own memory: when that is gone, everything ends. */
	const auto left = static_cast<unsigned>(now.free / mebibyte);
	const std::string own = text("%u MB free", left);
	write(0, top, "EMU", dim);
	write(value_column, top, own, left < 128 ? full : left < 256 ? high : ink);
	if (now.lent != 0)
		write(value_column + static_cast<int>(own.size()), top,
			text(", %u lent", static_cast<unsigned>(now.lent / mebibyte)), dim);
	top += line;

	if (has_network) {
		write(0, top, "NET", dim);
		write(value_column, top, text("%.1f MB/s in, %.1f out", *now.received / 1e6,
			now.sent.value_or(0) / 1e6), ink);
		top += line;
	}
	if (now.degrees != 0) {
		write(0, top, "TEMP", dim);
		write(value_column, top, text("%.0f\xc2\xb0" "C", now.degrees),
			now.degrees >= 80 ? full : now.degrees >= 70 ? high : ink);
		if (now.ram_rate != 0)
			write(bar_column + 2, top, text("RAM at %.0f MHz", now.ram_rate), dim);
		top += line;
	}
	if (now.battery) {
		write(0, top, "BAT", dim);
		write(value_column, top, text("%3u%%", *now.battery),
			*now.battery < 10 ? full : *now.battery < 20 ? high : ink);
		if (now.charging)
			write(bar_column, top, "charging", dim);
	}
}

} // namespace ouncarium

// SPDX-License-Identifier: GPL-2.0-or-later
/* A small see-through table of how the guest runs, for over its picture. Without anything of
 * a host's. */
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace ouncarium {

/* What was measured. Rates are in MHz, memory is in bytes, loads are in percent, and 0 stands
 * for what is not known. */
struct Meters final {
	double pictures{};       /* per second */
	double longest_gap{};    /* between two of them, in milliseconds */
	std::vector<double> cpus{};
	double cpu_rate{}, gpu_rate{}, ram_rate{};
	std::optional<double> gpu{};
	std::uint64_t ram{}, ram_available{}, swap{}, swap_free{};
	/* Outside of the guest's RAM, and what the GPU has of the guest's. */
	std::uint64_t free{}, lent{};
	/* Bytes per second. */
	std::optional<double> received{}, sent{};
	double degrees{};
	std::optional<unsigned> battery{};
	bool charging{};
};

class MetersPicture final {
public:
	void draw(const Meters &meters);

	/* 0xAABBGGRR; the colours are not multiplied with the alpha. */
	[[nodiscard]] const std::uint32_t *pixels() const noexcept { return pixels_.data(); }
	[[nodiscard]] int width() const noexcept;
	[[nodiscard]] int height() const noexcept { return height_; }

private:
	void fill(int left, int top, int width, int height, std::uint32_t colour);
	void write(int column, int top, std::string_view text, std::uint32_t colour);
	/* A load as a number and in the colour that it deserves. */
	void load(int top, std::string_view name, double percent);
	void bar(int top, double percent);

	std::vector<std::uint32_t> pixels_;
	int height_{};
};

} // namespace ouncarium

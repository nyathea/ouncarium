// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "touches.hpp"
#include "runtime/terminal/screen.hpp"
#include "runtime/terminal/terminal.hpp"

#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <switch.h>

/* The console's screen as a terminal, and the buttons. One
 * thread owns it; only write() is for all. */
class Display final {
public:
	Display() = default;
	Display(const Display &) = delete;
	Display &operator=(const Display &) = delete;
	~Display() { close(); }

	/* False when there is no picture; report() says why. */
	bool open();
	void close();

	/* The GPU can be opened once at a time, and this has it, for libounce's
	 * framebuffer. lend_screen() closes that. From then on `show` gets the
	 * picture, and may refuse it; without one there is none. The rows have
	 * width * 4 bytes. */
	using Show = std::function<bool(unsigned width, unsigned height, const std::byte *pixels)>;
	void lend_screen();
	void show_with(Show show);
	/* False when the framebuffer cannot be had again. */
	bool take_screen_back();
	/* Whether the picture is for someone to see. */
	void set_visible(bool visible);

	/* Shows what was written. False: the system wants the program to end. */
	bool frame();

	/* Text of the program's own has lines that end with \n only. */
	void write(std::string_view text);
	void set_help(std::string_view help) { screen_->set_help(help); }

	/* The gamepad's buttons that went down in the last frame. */
	[[nodiscard]] u64 pressed() const noexcept { return pressed_; }
	[[nodiscard]] TouchRange touch_range() const noexcept { return touch_range_; }

	/* What there is to know about screen and input, since the last call. */
	[[nodiscard]] std::string take_report() { return std::exchange(report_, {}); }

	[[nodiscard]] int rows() const noexcept { return screen_->rows(); }
	[[nodiscard]] int columns() const noexcept { return screen_->columns(); }

private:
	[[gnu::format(printf, 2, 3)]] void report(const char *format, ...);
	bool open_screen(u32 width, u32 height);
	void read_input();
	void present();

	Framebuffer framebuffer_{};
	bool open_{};
	Show show_;
	bool visible_{true};
	/* The screen shows something else than what was drawn last. */
	bool stale_{};
	std::optional<ouncarium::Screen> screen_;
	std::optional<ouncarium::Terminal> terminal_;
	PadState pad_{};
	u64 pressed_{};
	bool touch_{};
	TouchRange touch_range_;
	int back_{};
	std::string report_;
	u64 last_frame_{};

	std::mutex mutex_;
	std::string written_;
};

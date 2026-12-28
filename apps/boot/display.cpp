// SPDX-License-Identifier: GPL-2.0-or-later
#include "display.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {

/* The command of the input service that hidInitializeTouchScreen() sends. That ends the
 * program when it fails; it can do without. */
Result activate_touch_screen()
{
	const u64 user = appletGetAppletResourceUserId();
	return serviceDispatchIn(hidGetServiceSession(), 11, user,
		.in_send_pid = true, );
}

constexpr double frame_seconds = 0.016;

double seconds(u64 ticks)
{
	return static_cast<double>(ticks) / static_cast<double>(armGetSystemTickFreq());
}

} // namespace

void Display::report(const char *format, ...)
{
	char text[256];
	va_list arguments;
	va_start(arguments, format);
	std::vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	report_ += text;
	report_ += '\n';
}

bool Display::open_screen(u32 width, u32 height)
{
	Result rc = framebufferCreate(&framebuffer_, nwindowGetDefault(), width,
		height, PIXEL_FORMAT_RGBA_8888, 2);
	if (R_SUCCEEDED(rc)) {
		rc = framebufferMakeLinear(&framebuffer_);
		if (R_FAILED(rc))
			framebufferClose(&framebuffer_);
	}
	report("screen of %ux%u: result %#x", width, height, rc);
	return R_SUCCEEDED(rc);
}

bool Display::open()
{
	padConfigureInput(1, HidNpadStyleSet_NpadStandard);
	padInitializeDefault(&pad_);
	if (!open_screen(1920, 1080) && !open_screen(1280, 720))
		return false;
	open_ = true;
	screen_.emplace(static_cast<int>(framebuffer_.win->width),
		static_cast<int>(framebuffer_.win->height));
	terminal_.emplace(screen_->rows(), screen_->columns());
	terminal_->set_line_feed_returns(true);

	const Result touch = activate_touch_screen();
	touch_ = R_SUCCEEDED(touch);
	const Result range = touch_ ? hidSetTouchScreenOutputRanges(1920, 1080) : 0;
	if (touch_ && R_SUCCEEDED(range)) {
		touch_range_ = {1920, 1080};
	}
	report("touch screen: result %#x, range %#x", touch, range);
	return true;
}

void Display::close()
{
	if (open_)
		framebufferClose(&framebuffer_);
	open_ = false;
}

void Display::lend_screen()
{
	close();
}

void Display::show_with(Show show)
{
	show_ = std::move(show);
	stale_ = true;
}

bool Display::take_screen_back()
{
	show_ = nullptr;
	if (open_)
		return true;
	open_ = open_screen(static_cast<u32>(screen_->width()), static_cast<u32>(screen_->height()));
	stale_ = true;
	return open_;
}

void Display::set_visible(bool visible)
{
	stale_ = stale_ || visible != visible_;
	visible_ = visible;
}

void Display::write(std::string_view text)
{
	std::lock_guard lock{mutex_};
	written_ += text;
}

void Display::read_input()
{
	padUpdate(&pad_);
	pressed_ = padGetButtonsDown(&pad_);
	const u64 held = padGetButtons(&pad_);
	/* The right stick shows older lines. */
	const int lines = (held & HidNpadButton_StickRUp) != 0 ? 1 :
		(held & HidNpadButton_StickRDown) != 0 ? -1 : 0;
	back_ = std::clamp(back_ + lines, 0, terminal_->history_lines());
}

void Display::present()
{
	if (!visible_ || (!open_ && !show_))
		return;
	auto changed = screen_->draw(*terminal_, back_);
	if (std::exchange(stale_, false))
		changed = {0, screen_->height()};
	if (changed.first == changed.last)
		return;
	if (show_) {
		stale_ = !show_(static_cast<unsigned>(screen_->width()),
			static_cast<unsigned>(screen_->height()),
			reinterpret_cast<const std::byte *>(screen_->row(0)));
		return;
	}
	u32 stride = 0;
	auto *const pixels =
		static_cast<std::byte *>(framebufferBegin(&framebuffer_, &stride));
	const auto bytes = static_cast<std::size_t>(screen_->width()) * 4;
	for (int y = changed.first; y < changed.last; ++y)
		std::memcpy(pixels + static_cast<std::size_t>(y) * stride,
			screen_->row(y), bytes);
	framebufferEnd(&framebuffer_);
}

bool Display::frame()
{
	const bool open_program = appletMainLoop();
	std::string text;
	{
		std::lock_guard lock{mutex_};
		text.swap(written_);
	}
	const int lines = terminal_->history_lines();
	terminal_->write(text);
	/* Whoever reads old lines keeps them in view. */
	if (back_ > 0)
		back_ += terminal_->history_lines() - lines;
	read_input();
	present();

	const double spent = seconds(armGetSystemTick() - last_frame_);
	if (spent < frame_seconds)
		svcSleepThread(static_cast<s64>((frame_seconds - spent) * 1e9));
	last_frame_ = armGetSystemTick();
	return open_program;
}

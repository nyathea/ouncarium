// SPDX-License-Identifier: GPL-2.0-or-later
/* The test host: Mesa's software drivers, whose pictures go to the caller. */
#include "runtime/graphics/gallium.hpp"
#include "runtime/kernel/beat.hpp"

#include "uml_ounce_host.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>

extern "C" {
struct sw_winsys;
sw_winsys *null_sw_create(void);
pipe_screen *llvmpipe_create_screen(sw_winsys *winsys);
pipe_screen *softpipe_create_screen(sw_winsys *winsys);
pipe_screen *zink_create_screen(sw_winsys *winsys, const struct pipe_screen_config *config);
}

namespace ouncarium::graphics {
namespace {

/* A screen for runtime/kernel/beat.hpp to follow, with OUNCARIUM_REFRESH refreshes a second. It
 * tells of a picture what the console does, though only when the next one comes. */
class Refreshes final {
public:
	void picture()
	{
		if (period_ == 0)
			return;
		const auto now = ounce_monotonic_ns();
		constexpr unsigned long long taking = 1'000'000, step = 1'000'000;
		if (pictures_ != 0) {
			if (now < seen_ + step)
				return;
			const auto off = seen_ * 7 % step;
			beat::reading(counter, pictures_ - 2, seen_ - off, seen_ - off);
			beat::reading(counter, pictures_ - 1, seen_ + step - off, seen_ + step - off);
		}
		beat::picture(counter, ++pictures_, now);
		seen_ = static_cast<unsigned long long>(
			(std::floor(static_cast<double>(now + taking) / period_) + 1) * period_);
	}

private:
	static constexpr std::uint32_t counter = 1;
	const double period_ = [] {
		const char *const rate = std::getenv("OUNCARIUM_REFRESH");
		return rate == nullptr ? 0 : 1e9 / std::atof(rate);
	}();
	std::uint64_t pictures_{};
	unsigned long long seen_{};
};

class Memory final : public Window {
public:
	explicit Memory(ShowPicture show) : show_{std::move(show)} {}

	bool show(pipe_context &pipe, pipe_resource &shown, unsigned width,
		unsigned height, const Overlay &overlay) override
	{
		if (!show_)
			return false;
		if (overlay.texture != nullptr && !copy(pipe, shown, width, height))
			return false;
		pipe_resource &picture = overlay.texture != nullptr ? *back_ : shown;
		overlay.draw(pipe, picture);
		pipe_box box{};
		u_box_2d(0, 0, static_cast<int>(width), static_cast<int>(height), &box);
		pipe_transfer *mapping{};
		const auto *const pixels = static_cast<const std::uint8_t *>(
			pipe.texture_map(&pipe, &picture, 0, PIPE_MAP_READ, &box, &mapping));
		if (pixels == nullptr)
			return false;
		const std::size_t stride = std::size_t{width} * 4;
		pixels_.resize(stride * height);
		util_format_unpack_rgba_8unorm_rect(picture.format,
			reinterpret_cast<std::uint8_t *>(pixels_.data()), static_cast<unsigned>(stride),
			pixels, mapping->stride, width, height);
		pipe.texture_unmap(&pipe, mapping);
		show_({width, height, stride, pixels_.data()});
		refreshes_.picture();
		return true;
	}

private:
	/* As the console's window, so that something can be drawn over it. */
	bool copy(pipe_context &pipe, pipe_resource &picture, unsigned width, unsigned height)
	{
		if (back_ == nullptr || back_->width0 != width || back_->height0 != height) {
			pipe_resource wanted{};
			wanted.target = PIPE_TEXTURE_2D;
			wanted.format = PIPE_FORMAT_R8G8B8A8_UNORM;
			wanted.width0 = width;
			wanted.height0 = static_cast<std::uint16_t>(height);
			wanted.depth0 = wanted.array_size = 1;
			wanted.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
			back_ = {pipe.screen->resource_create(pipe.screen, &wanted),
				[](pipe_resource *old) { pipe_resource_reference(&old, nullptr); }};
			if (back_ == nullptr)
				return false;
		}
		pipe_blit_info info{};
		info.mask = PIPE_MASK_RGBA;
		info.src.resource = &picture;
		info.src.format = picture.format;
		u_box_2d(0, 0, static_cast<int>(width), static_cast<int>(height), &info.src.box);
		info.dst.resource = back_.get();
		info.dst.format = back_->format;
		info.dst.box = info.src.box;
		info.filter = PIPE_TEX_FILTER_NEAREST;
		pipe.blit(&pipe, &info);
		return true;
	}

	ShowPicture show_;
	Texture back_;
	std::vector<std::byte> pixels_;
	Refreshes refreshes_;
};

ShowPicture usual_show;

} // namespace

void set_picture_output(ShowPicture show)
{
	usual_show = std::move(show);
}

/* Linux has a stderr. */
void set_message_output(void (*)(std::string_view)) {}

pipe_screen *create_screen(std::string_view driver)
{
	pipe_screen *screen{};
	if (const char *const wanted = std::getenv("OUNCARIUM_DRIVER");
	    driver.empty() && wanted != nullptr)
		driver = wanted;
	if (driver.empty() || driver == "llvmpipe")
		screen = llvmpipe_create_screen(null_sw_create());
	else if (driver == "softpipe")
		screen = softpipe_create_screen(null_sw_create());
	else if (driver == "zink") {
		/* The only Vulkan here is Mesa's software one, which Zink refuses
		 * unless it is asked for. */
		(void)setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);
		screen = zink_create_screen(nullptr, nullptr);
	}
	if (screen == nullptr)
		(void)std::fprintf(stderr, "graphics: no driver %.*s\n",
			static_cast<int>(driver.size()), driver.data());
	return screen;
}

void destroy_screen(pipe_screen *screen)
{
	screen->destroy(screen);
}

void *vulkan_driver()
{
	/* The one that Zink has. */
	void *const library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
	return library == nullptr ? nullptr : dlsym(library, "vkGetInstanceProcAddr");
}

std::unique_ptr<Window> create_window(pipe_screen &, ShowPicture show)
{
	return std::make_unique<Memory>(show ? std::move(show) : usual_show);
}

} // namespace ouncarium::graphics

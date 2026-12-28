// SPDX-License-Identifier: GPL-2.0-or-later
/* The test host: Mesa's software drivers, whose pictures go to the caller. */
#include "runtime/graphics/gallium.hpp"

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

class Memory final : public Window {
public:
	explicit Memory(ShowPicture show) : show_{std::move(show)} {}

	bool show(pipe_context &pipe, pipe_resource &picture, unsigned width,
		unsigned height) override
	{
		if (!show_)
			return false;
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
		return true;
	}

private:
	ShowPicture show_;
	std::vector<std::byte> pixels_;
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

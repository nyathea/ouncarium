// SPDX-License-Identifier: GPL-2.0-or-later
/* The console: Zink on OunceVK, whose window is the console's screen.
 *
 * A program may open the GPU once at a time, and the framebuffer of libounce's does
 * that too: it must be closed before create_screen(). */
#include <switch.h>
#include <sys/iosupport.h>

#define VK_USE_PLATFORM_VI_NN
#include "runtime/graphics/gallium.hpp"
#include "runtime/kernel/beat.hpp"

#include "uml_ounce_host.h"

#include "kopper_interface.h"
#include <vulkan/vulkan.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
/* OunceVK's (nvkmd_nvgpu_discovery.h). */
bool nvkmd_nvgpu_native_acquire_default_platform(void);
std::uint32_t nvkmd_nvgpu_native_release_default_platform(void);

/* Zink's. */
struct sw_winsys;
pipe_screen *zink_create_screen(sw_winsys *winsys, const struct pipe_screen_config *config);
bool zink_kopper_check(pipe_resource *resource);

/* libounce's, which the driver calls. The linker puts ours in between (--wrap). */
Result __real_vi2PresentLayer(Vi2Layer *layer, u8 slot, u32 image, const Vi2PresentOptions *options,
	const Vi2Dependency *producer, u64 *slots, Vi2Dependency *release);
Result __real_gsvSyncReadCounter(GsvSync *sync, u32 counter, u64 *value, u8 *mode);

/* Each picture for the console comes through here. `release` says when it has left the screen:
 * the counter's number, inverted, and its value then. */
Result __wrap_vi2PresentLayer(Vi2Layer *layer, u8 slot, u32 image, const Vi2PresentOptions *options,
	const Vi2Dependency *producer, u64 *slots, Vi2Dependency *release)
{
	const auto now = ounce_monotonic_ns();
	const Result result = __real_vi2PresentLayer(layer, slot, image, options, producer, slots,
		release);
	if (R_SUCCEEDED(result) && release != nullptr) {
		std::uint32_t inverted{};
		std::uint64_t end{};
		std::memcpy(&inverted, release->data, sizeof(inverted));
		std::memcpy(&end, release->data + 8, sizeof(end));
		if (inverted != 0)
			ouncarium::beat::picture(~inverted, end, now);
	}
	return result;
}

Result __wrap_gsvSyncReadCounter(GsvSync *sync, u32 counter, u64 *value, u8 *mode)
{
	if (value == nullptr || !ouncarium::beat::waits_for(counter))
		return __real_gsvSyncReadCounter(sync, counter, value, mode);
	const auto before = ounce_monotonic_ns();
	const Result result = __real_gsvSyncReadCounter(sync, counter, value, mode);
	if (R_SUCCEEDED(result))
		ouncarium::beat::reading(counter, *value, before, ounce_monotonic_ns());
	return result;
}
}

namespace ouncarium::graphics {
namespace {

constexpr unsigned screen_width = 1920;
constexpr unsigned screen_height = 1080;

class Television final : public Window {
public:
	explicit Television(pipe_screen &screen) : screen_{screen} {}
	~Television() override { pipe_resource_reference(&back_, nullptr); }

	bool show(pipe_context &pipe, pipe_resource &picture, unsigned width,
		unsigned height, const Overlay &overlay) override
	{
		if (lost_ || (back_ == nullptr && !open()))
			return false;
		pipe_blit_info info{};
		info.mask = PIPE_MASK_RGBA;
		info.src.resource = &picture;
		info.src.format = picture.format;
		u_box_2d(0, 0, static_cast<int>(width), static_cast<int>(height), &info.src.box);
		info.dst.resource = back_;
		info.dst.format = back_->format;
		u_box_2d(0, 0, static_cast<int>(back_->width0), static_cast<int>(back_->height0),
			&info.dst.box);
		info.filter = width == back_->width0 && height == back_->height0 ?
			PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
		pipe.blit(&pipe, &info);
		overlay.draw(pipe, *back_);
		pipe.flush_resource(&pipe, back_);
		pipe.flush(&pipe, nullptr, PIPE_FLUSH_END_OF_FRAME);
		screen_.flush_frontbuffer(&screen_, &pipe, back_, 0, 0, nullptr, 0, nullptr);
		if (!zink_kopper_check(back_)) {
			lost_ = true;
			(void)std::fprintf(stderr, "graphics: the screen takes no more pictures\n");
		}
		return !lost_;
	}

private:
	bool open()
	{
		(void)std::fprintf(stderr, "graphics: opening the screen\n");
		NWindow *const window = nwindowGetDefault();
		pipe_resource wanted{};
		wanted.target = PIPE_TEXTURE_2D;
		wanted.format = PIPE_FORMAT_R8G8B8A8_UNORM;
		wanted.width0 = screen_width;
		wanted.height0 = screen_height;
		wanted.depth0 = wanted.array_size = 1;
		wanted.usage = PIPE_USAGE_DEFAULT;
		wanted.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW |
			PIPE_BIND_DISPLAY_TARGET;
		kopper_loader_info loader{};
		VkViSurfaceCreateInfoNN surface{};
		static_assert(sizeof(surface) <= sizeof(loader.bos));
		surface.sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN;
		surface.window = window;
		std::memcpy(&loader.bos, &surface, sizeof(surface));
		/* The guest has its own clock for pictures, and must not wait for the
		 * screen's. */
		loader.initial_swap_interval = 0;
		back_ = screen_.resource_create_drawable(&screen_, &wanted, &loader);
		lost_ = back_ == nullptr;
		(void)std::fprintf(stderr, "graphics: the screen is %s\n",
			lost_ ? "not to be had" : "open");
		return !lost_;
	}

	pipe_screen &screen_;
	pipe_resource *back_{};
	bool lost_{};
};

void (*message_output)(std::string_view);

ssize_t write_message(struct _reent *, void *, const char *text, std::size_t length)
{
	message_output({text, length});
	return static_cast<ssize_t>(length);
}

} // namespace

void set_message_output(void (*output)(std::string_view))
{
	static const devoptab_t device = [] {
		devoptab_t made{};
		made.name = "messages";
		made.write_r = write_message;
		return made;
	}();
	message_output = output;
	devoptab_list[STD_ERR] = &device;
	/* Whole lines, so that those of two threads do not mix. */
	static char line[1024];
	(void)std::setvbuf(stderr, line, _IOLBF, sizeof(line));
}

void set_picture_output(ShowPicture) {}

pipe_screen *create_screen(std::string_view)
{
	/* Compiled shaders, so that they do not take their time again. */
	(void)setenv("MESA_SHADER_CACHE_DIR", "sdmc:/switch/ouncarium/shader-cache", 0);
	(void)setenv("MESA_SHADER_CACHE_MAX_SIZE", "128M", 0);
	/* OunceVK keeps its errors for itself otherwise. */
	(void)setenv("NVK_DEBUG", "errors", 0);
	const Result size = nwindowSetDimensions(nwindowGetDefault(), screen_width, screen_height);
	if (R_FAILED(size))
		(void)std::fprintf(stderr, "graphics: size of the screen: %#x\n", size);
	/* Android's beat follows the screen's (runtime/kernel/beat.hpp), so the screen must not
	 * follow Android's pictures. */
	if (const Result rate = nwindowSetVrr(nwindowGetDefault(), false); R_FAILED(rate))
		(void)std::fprintf(stderr, "graphics: rate of the screen: %#x\n", rate);
	if (!nvkmd_nvgpu_native_acquire_default_platform()) {
		(void)std::fprintf(stderr, "graphics: no memory for the GPU\n");
		return nullptr;
	}
	(void)std::fprintf(stderr, "graphics: opening the GPU\n");
	auto *const screen = zink_create_screen(nullptr, nullptr);
	if (screen != nullptr) {
		(void)std::fprintf(stderr, "graphics: %s\n", screen->get_name(screen));
	} else {
		const auto status = nvkmd_nvgpu_native_release_default_platform();
		(void)std::fprintf(stderr, "graphics: the GPU does not open; closed with %#x\n",
			static_cast<unsigned>(status));
	}
	return screen;
}

void destroy_screen(pipe_screen *screen)
{
	screen->destroy(screen);
	const auto status = nvkmd_nvgpu_native_release_default_platform();
	if (status != 0)
		(void)std::fprintf(stderr, "graphics: the GPU closed with %#x\n",
			static_cast<unsigned>(status));
}

void *vulkan_driver()
{
	return reinterpret_cast<void *>(&vkGetInstanceProcAddr);
}

std::unique_ptr<Window> create_window(pipe_screen &screen, ShowPicture)
{
	return std::make_unique<Television>(screen);
}

} // namespace ouncarium::graphics

// SPDX-License-Identifier: GPL-2.0-or-later
/* Mesa's driver interface, for the sources in this directory only. */
#pragma once

#include "runtime/graphics/renderer.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "cso_cache/cso_context.h"
#include "pipe/p_context.h"
#include "pipe/p_defines.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "pipe/p_shader_tokens.h"
#include "tgsi/tgsi_text.h"
#include "util/format/u_format.h"
#include "util/os_time.h"
#include "util/u_inlines.h"
#include "util/u_upload_mgr.h"
#include "virtio-gpu/virgl_hw.h"
#include "virtio-gpu/virgl_protocol.h"
#pragma clang diagnostic pop

#include <array>
#include <string>
#include <unordered_map>
#include <utility>

namespace ouncarium::graphics {

/* PIPE_FORMAT_NONE for what neither side knows. */
[[nodiscard]] pipe_format format_of(std::uint32_t virgl_format) noexcept;

/* What the driver can do, as Virgl's capability set 2. */
[[nodiscard]] virgl_caps_v2 describe(pipe_screen &screen);

/* The host's part. Null, with a message, when there is no such driver. */
[[nodiscard]] pipe_screen *create_screen(std::string_view driver);
/* On the thread that created it. */
void destroy_screen(pipe_screen *screen);
/* The driver's vkGetInstanceProcAddr, once there is a screen; null without Vulkan. */
[[nodiscard]] void *vulkan_driver();

using Texture = std::shared_ptr<pipe_resource>;

/* What goes over the guest's pictures, and how large. */
struct Overlay final {
	Texture texture;
	float size{1};

	/* Blends it over a picture for the screen. */
	void draw(pipe_context &pipe, pipe_resource &picture) const;
};

/* Where the picture goes. */
class Window {
public:
	virtual ~Window() = default;
	/* False when that is not possible. The picture itself stays as it is. */
	virtual bool show(pipe_context &pipe, pipe_resource &picture, unsigned width,
		unsigned height, const Overlay &overlay) = 0;
};
[[nodiscard]] std::unique_ptr<Window> create_window(pipe_screen &screen, ShowPicture show);

/* The guest's memory behind a resource. */
class GuestMemory final {
public:
	explicit GuestMemory(const Backing &pieces);

	/* False, with nothing copied, if it does not reach that far. */
	bool read(std::uint64_t offset, std::span<std::byte> bytes) const noexcept;
	bool write(std::uint64_t offset, std::span<const std::byte> bytes) const noexcept;

private:
	template<typename Copy>
	bool visit(std::uint64_t offset, std::size_t bytes, Copy copy) const noexcept;

	struct Piece final {
		std::uint64_t start{};
		std::span<std::byte> bytes;
	};
	std::vector<Piece> pieces_;
	std::uint64_t bytes_{};
};

class Planes;

struct Resource final {
	/* Null when only the guest's memory is used, and with `planes`. */
	Texture texture;
	/* A film's picture (runtime/graphics/planes.hpp), until it is used for something
	 * that those cannot do. */
	std::shared_ptr<Planes> planes;
	std::shared_ptr<GuestMemory> memory;
};
using Resources = std::unordered_map<std::uint32_t, Resource>;

/* One of the guest's OpenGL contexts. The driver does not hold on to all that is
 * bound, and the guest may delete what is bound, so each slot owns its part. */
class Context final {
public:
	Context(pipe_screen &screen, Resources &resources);
	~Context();
	Context(const Context &) = delete;
	Context &operator=(const Context &) = delete;

	/* A command with its head, whose length fits. */
	void run(std::span<const std::uint32_t> words);
	/* `memory` is the resource's own, or another's with the same content. */
	bool transfer(const Resource &resource, const Transfer &transfer,
		const GuestMemory &memory);
	[[nodiscard]] pipe_context &pipe() noexcept { return *pipe_; }

	struct Query final {
		Query(pipe_context &pipe, unsigned type, unsigned index);
		~Query();
		/* Gives the guest the result, waiting for it if it must. */
		void answer();

		pipe_context &pipe;
		pipe_query *query{};
		unsigned type{};
		std::weak_ptr<GuestMemory> memory;
		std::uint32_t offset{};
		bool asked{};
	};
	/* The queries whose results were asked for since the last call. */
	[[nodiscard]] std::vector<std::weak_ptr<Query>> take_asked() noexcept
	{
		return std::exchange(asked_, {});
	}

private:
	using State = std::shared_ptr<void>;
	using View = std::shared_ptr<pipe_sampler_view>;
	using Target = std::shared_ptr<pipe_stream_output_target>;
	struct Shader final {
		mesa_shader_stage stage{};
		unsigned tokens{};
		unsigned shared_bytes{};
		pipe_stream_output_info outputs{};
		/* As much as came yet. */
		std::string text;
		std::size_t bytes{};
		State state;
	};
	struct Surface final {
		Texture texture;
		pipe_surface surface{};
	};
	struct Object final {
		unsigned kind{};
		State state;
		View view;
		Target target;
		std::shared_ptr<Shader> shader;
		std::shared_ptr<cso_velems_state> layout;
		std::shared_ptr<Surface> surface;
		std::shared_ptr<Query> query;
	};
	using Words = std::span<const std::uint32_t>;
	using Delete = void (*)(pipe_context *, void *);

	[[nodiscard]] State own(void *state, Delete function);
	[[nodiscard]] const Object *find(unsigned kind, std::uint32_t handle) const noexcept;
	[[nodiscard]] Texture texture(std::uint32_t resource);
	/* Null, and a complaint when the guest named one, if it is no buffer that reaches so far. */
	[[nodiscard]] Texture buffer(std::uint32_t resource, const char *use,
		std::uint32_t offset = 0);
	/* The same for a view, which may want one area of a film's picture. */
	[[nodiscard]] Texture viewed(std::uint32_t resource, pipe_sampler_view &view,
		std::uint32_t layers);

	void create(Words words);
	void create_blend(Words words, Object &object);
	void create_depth_stencil(Words words, Object &object);
	void create_rasterizer(Words words, Object &object);
	void create_shader(Words words);
	void create_layout(Words words, Object &object);
	void create_view(Words words, Object &object);
	void create_sampler(Words words, Object &object);
	void create_surface(Words words, Object &object);
	void create_query(Words words, Object &object);
	void create_target(Words words, Object &object);
	void bind(unsigned kind, std::uint32_t handle);
	void bind_shader(std::uint32_t handle, unsigned virgl_stage);

	void set_viewports(Words words);
	void set_scissors(Words words);
	void set_framebuffer(Words words);
	void set_framebuffer_size(Words words);
	void set_vertex_buffers(Words words);
	void set_index_buffer(Words words);
	void set_constants(Words words);
	void set_uniform_buffer(Words words);
	void set_shader_buffers(Words words);
	void set_shader_images(Words words);
	void set_views(Words words);
	void set_samplers(Words words);
	void set_targets(Words words);
	void set_render_condition(Words words);
	void clear(Words words);
	void clear_surface(Words words);
	void draw(Words words);
	void compute(Words words);
	void blit(Words words);
	void copy(Words words);
	void run_query(unsigned command, Words words);
	void run_transfer(Words words, bool staging);

	struct VertexBuffer final {
		Texture texture;
		std::uint32_t stride{};
		std::uint32_t offset{};
	};
	static constexpr unsigned stages = 6, slots = 32;

	Resources &resources_;
	/* These outlive the driver's context. The first are the guest's, the second
	 * those that the driver has since the last drawing. */
	std::array<VertexBuffer, PIPE_MAX_ATTRIBS> vertex_buffers_, drawn_buffers_;
	std::array<std::array<Texture, slots>, stages> uniform_buffers_, shader_buffers_,
		shader_images_;
	Texture index_buffer_;

	pipe_context *pipe_{};
	cso_context *cso_{};
	std::unordered_map<std::uint32_t, Object> objects_;
	State blend_, depth_stencil_, rasterizer_;
	std::array<State, stages> shaders_;
	std::array<std::array<State, slots>, stages> samplers_;
	std::array<std::array<View, slots>, stages> views_;
	std::shared_ptr<cso_velems_state> layout_;
	std::array<std::shared_ptr<Surface>, PIPE_MAX_COLOR_BUFS> colors_;
	unsigned color_count_{};
	std::shared_ptr<Surface> depth_;
	/* The guest draws into a picture that could not be made. */
	bool target_is_missing_{};
	std::array<Target, PIPE_MAX_SO_BUFFERS> targets_;
	std::shared_ptr<Query> condition_;
	unsigned index_size_{};
	std::uint32_t index_offset_{};
	bool vertices_changed_{true};
	std::vector<std::weak_ptr<Query>> asked_;
};

/* Says something about the guest's commands on stderr, but not for ever. */
[[gnu::format(printf, 1, 2)]] void complain(const char *format, ...);

} // namespace ouncarium::graphics

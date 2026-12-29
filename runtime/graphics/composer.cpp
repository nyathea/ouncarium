// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/graphics/composer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ouncarium::graphics {
namespace {

constexpr const char *vertex_text =
	"VERT\n"
	"DCL IN[0]\nDCL IN[1]\nDCL IN[2]\n"
	"DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL OUT[2], GENERIC[1]\n"
	"  0: MOV OUT[0], IN[0]\n"
	"  1: MOV OUT[1], IN[1]\n"
	"  2: MOV OUT[2], IN[2]\n"
	"  3: END\n";

/* IN[1] says what a pixel's own alpha is for: x is 1 if it counts at all, y is 1 - x, and
 * z is 1 if the colours are not multiplied with it yet. w is the whole layer's alpha. The
 * result has its colours multiplied, so that one way to blend does for all. */
constexpr const char *fragment_text =
	"FRAG\n"
	"DCL IN[0], GENERIC[0], LINEAR\nDCL IN[1], GENERIC[1], CONSTANT\n"
	"DCL OUT[0], COLOR\n"
	"DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
	"DCL TEMP[0..1]\n"
	"IMM[0] FLT32 { 1.0, 0.0, 0.0, 0.0 }\n"
	"  0: TEX TEMP[0], IN[0], SAMP[0], 2D\n"
	"  1: MAD TEMP[0].w, TEMP[0].wwww, IN[1].xxxx, IN[1].yyyy\n"
	"  2: LRP TEMP[1].x, IN[1].zzzz, TEMP[0].wwww, IMM[0].xxxx\n"
	"  3: MUL TEMP[0].xyz, TEMP[0].xyzz, TEMP[1].xxxx\n"
	"  4: MUL OUT[0], TEMP[0], IN[1].wwww\n"
	"  5: END\n";

struct Corner final {
	std::array<float, 4> place;
	std::array<float, 4> texture;
	std::array<float, 4> how;
};

void *translate(const char *text, pipe_context &pipe, bool vertex)
{
	std::array<tgsi_token, 512> tokens;
	if (!tgsi_text_translate(text, tokens.data(), tokens.size()))
		return nullptr;
	pipe_shader_state state{};
	state.type = PIPE_SHADER_IR_TGSI;
	state.tokens = tokens.data();
	return vertex ? pipe.create_vs_state(&pipe, &state) : pipe.create_fs_state(&pipe, &state);
}

/* From the corner of the screen, in its pixels. */
constexpr int overlay_place = 12;

} // namespace

void Overlay::draw(pipe_context &pipe, pipe_resource &picture) const
{
	if (texture == nullptr)
		return;
	const auto on_screen = [this](unsigned pixels) {
		return static_cast<int>(std::lround(static_cast<float>(pixels) * size));
	};
	pipe_blit_info info{};
	info.mask = PIPE_MASK_RGBA;
	info.src.resource = texture.get();
	info.src.format = texture->format;
	u_box_2d(0, 0, static_cast<int>(texture->width0), static_cast<int>(texture->height0),
		&info.src.box);
	info.dst.resource = &picture;
	info.dst.format = picture.format;
	u_box_2d(overlay_place, overlay_place, on_screen(texture->width0), on_screen(texture->height0),
		&info.dst.box);
	if (info.dst.box.x + info.dst.box.width > static_cast<int>(picture.width0) ||
	    info.dst.box.y + info.dst.box.height > static_cast<int>(picture.height0))
		return;
	info.filter = size == 1 ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
	info.alpha_blend = true;
	pipe.blit(&pipe, &info);
}

Composer::Composer(pipe_context &pipe)
	: pipe_{pipe}, cso_{cso_create_context(&pipe, 0)},
	  vertex_shader_{translate(vertex_text, pipe, true)},
	  fragment_shader_{translate(fragment_text, pipe, false)}
{
	if (cso_ == nullptr || vertex_shader_ == nullptr || fragment_shader_ == nullptr)
		(void)std::fprintf(stderr, "graphics: the windows cannot be put together\n");
}

Composer::~Composer()
{
	if (cso_ != nullptr)
		cso_unbind_context(cso_);
	if (vertex_shader_ != nullptr)
		pipe_.delete_vs_state(&pipe_, vertex_shader_);
	if (fragment_shader_ != nullptr)
		pipe_.delete_fs_state(&pipe_, fragment_shader_);
	if (cso_ != nullptr)
		cso_destroy_context(cso_);
}

/* The picture and all state that is the same for each layer. */
bool Composer::prepare(unsigned width, unsigned height)
{
	if (cso_ == nullptr || vertex_shader_ == nullptr || fragment_shader_ == nullptr)
		return false;
	if (picture_ == nullptr || picture_->width0 != width || picture_->height0 != height) {
		pipe_resource wanted{};
		wanted.target = PIPE_TEXTURE_2D;
		wanted.format = PIPE_FORMAT_R8G8B8A8_UNORM;
		wanted.width0 = width;
		wanted.height0 = static_cast<std::uint16_t>(height);
		wanted.depth0 = wanted.array_size = 1;
		wanted.usage = PIPE_USAGE_DEFAULT;
		wanted.bind = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW;
		picture_ = {pipe_.screen->resource_create(pipe_.screen, &wanted),
			[](pipe_resource *old) { pipe_resource_reference(&old, nullptr); }};
		if (picture_ == nullptr)
			return false;
	}
	pipe_framebuffer_state target{};
	target.width = static_cast<std::uint16_t>(width);
	target.height = static_cast<std::uint16_t>(height);
	target.nr_cbufs = 1;
	target.cbufs[0].texture = picture_.get();
	target.cbufs[0].format = picture_->format;
	cso_set_framebuffer(cso_, &target);
	cso_set_viewport_dims(cso_, static_cast<float>(width), static_cast<float>(height), false);

	pipe_blend_state blend{};
	blend.rt[0].blend_enable = 1;
	blend.rt[0].rgb_func = blend.rt[0].alpha_func = PIPE_BLEND_ADD;
	blend.rt[0].rgb_src_factor = blend.rt[0].alpha_src_factor = PIPE_BLENDFACTOR_ONE;
	blend.rt[0].rgb_dst_factor = blend.rt[0].alpha_dst_factor = PIPE_BLENDFACTOR_INV_SRC_ALPHA;
	blend.rt[0].colormask = PIPE_MASK_RGBA;
	cso_set_blend(cso_, &blend);
	const pipe_depth_stencil_alpha_state depth{};
	cso_set_depth_stencil_alpha(cso_, &depth);
	pipe_rasterizer_state rasterizer{};
	rasterizer.half_pixel_center = 1;
	rasterizer.depth_clip_near = rasterizer.depth_clip_far = 1;
	rasterizer.line_width = rasterizer.point_size = 1;
	cso_set_rasterizer(cso_, &rasterizer);
	cso_set_sample_mask(cso_, ~0U);
	cso_set_vertex_shader_handle(cso_, vertex_shader_);
	cso_set_fragment_shader_handle(cso_, fragment_shader_);
	return true;
}

pipe_resource *Composer::draw(std::span<const Piece> pieces, unsigned width, unsigned height)
{
	if (width == 0 || height == 0 || !prepare(width, height))
		return nullptr;
	const pipe_color_union black{.f = {0, 0, 0, 1}};
	pipe_.clear(&pipe_, PIPE_CLEAR_COLOR0, 0xff, 0xff, nullptr, &black, 0, 0);

	std::vector<Corner> corners;
	corners.reserve(pieces.size() * 4);
	for (const auto &[layer, texture] : pieces) {
		const bool counts = layer.blend != Layer::Blend::none;
		const std::array<float, 4> how{counts ? 1.0F : 0.0F, counts ? 0.0F : 1.0F,
			layer.blend == Layer::Blend::coverage ? 1.0F : 0.0F, layer.alpha};
		for (unsigned corner = 0; corner < 4; ++corner) {
			const auto right = static_cast<float>(corner & 1U);
			const auto down = static_cast<float>(corner >> 1U);
			corners.push_back({
				{(layer.to.x + right * layer.to.width) * 2 / static_cast<float>(width) - 1,
				 (layer.to.y + down * layer.to.height) * 2 / static_cast<float>(height) - 1,
				 0, 1},
				{(layer.from.x + right * layer.from.width) /
					static_cast<float>(texture->width0),
				 (layer.from.y + down * layer.from.height) /
					static_cast<float>(texture->height0), 0, 1},
				how});
		}
	}
	if (corners.empty())
		return picture_.get();
	pipe_vertex_buffer buffer{};
	pipe_resource *memory{};
	u_upload_data_ref(pipe_.stream_uploader, 0,
		static_cast<unsigned>(corners.size() * sizeof(Corner)), 16, corners.data(),
		&buffer.buffer_offset, &memory);
	if (memory == nullptr)
		return nullptr;
	u_upload_unmap(pipe_.stream_uploader);
	/* What is bound keeps no reference; the old one is until this one is. */
	const Texture old = std::exchange(corners_, {memory, [](pipe_resource *done) {
		pipe_resource_reference(&done, nullptr);
	}});
	buffer.buffer.resource = memory;
	cso_velems_state layout{};
	layout.count = 3;
	for (unsigned index = 0; index < layout.count; ++index) {
		layout.velems[index].src_offset = static_cast<std::uint16_t>(index * 16);
		layout.velems[index].src_format = PIPE_FORMAT_R32G32B32A32_FLOAT;
		layout.velems[index].src_stride = sizeof(Corner);
	}
	cso_set_vertex_buffers_and_elements(cso_, &layout, 1, false, &buffer);

	unsigned first = 0;
	for (const auto &[layer, texture] : pieces) {
		const auto same = [](float one, float other) { return std::abs(one - other) < 0.01F; };
		const auto whole = [&](float value) { return same(value, std::round(value)); };
		const bool exact = same(layer.from.width, layer.to.width) &&
			same(layer.from.height, layer.to.height) && whole(layer.from.x) &&
			whole(layer.from.y);
		pipe_sampler_state sampler{};
		sampler.wrap_s = sampler.wrap_t = sampler.wrap_r = PIPE_TEX_WRAP_CLAMP_TO_EDGE;
		sampler.min_img_filter = sampler.mag_img_filter =
			exact ? PIPE_TEX_FILTER_NEAREST : PIPE_TEX_FILTER_LINEAR;
		sampler.min_mip_filter = PIPE_TEX_MIPFILTER_NONE;
		const pipe_sampler_state *state = &sampler;
		cso_set_samplers(cso_, MESA_SHADER_FRAGMENT, 1, &state);
		pipe_sampler_view wanted{};
		wanted.format = texture->format;
		wanted.target = PIPE_TEXTURE_2D;
		wanted.swizzle_r = PIPE_SWIZZLE_X;
		wanted.swizzle_g = PIPE_SWIZZLE_Y;
		wanted.swizzle_b = PIPE_SWIZZLE_Z;
		wanted.swizzle_a = PIPE_SWIZZLE_W;
		auto *view = pipe_.create_sampler_view(&pipe_, texture.get(), &wanted);
		if (view != nullptr) {
			pipe_.set_sampler_views(&pipe_, MESA_SHADER_FRAGMENT, 0, 1, 0, &view);
			cso_draw_arrays(cso_, MESA_PRIM_TRIANGLE_STRIP, first, 4);
			pipe_.set_sampler_views(&pipe_, MESA_SHADER_FRAGMENT, 0, 0, 1, nullptr);
			pipe_sampler_view_release(view);
		}
		first += 4;
	}
	/* It is a source from here on. */
	const pipe_framebuffer_state none{};
	cso_set_framebuffer(cso_, &none);
	return picture_.get();
}

} // namespace ouncarium::graphics

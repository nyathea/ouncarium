// SPDX-License-Identifier: GPL-2.0-or-later
/* A renderer that draws nothing, for programs without Mesa: what the guest reads
 * back is what it wrote itself, and its queries say that something was drawn. It
 * claims all of OpenGL ES 3.2, since every format and all common limits are fine. */
#include "runtime/graphics/renderer.hpp"

#include "virgl_hw.h"
#include "virgl_protocol.h"

#include <atomic>
#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace ouncarium::graphics {
namespace {

virgl_caps_v2 make_capabilities()
{
	virgl_caps_v2 caps;
	std::memset(&caps, 0, sizeof(caps));
	const auto all = [](virgl_supported_format_mask &mask) {
		std::ranges::fill(mask.bitmask, ~0U);
	};
	auto &old = caps.v1;
	old.max_version = 1;
	all(old.sampler);
	all(old.render);
	all(old.depthstencil);
	all(old.vertexbuffer);
	auto &can = old.bset;
	can.indep_blend_enable = can.indep_blend_func = can.cube_map_array = 1;
	can.shader_stencil_export = can.conditional_render = can.start_instance = 1;
	can.primitive_restart = can.blend_eq_sep = can.instanceid = 1;
	can.vertex_element_instance_divisor = can.seamless_cube_map = 1;
	can.occlusion_query = can.timer_query = can.streamout_pause_resume = 1;
	can.texture_multisample = can.fragment_coord_conventions = 1;
	can.depth_clip_disable = can.seamless_cube_map_per_texture = can.ubo = 1;
	can.mirror_clamp = can.texture_query_lod = can.has_tessellation_shaders = 1;
	can.has_indirect_draw = can.has_sample_shading = can.has_cull = 1;
	can.conditional_render_inverted = can.derivative_control = 1;
	can.polygon_offset_clamp = 1;
	old.glsl_level = 430;
	old.max_texture_array_layers = 2048;
	old.max_streamout_buffers = 4;
	old.max_dual_source_render_targets = 1;
	old.max_render_targets = 8;
	old.max_samples = 4;
	old.prim_mask = 0x7fff;
	old.max_tbo_size = 128U << 20U;
	old.max_uniform_blocks = 15;
	old.max_viewports = 16;
	old.max_texture_gather_components = 4;

	caps.min_aliased_point_size = caps.min_smooth_point_size = 1;
	caps.max_aliased_point_size = caps.max_smooth_point_size = 1024;
	caps.min_aliased_line_width = caps.min_smooth_line_width = 1;
	caps.max_aliased_line_width = caps.max_smooth_line_width = 16;
	caps.max_texture_lod_bias = 16;
	caps.max_geom_output_vertices = 256;
	caps.max_geom_total_output_components = 1024;
	caps.max_vertex_outputs = 32;
	caps.max_vertex_attribs = 16;
	caps.max_shader_patch_varyings = 30;
	caps.min_texel_offset = caps.min_texture_gather_offset = -8;
	caps.max_texel_offset = caps.max_texture_gather_offset = 7;
	caps.texture_buffer_offset_alignment = 16;
	caps.uniform_buffer_offset_alignment = 256;
	caps.shader_buffer_offset_alignment = 256;
	caps.capability_bits = VIRGL_CAP_TGSI_INVARIANT | VIRGL_CAP_TEXTURE_VIEW |
		VIRGL_CAP_SET_MIN_SAMPLES | VIRGL_CAP_COPY_IMAGE | VIRGL_CAP_TGSI_PRECISE |
		VIRGL_CAP_TXQS | VIRGL_CAP_MEMORY_BARRIER | VIRGL_CAP_COMPUTE_SHADER |
		VIRGL_CAP_FB_NO_ATTACH | VIRGL_CAP_ROBUST_BUFFER_ACCESS | VIRGL_CAP_TGSI_FBFETCH |
		VIRGL_CAP_TEXTURE_BARRIER | VIRGL_CAP_TGSI_COMPONENTS |
		VIRGL_CAP_SRGB_WRITE_CONTROL | VIRGL_CAP_FBO_MIXED_COLOR_FORMATS |
		VIRGL_CAP_BIND_COMMAND_ARGS | VIRGL_CAP_MULTI_DRAW_INDIRECT |
		VIRGL_CAP_INDIRECT_PARAMS | VIRGL_CAP_TRANSFORM_FEEDBACK3 | VIRGL_CAP_3D_ASTC |
		VIRGL_CAP_INDIRECT_INPUT_ADDR | VIRGL_CAP_CLIP_HALFZ | VIRGL_CAP_CLEAR_TEXTURE;
	caps.max_vertex_attrib_stride = 2048;
	caps.max_shader_buffer_frag_compute = caps.max_shader_buffer_other_stages = 16;
	caps.max_shader_image_frag_compute = caps.max_shader_image_other_stages = 8;
	caps.max_image_samples = 4;
	caps.max_compute_work_group_invocations = 1024;
	caps.max_compute_shared_memory_size = 32768;
	std::ranges::fill(caps.max_compute_grid_size, 65535U);
	caps.max_compute_block_size[0] = caps.max_compute_block_size[1] = 1024;
	caps.max_compute_block_size[2] = 64;
	caps.max_texture_2d_size = caps.max_texture_cube_size = 16384;
	caps.max_texture_3d_size = 2048;
	caps.max_combined_shader_buffers = 96;
	std::ranges::fill(caps.max_atomic_counters, 4096U);
	std::ranges::fill(caps.max_atomic_counter_buffers, 8U);
	caps.max_combined_atomic_counters = 4096;
	caps.max_combined_atomic_counter_buffers = 8;
	caps.host_feature_check_version = 22;
	all(caps.supported_readback_formats);
	all(caps.scanout);
	caps.capability_bits_v2 = VIRGL_CAP_V2_BLEND_EQUATION | VIRGL_CAP_V2_IMPLICIT_MSAA |
		VIRGL_CAP_V2_TEXTURE_SHADOW_LOD | VIRGL_CAP_V2_MIRROR_CLAMP_TO_EDGE;
	caps.max_video_memory = 1024;
	std::strncpy(caps.renderer, "ouncarium (draws nothing)", sizeof(caps.renderer) - 1);
	caps.max_anisotropy = 16;
	caps.max_texture_samplers = 32;
	all(caps.supported_multisample_formats);
	std::ranges::fill(caps.max_const_buffer_size, 65536U);
	caps.max_uniform_block_size = 65536;
	caps.max_tcs_outputs = caps.max_tes_outputs = 32;
	std::ranges::fill(caps.max_shader_storage_blocks, 16U);
	return caps;
}


/* Where a query's result goes. */
struct Query final {
	std::uint32_t resource{};
	std::uint32_t offset{};
};

class Blank final : public Renderer {
public:
	std::span<const std::byte> capabilities(std::uint32_t set) const noexcept override
	{
		static const virgl_caps_v2 claimed = make_capabilities();
		const auto bytes = std::as_bytes(std::span{&claimed, 1});
		if (set == 1)
			return bytes.first(sizeof(virgl_caps_v1));
		return set == 2 ? bytes : std::span<const std::byte>{};
	}
	bool create_context(std::uint32_t context) override
	{
		return contexts_.try_emplace(context).second;
	}
	bool destroy_context(std::uint32_t context) override
	{
		return contexts_.erase(context) != 0;
	}
	bool create_resource(std::uint32_t resource, const Shape &) override
	{
		return resources_.try_emplace(resource).second;
	}
	bool destroy_resource(std::uint32_t resource) override
	{
		return resources_.erase(resource) != 0;
	}
	bool set_backing(std::uint32_t resource, Backing backing) override
	{
		const auto found = resources_.find(resource);
		if (found == resources_.end())
			return false;
		found->second = std::move(backing);
		return true;
	}
	bool submit(std::uint32_t context, std::span<const std::uint32_t> words) override;
	bool transfer(std::uint32_t, const Transfer &transfer) override
	{
		return resources_.contains(transfer.resource);
	}
	bool show(std::span<const Layer> layers, unsigned, unsigned) override
	{
		pictures_.fetch_add(1, std::memory_order_relaxed);
		return std::ranges::all_of(layers, [this](const Layer &layer) {
			return resources_.contains(layer.resource);
		});
	}
	std::unique_ptr<Work> start() override { return std::make_unique<Work>(); }
	void wait(Work &) override {}
	void finish(Work &) override {}
	void reset() override
	{
		contexts_.clear();
		resources_.clear();
	}
	bool cover(const Picture &) override { return false; }
	bool uncover() override { return true; }
	void set_overlay(const Picture *, float) override {}
	void update_overlay() override {}
	std::uint64_t pictures() const noexcept override
	{
		return pictures_.load(std::memory_order_relaxed);
	}

private:
	void answer(const Query &query);

	std::unordered_map<std::uint32_t, Backing> resources_;
	std::unordered_map<std::uint32_t, std::unordered_map<std::uint32_t, Query>> contexts_;
	std::atomic<std::uint64_t> pictures_{0};
};

/* A program waits for its queries. */
void Blank::answer(const Query &query)
{
	const auto resource = resources_.find(query.resource);
	if (resource == resources_.end())
		return;
	const virgl_host_query_state state{.query_state = VIRGL_QUERY_STATE_DONE,
		.result_size = 8, .result = 1};
	auto bytes = std::as_bytes(std::span{&state, 1});
	std::size_t offset = query.offset;
	for (const auto piece : resource->second) {
		if (offset >= piece.size()) {
			offset -= piece.size();
			continue;
		}
		const auto count = std::min(bytes.size(), piece.size() - offset);
		std::memcpy(piece.data() + offset, bytes.data(), count);
		bytes = bytes.subspan(count);
		offset = 0;
		if (bytes.empty())
			break;
	}
}

bool Blank::submit(std::uint32_t context, std::span<const std::uint32_t> words)
{
	const auto found = contexts_.find(context);
	if (found == contexts_.end())
		return false;
	auto &queries = found->second;
	/* Each command starts with its length in words, object type and number. */
	while (!words.empty()) {
		const std::uint32_t head = words[0];
		const std::size_t length = head >> 16U;
		const std::uint32_t command = head & 0xffU, object = head >> 8U & 0xffU;
		if (length >= words.size())
			return false;
		const auto arguments = words.subspan(1, length);
		words = words.subspan(length + 1);
		if (command == VIRGL_CCMD_CREATE_OBJECT && object == VIRGL_OBJECT_QUERY &&
		    length >= 4)
			queries[arguments[0]] = {.resource = arguments[3], .offset = arguments[2]};
		else if (command == VIRGL_CCMD_DESTROY_OBJECT && length >= 1)
			queries.erase(arguments[0]);
		else if ((command == VIRGL_CCMD_GET_QUERY_RESULT ||
				 command == VIRGL_CCMD_END_QUERY) && length >= 1)
			if (const auto query = queries.find(arguments[0]); query != queries.end())
				answer(query->second);
	}
	return true;
}

} // namespace

std::unique_ptr<Renderer> make_blank_renderer()
{
	return std::make_unique<Blank>();
}

} // namespace ouncarium::graphics

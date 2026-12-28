// SPDX-License-Identifier: GPL-2.0-or-later
/* What the guest's Virgl driver may offer to programs, from what the host's
 * driver can do. Mesa's virgl_screen.c has the other side, and its version.c what makes
 * these capabilities OpenGL ES 3.2.
 *
 * The shaders come in Mesa's old text form. What reads that (tgsi_to_nir.c) knows
 * images, storage buffers, atomics, geometry, tessellation and compute shaders since
 * patches/mesa/0005. */
#include "runtime/graphics/planes.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace ouncarium::graphics {
namespace {

/* Of desktop OpenGL 4.3. More would only add what OpenGL ES does not have. */
constexpr unsigned highest_language = 430;
/* The guest keeps one half of the buffers of a shader for atomic counters. */
constexpr unsigned most_buffers = 16;
constexpr unsigned most_images = 8;

/* What Mesa in the guest will miss for OpenGL ES 3.2, for the log. */
std::string missing(const virgl_caps_v2 &caps)
{
	std::string text;
	const auto need = [&text](bool there, const char *name) {
		if (!there)
			text.append(text.empty() ? "" : ", ").append(name);
	};
	const auto &can = caps.v1.bset;
	const auto sampled = [&caps](std::uint32_t format) {
		return (caps.v1.sampler.bitmask[format / 32] >> format % 32 & 1U) != 0;
	};
	need((caps.capability_bits & VIRGL_CAP_COMPUTE_SHADER) != 0, "compute shaders");
	need(caps.max_shader_buffer_frag_compute >= 2, "storage buffers");
	need(caps.max_shader_image_frag_compute != 0, "images");
	need(can.has_indirect_draw != 0, "indirect drawing");
	need(can.texture_multisample != 0, "textures with samples");
	need(can.has_sample_shading != 0, "shading of samples");
	need(caps.v1.max_texture_gather_components == 4, "gathering");
	need(sampled(VIRGL_FORMAT_X24S8_UINT) || sampled(VIRGL_FORMAT_S8X24_UINT),
		"stencil textures");
	need(caps.max_vertex_attrib_stride >= 2048, "wide vertices");
	need(can.has_tessellation_shaders != 0, "tessellation");
	need(caps.max_geom_output_vertices != 0, "geometry shaders");
	need(can.cube_map_array != 0, "arrays of cubes");
	need(caps.v1.max_tbo_size != 0 && sampled(VIRGL_FORMAT_R32G32B32_FLOAT),
		"textures from buffers");
	need((caps.capability_bits & VIRGL_CAP_TGSI_FBFETCH) != 0, "advanced blending");
	need((caps.capability_bits & VIRGL_CAP_ROBUST_BUFFER_ACCESS) != 0, "robustness");
	need((caps.capability_bits & VIRGL_CAP_COPY_IMAGE) != 0, "copies between formats");
	need(caps.v1.glsl_level >= 400, "shader language 4");
	return text;
}

void add(virgl_supported_format_mask &mask, std::uint32_t format)
{
	mask.bitmask[format / 32] |= 1U << format % 32;
}

} // namespace

virgl_caps_v2 describe(pipe_screen &screen)
{
	const auto &has = screen.caps;
	const auto &vertex = screen.shader_caps[MESA_SHADER_VERTEX];
	const auto &fragment = screen.shader_caps[MESA_SHADER_FRAGMENT];
	const auto supported = [&](pipe_format format, pipe_texture_target target, unsigned samples,
			unsigned use) {
		return screen.is_format_supported(&screen, format, target, samples, samples, use);
	};
	unsigned samples = 1;
	for (const unsigned more : {2U, 4U})
		if (supported(PIPE_FORMAT_R8G8B8A8_UNORM, PIPE_TEXTURE_2D, more,
			PIPE_BIND_RENDER_TARGET))
			samples = more;

	virgl_caps_v2 caps;
	std::memset(&caps, 0, sizeof(caps));
	auto &old = caps.v1;
	old.max_version = 1;
	for (std::uint32_t number = 1; number < VIRGL_FORMAT_MAX; ++number) {
		const auto format = format_of(number);
		if (format == PIPE_FORMAT_NONE || util_format_is_yuv(format) ||
		    util_format_get_num_planes(format) > 1)
			continue;
		/* Vertex elements have 8 bits for theirs. */
		if (format < 256 && supported(format, PIPE_BUFFER, 0, PIPE_BIND_VERTEX_BUFFER))
			add(old.vertexbuffer, number);
		if (!supported(format, PIPE_TEXTURE_2D, 0, PIPE_BIND_SAMPLER_VIEW))
			continue;
		add(old.sampler, number);
		add(caps.supported_readback_formats, number);
		const bool deep = util_format_is_depth_or_stencil(format);
		const auto use = deep ? PIPE_BIND_DEPTH_STENCIL : PIPE_BIND_RENDER_TARGET;
		if (!supported(format, PIPE_TEXTURE_2D, 0, use))
			continue;
		add(deep ? old.depthstencil : old.render, number);
		if (samples > 1 && supported(format, PIPE_TEXTURE_2D, samples, use))
			add(caps.supported_multisample_formats, number);
	}
	/* These are only for textures from buffers, and the guest knows that. */
	for (const auto format : {VIRGL_FORMAT_R32G32B32_FLOAT, VIRGL_FORMAT_R32G32B32_SINT,
			VIRGL_FORMAT_R32G32B32_UINT})
		if (supported(format_of(format), PIPE_BUFFER, 0, PIPE_BIND_SAMPLER_VIEW))
			add(old.sampler, format);
	for (const auto format : {VIRGL_FORMAT_B8G8R8A8_UNORM, VIRGL_FORMAT_B8G8R8X8_UNORM,
			VIRGL_FORMAT_R8G8B8A8_UNORM, VIRGL_FORMAT_R8G8B8X8_UNORM,
			VIRGL_FORMAT_B5G6R5_UNORM, VIRGL_FORMAT_R10G10B10A2_UNORM})
		if ((old.render.bitmask[format / 32] >> format % 32 & 1U) != 0)
			add(caps.scanout, format);

	auto &can = old.bset;
	can.indep_blend_enable = has.indep_blend_enable;
	can.indep_blend_func = has.indep_blend_func;
	can.shader_stencil_export = has.shader_stencil_export;
	can.conditional_render = has.conditional_render;
	can.conditional_render_inverted = has.conditional_render_inverted;
	can.start_instance = has.start_instance;
	can.primitive_restart = has.primitive_restart || has.primitive_restart_fixed_index;
	can.blend_eq_sep = can.instanceid = can.vertex_element_instance_divisor = can.ubo = 1;
	can.seamless_cube_map = has.seamless_cube_map;
	can.seamless_cube_map_per_texture = has.seamless_cube_map_per_texture;
	can.occlusion_query = has.occlusion_query;
	can.timer_query = has.query_timestamp;
	can.streamout_pause_resume = has.stream_output_pause_resume;
	can.texture_multisample = has.texture_multisample && samples > 1;
	can.fragment_coord_conventions = has.fs_coord_origin_lower_left;
	can.depth_clip_disable = has.depth_clip_disable;
	can.mirror_clamp = has.texture_mirror_clamp_to_edge;
	can.derivative_control = has.fs_fine_derivative;
	can.polygon_offset_clamp = has.polygon_offset_clamp;
	can.cube_map_array = has.cube_map_array;
	can.texture_query_lod = has.texture_query_lod;
	can.has_indirect_draw = has.draw_indirect;
	can.has_sample_shading = has.sample_shading && samples > 1;
	can.has_tessellation_shaders =
		screen.shader_caps[MESA_SHADER_TESS_CTRL].max_instructions != 0 &&
		screen.shader_caps[MESA_SHADER_TESS_EVAL].max_instructions != 0;

	old.glsl_level = std::min(has.glsl_feature_level, highest_language);
	old.max_texture_array_layers = has.max_texture_array_layers;
	old.max_streamout_buffers = std::min(has.max_stream_output_buffers, 4U);
	old.max_dual_source_render_targets = has.max_dual_source_render_targets;
	old.max_render_targets = std::min<unsigned>(has.max_render_targets, VIRGL_MAX_COLOR_BUFS);
	old.max_samples = samples;
	old.prim_mask = has.supported_prim_modes;
	old.max_tbo_size = has.max_texel_buffer_elements;
	old.max_uniform_blocks = std::min({vertex.max_const_buffers, fragment.max_const_buffers, 16U});
	old.max_viewports = 1;
	old.max_texture_gather_components = std::min<unsigned>(has.max_texture_gather_components, 4U);

	caps.min_aliased_point_size = caps.min_smooth_point_size = 1;
	caps.max_aliased_point_size = has.max_point_size;
	caps.max_smooth_point_size = has.max_point_size_aa;
	caps.min_aliased_line_width = caps.min_smooth_line_width = 1;
	caps.max_aliased_line_width = has.max_line_width;
	caps.max_smooth_line_width = has.max_line_width_aa;
	caps.max_texture_lod_bias = has.max_texture_lod_bias;
	caps.max_vertex_outputs = std::min(vertex.max_outputs, 32U);
	caps.max_tcs_outputs = std::min(screen.shader_caps[MESA_SHADER_TESS_CTRL].max_outputs, 32U);
	caps.max_tes_outputs = std::min(screen.shader_caps[MESA_SHADER_TESS_EVAL].max_outputs, 32U);
	caps.max_shader_patch_varyings = std::min<unsigned>(has.max_shader_patch_varyings, 30U);
	if (screen.shader_caps[MESA_SHADER_GEOMETRY].max_instructions != 0) {
		caps.max_geom_output_vertices = has.max_geometry_output_vertices;
		caps.max_geom_total_output_components = has.max_geometry_total_output_components;
	}
	/* Below language level 150 the guest takes it for the varyings as well. */
	caps.max_vertex_attribs = std::min({vertex.max_inputs, has.max_varyings, 16U});
	caps.min_texel_offset = has.min_texel_offset;
	caps.max_texel_offset = has.max_texel_offset;
	caps.min_texture_gather_offset = has.min_texture_gather_offset;
	caps.max_texture_gather_offset = has.max_texture_gather_offset;
	caps.texture_buffer_offset_alignment = has.texture_buffer_offset_alignment;
	caps.uniform_buffer_offset_alignment = has.constant_buffer_offset_alignment;
	caps.shader_buffer_offset_alignment = has.shader_buffer_offset_alignment;
	caps.capability_bits = VIRGL_CAP_TGSI_INVARIANT | VIRGL_CAP_TGSI_PRECISE |
		VIRGL_CAP_TGSI_COMPONENTS | VIRGL_CAP_FB_NO_ATTACH | VIRGL_CAP_TRANSFER |
		VIRGL_CAP_COPY_TRANSFER;
	const auto claim = [](std::uint32_t &word, bool real, std::uint32_t bit) {
		if (real)
			word |= bit;
	};
	claim(caps.capability_bits, has.sampler_view_target, VIRGL_CAP_TEXTURE_VIEW);
	claim(caps.capability_bits, has.copy_between_compressed_and_plain_formats,
		VIRGL_CAP_COPY_IMAGE);
	claim(caps.capability_bits, has.texture_barrier, VIRGL_CAP_TEXTURE_BARRIER);
	claim(caps.capability_bits, has.dest_surface_srgb_control, VIRGL_CAP_SRGB_WRITE_CONTROL);
	claim(caps.capability_bits, has.mixed_colorbuffer_formats,
		VIRGL_CAP_FBO_MIXED_COLOR_FORMATS);
	claim(caps.capability_bits, vertex.tgsi_any_inout_decl_range, VIRGL_CAP_INDIRECT_INPUT_ADDR);
	claim(caps.capability_bits, has.clip_halfz, VIRGL_CAP_CLIP_HALFZ);
	claim(caps.capability_bits, has.sample_shading, VIRGL_CAP_SET_MIN_SAMPLES);
	claim(caps.capability_bits, has.texture_query_samples, VIRGL_CAP_TXQS);
	claim(caps.capability_bits, has.robust_buffer_access_behavior,
		VIRGL_CAP_ROBUST_BUFFER_ACCESS);
	/* The guest blends in the shader, which reads the picture. */
	claim(caps.capability_bits, has.fbfetch != 0, VIRGL_CAP_TGSI_FBFETCH);
	claim(caps.capability_bits, has.multi_draw_indirect, VIRGL_CAP_MULTI_DRAW_INDIRECT);

	const auto &compute = screen.shader_caps[MESA_SHADER_COMPUTE];
	unsigned other_buffers = most_buffers, other_images = most_images;
	for (const auto stage : {MESA_SHADER_VERTEX, MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL,
			MESA_SHADER_GEOMETRY}) {
		const auto &shader = screen.shader_caps[stage];
		if (shader.max_instructions == 0)
			continue;
		other_buffers = std::min<unsigned>(other_buffers, shader.max_shader_buffers);
		other_images = std::min<unsigned>(other_images, shader.max_shader_images);
	}
	unsigned buffers = std::min<unsigned>(most_buffers, fragment.max_shader_buffers);
	unsigned images = std::min<unsigned>(most_images, fragment.max_shader_images);
	if (has.compute) {
		const auto &limits = screen.compute_caps;
		buffers = std::min<unsigned>(buffers, compute.max_shader_buffers);
		images = std::min<unsigned>(images, compute.max_shader_images);
		caps.capability_bits |= VIRGL_CAP_COMPUTE_SHADER | VIRGL_CAP_MEMORY_BARRIER;
		const auto limit = [](std::uint64_t most) {
			return static_cast<std::uint32_t>(std::min<std::uint64_t>(most, INT32_MAX));
		};
		caps.max_compute_work_group_invocations = limit(limits.max_threads_per_block);
		caps.max_compute_shared_memory_size = limit(limits.max_local_size);
		for (unsigned axis = 0; axis < 3; ++axis) {
			caps.max_compute_grid_size[axis] = limit(limits.max_grid_size[axis]);
			caps.max_compute_block_size[axis] = limit(limits.max_block_size[axis]);
		}
	}
	caps.max_shader_buffer_frag_compute = buffers;
	caps.max_shader_buffer_other_stages = other_buffers;
	caps.max_shader_image_frag_compute = images;
	caps.max_shader_image_other_stages = other_images;
	for (unsigned stage = 0; stage < 6; ++stage)
		caps.max_shader_storage_blocks[stage] =
			stage == VIRGL_SHADER_FRAGMENT || stage == VIRGL_SHADER_COMPUTE ?
			buffers : other_buffers;

	caps.capability_bits_v2 = VIRGL_CAP_V2_COPY_TRANSFER_BOTH_DIRECTIONS | knows_planes;
	claim(caps.capability_bits_v2, has.texture_shadow_lod, VIRGL_CAP_V2_TEXTURE_SHADOW_LOD);
	claim(caps.capability_bits_v2, has.texture_mirror_clamp_to_edge,
		VIRGL_CAP_V2_MIRROR_CLAMP_TO_EDGE);
	claim(caps.capability_bits_v2, has.surface_sample_count && samples > 1,
		VIRGL_CAP_V2_IMPLICIT_MSAA);
	caps.max_vertex_attrib_stride = has.max_vertex_attrib_stride;
	caps.max_image_samples = 1;
	caps.max_texture_2d_size = std::min(has.max_texture_2d_size, 16384U);
	caps.max_texture_3d_size = 1U << (std::min(has.max_texture_3d_levels, 12U) - 1);
	caps.max_texture_cube_size = 1U << (std::min(has.max_texture_cube_levels, 15U) - 1);
	caps.host_feature_check_version = 22;
	(void)std::snprintf(caps.renderer, sizeof(caps.renderer), "ouncarium, %s",
		screen.get_name(&screen));
	caps.max_anisotropy = has.max_texture_anisotropy;
	caps.max_texture_samplers = std::min({vertex.max_texture_samplers,
		fragment.max_texture_samplers, 16U});
	std::ranges::fill(caps.max_const_buffer_size,
		std::min({vertex.max_const_buffer0_size, fragment.max_const_buffer0_size, 65536U}));
	caps.max_uniform_block_size = std::min(has.max_constant_buffer_size, 65536U);
	const auto lacks = missing(caps);
	(void)std::fprintf(stderr, "graphics: %s%s\n", lacks.empty() ?
		"Android's programs get OpenGL ES 3.2" : "no OpenGL ES 3.2 for Android's programs, without ",
		lacks.c_str());
	return caps;
}

} // namespace ouncarium::graphics

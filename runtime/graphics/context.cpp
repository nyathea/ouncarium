// SPDX-License-Identifier: GPL-2.0-or-later
/* Virgl's commands, as the calls of Mesa's driver interface that they stand for.
 * Mesa's virgl_encode.c writes them. */
#include "runtime/graphics/planes.hpp"

#include <algorithm>
#include <bit>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace ouncarium::graphics {
namespace {

constexpr unsigned bits(std::uint32_t word, unsigned shift, unsigned count) noexcept
{
	return word >> shift & ((1U << count) - 1);
}

constexpr float real(std::uint32_t word) noexcept
{
	return std::bit_cast<float>(word);
}

double wide(std::uint32_t low, std::uint32_t high) noexcept
{
	return std::bit_cast<double>(std::uint64_t{high} << 32U | low);
}

/* Virgl's order of the stages is not Mesa's. */
constexpr std::array stage_of{MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT, MESA_SHADER_GEOMETRY,
	MESA_SHADER_TESS_CTRL, MESA_SHADER_TESS_EVAL, MESA_SHADER_COMPUTE};

/* The numbers of virgl_query.c. */
constexpr std::array query_types{PIPE_QUERY_OCCLUSION_COUNTER, PIPE_QUERY_OCCLUSION_PREDICATE,
	PIPE_QUERY_TIMESTAMP, PIPE_QUERY_TIMESTAMP_DISJOINT, PIPE_QUERY_TIME_ELAPSED,
	PIPE_QUERY_PRIMITIVES_GENERATED, PIPE_QUERY_PRIMITIVES_EMITTED,
	PIPE_QUERY_SO_STATISTICS, PIPE_QUERY_SO_OVERFLOW_PREDICATE, PIPE_QUERY_GPU_FINISHED,
	PIPE_QUERY_PIPELINE_STATISTICS, PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE,
	PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE};

/* No shader is longer than this. */
constexpr std::size_t maximum_shader_bytes = std::size_t{16} << 20U;

/* The fewest words that each command has after its head. */
constexpr auto fewest = [] {
	std::array<std::uint8_t, VIRGL_MAX_COMMANDS> words{};
	words[VIRGL_CCMD_CREATE_OBJECT] = words[VIRGL_CCMD_BIND_OBJECT] = 1;
	words[VIRGL_CCMD_DESTROY_OBJECT] = words[VIRGL_CCMD_SET_VIEWPORT_STATE] = 1;
	words[VIRGL_CCMD_SET_FRAMEBUFFER_STATE] = 2;
	words[VIRGL_CCMD_CLEAR] = VIRGL_OBJ_CLEAR_SIZE;
	words[VIRGL_CCMD_DRAW_VBO] = VIRGL_DRAW_VBO_SIZE;
	words[VIRGL_CCMD_SET_SAMPLER_VIEWS] = words[VIRGL_CCMD_BIND_SAMPLER_STATES] = 2;
	words[VIRGL_CCMD_SET_INDEX_BUFFER] = 1;
	words[VIRGL_CCMD_SET_CONSTANT_BUFFER] = 2;
	words[VIRGL_CCMD_SET_STENCIL_REF] = VIRGL_SET_STENCIL_REF_SIZE;
	words[VIRGL_CCMD_SET_BLEND_COLOR] = VIRGL_SET_BLEND_COLOR_SIZE;
	words[VIRGL_CCMD_SET_SCISSOR_STATE] = 1;
	words[VIRGL_CCMD_BLIT] = VIRGL_CMD_BLIT_SIZE;
	words[VIRGL_CCMD_RESOURCE_COPY_REGION] = VIRGL_CMD_RESOURCE_COPY_REGION_SIZE;
	words[VIRGL_CCMD_BEGIN_QUERY] = words[VIRGL_CCMD_END_QUERY] = 1;
	words[VIRGL_CCMD_GET_QUERY_RESULT] = VIRGL_QUERY_RESULT_SIZE;
	words[VIRGL_CCMD_SET_POLYGON_STIPPLE] = VIRGL_POLYGON_STIPPLE_SIZE;
	words[VIRGL_CCMD_SET_CLIP_STATE] = VIRGL_SET_CLIP_STATE_SIZE;
	words[VIRGL_CCMD_SET_SAMPLE_MASK] = VIRGL_SET_SAMPLE_MASK_SIZE;
	words[VIRGL_CCMD_SET_STREAMOUT_TARGETS] = 1;
	words[VIRGL_CCMD_SET_RENDER_CONDITION] = VIRGL_RENDER_CONDITION_SIZE;
	words[VIRGL_CCMD_SET_UNIFORM_BUFFER] = VIRGL_SET_UNIFORM_BUFFER_SIZE;
	words[VIRGL_CCMD_BIND_SHADER] = VIRGL_BIND_SHADER_SIZE;
	words[VIRGL_CCMD_SET_TESS_STATE] = VIRGL_TESS_STATE_SIZE;
	words[VIRGL_CCMD_SET_MIN_SAMPLES] = VIRGL_SET_MIN_SAMPLES_SIZE;
	words[VIRGL_CCMD_SET_FRAMEBUFFER_STATE_NO_ATTACH] =
		VIRGL_SET_FRAMEBUFFER_STATE_NO_ATTACH_SIZE;
	words[VIRGL_CCMD_TEXTURE_BARRIER] = VIRGL_TEXTURE_BARRIER_SIZE;
	words[VIRGL_CCMD_TRANSFER3D] = VIRGL_TRANSFER3D_SIZE;
	words[VIRGL_CCMD_COPY_TRANSFER3D] = VIRGL_COPY_TRANSFER3D_SIZE;
	words[VIRGL_CCMD_CLEAR_SURFACE] = VIRGL_CLEAR_SURFACE_SIZE;
	words[VIRGL_CCMD_SET_SHADER_BUFFERS] = words[VIRGL_CCMD_SET_SHADER_IMAGES] = 2;
	words[VIRGL_CCMD_MEMORY_BARRIER] = VIRGL_MEMORY_BARRIER_SIZE;
	words[VIRGL_CCMD_LAUNCH_GRID] = VIRGL_LAUNCH_GRID_SIZE;
	return words;
}();

constexpr auto fewest_of_object = [] {
	std::array<std::uint8_t, VIRGL_MAX_OBJECTS> words{};
	words[VIRGL_OBJECT_BLEND] = VIRGL_OBJ_BLEND_SIZE;
	words[VIRGL_OBJECT_RASTERIZER] = VIRGL_OBJ_RS_SIZE;
	words[VIRGL_OBJECT_DSA] = VIRGL_OBJ_DSA_SIZE;
	words[VIRGL_OBJECT_SHADER] = VIRGL_OBJ_SHADER_HDR_SIZE(0);
	words[VIRGL_OBJECT_VERTEX_ELEMENTS] = 1;
	words[VIRGL_OBJECT_SAMPLER_VIEW] = VIRGL_OBJ_SAMPLER_VIEW_SIZE;
	words[VIRGL_OBJECT_SAMPLER_STATE] = VIRGL_OBJ_SAMPLER_STATE_SIZE;
	words[VIRGL_OBJECT_SURFACE] = VIRGL_OBJ_SURFACE_SIZE;
	words[VIRGL_OBJECT_QUERY] = VIRGL_OBJ_QUERY_SIZE;
	words[VIRGL_OBJECT_STREAMOUT_TARGET] = VIRGL_OBJ_STREAMOUT_SIZE;
	words[VIRGL_OBJECT_MSAA_SURFACE] = VIRGL_OBJ_MSAA_SURFACE_SIZE;
	return words;
}();

pipe_box box_of(std::span<const std::uint32_t> words)
{
	pipe_box box{};
	u_box_3d(static_cast<int>(words[0]), static_cast<int>(words[1]),
		static_cast<int>(words[2]), static_cast<int>(words[3]),
		static_cast<int>(words[4]), static_cast<int>(words[5]), &box);
	return box;
}

/* Drivers trust their boxes. The size may be negative: a mirrored picture. */
bool inside(const pipe_resource &texture, unsigned level, const pipe_box &box)
{
	if (level > texture.last_level)
		return false;
	const auto fits = [](int start, int size, unsigned limit) {
		const auto end = std::int64_t{start} + size;
		return std::min<std::int64_t>(start, end) >= 0 &&
			std::max<std::int64_t>(start, end) <= limit;
	};
	const auto &format = *util_format_description(texture.format);
	/* A compressed texture's last blocks may stick out. */
	const auto whole = [](unsigned size, unsigned block) {
		return (size + block - 1) / block * block;
	};
	const unsigned layers = texture.target == PIPE_TEXTURE_3D ?
		u_minify(texture.depth0, level) : texture.array_size;
	return fits(box.x, box.width,
			whole(u_minify(texture.width0, level), format.block.width)) &&
		fits(box.y, box.height,
			whole(u_minify(texture.height0, level), format.block.height)) &&
		fits(box.z, box.depth, layers) && box.width != 0 && box.height != 0 &&
		box.depth != 0;
}

} // namespace

void complain(const char *format, ...)
{
	/* So many of each kind, so that one that comes with every picture leaves room for others. */
	constexpr unsigned most = 8;
	static std::mutex mutex;
	static std::unordered_map<const char *, unsigned> told;
	const std::lock_guard lock{mutex};
	auto &count = told[format];
	if (count == most)
		return;
	++count;
	char text[512];
	std::va_list arguments;
	va_start(arguments, format);
	(void)std::vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	std::fprintf(stderr, "graphics: %s%s\n", text, count == most ? " (no more of these)" : "");
}

GuestMemory::GuestMemory(const Backing &pieces)
{
	for (const auto piece : pieces) {
		if (piece.empty())
			continue;
		if (!pieces_.empty() && std::to_address(pieces_.back().bytes.end()) == piece.data())
			pieces_.back().bytes = {pieces_.back().bytes.data(),
				pieces_.back().bytes.size() + piece.size()};
		else
			pieces_.push_back({bytes_, piece});
		bytes_ += piece.size();
	}
}

template<typename Copy>
bool GuestMemory::visit(std::uint64_t offset, std::size_t bytes, Copy copy) const noexcept
{
	if (offset > bytes_ || bytes > bytes_ - offset)
		return false;
	if (bytes == 0)
		return true;
	auto piece = std::ranges::upper_bound(pieces_, offset, {}, &Piece::start) - 1;
	for (std::size_t done = 0; done < bytes; ++piece) {
		const auto start = offset + done - piece->start;
		const auto count = std::min<std::size_t>(piece->bytes.size() - start, bytes - done);
		copy(done, piece->bytes.subspan(start, count));
		done += count;
	}
	return true;
}

bool GuestMemory::read(std::uint64_t offset, std::span<std::byte> bytes) const noexcept
{
	return visit(offset, bytes.size(), [&](std::size_t at, std::span<std::byte> piece) {
		std::memcpy(bytes.data() + at, piece.data(), piece.size());
	});
}

bool GuestMemory::write(std::uint64_t offset, std::span<const std::byte> bytes) const noexcept
{
	return visit(offset, bytes.size(), [&](std::size_t at, std::span<std::byte> piece) {
		std::memcpy(piece.data(), bytes.data() + at, piece.size());
	});
}

Context::Context(pipe_screen &screen, Resources &resources)
	: resources_{resources}, pipe_{screen.context_create(&screen, nullptr, 0)}
{
	if (pipe_ == nullptr)
		throw std::bad_alloc{};
	cso_ = cso_create_context(pipe_, 0);
	if (cso_ == nullptr) {
		pipe_->destroy(pipe_);
		throw std::bad_alloc{};
	}
	/* What the guest does not mention. */
	pipe_->set_sample_mask(pipe_, ~0U);
	if (pipe_->set_min_samples != nullptr)
		pipe_->set_min_samples(pipe_, 1);
}

Context::~Context()
{
	if (condition_ != nullptr)
		pipe_->render_condition(pipe_, nullptr, false, PIPE_RENDER_COND_WAIT);
	cso_unbind_context(cso_);
	condition_.reset();
	blend_.reset();
	depth_stencil_.reset();
	rasterizer_.reset();
	shaders_ = {};
	samplers_ = {};
	views_ = {};
	targets_ = {};
	colors_ = {};
	depth_.reset();
	objects_.clear();
	cso_destroy_context(cso_);
	pipe_->destroy(pipe_);
}

Context::State Context::own(void *state, Delete function)
{
	if (state == nullptr)
		return nullptr;
	return {state, [pipe = pipe_, function](void *old) { function(pipe, old); }};
}

const Context::Object *Context::find(unsigned kind, std::uint32_t handle) const noexcept
{
	const auto found = objects_.find(handle);
	return found != objects_.end() && found->second.kind == kind ? &found->second : nullptr;
}

Texture Context::texture(std::uint32_t resource)
{
	const auto found = resources_.find(resource);
	if (found == resources_.end())
		return nullptr;
	auto &[image, planes, memory] = found->second;
	if (planes != nullptr) {
		complain("a film's picture is used as an image");
		image = planes->image(*pipe_);
		planes.reset();
	}
	return image;
}

Texture Context::buffer(std::uint32_t resource, const char *use, std::uint32_t offset)
{
	if (resource == 0)
		return nullptr;
	auto found = texture(resource);
	if (found != nullptr && found->target == PIPE_BUFFER && offset <= found->width0)
		return found;
	complain("resource %u, from byte %u, is no buffer for %s", resource, offset, use);
	return nullptr;
}

Texture Context::viewed(std::uint32_t resource, pipe_sampler_view &view, std::uint32_t layers)
{
	const auto found = resources_.find(resource);
	if (found == resources_.end() || found->second.planes == nullptr)
		return texture(resource);
	/* The guest's driver puts the area's number where the first layer goes, and 0
	 * for the last. */
	auto area = found->second.planes->area(*pipe_, layers);
	if (area == nullptr)
		return texture(resource);
	if (util_format_get_blocksize(view.format) != util_format_get_blocksize(area->format))
		view.format = area->format;
	return area;
}

/* --- objects ------------------------------------------------------------- */

void Context::create_blend(Words words, Object &object)
{
	pipe_blend_state state{};
	const auto flags = words[VIRGL_OBJ_BLEND_S0];
	state.independent_blend_enable = bits(flags, 0, 1);
	state.logicop_enable = bits(flags, 1, 1);
	state.dither = bits(flags, 2, 1);
	state.alpha_to_coverage = bits(flags, 3, 1);
	state.alpha_to_one = bits(flags, 4, 1);
	state.logicop_func = bits(words[VIRGL_OBJ_BLEND_S1], 0, 4);
	state.max_rt = VIRGL_MAX_COLOR_BUFS - 1;
	for (unsigned index = 0; index < VIRGL_MAX_COLOR_BUFS; ++index) {
		const auto word = words[VIRGL_OBJ_BLEND_S2(index)];
		auto &target = state.rt[index];
		target.blend_enable = bits(word, 0, 1);
		target.rgb_func = bits(word, 1, 3);
		target.rgb_src_factor = bits(word, 4, 5);
		target.rgb_dst_factor = bits(word, 9, 5);
		target.alpha_func = bits(word, 14, 3);
		target.alpha_src_factor = bits(word, 17, 5);
		target.alpha_dst_factor = bits(word, 22, 5);
		target.colormask = bits(word, 27, 4);
	}
	object.state = own(pipe_->create_blend_state(pipe_, &state), pipe_->delete_blend_state);
}

void Context::create_depth_stencil(Words words, Object &object)
{
	pipe_depth_stencil_alpha_state state{};
	const auto flags = words[VIRGL_OBJ_DSA_S0];
	state.depth_enabled = bits(flags, 0, 1);
	state.depth_writemask = bits(flags, 1, 1);
	state.depth_func = bits(flags, 2, 3);
	state.alpha_enabled = bits(flags, 8, 1);
	state.alpha_func = bits(flags, 9, 3);
	state.alpha_ref_value = real(words[VIRGL_OBJ_DSA_ALPHA_REF]);
	for (unsigned side = 0; side < 2; ++side) {
		const auto word = words[VIRGL_OBJ_DSA_S1 + side];
		auto &stencil = state.stencil[side];
		stencil.enabled = bits(word, 0, 1);
		stencil.func = bits(word, 1, 3);
		stencil.fail_op = bits(word, 4, 3);
		stencil.zpass_op = bits(word, 7, 3);
		stencil.zfail_op = bits(word, 10, 3);
		stencil.valuemask = bits(word, 13, 8);
		stencil.writemask = bits(word, 21, 8);
	}
	object.state = own(pipe_->create_depth_stencil_alpha_state(pipe_, &state),
		pipe_->delete_depth_stencil_alpha_state);
}

void Context::create_rasterizer(Words words, Object &object)
{
	pipe_rasterizer_state state{};
	const auto flags = words[VIRGL_OBJ_RS_S0];
	state.flatshade = bits(flags, 0, 1);
	state.depth_clip_near = state.depth_clip_far = bits(flags, 1, 1);
	state.depth_clamp = !bits(flags, 1, 1);
	state.clip_halfz = bits(flags, 2, 1);
	state.rasterizer_discard = bits(flags, 3, 1);
	state.flatshade_first = bits(flags, 4, 1);
	state.light_twoside = bits(flags, 5, 1);
	state.sprite_coord_mode = bits(flags, 6, 1);
	state.point_quad_rasterization = bits(flags, 7, 1);
	state.cull_face = bits(flags, 8, 2);
	state.fill_front = bits(flags, 10, 2);
	state.fill_back = bits(flags, 12, 2);
	state.scissor = bits(flags, 14, 1);
	state.front_ccw = bits(flags, 15, 1);
	state.clamp_vertex_color = bits(flags, 16, 1);
	state.clamp_fragment_color = bits(flags, 17, 1);
	state.offset_line = bits(flags, 18, 1);
	state.offset_point = bits(flags, 19, 1);
	state.offset_tri = bits(flags, 20, 1);
	state.poly_smooth = bits(flags, 21, 1);
	state.poly_stipple_enable = bits(flags, 22, 1);
	state.point_smooth = bits(flags, 23, 1);
	state.point_size_per_vertex = bits(flags, 24, 1);
	state.multisample = bits(flags, 25, 1);
	state.line_smooth = bits(flags, 26, 1);
	state.line_stipple_enable = bits(flags, 27, 1);
	state.line_last_pixel = bits(flags, 28, 1);
	state.half_pixel_center = bits(flags, 29, 1);
	state.bottom_edge_rule = bits(flags, 30, 1);
	state.force_persample_interp = bits(flags, 31, 1);
	/* Mesa's rules for OpenGL ES, which Virgl leaves to the host's OpenGL. */
	state.point_line_tri_clip = 1;
	state.line_rectangular = state.multisample || state.line_smooth;
	state.point_size = real(words[VIRGL_OBJ_RS_POINT_SIZE]);
	state.sprite_coord_enable =
		static_cast<std::uint16_t>(words[VIRGL_OBJ_RS_SPRITE_COORD_ENABLE]);
	const auto pattern = words[VIRGL_OBJ_RS_S3];
	state.line_stipple_pattern = bits(pattern, 0, 16);
	state.line_stipple_factor = bits(pattern, 16, 8);
	state.clip_plane_enable = bits(pattern, 24, 8);
	state.line_width = real(words[VIRGL_OBJ_RS_LINE_WIDTH]);
	state.offset_units = real(words[VIRGL_OBJ_RS_OFFSET_UNITS]);
	state.offset_scale = real(words[VIRGL_OBJ_RS_OFFSET_SCALE]);
	state.offset_clamp = real(words[VIRGL_OBJ_RS_OFFSET_CLAMP]);
	object.state = own(pipe_->create_rasterizer_state(pipe_, &state),
		pipe_->delete_rasterizer_state);
}

/* The text of a long shader comes in several commands. */
void Context::create_shader(Words words)
{
	const auto handle = words[VIRGL_OBJ_SHADER_HANDLE];
	const auto virgl_stage = words[VIRGL_OBJ_SHADER_TYPE];
	const auto offset = words[VIRGL_OBJ_SHADER_OFFSET];
	const auto value = offset & 0x7fffffffU;
	std::size_t at = VIRGL_OBJ_SHADER_SO_NUM_OUTPUTS;
	std::shared_ptr<Shader> shader;
	if ((offset & VIRGL_OBJ_SHADER_OFFSET_CONT) == 0) {
		if (virgl_stage >= stage_of.size() || value == 0 || value > maximum_shader_bytes) {
			complain("a shader of stage %u with %u bytes", virgl_stage, value);
			return;
		}
		shader = std::make_shared<Shader>();
		shader->stage = stage_of[virgl_stage];
		shader->tokens = words[VIRGL_OBJ_SHADER_NUM_TOKENS];
		shader->bytes = value;
		/* A compute shader has the size of its shared memory here. */
		const bool compute = shader->stage == MESA_SHADER_COMPUTE;
		const auto count = compute ? 0 : words[at];
		shader->shared_bytes = compute ? words[at] : 0;
		auto &outputs = shader->outputs;
		++at;
		if (count > PIPE_MAX_SO_OUTPUTS || (count != 0 && words.size() < at + 4 + 2 * count)) {
			complain("a shader with %u captured outputs", count);
			return;
		}
		if (count != 0) {
			outputs.num_outputs = count;
			for (unsigned buffer = 0; buffer < 4; ++buffer)
				outputs.stride[buffer] = static_cast<std::uint16_t>(words[at++]);
			for (unsigned index = 0; index < count; ++index) {
				const auto word = words[at++];
				auto &output = outputs.output[index];
				output.register_index = bits(word, 0, 6);
				output.start_component = bits(word, 8, 2);
				output.num_components = bits(word, 10, 3);
				output.output_buffer = bits(word, 13, 3);
				output.dst_offset = bits(word, 16, 16);
				output.stream = bits(words[at++], 0, 2);
			}
		}
		objects_.insert_or_assign(handle,
			Object{.kind = VIRGL_OBJECT_SHADER, .shader = shader});
	} else {
		const auto *const object = find(VIRGL_OBJECT_SHADER, handle);
		if (object == nullptr || object->shader->text.size() != value) {
			complain("the rest of a shader that did not start");
			return;
		}
		shader = object->shader;
		++at;
	}
	const auto text = std::as_bytes(words.subspan(at));
	shader->text.append(reinterpret_cast<const char *>(text.data()),
		std::min(text.size(), shader->bytes - shader->text.size()));
	if (shader->text.size() < shader->bytes)
		return;

	std::vector<tgsi_token> tokens(std::min(shader->tokens, 1U << 20U) + 1024U);
	if (!tgsi_text_translate(shader->text.c_str(), tokens.data(),
		static_cast<unsigned>(tokens.size()))) {
		complain("a shader that cannot be read:\n%.400s", shader->text.c_str());
		return;
	}
	pipe_shader_state state{};
	state.type = PIPE_SHADER_IR_TGSI;
	state.tokens = tokens.data();
	state.stream_output = shader->outputs;
	switch (shader->stage) {
	case MESA_SHADER_VERTEX:
		shader->state = own(pipe_->create_vs_state(pipe_, &state), pipe_->delete_vs_state);
		break;
	case MESA_SHADER_FRAGMENT:
		shader->state = own(pipe_->create_fs_state(pipe_, &state), pipe_->delete_fs_state);
		break;
	case MESA_SHADER_GEOMETRY:
		shader->state = own(pipe_->create_gs_state(pipe_, &state), pipe_->delete_gs_state);
		break;
	case MESA_SHADER_TESS_CTRL:
		if (pipe_->create_tcs_state != nullptr)
			shader->state = own(pipe_->create_tcs_state(pipe_, &state),
				pipe_->delete_tcs_state);
		break;
	case MESA_SHADER_TESS_EVAL:
		if (pipe_->create_tes_state != nullptr)
			shader->state = own(pipe_->create_tes_state(pipe_, &state),
				pipe_->delete_tes_state);
		break;
	case MESA_SHADER_COMPUTE:
		if (pipe_->create_compute_state != nullptr) {
			pipe_compute_state compute{};
			compute.ir_type = PIPE_SHADER_IR_TGSI;
			compute.prog = tokens.data();
			compute.static_shared_mem = shader->shared_bytes;
			shader->state = own(pipe_->create_compute_state(pipe_, &compute),
				pipe_->delete_compute_state);
		}
		break;
	default:
		complain("a shader of stage %u", static_cast<unsigned>(shader->stage));
		return;
	}
	if (shader->state == nullptr)
		complain("a shader that the driver refuses:\n%.400s", shader->text.c_str());
	shader->text = {};
}

void Context::create_layout(Words words, Object &object)
{
	const std::size_t count = (words.size() - 2) / 4;
	object.layout = std::make_shared<cso_velems_state>();
	auto &layout = *object.layout;
	std::memset(&layout, 0, sizeof(layout));
	layout.count = static_cast<unsigned>(std::min<std::size_t>(count, PIPE_MAX_ATTRIBS));
	for (unsigned index = 0; index < layout.count; ++index) {
		auto &element = layout.velems[index];
		element.src_offset = static_cast<std::uint16_t>(
			words[VIRGL_OBJ_VERTEX_ELEMENTS_V0_SRC_OFFSET(index)]);
		element.instance_divisor =
			words[VIRGL_OBJ_VERTEX_ELEMENTS_V0_INSTANCE_DIVISOR(index)];
		element.vertex_buffer_index =
			words[VIRGL_OBJ_VERTEX_ELEMENTS_V0_VERTEX_BUFFER_INDEX(index)] %
			PIPE_MAX_ATTRIBS;
		element.src_format = static_cast<std::uint8_t>(
			format_of(words[VIRGL_OBJ_VERTEX_ELEMENTS_V0_SRC_FORMAT(index)]));
	}
}

void Context::create_view(Words words, Object &object)
{
	const auto word = words[VIRGL_OBJ_SAMPLER_VIEW_FORMAT];
	pipe_sampler_view view{};
	view.format = format_of(word & 0xffffffU);
	view.target = static_cast<pipe_texture_target>(word >> 24U);
	const auto resource = viewed(words[VIRGL_OBJ_SAMPLER_VIEW_RES_HANDLE], view,
		words[VIRGL_OBJ_SAMPLER_VIEW_TEXTURE_LAYER]);
	if (resource == nullptr) {
		complain("a view of resource %u, which does not exist",
			words[VIRGL_OBJ_SAMPLER_VIEW_RES_HANDLE]);
		return;
	}
	const auto swizzle = words[VIRGL_OBJ_SAMPLER_VIEW_SWIZZLE];
	view.swizzle_r = bits(swizzle, 0, 3);
	view.swizzle_g = bits(swizzle, 3, 3);
	view.swizzle_b = bits(swizzle, 6, 3);
	view.swizzle_a = bits(swizzle, 9, 3);
	if (view.format == PIPE_FORMAT_NONE || view.target >= PIPE_MAX_TEXTURE_TYPES ||
	    (view.target == PIPE_BUFFER) != (resource->target == PIPE_BUFFER)) {
		complain("a view of format %u and target %u", word & 0xffffffU, word >> 24U);
		return;
	}
	if (resource->target == PIPE_BUFFER) {
		const std::uint64_t size = util_format_get_blocksize(view.format);
		const auto first = words[VIRGL_OBJ_SAMPLER_VIEW_BUFFER_FIRST_ELEMENT] * size;
		const auto end = std::min<std::uint64_t>(resource->width0,
			(std::uint64_t{words[VIRGL_OBJ_SAMPLER_VIEW_BUFFER_LAST_ELEMENT]} + 1) * size);
		if (first >= end)
			return;
		view.u.buf.offset = static_cast<unsigned>(first);
		view.u.buf.size = static_cast<unsigned>(end - first);
	} else {
		const auto layers = words[VIRGL_OBJ_SAMPLER_VIEW_TEXTURE_LAYER];
		const auto levels = words[VIRGL_OBJ_SAMPLER_VIEW_TEXTURE_LEVEL];
		const unsigned last = resource->target == PIPE_TEXTURE_3D ?
			resource->depth0 - 1U : resource->array_size - 1U;
		view.u.tex.last_layer = std::min(bits(layers, 16, 16), last);
		view.u.tex.first_layer = std::min<unsigned>(bits(layers, 0, 16),
			view.u.tex.last_layer);
		view.u.tex.last_level = std::min<unsigned>(bits(levels, 8, 8), resource->last_level);
		view.u.tex.first_level = std::min<unsigned>(bits(levels, 0, 8),
			view.u.tex.last_level);
	}
	auto *const made = pipe_->create_sampler_view(pipe_, resource.get(), &view);
	if (made == nullptr) {
		complain("a view that the driver refuses: %s", util_format_name(view.format));
		return;
	}
	object.view = {made, [pipe = pipe_](pipe_sampler_view *old) {
		pipe->sampler_view_release(pipe, old);
	}};
}

void Context::create_sampler(Words words, Object &object)
{
	pipe_sampler_state state{};
	const auto flags = words[VIRGL_OBJ_SAMPLER_STATE_S0];
	state.wrap_s = bits(flags, 0, 3);
	state.wrap_t = bits(flags, 3, 3);
	state.wrap_r = bits(flags, 6, 3);
	state.min_img_filter = bits(flags, 9, 1);
	state.min_mip_filter = bits(flags, 11, 2);
	state.mag_img_filter = bits(flags, 13, 1);
	state.compare_mode = bits(flags, 15, 1);
	state.compare_func = bits(flags, 16, 3);
	state.seamless_cube_map = bits(flags, 19, 1);
	state.max_anisotropy = bits(flags, 20, 5);
	state.lod_bias = real(words[VIRGL_OBJ_SAMPLER_STATE_LOD_BIAS]);
	state.min_lod = real(words[VIRGL_OBJ_SAMPLER_STATE_MIN_LOD]);
	state.max_lod = real(words[VIRGL_OBJ_SAMPLER_STATE_MAX_LOD]);
	for (unsigned index = 0; index < 4; ++index)
		state.border_color.ui[index] = words[VIRGL_OBJ_SAMPLER_STATE_BORDER_COLOR(index)];
	object.state = own(pipe_->create_sampler_state(pipe_, &state),
		pipe_->delete_sampler_state);
}

void Context::create_surface(Words words, Object &object)
{
	auto surface = std::make_shared<Surface>();
	surface->texture = texture(words[VIRGL_OBJ_SURFACE_RES_HANDLE]);
	const auto format = format_of(words[VIRGL_OBJ_SURFACE_FORMAT]);
	if (surface->texture == nullptr || surface->texture->target == PIPE_BUFFER ||
	    format == PIPE_FORMAT_NONE) {
		complain("a surface of resource %u and format %u",
			words[VIRGL_OBJ_SURFACE_RES_HANDLE], words[VIRGL_OBJ_SURFACE_FORMAT]);
		return;
	}
	const auto &resource = *surface->texture;
	const auto layers = words[VIRGL_OBJ_SURFACE_TEXTURE_LAYERS];
	auto &view = surface->surface;
	view.format = format;
	view.texture = surface->texture.get();
	view.level = std::min<unsigned>(words[VIRGL_OBJ_SURFACE_TEXTURE_LEVEL],
		resource.last_level);
	const unsigned last = resource.target == PIPE_TEXTURE_3D ?
		u_minify(resource.depth0, view.level) - 1U : resource.array_size - 1U;
	view.last_layer = std::min(bits(layers, 16, 16), last);
	view.first_layer = std::min<unsigned>(bits(layers, 0, 16), view.last_layer);
	object.surface = std::move(surface);
}

Context::Query::Query(pipe_context &context, unsigned kind, unsigned index)
	: pipe{context}, query{context.create_query(&context, kind, index)}, type{kind}
{
}

Context::Query::~Query()
{
	if (query != nullptr)
		pipe.destroy_query(&pipe, query);
}

void Context::Query::answer()
{
	if (!std::exchange(asked, false))
		return;
	const auto place = memory.lock();
	if (place == nullptr)
		return;
	pipe_query_result result{};
	if (query != nullptr)
		(void)pipe.get_query_result(&pipe, query, true, &result);
	virgl_host_query_state state{.query_state = VIRGL_QUERY_STATE_DONE, .result_size = 8,
		.result = result.u64};
	switch (type) {
	case PIPE_QUERY_OCCLUSION_PREDICATE:
	case PIPE_QUERY_OCCLUSION_PREDICATE_CONSERVATIVE:
	case PIPE_QUERY_SO_OVERFLOW_PREDICATE:
	case PIPE_QUERY_SO_OVERFLOW_ANY_PREDICATE:
	case PIPE_QUERY_GPU_FINISHED:
		state.result = result.b;
		break;
	default:
		break;
	}
	(void)place->write(offset, std::as_bytes(std::span{&state, 1}));
}

void Context::create_query(Words words, Object &object)
{
	const auto word = words[VIRGL_OBJ_QUERY_TYPE_INDEX];
	const auto resource = resources_.find(words[VIRGL_OBJ_QUERY_RES_HANDLE]);
	if (bits(word, 0, 16) >= query_types.size() || resource == resources_.end()) {
		complain("a query of type %u", bits(word, 0, 16));
		return;
	}
	object.query = std::make_shared<Query>(*pipe_, query_types[bits(word, 0, 16)],
		word >> 16U);
	object.query->memory = resource->second.memory;
	object.query->offset = words[VIRGL_OBJ_QUERY_OFFSET];
}

void Context::create_target(Words words, Object &object)
{
	const auto buffer = texture(words[VIRGL_OBJ_STREAMOUT_RES_HANDLE]);
	const auto offset = words[VIRGL_OBJ_STREAMOUT_BUFFER_OFFSET];
	const auto size = words[VIRGL_OBJ_STREAMOUT_BUFFER_SIZE];
	if (buffer == nullptr || buffer->target != PIPE_BUFFER || offset > buffer->width0 ||
	    size > buffer->width0 - offset) {
		complain("a capture into resource %u", words[VIRGL_OBJ_STREAMOUT_RES_HANDLE]);
		return;
	}
	auto *const made = pipe_->create_stream_output_target(pipe_, buffer.get(), offset, size);
	if (made != nullptr)
		object.target = {made, [](pipe_stream_output_target *old) {
			pipe_so_target_reference(&old, nullptr);
		}};
}

void Context::create(Words words)
{
	const auto kind = bits(words[0], 8, 8);
	if (kind >= VIRGL_MAX_OBJECTS || words.size() - 1 < fewest_of_object[kind]) {
		complain("an object of kind %u with %zu words", kind, words.size() - 1);
		return;
	}
	if (kind == VIRGL_OBJECT_SHADER) {
		create_shader(words);
		return;
	}
	Object object{.kind = kind};
	switch (kind) {
	case VIRGL_OBJECT_BLEND:
		create_blend(words, object);
		break;
	case VIRGL_OBJECT_RASTERIZER:
		create_rasterizer(words, object);
		break;
	case VIRGL_OBJECT_DSA:
		create_depth_stencil(words, object);
		break;
	case VIRGL_OBJECT_VERTEX_ELEMENTS:
		create_layout(words, object);
		break;
	case VIRGL_OBJECT_SAMPLER_VIEW:
		create_view(words, object);
		break;
	case VIRGL_OBJECT_SAMPLER_STATE:
		create_sampler(words, object);
		break;
	case VIRGL_OBJECT_MSAA_SURFACE:
	case VIRGL_OBJECT_SURFACE:
		object.kind = VIRGL_OBJECT_SURFACE;
		create_surface(words, object);
		if (kind == VIRGL_OBJECT_MSAA_SURFACE && object.surface != nullptr)
			object.surface->surface.nr_samples =
				bits(words[VIRGL_OBJ_SURFACE_SAMPLE_COUNT], 0, 5);
		break;
	case VIRGL_OBJECT_QUERY:
		create_query(words, object);
		break;
	case VIRGL_OBJECT_STREAMOUT_TARGET:
		create_target(words, object);
		break;
	default:
		complain("an object of kind %u", kind);
		return;
	}
	objects_.insert_or_assign(words[VIRGL_OBJ_CREATE_HANDLE], std::move(object));
}

/* --- state --------------------------------------------------------------- */

void Context::bind(unsigned kind, std::uint32_t handle)
{
	const auto *const object = find(kind, handle);
	if (object == nullptr && handle != 0)
		complain("binding object %u of kind %u, which does not exist", handle, kind);
	const auto state = object == nullptr ? nullptr : object->state;
	/* The old one may go only after the driver has the new one. */
	switch (kind) {
	case VIRGL_OBJECT_BLEND:
		pipe_->bind_blend_state(pipe_, state.get());
		blend_ = state;
		break;
	case VIRGL_OBJECT_RASTERIZER:
		pipe_->bind_rasterizer_state(pipe_, state.get());
		rasterizer_ = state;
		break;
	case VIRGL_OBJECT_DSA:
		pipe_->bind_depth_stencil_alpha_state(pipe_, state.get());
		depth_stencil_ = state;
		break;
	case VIRGL_OBJECT_VERTEX_ELEMENTS:
		layout_ = object == nullptr ? nullptr : object->layout;
		vertices_changed_ = true;
		break;
	default:
		complain("binding an object of kind %u", kind);
		break;
	}
}

void Context::bind_shader(std::uint32_t handle, unsigned virgl_stage)
{
	if (virgl_stage >= stage_of.size())
		return;
	const auto *const object = find(VIRGL_OBJECT_SHADER, handle);
	const auto state = object == nullptr ? nullptr : object->shader->state;
	switch (stage_of[virgl_stage]) {
	case MESA_SHADER_VERTEX:
		pipe_->bind_vs_state(pipe_, state.get());
		break;
	case MESA_SHADER_FRAGMENT:
		pipe_->bind_fs_state(pipe_, state.get());
		break;
	case MESA_SHADER_GEOMETRY:
		if (pipe_->bind_gs_state != nullptr)
			pipe_->bind_gs_state(pipe_, state.get());
		break;
	case MESA_SHADER_TESS_CTRL:
		if (pipe_->bind_tcs_state != nullptr)
			pipe_->bind_tcs_state(pipe_, state.get());
		break;
	case MESA_SHADER_TESS_EVAL:
		if (pipe_->bind_tes_state != nullptr)
			pipe_->bind_tes_state(pipe_, state.get());
		break;
	case MESA_SHADER_COMPUTE:
		if (pipe_->bind_compute_state != nullptr)
			pipe_->bind_compute_state(pipe_, state.get());
		break;
	default:
		if (state != nullptr)
			complain("binding a shader of stage %u", virgl_stage);
		return;
	}
	shaders_[virgl_stage] = state;
}

void Context::set_viewports(Words words)
{
	const auto start = words[VIRGL_SET_VIEWPORT_START_SLOT];
	const auto count = (words.size() - 2) / 6;
	if (count == 0 || start >= PIPE_MAX_VIEWPORTS || count > PIPE_MAX_VIEWPORTS - start)
		return;
	std::array<pipe_viewport_state, PIPE_MAX_VIEWPORTS> viewports{};
	for (std::size_t index = 0; index < count; ++index) {
		auto &viewport = viewports[index];
		for (std::size_t axis = 0; axis < 3; ++axis) {
			viewport.scale[axis] = real(words[2 + index * 6 + axis]);
			viewport.translate[axis] = real(words[5 + index * 6 + axis]);
		}
		viewport.swizzle_x = PIPE_VIEWPORT_SWIZZLE_POSITIVE_X;
		viewport.swizzle_y = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y;
		viewport.swizzle_z = PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z;
		viewport.swizzle_w = PIPE_VIEWPORT_SWIZZLE_POSITIVE_W;
	}
	pipe_->set_viewport_states(pipe_, start, static_cast<unsigned>(count), viewports.data());
}

void Context::set_scissors(Words words)
{
	const auto start = words[VIRGL_SET_SCISSOR_START_SLOT];
	const auto count = (words.size() - 2) / 2;
	if (count == 0 || start >= PIPE_MAX_VIEWPORTS || count > PIPE_MAX_VIEWPORTS - start)
		return;
	std::array<pipe_scissor_state, PIPE_MAX_VIEWPORTS> scissors{};
	for (std::size_t index = 0; index < count; ++index) {
		const auto low = words[VIRGL_SET_SCISSOR_MINX_MINY(index)];
		const auto high = words[VIRGL_SET_SCISSOR_MAXX_MAXY(index)];
		scissors[index] = {bits(low, 0, 16), low >> 16U, bits(high, 0, 16), high >> 16U};
	}
	pipe_->set_scissor_states(pipe_, start, static_cast<unsigned>(count), scissors.data());
}

/* The size comes in the next command, so the driver hears of both there. */
void Context::set_framebuffer(Words words)
{
	const auto count = words[VIRGL_SET_FRAMEBUFFER_STATE_NR_CBUFS];
	if (count > colors_.size() || words.size() < 3 + count) {
		complain("a framebuffer with %u colours", count);
		return;
	}
	target_is_missing_ = false;
	const auto surface = [this](std::uint32_t handle) -> std::shared_ptr<Surface> {
		const auto *const object = find(VIRGL_OBJECT_SURFACE, handle);
		if (handle != 0 && (object == nullptr || object->surface == nullptr))
			target_is_missing_ = true;
		return object == nullptr ? nullptr : object->surface;
	};
	/* The driver still has the old ones. */
	auto old_colors = std::move(colors_);
	const auto old_depth = std::move(depth_);
	colors_ = {};
	color_count_ = count;
	for (unsigned index = 0; index < count; ++index)
		colors_[index] = surface(words[VIRGL_SET_FRAMEBUFFER_STATE_CBUF_HANDLE(index)]);
	depth_ = surface(words[VIRGL_SET_FRAMEBUFFER_STATE_NR_ZSURF_HANDLE]);
	if (target_is_missing_)
		complain("nothing is drawn into a picture that is not there");
	/* With the smallest size that is right until the guest's comes. */
	unsigned width = ~0U, height = ~0U;
	const auto fit = [&](const std::shared_ptr<Surface> &attached) {
		if (attached == nullptr)
			return;
		const auto level = attached->surface.level;
		width = std::min(width, u_minify(attached->texture->width0, level));
		height = std::min(height, u_minify(attached->texture->height0, level));
	};
	std::ranges::for_each(colors_, fit);
	fit(depth_);
	if (width == ~0U)
		width = height = 0;
	const std::array<std::uint32_t, 3> size{0, (width & 0xffffU) | height << 16U, 0};
	set_framebuffer_size(size);
}

void Context::set_framebuffer_size(Words words)
{
	const auto size = words[VIRGL_SET_FRAMEBUFFER_STATE_NO_ATTACH_WIDTH_HEIGHT];
	const auto rest = words[VIRGL_SET_FRAMEBUFFER_STATE_NO_ATTACH_LAYERS_SAMPLES];
	pipe_framebuffer_state state{};
	state.width = bits(size, 0, 16);
	state.height = size >> 16U;
	state.layers = static_cast<std::uint16_t>(bits(rest, 0, 16));
	state.samples = static_cast<std::uint8_t>(bits(rest, 16, 8));
	state.nr_cbufs = static_cast<std::uint8_t>(color_count_);
	for (unsigned index = 0; index < color_count_; ++index)
		if (colors_[index] != nullptr)
			state.cbufs[index] = colors_[index]->surface;
	if (depth_ != nullptr)
		state.zsbuf = depth_->surface;
	pipe_->set_framebuffer_state(pipe_, &state);
}

void Context::set_vertex_buffers(Words words)
{
	const auto count = std::min((words.size() - 1) / 3, vertex_buffers_.size());
	for (std::size_t index = 0; index < vertex_buffers_.size(); ++index) {
		auto &buffer = vertex_buffers_[index];
		buffer = {};
		if (index >= count)
			continue;
		buffer.stride = words[VIRGL_SET_VERTEX_BUFFER_STRIDE(index)];
		buffer.offset = words[VIRGL_SET_VERTEX_BUFFER_OFFSET(index)];
		buffer.texture = this->buffer(words[VIRGL_SET_VERTEX_BUFFER_HANDLE(index)], "vertices",
			buffer.offset);
	}
	vertices_changed_ = true;
}

void Context::set_index_buffer(Words words)
{
	index_buffer_ = buffer(words[VIRGL_SET_INDEX_BUFFER_HANDLE], "indices");
	if (index_buffer_ == nullptr || words.size() <= VIRGL_SET_INDEX_BUFFER_OFFSET) {
		index_buffer_ = nullptr;
		return;
	}
	index_size_ = words[VIRGL_SET_INDEX_BUFFER_INDEX_SIZE];
	index_offset_ = words[VIRGL_SET_INDEX_BUFFER_OFFSET];
	if ((index_size_ != 1 && index_size_ != 2 && index_size_ != 4) ||
	    index_offset_ % index_size_ != 0) {
		complain("indices of %u bytes at %u", index_size_, index_offset_);
		index_buffer_ = nullptr;
	}
}

void Context::set_constants(Words words)
{
	const auto stage = words[VIRGL_SET_CONSTANT_BUFFER_SHADER_TYPE];
	const auto index = words[VIRGL_SET_CONSTANT_BUFFER_INDEX];
	if (stage >= stages || index >= slots)
		return;
	const auto data = words.subspan(VIRGL_SET_CONSTANT_BUFFER_DATA_START);
	if (data.empty()) {
		pipe_->set_constant_buffer(pipe_, stage_of[stage], index, nullptr);
		uniform_buffers_[stage][index] = nullptr;
		return;
	}
	/* Not all drivers take constants that are in no buffer. Shaders read them in
	 * fours. */
	pipe_constant_buffer buffer{};
	buffer.buffer_size = static_cast<unsigned>((data.size_bytes() + 15) & ~std::size_t{15});
	pipe_resource *resource{};
	void *place{};
	u_upload_alloc_ref(pipe_->const_uploader, 0, buffer.buffer_size,
		std::max(64U, pipe_->screen->caps.constant_buffer_offset_alignment),
		&buffer.buffer_offset, &resource, &place);
	if (place == nullptr) {
		complain("no memory for %zu constants", data.size());
		return;
	}
	std::memset(place, 0, buffer.buffer_size);
	std::memcpy(place, data.data(), data.size_bytes());
	u_upload_unmap(pipe_->const_uploader);
	buffer.buffer = resource;
	pipe_->set_constant_buffer(pipe_, stage_of[stage], index, &buffer);
	uniform_buffers_[stage][index] = Texture{resource, [](pipe_resource *used) {
		pipe_resource_reference(&used, nullptr);
	}};
}

void Context::set_uniform_buffer(Words words)
{
	const auto stage = words[VIRGL_SET_UNIFORM_BUFFER_SHADER_TYPE];
	const auto index = words[VIRGL_SET_UNIFORM_BUFFER_INDEX];
	if (stage >= stages || index >= slots)
		return;
	pipe_constant_buffer buffer{};
	buffer.buffer_offset = words[VIRGL_SET_UNIFORM_BUFFER_OFFSET];
	auto resource = this->buffer(words[VIRGL_SET_UNIFORM_BUFFER_RES_HANDLE], "constants",
		buffer.buffer_offset);
	buffer.buffer = resource.get();
	if (resource == nullptr || buffer.buffer_offset == resource->width0)
		resource = nullptr;
	else
		buffer.buffer_size = std::min(words[VIRGL_SET_UNIFORM_BUFFER_LENGTH],
			resource->width0 - buffer.buffer_offset);
	pipe_->set_constant_buffer(pipe_, stage_of[stage], index,
		resource == nullptr ? nullptr : &buffer);
	uniform_buffers_[stage][index] = std::move(resource);
}

void Context::set_shader_buffers(Words words)
{
	const auto stage = words[VIRGL_SET_SHADER_BUFFER_SHADER_TYPE];
	const auto start = words[VIRGL_SET_SHADER_BUFFER_START_SLOT];
	const auto count = (words.size() - VIRGL_SET_SHADER_BUFFER_OFFSET(0)) /
		VIRGL_SET_SHADER_BUFFER_ELEMENT_SIZE;
	if (stage >= stages || start >= slots || count > slots - start || count == 0 ||
	    pipe_->set_shader_buffers == nullptr)
		return;
	std::array<pipe_shader_buffer, slots> buffers{};
	std::array<Texture, slots> kept;
	for (std::size_t index = 0; index < count; ++index) {
		const auto offset = words[VIRGL_SET_SHADER_BUFFER_OFFSET(index)];
		auto resource = buffer(words[VIRGL_SET_SHADER_BUFFER_RES_HANDLE(index)], "shaders", offset);
		if (resource == nullptr || offset == resource->width0)
			continue;
		buffers[index].buffer = resource.get();
		buffers[index].buffer_offset = offset;
		buffers[index].buffer_size = std::min(words[VIRGL_SET_SHADER_BUFFER_LENGTH(index)],
			resource->width0 - offset);
		kept[index] = std::move(resource);
	}
	/* The guest does not say which of them are only read. */
	pipe_->set_shader_buffers(pipe_, stage_of[stage], start, static_cast<unsigned>(count),
		buffers.data(), ~0U);
	std::move(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(count),
		shader_buffers_[stage].begin() + start);
}

void Context::set_shader_images(Words words)
{
	const auto stage = words[VIRGL_SET_SHADER_IMAGE_SHADER_TYPE];
	const auto start = words[VIRGL_SET_SHADER_IMAGE_START_SLOT];
	const auto count = (words.size() - VIRGL_SET_SHADER_IMAGE_FORMAT(0)) /
		VIRGL_SET_SHADER_IMAGE_ELEMENT_SIZE;
	if (stage >= stages || start >= slots || count > slots - start || count == 0 ||
	    pipe_->set_shader_images == nullptr)
		return;
	std::array<pipe_image_view, slots> images{};
	std::array<Texture, slots> kept;
	for (std::size_t index = 0; index < count; ++index) {
		auto resource = texture(words[VIRGL_SET_SHADER_IMAGE_RES_HANDLE(index)]);
		const auto format = format_of(words[VIRGL_SET_SHADER_IMAGE_FORMAT(index)]);
		const auto access = words[VIRGL_SET_SHADER_IMAGE_ACCESS(index)] &
			PIPE_IMAGE_ACCESS_READ_WRITE;
		const auto layers = words[VIRGL_SET_SHADER_IMAGE_LAYER_OFFSET(index)];
		const auto level = words[VIRGL_SET_SHADER_IMAGE_LEVEL_SIZE(index)];
		if (resource == nullptr || format == PIPE_FORMAT_NONE)
			continue;
		auto &image = images[index];
		if (resource->target == PIPE_BUFFER) {
			if (layers >= resource->width0)
				continue;
			image.u.buf.offset = layers;
			image.u.buf.size = std::min(level, resource->width0 - layers);
		} else {
			const auto depth = resource->target == PIPE_TEXTURE_3D ?
				u_minify(resource->depth0, bits(level, 0, 8)) : resource->array_size;
			if (bits(level, 0, 8) > resource->last_level || bits(layers, 0, 16) >= depth)
				continue;
			image.u.tex.level = bits(level, 0, 8);
			image.u.tex.first_layer = bits(layers, 0, 16);
			image.u.tex.last_layer = std::clamp(bits(layers, 16, 16), bits(layers, 0, 16),
				depth - 1U);
			/* One of several, which the shader sees as a flat picture. */
			const bool one = image.u.tex.first_layer == image.u.tex.last_layer;
			image.u.tex.single_layer_view = one && (depth > 1 || bits(level, 8, 1) != 0);
			image.u.tex.is_2d_view_of_3d = image.u.tex.single_layer_view &&
				resource->target == PIPE_TEXTURE_3D;
		}
		image.resource = resource.get();
		image.format = format;
		image.access = image.shader_access = static_cast<std::uint16_t>(access);
		kept[index] = std::move(resource);
	}
	pipe_->set_shader_images(pipe_, stage_of[stage], start, static_cast<unsigned>(count), 0,
		images.data());
	std::move(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(count),
		shader_images_[stage].begin() + start);
}

void Context::compute(Words words)
{
	if (shaders_[VIRGL_SHADER_COMPUTE] == nullptr || pipe_->launch_grid == nullptr) {
		complain("a computation without its shader");
		return;
	}
	pipe_grid_info info{};
	info.work_dim = 3;
	for (unsigned index = 0; index < 3; ++index) {
		info.block[index] = words[VIRGL_LAUNCH_BLOCK_X + index];
		info.grid[index] = words[VIRGL_LAUNCH_GRID_X + index];
	}
	Texture indirect;
	if (words[VIRGL_LAUNCH_INDIRECT_HANDLE] != 0) {
		indirect = texture(words[VIRGL_LAUNCH_INDIRECT_HANDLE]);
		info.indirect_offset = words[VIRGL_LAUNCH_INDIRECT_OFFSET];
		if (indirect == nullptr || indirect->target != PIPE_BUFFER ||
		    info.indirect_offset % 4 != 0 || indirect->width0 < 12 ||
		    info.indirect_offset > indirect->width0 - 12) {
			complain("a computation whose size is nowhere");
			return;
		}
		info.indirect = indirect.get();
	} else if (info.grid[0] == 0 || info.grid[1] == 0 || info.grid[2] == 0) {
		return;
	}
	pipe_->launch_grid(pipe_, &info);
}

void Context::set_views(Words words)
{
	const auto stage = words[VIRGL_SET_SAMPLER_VIEWS_SHADER_TYPE];
	const auto start = words[VIRGL_SET_SAMPLER_VIEWS_START_SLOT];
	const auto count = words.size() - VIRGL_SET_SAMPLER_VIEWS_V0_HANDLE;
	if (stage >= stages || start >= slots || count > slots - start || count == 0)
		return;
	std::array<pipe_sampler_view *, slots> views{};
	std::array<View, slots> kept;
	for (std::size_t index = 0; index < count; ++index) {
		const auto *const object = find(VIRGL_OBJECT_SAMPLER_VIEW,
			words[VIRGL_SET_SAMPLER_VIEWS_V0_HANDLE + index]);
		if (object != nullptr)
			kept[index] = object->view;
		views[index] = kept[index].get();
	}
	pipe_->set_sampler_views(pipe_, stage_of[stage], start, static_cast<unsigned>(count), 0,
		views.data());
	std::move(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(count),
		views_[stage].begin() + start);
}

void Context::set_samplers(Words words)
{
	const auto stage = words[VIRGL_BIND_SAMPLER_STATES_SHADER_TYPE];
	const auto start = words[VIRGL_BIND_SAMPLER_STATES_START_SLOT];
	const auto count = words.size() - VIRGL_BIND_SAMPLER_STATES_S0_HANDLE;
	if (stage >= stages || start >= slots || count > slots - start || count == 0)
		return;
	std::array<void *, slots> states{};
	std::array<State, slots> kept;
	for (std::size_t index = 0; index < count; ++index) {
		const auto *const object = find(VIRGL_OBJECT_SAMPLER_STATE,
			words[VIRGL_BIND_SAMPLER_STATES_S0_HANDLE + index]);
		if (object != nullptr)
			kept[index] = object->state;
		states[index] = kept[index].get();
	}
	pipe_->bind_sampler_states(pipe_, stage_of[stage], start, static_cast<unsigned>(count),
		states.data());
	std::move(kept.begin(), kept.begin() + static_cast<std::ptrdiff_t>(count),
		samplers_[stage].begin() + start);
}

void Context::set_targets(Words words)
{
	const auto append = words[VIRGL_SET_STREAMOUT_TARGETS_APPEND_BITMASK];
	const auto count = words.size() - VIRGL_SET_STREAMOUT_TARGETS_H0;
	if (count > targets_.size() || pipe_->set_stream_output_targets == nullptr)
		return;
	std::array<Target, PIPE_MAX_SO_BUFFERS> kept;
	std::array<pipe_stream_output_target *, PIPE_MAX_SO_BUFFERS> targets{};
	std::array<unsigned, PIPE_MAX_SO_BUFFERS> offsets{};
	for (std::size_t index = 0; index < count; ++index) {
		const auto *const object = find(VIRGL_OBJECT_STREAMOUT_TARGET,
			words[VIRGL_SET_STREAMOUT_TARGETS_H0 + index]);
		if (object != nullptr)
			kept[index] = object->target;
		targets[index] = kept[index].get();
		offsets[index] = (append >> index & 1U) != 0 ? ~0U : 0;
	}
	/* Only drivers that this never uses look at the kind of primitive. */
	pipe_->set_stream_output_targets(pipe_, static_cast<unsigned>(count), targets.data(),
		offsets.data(), MESA_PRIM_UNKNOWN);
	targets_ = std::move(kept);
}

void Context::set_render_condition(Words words)
{
	const auto *const object = find(VIRGL_OBJECT_QUERY, words[VIRGL_RENDER_CONDITION_HANDLE]);
	const auto query = object == nullptr ? nullptr : object->query;
	pipe_->render_condition(pipe_, query == nullptr ? nullptr : query->query,
		words[VIRGL_RENDER_CONDITION_CONDITION] != 0,
		static_cast<pipe_render_cond_flag>(words[VIRGL_RENDER_CONDITION_MODE]));
	condition_ = query;
}

/* --- drawing ------------------------------------------------------------- */

void Context::clear(Words words)
{
	auto buffers = words[VIRGL_OBJ_CLEAR_BUFFERS] & PIPE_CLEAR_COLOR;
	for (unsigned index = 0; index < colors_.size(); ++index)
		if (index >= color_count_ || colors_[index] == nullptr)
			buffers &= ~(static_cast<unsigned>(PIPE_CLEAR_COLOR0) << index);
	if (depth_ != nullptr)
		buffers |= words[VIRGL_OBJ_CLEAR_BUFFERS] & PIPE_CLEAR_DEPTHSTENCIL;
	if (buffers == 0 || target_is_missing_)
		return;
	pipe_color_union color{};
	for (unsigned index = 0; index < 4; ++index)
		color.ui[index] = words[VIRGL_OBJ_CLEAR_COLOR_0 + index];
	pipe_->clear(pipe_, buffers, ~0U, 0xff, nullptr, &color,
		wide(words[VIRGL_OBJ_CLEAR_DEPTH_0], words[VIRGL_OBJ_CLEAR_DEPTH_1]),
		words[VIRGL_OBJ_CLEAR_STENCIL] & 0xffU);
}

void Context::clear_surface(Words words)
{
	const auto *const object = find(VIRGL_OBJECT_SURFACE, words[VIRGL_CLEAR_SURFACE_HANDLE]);
	if (object == nullptr || object->surface == nullptr)
		return;
	auto &surface = object->surface->surface;
	const auto flags = words[VIRGL_CLEAR_SURFACE_S0];
	const bool conditional = bits(flags, 0, 1) != 0;
	const auto buffers = bits(flags, 1, 3);
	const auto x = words[VIRGL_CLEAR_SURFACE_DST_X], y = words[VIRGL_CLEAR_SURFACE_DST_Y];
	const auto width = u_minify(surface.texture->width0, surface.level);
	const auto height = u_minify(surface.texture->height0, surface.level);
	if (x >= width || y >= height)
		return;
	const auto columns = std::min(words[VIRGL_CLEAR_SURFACE_WIDTH], width - x);
	const auto rows = std::min(words[VIRGL_CLEAR_SURFACE_HEIGHT], height - y);
	const auto color = words.subspan(VIRGL_CLEAR_SURFACE_COLOR_0, 4);
	if ((buffers & PIPE_CLEAR_DEPTHSTENCIL) != 0) {
		pipe_->clear_depth_stencil(pipe_, &surface, buffers & PIPE_CLEAR_DEPTHSTENCIL,
			wide(color[0], color[1]), color[2] & 0xffU, x, y, columns, rows, conditional);
		return;
	}
	pipe_color_union value{};
	std::ranges::copy(color, value.ui);
	pipe_->clear_render_target(pipe_, &surface, &value, x, y, columns, rows, conditional);
}

void Context::draw(Words words)
{
	const auto mode = words[VIRGL_DRAW_VBO_MODE];
	const bool indexed = words[VIRGL_DRAW_VBO_INDEXED] != 0;
	const bool patches = mode == MESA_PRIM_PATCHES;
	const bool indirect = words.size() > VIRGL_DRAW_VBO_SIZE_INDIRECT;
	if (mode > MESA_PRIM_PATCHES || words.size() > VIRGL_DRAW_VBO_SIZE_INDIRECT + 1 ||
	    (patches && (words.size() <= VIRGL_DRAW_VBO_VERTICES_PER_PATCH ||
			shaders_[VIRGL_SHADER_TESS_EVAL] == nullptr))) {
		complain("a drawing of kind %u with %zu words", mode, words.size() - 1);
		return;
	}
	/* The GPU itself can stop over one of these, and then nothing is drawn any more. */
	if (target_is_missing_)
		return;
	/* Without these, drivers crash instead of drawing nothing. */
	const char *const missing = shaders_[VIRGL_SHADER_VERTEX] == nullptr ? "vertex shader" :
		shaders_[VIRGL_SHADER_FRAGMENT] == nullptr ? "fragment shader" :
		rasterizer_ == nullptr ? "rasterizer" : blend_ == nullptr ? "blending" :
		depth_stencil_ == nullptr ? "depth and stencil" : layout_ == nullptr ? "layout" :
		indexed && index_buffer_ == nullptr ? "indices" : nullptr;
	if (missing != nullptr) {
		complain("a drawing without its %s", missing);
		return;
	}
	if (vertices_changed_) {
		vertices_changed_ = false;
		cso_velems_state layout = *layout_;
		std::array<pipe_vertex_buffer, PIPE_MAX_ATTRIBS> buffers{};
		unsigned count = 0;
		for (unsigned index = 0; index < layout.count; ++index) {
			auto &element = layout.velems[index];
			element.src_stride = vertex_buffers_[element.vertex_buffer_index].stride;
			count = std::max(count, element.vertex_buffer_index + 1U);
		}
		for (unsigned index = 0; index < count; ++index) {
			buffers[index].buffer_offset = vertex_buffers_[index].offset;
			buffers[index].buffer.resource = vertex_buffers_[index].texture.get();
		}
		cso_set_vertex_buffers_and_elements(cso_, &layout, count, false, buffers.data());
		drawn_buffers_ = vertex_buffers_;
	}

	pipe_draw_info info{};
	info.mode = static_cast<mesa_prim>(mode);
	info.index_size = static_cast<std::uint16_t>(indexed ? index_size_ : 0);
	info.index.resource = indexed ? index_buffer_.get() : nullptr;
	info.instance_count = words[VIRGL_DRAW_VBO_INSTANCE_COUNT];
	info.start_instance = words[VIRGL_DRAW_VBO_START_INSTANCE];
	info.primitive_restart = words[VIRGL_DRAW_VBO_PRIMITIVE_RESTART] != 0;
	info.restart_index = words[VIRGL_DRAW_VBO_RESTART_INDEX];
	info.min_index = words[VIRGL_DRAW_VBO_MIN_INDEX];
	info.max_index = words[VIRGL_DRAW_VBO_MAX_INDEX];
	info.index_bounds_valid = indexed && info.max_index != ~0U;
	pipe_draw_start_count_bias range{};
	/* The indices' own offset has the start in it. */
	range.start = indexed ? index_offset_ / index_size_ : words[VIRGL_DRAW_VBO_START];
	range.count = words[VIRGL_DRAW_VBO_COUNT];
	range.index_bias = static_cast<int>(words[VIRGL_DRAW_VBO_INDEX_BIAS]);
	const auto number = words.size() > VIRGL_DRAW_VBO_DRAWID ? words[VIRGL_DRAW_VBO_DRAWID] : 0;

	pipe_draw_indirect_info captured{};
	if (words[VIRGL_DRAW_VBO_COUNT_FROM_SO] != 0) {
		captured.count_from_stream_output = targets_[0].get();
		if (captured.count_from_stream_output == nullptr)
			return;
	}
	/* The numbers of these drawings are in buffers. */
	Texture numbers, count;
	if (indirect) {
		const auto handle = words[VIRGL_DRAW_VBO_INDIRECT_DRAW_COUNT_HANDLE];
		const auto bytes = indexed ? 20U : 16U;
		numbers = texture(words[VIRGL_DRAW_VBO_INDIRECT_HANDLE]);
		count = handle == 0 ? nullptr : texture(handle);
		captured.offset = words[VIRGL_DRAW_VBO_INDIRECT_OFFSET];
		captured.stride = words[VIRGL_DRAW_VBO_INDIRECT_STRIDE];
		captured.draw_count = words[VIRGL_DRAW_VBO_INDIRECT_DRAW_COUNT];
		captured.indirect_draw_count_offset = words[VIRGL_DRAW_VBO_INDIRECT_DRAW_COUNT_OFFSET];
		if (captured.draw_count == 0)
			return;
		if (captured.stride == 0)
			captured.stride = bytes;
		if (numbers == nullptr || numbers->target != PIPE_BUFFER ||
		    captured.offset % 4 != 0 || captured.stride % 4 != 0 ||
		    captured.offset + std::uint64_t{captured.stride} * (captured.draw_count - 1) + bytes >
				numbers->width0 || (handle != 0 && (count == nullptr ||
				captured.indirect_draw_count_offset + std::uint64_t{4} > count->width0))) {
			complain("a drawing whose numbers are nowhere");
			return;
		}
		captured.buffer = numbers.get();
		captured.indirect_draw_count = count.get();
	}
	if (patches)
		pipe_->set_patch_vertices(pipe_,
			static_cast<std::uint8_t>(words[VIRGL_DRAW_VBO_VERTICES_PER_PATCH]));
	const bool special = indirect || captured.count_from_stream_output != nullptr;
	cso_draw_vbo(cso_, &info, number, special ? &captured : nullptr, &range, 1);
}

void Context::blit(Words words)
{
	const auto to = texture(words[VIRGL_CMD_BLIT_DST_RES_HANDLE]);
	const auto from = texture(words[VIRGL_CMD_BLIT_SRC_RES_HANDLE]);
	pipe_blit_info info{};
	const auto flags = words[VIRGL_CMD_BLIT_S0];
	info.mask = bits(flags, 0, 8);
	info.filter = bits(flags, 8, 2);
	info.scissor_enable = bits(flags, 10, 1) != 0;
	info.render_condition_enable = bits(flags, 11, 1) != 0;
	info.alpha_blend = bits(flags, 12, 1) != 0;
	const auto low = words[VIRGL_CMD_BLIT_SCISSOR_MINX_MINY];
	const auto high = words[VIRGL_CMD_BLIT_SCISSOR_MAXX_MAXY];
	info.scissor = {bits(low, 0, 16), low >> 16U, bits(high, 0, 16), high >> 16U};
	info.dst.resource = to.get();
	info.dst.level = words[VIRGL_CMD_BLIT_DST_LEVEL];
	info.dst.format = format_of(words[VIRGL_CMD_BLIT_DST_FORMAT]);
	info.dst.box = box_of(words.subspan(VIRGL_CMD_BLIT_DST_X, 6));
	info.src.resource = from.get();
	info.src.level = words[VIRGL_CMD_BLIT_SRC_LEVEL];
	info.src.format = format_of(words[VIRGL_CMD_BLIT_SRC_FORMAT]);
	info.src.box = box_of(words.subspan(VIRGL_CMD_BLIT_SRC_X, 6));
	if (to == nullptr || from == nullptr || info.dst.format == PIPE_FORMAT_NONE ||
	    info.src.format == PIPE_FORMAT_NONE || info.dst.level > to->last_level ||
	    info.src.level > from->last_level) {
		complain("a copy from resource %u to %u", words[VIRGL_CMD_BLIT_SRC_RES_HANDLE],
			words[VIRGL_CMD_BLIT_DST_RES_HANDLE]);
		return;
	}
	pipe_->blit(pipe_, &info);
}

void Context::copy(Words words)
{
	const auto to = texture(words[VIRGL_CMD_RCR_DST_RES_HANDLE]);
	const auto from = texture(words[VIRGL_CMD_RCR_SRC_RES_HANDLE]);
	const auto box = box_of(words.subspan(VIRGL_CMD_RCR_SRC_X, 6));
	const auto level = words[VIRGL_CMD_RCR_SRC_LEVEL];
	const auto to_level = words[VIRGL_CMD_RCR_DST_LEVEL];
	if (to == nullptr || from == nullptr || !inside(*from, level, box) || box.width < 0 ||
	    box.height < 0 || box.depth < 0 || to_level > to->last_level) {
		complain("a copy from resource %u to %u", words[VIRGL_CMD_RCR_SRC_RES_HANDLE],
			words[VIRGL_CMD_RCR_DST_RES_HANDLE]);
		return;
	}
	pipe_->resource_copy_region(pipe_, to.get(), to_level, words[VIRGL_CMD_RCR_DST_X],
		words[VIRGL_CMD_RCR_DST_Y], words[VIRGL_CMD_RCR_DST_Z], from.get(), level, &box);
}

void Context::run_query(unsigned command, Words words)
{
	const auto *const object = find(VIRGL_OBJECT_QUERY, words[VIRGL_QUERY_BEGIN_HANDLE]);
	if (object == nullptr || object->query == nullptr)
		return;
	auto &query = *object->query;
	if (command == VIRGL_CCMD_GET_QUERY_RESULT) {
		query.asked = true;
		asked_.emplace_back(object->query);
		return;
	}
	if (query.query == nullptr)
		return;
	/* What was asked about the last time would be lost. */
	query.answer();
	if (command == VIRGL_CCMD_BEGIN_QUERY)
		(void)pipe_->begin_query(pipe_, query.query);
	else
		(void)pipe_->end_query(pipe_, query.query);
}

/* --- transfers ----------------------------------------------------------- */

bool Context::transfer(const Resource &resource, const Transfer &transfer,
	const GuestMemory &memory)
{
	if (resource.planes != nullptr) {
		const bool done = resource.planes->transfer(transfer, memory);
		resource.planes->upload(*pipe_);
		return done;
	}
	/* The guest's memory is all there is. */
	if (resource.texture == nullptr)
		return true;
	auto &texture = *resource.texture;
	const auto &from = transfer.box;
	const std::array words{from.x, from.y, from.z, from.width, from.height, from.depth};
	const auto box = box_of(words);
	if (!inside(texture, transfer.level, box) || box.width < 0 || box.height < 0 ||
	    box.depth < 0) {
		complain("a transfer of %ux%ux%u at %u,%u,%u, level %u of a %s of %ux%u",
			from.width, from.height, from.depth, from.x, from.y, from.z, transfer.level,
			util_format_name(texture.format), texture.width0, texture.height0);
		return false;
	}
	const bool buffer = texture.target == PIPE_BUFFER;
	const std::uint64_t stride = transfer.stride != 0 ? transfer.stride :
		util_format_get_stride(texture.format, u_minify(texture.width0, transfer.level));
	const std::uint64_t layer_stride = transfer.layer_stride != 0 ? transfer.layer_stride :
		stride * util_format_get_nblocksy(texture.format,
			u_minify(texture.height0, transfer.level));
	const auto usage = transfer.to_host ?
		static_cast<unsigned>(PIPE_MAP_WRITE) | PIPE_MAP_DISCARD_RANGE :
		static_cast<unsigned>(PIPE_MAP_READ);
	pipe_transfer *mapping{};
	auto *const pixels = static_cast<std::byte *>((buffer ? pipe_->buffer_map :
		pipe_->texture_map)(pipe_, &texture, transfer.level, usage, &box, &mapping));
	if (pixels == nullptr) {
		complain("a transfer that the driver refuses: %s", util_format_name(texture.format));
		return false;
	}
	const std::size_t bytes = buffer ? from.width :
		util_format_get_stride(texture.format, from.width);
	const auto rows = buffer ? 1 : util_format_get_nblocksy(texture.format, from.height);
	bool fits = true;
	for (std::uint64_t layer = 0; layer < from.depth && fits; ++layer)
		for (std::uint64_t row = 0; row < rows && fits; ++row) {
			const std::span line{pixels + layer * mapping->layer_stride +
				row * mapping->stride, bytes};
			const auto place = transfer.offset + layer * layer_stride + row * stride;
			fits = transfer.to_host ? memory.read(place, line) : memory.write(place, line);
		}
	(buffer ? pipe_->buffer_unmap : pipe_->texture_unmap)(pipe_, mapping);
	if (!fits)
		complain("a transfer beyond the resource's memory");
	return fits;
}

void Context::run_transfer(Words words, bool staging)
{
	Transfer wanted{.resource = words[VIRGL_RESOURCE_IW_RES_HANDLE],
		.level = words[VIRGL_RESOURCE_IW_LEVEL],
		.box = {words[VIRGL_RESOURCE_IW_X], words[VIRGL_RESOURCE_IW_Y],
			words[VIRGL_RESOURCE_IW_Z], words[VIRGL_RESOURCE_IW_W],
			words[VIRGL_RESOURCE_IW_H], words[VIRGL_RESOURCE_IW_D]},
		.stride = words[VIRGL_RESOURCE_IW_STRIDE],
		.layer_stride = words[VIRGL_RESOURCE_IW_LAYER_STRIDE]};
	auto memory = wanted.resource;
	if (staging) {
		memory = words[VIRGL_COPY_TRANSFER3D_SRC_RES_HANDLE];
		wanted.offset = words[VIRGL_COPY_TRANSFER3D_SRC_RES_OFFSET];
		wanted.to_host = (words[VIRGL_COPY_TRANSFER3D_FLAGS] &
			VIRGL_COPY_TRANSFER3D_FLAGS_READ_FROM_HOST) == 0;
	} else {
		wanted.offset = words[VIRGL_TRANSFER3D_DATA_OFFSET];
		wanted.to_host = words[VIRGL_TRANSFER3D_DIRECTION] == VIRGL_TRANSFER_TO_HOST;
	}
	const auto resource = resources_.find(wanted.resource);
	const auto place = resources_.find(memory);
	if (resource == resources_.end() || place == resources_.end() ||
	    place->second.memory == nullptr) {
		complain("a transfer of resource %u with the memory of %u", wanted.resource, memory);
		return;
	}
	(void)transfer(resource->second, wanted, *place->second.memory);
}

/* --- the commands -------------------------------------------------------- */

void Context::run(Words words)
{
	const auto command = bits(words[0], 0, 8);
	if (command >= VIRGL_MAX_COMMANDS || words.size() - 1 < fewest[command]) {
		complain("command %u with %zu words", command, words.size() - 1);
		return;
	}
	switch (command) {
	case VIRGL_CCMD_NOP:
	case VIRGL_CCMD_END_TRANSFERS:
	/* All resources have a type here. */
	case VIRGL_CCMD_PIPE_RESOURCE_SET_TYPE:
	case VIRGL_CCMD_LINK_SHADER:
	case VIRGL_CCMD_SET_TWEAKS:
	case VIRGL_CCMD_SET_DEBUG_FLAGS:
	case VIRGL_CCMD_EMIT_STRING_MARKER:
		break;
	case VIRGL_CCMD_CREATE_OBJECT:
		create(words);
		break;
	case VIRGL_CCMD_BIND_OBJECT:
		bind(bits(words[0], 8, 8), words[VIRGL_OBJ_BIND_HANDLE]);
		break;
	case VIRGL_CCMD_DESTROY_OBJECT:
		(void)objects_.erase(words[VIRGL_OBJ_DESTROY_HANDLE]);
		break;
	case VIRGL_CCMD_BIND_SHADER:
		bind_shader(words[VIRGL_BIND_SHADER_HANDLE], words[VIRGL_BIND_SHADER_TYPE]);
		break;
	case VIRGL_CCMD_SET_VIEWPORT_STATE:
		set_viewports(words);
		break;
	case VIRGL_CCMD_SET_SCISSOR_STATE:
		set_scissors(words);
		break;
	case VIRGL_CCMD_SET_FRAMEBUFFER_STATE:
		set_framebuffer(words);
		break;
	case VIRGL_CCMD_SET_FRAMEBUFFER_STATE_NO_ATTACH:
		set_framebuffer_size(words);
		break;
	case VIRGL_CCMD_SET_VERTEX_BUFFERS:
		set_vertex_buffers(words);
		break;
	case VIRGL_CCMD_SET_INDEX_BUFFER:
		set_index_buffer(words);
		break;
	case VIRGL_CCMD_SET_CONSTANT_BUFFER:
		set_constants(words);
		break;
	case VIRGL_CCMD_SET_UNIFORM_BUFFER:
		set_uniform_buffer(words);
		break;
	case VIRGL_CCMD_SET_SAMPLER_VIEWS:
		set_views(words);
		break;
	case VIRGL_CCMD_BIND_SAMPLER_STATES:
		set_samplers(words);
		break;
	case VIRGL_CCMD_SET_STREAMOUT_TARGETS:
		set_targets(words);
		break;
	case VIRGL_CCMD_SET_STENCIL_REF: {
		const auto value = words[VIRGL_SET_STENCIL_REF];
		pipe_stencil_ref reference{};
		reference.ref_value[0] = static_cast<std::uint8_t>(bits(value, 0, 8));
		reference.ref_value[1] = static_cast<std::uint8_t>(bits(value, 8, 8));
		pipe_->set_stencil_ref(pipe_, reference);
		break;
	}
	case VIRGL_CCMD_SET_BLEND_COLOR: {
		pipe_blend_color color{};
		for (unsigned index = 0; index < 4; ++index)
			color.color[index] = real(words[VIRGL_SET_BLEND_COLOR(index)]);
		pipe_->set_blend_color(pipe_, &color);
		break;
	}
	case VIRGL_CCMD_SET_POLYGON_STIPPLE: {
		pipe_poly_stipple stipple{};
		std::ranges::copy(words.subspan(1, 32), stipple.stipple);
		pipe_->set_polygon_stipple(pipe_, &stipple);
		break;
	}
	case VIRGL_CCMD_SET_CLIP_STATE: {
		pipe_clip_state planes{};
		std::memcpy(planes.ucp, &words[VIRGL_SET_CLIP_STATE_C0], sizeof(planes.ucp));
		pipe_->set_clip_state(pipe_, &planes);
		break;
	}
	case VIRGL_CCMD_SET_SAMPLE_MASK:
		pipe_->set_sample_mask(pipe_, words[VIRGL_SET_SAMPLE_MASK_MASK]);
		break;
	case VIRGL_CCMD_SET_MIN_SAMPLES:
		if (pipe_->set_min_samples != nullptr)
			pipe_->set_min_samples(pipe_, words[VIRGL_SET_MIN_SAMPLES_MASK]);
		break;
	case VIRGL_CCMD_SET_TESS_STATE:
		if (pipe_->set_tess_state != nullptr) {
			std::array<float, 6> levels{};
			for (unsigned index = 0; index < levels.size(); ++index)
				levels[index] = real(words[1 + index]);
			pipe_->set_tess_state(pipe_, levels.data(), levels.data() + 4);
		}
		break;
	case VIRGL_CCMD_SET_SHADER_BUFFERS:
		set_shader_buffers(words);
		break;
	case VIRGL_CCMD_SET_SHADER_IMAGES:
		set_shader_images(words);
		break;
	case VIRGL_CCMD_MEMORY_BARRIER:
		if (pipe_->memory_barrier != nullptr)
			pipe_->memory_barrier(pipe_, words[VIRGL_MEMORY_BARRIER_FLAGS]);
		break;
	case VIRGL_CCMD_LAUNCH_GRID:
		compute(words);
		break;
	case VIRGL_CCMD_SET_RENDER_CONDITION:
		set_render_condition(words);
		break;
	case VIRGL_CCMD_TEXTURE_BARRIER:
		if (pipe_->texture_barrier != nullptr)
			pipe_->texture_barrier(pipe_, words[VIRGL_TEXTURE_BARRIER_FLAGS]);
		break;
	case VIRGL_CCMD_CLEAR:
		clear(words);
		break;
	case VIRGL_CCMD_CLEAR_SURFACE:
		clear_surface(words);
		break;
	case VIRGL_CCMD_DRAW_VBO:
		draw(words);
		break;
	case VIRGL_CCMD_BLIT:
		blit(words);
		break;
	case VIRGL_CCMD_RESOURCE_COPY_REGION:
		copy(words);
		break;
	case VIRGL_CCMD_BEGIN_QUERY:
	case VIRGL_CCMD_END_QUERY:
	case VIRGL_CCMD_GET_QUERY_RESULT:
		run_query(command, words);
		break;
	case VIRGL_CCMD_TRANSFER3D:
		run_transfer(words, false);
		break;
	case VIRGL_CCMD_COPY_TRANSFER3D:
		run_transfer(words, true);
		break;
	default:
		complain("command %u, which is not known", command);
		break;
	}
}

} // namespace ouncarium::graphics

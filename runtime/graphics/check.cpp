// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/graphics/check.hpp"

#include "uml_ounce_host.h"
#include "virgl_hw.h"
#include "virgl_protocol.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string_view>

namespace ouncarium::graphics {
namespace {

constexpr unsigned width = 1280;
constexpr unsigned height = 720;
constexpr std::uint32_t context = 1;

/* The guest's names for things. */
enum : std::uint32_t { picture = 1, corners, squares, film, numbers = 20, captured, loose_corners,
	loose_indices };
enum : std::uint32_t { blend_off = 1, blend_on, rasterizer, depth_stencil, layout, vertex_shader,
	colour_shader, texture_shader, surface, view, sampler, film_views,
	compute_shader = 40, geometry_shader, control_shader, evaluation_shader, reading_shader,
	capturing_shader, target };

constexpr std::string_view vertex_text =
	"VERT\n"
	"DCL IN[0]\nDCL IN[1]\n"
	"DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
	"DCL CONST[0..1]\nDCL TEMP[0]\n"
	"  0: MUL TEMP[0], IN[0].xxxx, CONST[0]\n"
	"  1: MAD TEMP[0], IN[0].yyyy, CONST[1], TEMP[0]\n"
	"  2: MOV TEMP[0].zw, IN[0]\n"
	"  3: MOV OUT[0], TEMP[0]\n"
	"  4: MOV OUT[1], IN[1]\n"
	"  5: END\n";
constexpr std::string_view colour_text =
	"FRAG\n"
	"DCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
	"  0: MOV OUT[0], IN[0]\n"
	"  1: END\n";
constexpr std::string_view texture_text =
	"FRAG\n"
	"DCL IN[0], GENERIC[0], PERSPECTIVE\nDCL OUT[0], COLOR\n"
	"DCL SAMP[0]\nDCL SVIEW[0], 2D, FLOAT\n"
	"  0: TEX OUT[0], IN[0], SAMP[0], 2D\n"
	"  1: END\n";

/* Sixteen threads in groups of four. Each adds its number to the first word, and writes
 * three times that of another one of its group, and one pixel. */
constexpr std::string_view compute_text =
	"COMP\n"
	"PROPERTY CS_FIXED_BLOCK_WIDTH 4\nPROPERTY CS_FIXED_BLOCK_HEIGHT 1\n"
	"PROPERTY CS_FIXED_BLOCK_DEPTH 1\n"
	"DCL SV[0], THREAD_ID\nDCL SV[1], BLOCK_ID\nDCL BUFFER[0]\n"
	"DCL IMAGE[0], 2D, PIPE_FORMAT_R8G8B8A8_UNORM, WR\nDCL MEMORY[0], SHARED\n"
	"DCL TEMP[0..3]\n"
	"IMM[0] UINT32 {4, 16, 3, 0}\nIMM[1] FLT32 {0.0, 1.0, 0.0, 1.0}\n"
	"  0: UMAD TEMP[0].x, SV[1].xxxx, IMM[0].xxxx, SV[0].xxxx\n"
	"  1: ATOMUADD TEMP[1].x, BUFFER[0], IMM[0].wwww, TEMP[0].xxxx\n"
	"  2: UMUL TEMP[1].x, SV[0].xxxx, IMM[0].xxxx\n"
	"  3: STORE MEMORY[0].x, TEMP[1].xxxx, TEMP[0].xxxx\n"
	"  4: BARRIER\n"
	"  5: XOR TEMP[1].x, SV[0].xxxx, IMM[0].zzzz\n"
	"  6: UMUL TEMP[1].x, TEMP[1].xxxx, IMM[0].xxxx\n"
	"  7: LOAD TEMP[2].x, MEMORY[0], TEMP[1].xxxx\n"
	"  8: UMUL TEMP[2].x, TEMP[2].xxxx, IMM[0].zzzz\n"
	"  9: UMAD TEMP[1].x, TEMP[0].xxxx, IMM[0].xxxx, IMM[0].yyyy\n"
	" 10: STORE BUFFER[0].x, TEMP[1].xxxx, TEMP[2].xxxx\n"
	" 11: MOV TEMP[3].x, TEMP[0].xxxx\n"
	" 12: MOV TEMP[3].yzw, IMM[0].wwww\n"
	" 13: STORE IMAGE[0], TEMP[3], IMM[1], 2D, PIPE_FORMAT_R8G8B8A8_UNORM\n"
	" 14: END\n";
/* A square around each point. */
constexpr std::string_view geometry_text =
	"GEOM\n"
	"PROPERTY GS_INPUT_PRIMITIVE POINTS\nPROPERTY GS_OUTPUT_PRIMITIVE TRIANGLE_STRIP\n"
	"PROPERTY GS_MAX_OUTPUT_VERTICES 4\nPROPERTY GS_INVOCATIONS 1\n"
	"DCL IN[][0], POSITION\nDCL IN[][1], GENERIC[0]\n"
	"DCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n"
	"IMM[0] FLT32 {-0.2, 0.2, 0.0, 0.0}\nIMM[1] UINT32 {0, 0, 0, 0}\n"
	"  0: ADD OUT[0], IN[0][0], IMM[0].xxzz\n  1: MOV OUT[1], IN[0][1]\n"
	"  2: EMIT IMM[1].xxxx\n"
	"  3: ADD OUT[0], IN[0][0], IMM[0].yxzz\n  4: MOV OUT[1], IN[0][1]\n"
	"  5: EMIT IMM[1].xxxx\n"
	"  6: ADD OUT[0], IN[0][0], IMM[0].xyzz\n  7: MOV OUT[1], IN[0][1]\n"
	"  8: EMIT IMM[1].xxxx\n"
	"  9: ADD OUT[0], IN[0][0], IMM[0].yyzz\n 10: MOV OUT[1], IN[0][1]\n"
	" 11: EMIT IMM[1].xxxx\n 12: ENDPRIM IMM[1].xxxx\n 13: END\n";
/* A triangle in many parts, at half of its brightness. */
constexpr std::string_view control_text =
	"TESS_CTRL\nPROPERTY TCS_VERTICES_OUT 3\n"
	"DCL IN[][0], POSITION\nDCL IN[][1], GENERIC[0]\nDCL SV[0], INVOCATIONID\n"
	"DCL OUT[][0], POSITION\nDCL OUT[][1], GENERIC[0]\n"
	"DCL OUT[2], TESSOUTER\nDCL OUT[3], TESSINNER\nDCL OUT[4], PATCH[0]\nDCL ADDR[0]\n"
	"IMM[0] FLT32 {4.0, 0.5, 0.0, 0.0}\n"
	"  0: UARL ADDR[0].x, SV[0].xxxx\n"
	"  1: MOV OUT[ADDR[0].x][0], IN[ADDR[0].x][0]\n"
	"  2: MOV OUT[ADDR[0].x][1], IN[ADDR[0].x][1]\n"
	"  3: MOV OUT[2], IMM[0].xxxx\n  4: MOV OUT[3].xy, IMM[0].xxxx\n"
	"  5: MOV OUT[4], IMM[0].yyyy\n  6: END\n";
constexpr std::string_view evaluation_text =
	"TESS_EVAL\nPROPERTY TES_PRIM_MODE 4\nPROPERTY TES_SPACING 2\n"
	"PROPERTY TES_VERTEX_ORDER_CW 0\nPROPERTY TES_POINT_MODE 0\n"
	"DCL IN[][0], POSITION\nDCL IN[][1], GENERIC[0]\nDCL IN[2], PATCH[0]\n"
	"DCL SV[0], TESSCOORD\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\n"
	"  0: MUL TEMP[0], SV[0].xxxx, IN[0][0]\n"
	"  1: MAD TEMP[0], SV[0].yyyy, IN[1][0], TEMP[0]\n"
	"  2: MAD OUT[0], SV[0].zzzz, IN[2][0], TEMP[0]\n"
	"  3: MUL TEMP[0], SV[0].xxxx, IN[0][1]\n"
	"  4: MAD TEMP[0], SV[0].yyyy, IN[1][1], TEMP[0]\n"
	"  5: MAD TEMP[0], SV[0].zzzz, IN[2][1], TEMP[0]\n"
	"  6: MUL OUT[1], TEMP[0], IN[2]\n  7: END\n";
/* The opposite of what the picture has. */
constexpr std::string_view reading_text =
	"FRAG\nDCL OUT[0], COLOR\nDCL TEMP[0]\nIMM[0] FLT32 {1.0, 0.0, 0.0, 0.0}\n"
	"  0: FBFETCH TEMP[0], OUT[0]\n  1: ADD OUT[0], IMM[0].xxxx, -TEMP[0]\n  2: END\n";

struct Corner final {
	std::array<float, 4> place;
	std::array<float, 4> value;
};
/* A red rectangle over the left half; a square with the picture of four colours in
 * the middle; one that is half blue, over everything; and a triangle. */
constexpr std::array<Corner, 15> all_corners{{
	{{-1, -1, 0, 1}, {1, 0, 0, 1}}, {{0, -1, 0, 1}, {1, 0, 0, 1}},
	{{-1, 1, 0, 1}, {1, 0, 0, 1}}, {{0, 1, 0, 1}, {1, 0, 0, 1}},
	{{-0.5F, -0.5F, 0, 1}, {0, 0, 0, 1}}, {{0.5F, -0.5F, 0, 1}, {1, 0, 0, 1}},
	{{-0.5F, 0.5F, 0, 1}, {0, 1, 0, 1}}, {{0.5F, 0.5F, 0, 1}, {1, 1, 0, 1}},
	{{-1, -1, 0, 1}, {0, 0, 1, 0.5F}}, {{1, -1, 0, 1}, {0, 0, 1, 0.5F}},
	{{-1, 1, 0, 1}, {0, 0, 1, 0.5F}}, {{1, 1, 0, 1}, {0, 0, 1, 0.5F}},
	{{0, -0.8F, 0, 1}, {1, 0.3F, 0.2F, 1}}, {{0.7F, 0.6F, 0, 1}, {0.2F, 1, 0.3F, 1}},
	{{-0.7F, 0.6F, 0, 1}, {0.3F, 0.2F, 1, 1}},
}};

using Colour = std::array<std::uint8_t, 4>;
/* From the top left, row after row. */
constexpr std::array<Colour, 4> four_colours{{
	{255, 255, 255, 255}, {0, 255, 0, 255}, {255, 255, 0, 255}, {0, 0, 0, 255}}};

constexpr std::uint32_t word(float value) { return std::bit_cast<std::uint32_t>(value); }

class Commands final {
public:
	void add(std::uint32_t command, std::uint32_t kind, std::initializer_list<std::uint32_t> rest)
	{
		words_.push_back(VIRGL_CMD0(command, kind, static_cast<std::uint32_t>(rest.size())));
		words_.insert(words_.end(), rest);
	}
	/* The last is the shared memory of a compute shader, or how many outputs go to a
	 * buffer: one here, the second one's four numbers. */
	void shader(std::uint32_t handle, std::uint32_t stage, std::string_view text,
		std::uint32_t extra = 0)
	{
		const auto bytes = static_cast<std::uint32_t>(text.size() + 1);
		const bool captures = extra != 0 && stage == VIRGL_SHADER_VERTEX;
		const auto at = words_.size() + (captures ? 12 : 6);
		words_.insert(words_.end(), {
			VIRGL_CMD0(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SHADER, (captures ? 11 : 5) +
				(bytes + 3) / 4), handle, stage, bytes, 300, extra});
		if (captures)
			words_.insert(words_.end(), {4, 0, 0, 0, 1U | 4U << 10U, 0});
		words_.resize(at + (bytes + 3) / 4);
		std::memcpy(words_.data() + at, text.data(), text.size());
	}
	/* How x and y of a corner become those of the picture. */
	void turn(float angle)
	{
		const float across = std::cos(angle), up = std::sin(angle);
		add(VIRGL_CCMD_SET_CONSTANT_BUFFER, 0, {VIRGL_SHADER_VERTEX, 0,
			word(across), word(up), 0, 0, word(-up), word(across), 0, 0});
	}
	void draw(std::uint32_t first, std::uint32_t count, std::uint32_t kind)
	{
		add(VIRGL_CCMD_DRAW_VBO, 0, {first, count, kind, 0, 1, 0, 0, 0, 0, 0, ~0U, 0});
	}
	void clear(float red, float green, float blue)
	{
		add(VIRGL_CCMD_CLEAR, 0, {4 /* PIPE_CLEAR_COLOR0 */, word(red), word(green), word(blue),
			word(1), 0, 0, 0});
	}
	[[nodiscard]] std::span<const std::uint32_t> words() const { return words_; }

private:
	std::vector<std::uint32_t> words_;
};

template<typename Values>
std::span<std::byte> bytes_of(Values &values)
{
	return std::as_writable_bytes(std::span{values});
}

void wait_for(Renderer &renderer)
{
	const auto work = renderer.start();
	renderer.wait(*work);
	renderer.finish(*work);
}

using Tell = std::function<void(const std::string &)>;

/* Pictures of films, in both ways that Android lays them out: each area through a view
 * of its own, before and after a part of the picture changes. After check() has set
 * the rest up. */
bool check_films(Renderer &renderer, std::vector<Colour> &pixels, const Tell &tell)
{
	/* 20 bytes of the 32 in a row belong to the picture. */
	constexpr unsigned stride = 32, across = 20, rows = 10, below = 5;
	struct Way final {
		const char *name;
		std::uint32_t flag;
		std::uint32_t areas;
	};
	bool good = true;
	std::uint32_t resource = film, handle = film_views;
	for (const auto &[name, flag, areas] : {Way{"pairs", 1U << 8U, 2},
	     Way{"separate", 1U << 9U, 3}}) {
		std::vector<std::uint8_t> bytes(std::size_t{stride} * (rows + below), 9);
		for (unsigned row = 0; row < rows; ++row)
			std::fill_n(&bytes[std::size_t{row} * stride], across, 200);
		const auto colours = std::size_t{stride} * rows;
		for (std::size_t index = 0; index < std::size_t{stride} * below; ++index)
			bytes[colours + index] = areas == 2 ? (index % 2 == 0 ? 60 : 120) :
				(index < std::size_t{stride} / 2 * below ? 60 : 120);
		good = renderer.create_resource(resource, {.target = 2, .format = VIRGL_FORMAT_R8_UNORM,
			.bind = VIRGL_BIND_SAMPLER_VIEW, .width = stride, .height = rows + below, .depth = 1,
			.layers = 1, .flags = flag | across << 16U}) &&
			renderer.set_backing(resource, {bytes_of(bytes)}) && good;
		const auto bring = [&](std::uint32_t first, std::uint32_t count) {
			return renderer.transfer(0, {.resource = resource, .box = {.y = first,
				.width = stride, .height = count, .depth = 1},
				.offset = std::uint64_t{first} * stride, .to_host = true});
		};
		good = bring(0, rows + below) && good;
		const auto look = [&](std::uint32_t area, const char *when, Colour colour) {
			Commands next;
			next.clear(0, 0, 0);
			next.add(VIRGL_CCMD_BIND_SHADER, 0, {texture_shader, VIRGL_SHADER_FRAGMENT});
			next.add(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0, {VIRGL_SHADER_FRAGMENT, 0,
				handle + area});
			next.draw(4, 4, 5);
			good = renderer.submit(context, next.words()) && renderer.transfer(context,
				{.resource = picture, .box = {.width = width, .height = height, .depth = 1}}) &&
				good;
			wait_for(renderer);
			const auto &found = pixels[std::size_t{height} / 2 * width + width / 2];
			const bool right = std::ranges::equal(std::span{found}.first(3),
				std::span{colour}.first(3));
			char text[120];
			(void)std::snprintf(text, sizeof(text), "film, %s, area %u%s %3d %3d %3d: %s", name,
				area, when, found[0], found[1], found[2], right ? "right" : "WRONG");
			tell(text);
			good = good && right;
		};
		Commands views;
		for (std::uint32_t area = 0; area < areas; ++area)
			views.add(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_SAMPLER_VIEW, {handle + area,
				resource, (areas == 2 && area == 1 ? VIRGL_FORMAT_R8G8_UNORM :
				VIRGL_FORMAT_R8_UNORM) | 2U << 24U, area, 0,
				0U | 1U << 3U | 2U << 6U | 3U << 9U});
		good = renderer.submit(context, views.words()) && good;
		look(0, "", {200, 0, 0, 0});
		look(1, "", areas == 2 ? Colour{60, 120, 0, 0} : Colour{60, 0, 0, 0});
		if (areas == 3)
			look(2, "", {120, 0, 0, 0});
		std::fill(bytes.begin() + static_cast<std::ptrdiff_t>(colours), bytes.end(), 77);
		good = bring(rows, below) && good;
		look(areas - 1, ", later", areas == 2 ? Colour{77, 77, 0, 0} : Colour{77, 0, 0, 0});
		look(0, ", later", {200, 0, 0, 0});
		/* The guest gets back what it gave. */
		std::ranges::fill(bytes, 0);
		good = renderer.transfer(0, {.resource = resource, .box = {.x = 2, .y = 1, .width = 4,
			.height = rows, .depth = 1}, .offset = stride + 2}) && bytes[stride + 1] == 0 &&
			bytes[stride + 2] == 200 && bytes[rows * stride + 5] == 77 && good;
		++resource;
		handle += areas;
	}
	/* Flags that fit no picture. */
	good = !renderer.create_resource(resource, {.target = 2, .format = VIRGL_FORMAT_R8_UNORM,
		.bind = VIRGL_BIND_SAMPLER_VIEW, .width = stride, .height = rows + below, .depth = 1,
		.layers = 1, .flags = 1U << 8U | 33U << 16U}) && good;
	Commands before;
	before.add(VIRGL_CCMD_BIND_SHADER, 0, {colour_shader, VIRGL_SHADER_FRAGMENT});
	good = renderer.submit(context, before.words()) && good;
	return good;
}

/* What OpenGL ES 3.1 and 3.2 add. After check() has set the rest up. */
bool check_newer(Renderer &renderer, std::vector<Colour> &pixels, const Tell &tell)
{
	virgl_caps_v2 offered{};
	const auto said = renderer.capabilities(2);
	std::memcpy(&offered, said.data(), std::min(said.size(), sizeof(offered)));
	std::array<std::uint32_t, 64> words{};
	std::array<std::array<float, 4>, 3> caught{};
	/* Where the drawing of a point has its numbers. */
	constexpr unsigned place = 40;
	words[place] = words[place + 1] = 1;
	words[place + 2] = 13;
	bool good = renderer.create_resource(numbers, {.target = 0, .format = VIRGL_FORMAT_R8_UNORM,
		.bind = VIRGL_BIND_SHADER_BUFFER | VIRGL_BIND_COMMAND_ARGS, .width = sizeof(words),
		.height = 1, .depth = 1, .layers = 1}) &&
		renderer.create_resource(captured, {.target = 0, .format = VIRGL_FORMAT_R8_UNORM,
			.bind = VIRGL_BIND_STREAM_OUTPUT, .width = sizeof(caught), .height = 1,
			.depth = 1, .layers = 1}) &&
		renderer.set_backing(numbers, {bytes_of(words)}) &&
		renderer.set_backing(captured, {bytes_of(caught)}) &&
		renderer.transfer(context, {.resource = numbers, .box = {.width = sizeof(words),
			.height = 1, .depth = 1}, .to_host = true});
	const auto report = [&](const char *name, bool right) {
		tell(std::string{name} + (right ? ": right" : ": WRONG"));
		good = good && right;
	};
	const auto fetch = [&](std::uint32_t resource, unsigned size) {
		good = renderer.transfer(context, {.resource = resource, .box = {.width = size,
			.height = 1, .depth = 1}}) && good;
		wait_for(renderer);
	};
	const auto look = [&](const char *name, const Commands &next, unsigned x, unsigned y,
			Colour colour) {
		good = renderer.submit(context, next.words()) && renderer.transfer(context,
			{.resource = picture, .box = {.width = width, .height = height, .depth = 1}}) && good;
		wait_for(renderer);
		const auto &found = pixels[std::size_t{y} * width + x];
		const bool right = std::ranges::equal(std::span{found}.first(3),
			std::span{colour}.first(3), [](int one, int other) {
				return std::abs(one - other) <= 3;
			});
		char text[120];
		(void)std::snprintf(text, sizeof(text), "%s, %d %d %d", name, found[0], found[1],
			found[2]);
		report(text, right);
	};
	constexpr std::uint32_t points = 0, patches = 14;

	if ((offered.capability_bits & VIRGL_CAP_COMPUTE_SHADER) != 0) {
		Commands next;
		next.clear(0, 0, 0);
		next.shader(compute_shader, VIRGL_SHADER_COMPUTE, compute_text, 16);
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {compute_shader, VIRGL_SHADER_COMPUTE});
		next.add(VIRGL_CCMD_SET_SHADER_BUFFERS, 0, {VIRGL_SHADER_COMPUTE, 0, 0, 128, numbers});
		next.add(VIRGL_CCMD_SET_SHADER_IMAGES, 0, {VIRGL_SHADER_COMPUTE, 0,
			VIRGL_FORMAT_R8G8B8A8_UNORM, 2, 0, 0, picture});
		next.add(VIRGL_CCMD_LAUNCH_GRID, 0, {4, 1, 1, 4, 1, 1, 0, 0});
		next.add(VIRGL_CCMD_MEMORY_BARRIER, 0, {~0U});
		look("image of a compute shader", next, 15, 0, {0, 255, 0, 255});
		fetch(numbers, sizeof(words));
		bool right = words[0] == 120;
		for (std::uint32_t index = 0; index < 16; ++index)
			right = right && words[4 + index] == (index ^ 3U) * 3;
		report("buffer of a compute shader", right);
		Commands after;
		after.add(VIRGL_CCMD_SET_SHADER_IMAGES, 0, {VIRGL_SHADER_COMPUTE, 0, 0, 0, 0, 0, 0});
		after.add(VIRGL_CCMD_SET_SHADER_BUFFERS, 0, {VIRGL_SHADER_COMPUTE, 0, 0, 0, 0});
		good = renderer.submit(context, after.words()) && good;
	} else {
		tell("no compute shaders");
	}

	if (offered.max_geom_output_vertices != 0 && offered.v1.bset.has_indirect_draw != 0) {
		Commands next;
		next.clear(0, 0, 0);
		next.shader(geometry_shader, VIRGL_SHADER_GEOMETRY, geometry_text);
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {geometry_shader, VIRGL_SHADER_GEOMETRY});
		next.add(VIRGL_CCMD_DRAW_VBO, 0, {0, 0, points, 0, 1, 0, 0, 0, 0, 0, ~0U, 0, 0, 0,
			numbers, place * 4, 16, 1, 0, 0});
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {0, VIRGL_SHADER_GEOMETRY});
		look("geometry shader, drawn from a buffer", next, 1088 + 60, 576 + 40,
			{51, 255, 77, 255});
	} else {
		tell("no geometry shaders");
	}

	if (offered.v1.bset.has_tessellation_shaders != 0) {
		Commands next;
		next.clear(0, 0, 0);
		next.shader(control_shader, VIRGL_SHADER_TESS_CTRL, control_text);
		next.shader(evaluation_shader, VIRGL_SHADER_TESS_EVAL, evaluation_text);
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {control_shader, VIRGL_SHADER_TESS_CTRL});
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {evaluation_shader, VIRGL_SHADER_TESS_EVAL});
		next.add(VIRGL_CCMD_DRAW_VBO, 0, {12, 3, patches, 0, 1, 0, 0, 0, 0, 0, ~0U, 0, 3, 0});
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {0, VIRGL_SHADER_TESS_CTRL});
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {0, VIRGL_SHADER_TESS_EVAL});
		look("tessellation", next, width / 2, 408, {64, 64, 64, 255});
	} else {
		tell("no tessellation");
	}

	if ((offered.capability_bits & VIRGL_CAP_TGSI_FBFETCH) != 0) {
		Commands next;
		next.clear(0.8F, 0.4F, 0);
		next.shader(reading_shader, VIRGL_SHADER_FRAGMENT, reading_text);
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {reading_shader, VIRGL_SHADER_FRAGMENT});
		next.draw(8, 4, 5);
		next.add(VIRGL_CCMD_BIND_SHADER, 0, {colour_shader, VIRGL_SHADER_FRAGMENT});
		look("shader that reads the picture", next, width / 2, height / 2, {51, 153, 255, 255});
	} else {
		tell("no shaders that read the picture");
	}

	/* Buffers that the guest made without saying what for, as programs do that fill them
	 * through GL_COPY_WRITE_BUFFER. */
	{
		auto placed = all_corners;
		std::array<std::uint16_t, 4> order{9, 8, 11, 10};
		const auto make = [&](std::uint32_t resource, std::span<std::byte> bytes) {
			const auto size = static_cast<std::uint32_t>(bytes.size());
			good = renderer.create_resource(resource, {.target = 0,
				.format = VIRGL_FORMAT_R8_UNORM, .bind = 0, .width = size, .height = 1,
				.depth = 1, .layers = 1}) && renderer.set_backing(resource, {bytes}) &&
				renderer.transfer(context, {.resource = resource, .box = {.width = size,
					.height = 1, .depth = 1}, .to_host = true}) && good;
		};
		make(loose_corners, bytes_of(placed));
		make(loose_indices, bytes_of(order));
		Commands next;
		next.clear(0, 1, 0);
		next.add(VIRGL_CCMD_SET_INDEX_BUFFER, 0, {loose_indices, sizeof(order[0]), 0});
		next.add(VIRGL_CCMD_DRAW_VBO, 0, {0, order.size(), 5, 1, 1, 0, 0, 0, 0, 0, ~0U, 0});
		look("indices in a buffer for anything", next, width / 2, height / 2, {0, 0, 255, 255});
		Commands more;
		more.clear(0, 1, 0);
		more.add(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0, {sizeof(Corner), 0, loose_corners});
		more.draw(8, 4, 5);
		more.add(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0, {sizeof(Corner), 0, corners});
		look("vertices in a buffer for anything", more, width / 2, height / 2, {0, 0, 255, 255});
	}

	Commands next;
	next.shader(capturing_shader, VIRGL_SHADER_VERTEX, vertex_text, 1);
	next.add(VIRGL_CCMD_CREATE_OBJECT, VIRGL_OBJECT_STREAMOUT_TARGET,
		{target, captured, 0, sizeof(caught)});
	next.add(VIRGL_CCMD_BIND_SHADER, 0, {capturing_shader, VIRGL_SHADER_VERTEX});
	next.add(VIRGL_CCMD_SET_STREAMOUT_TARGETS, 0, {0, target});
	next.draw(12, 3, points);
	next.add(VIRGL_CCMD_SET_STREAMOUT_TARGETS, 0, {0});
	next.add(VIRGL_CCMD_BIND_SHADER, 0, {vertex_shader, VIRGL_SHADER_VERTEX});
	good = renderer.submit(context, next.words()) && good;
	fetch(captured, sizeof(caught));
	bool right = true;
	for (unsigned index = 0; index < caught.size(); ++index)
		right = right && caught[index] == all_corners[12 + index].value;
	report("vertices into a buffer", right);
	return good;
}

} // namespace

bool check(Renderer &renderer, double seconds, const std::function<void(const char *)> &say)
{
	const auto tell = [&say](const char *format, auto... values) {
		char text[200];
		(void)std::snprintf(text, sizeof(text), format, values...);
		say(text);
	};
	auto placed = all_corners;
	auto colours = four_colours;
	std::vector<Colour> pixels(std::size_t{width} * height);
	const Shape shapes[] = {
		{.target = 2, .format = VIRGL_FORMAT_R8G8B8A8_UNORM,
			.bind = VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW | VIRGL_BIND_SCANOUT,
			.width = width, .height = height, .depth = 1, .layers = 1},
		{.target = 0, .format = VIRGL_FORMAT_R8_UNORM, .bind = VIRGL_BIND_VERTEX_BUFFER,
			.width = sizeof(placed), .height = 1, .depth = 1, .layers = 1},
		{.target = 2, .format = VIRGL_FORMAT_R8G8B8A8_UNORM, .bind = VIRGL_BIND_SAMPLER_VIEW,
			.width = 2, .height = 2, .depth = 1, .layers = 1},
	};
	bool good = renderer.create_context(context);
	for (std::uint32_t index = 0; index < std::size(shapes); ++index)
		good = renderer.create_resource(index + 1, shapes[index]) && good;
	good = renderer.set_backing(picture, {bytes_of(pixels)}) &&
		renderer.set_backing(corners, {bytes_of(placed)}) &&
		renderer.set_backing(squares, {bytes_of(colours)}) && good;
	good = renderer.transfer(context, {.resource = corners, .box = {.width = sizeof(placed),
		.height = 1, .depth = 1}, .to_host = true}) && good;
	good = renderer.transfer(context, {.resource = squares, .box = {.width = 2, .height = 2,
		.depth = 1}, .to_host = true}) && good;
	if (!good) {
		say("there is no memory for the drawing");
		return false;
	}

	constexpr std::uint32_t every_colour = 0xfU << 27U;
	constexpr std::uint32_t number = VIRGL_FORMAT_R32G32B32A32_FLOAT;
	Commands start;
	const auto object = [&start](std::uint32_t kind, std::initializer_list<std::uint32_t> rest) {
		start.add(VIRGL_CCMD_CREATE_OBJECT, kind, rest);
	};
	object(VIRGL_OBJECT_BLEND, {blend_off, 0, 0, every_colour, 0, 0, 0, 0, 0, 0, 0});
	/* source * its alpha + target * (1 - that) */
	object(VIRGL_OBJECT_BLEND, {blend_on, 0, 0, every_colour | 1U | 3U << 4U | 0x13U << 9U |
		1U << 17U | 0x11U << 22U, 0, 0, 0, 0, 0, 0, 0});
	object(VIRGL_OBJECT_RASTERIZER, {rasterizer, VIRGL_OBJ_RS_S0_DEPTH_CLIP(1) |
		VIRGL_OBJ_RS_S0_HALF_PIXEL_CENTER(1), word(1), 0, 0, word(1), 0, 0, 0});
	object(VIRGL_OBJECT_DSA, {depth_stencil, 0, 0, 0, 0});
	object(VIRGL_OBJECT_VERTEX_ELEMENTS, {layout, 0, 0, 0, number, 16, 0, 0, number});
	object(VIRGL_OBJECT_SURFACE, {surface, picture, VIRGL_FORMAT_R8G8B8A8_UNORM, 0, 0});
	object(VIRGL_OBJECT_SAMPLER_VIEW, {view, squares, VIRGL_FORMAT_R8G8B8A8_UNORM | 2U << 24U,
		0, 0, 0U | 1U << 3U | 2U << 6U | 3U << 9U});
	/* No filter, and the edge outside of the texture. */
	object(VIRGL_OBJECT_SAMPLER_STATE, {sampler, 2U | 2U << 3U | 2U << 6U | 2U << 11U, 0, 0, 0,
		0, 0, 0, 0});
	start.shader(vertex_shader, VIRGL_SHADER_VERTEX, vertex_text);
	start.shader(colour_shader, VIRGL_SHADER_FRAGMENT, colour_text);
	start.shader(texture_shader, VIRGL_SHADER_FRAGMENT, texture_text);
	const auto bind = [&start](std::uint32_t kind, std::uint32_t handle) {
		start.add(VIRGL_CCMD_BIND_OBJECT, kind, {handle});
	};
	bind(VIRGL_OBJECT_BLEND, blend_off);
	bind(VIRGL_OBJECT_RASTERIZER, rasterizer);
	bind(VIRGL_OBJECT_DSA, depth_stencil);
	bind(VIRGL_OBJECT_VERTEX_ELEMENTS, layout);
	start.add(VIRGL_CCMD_BIND_SHADER, 0, {vertex_shader, VIRGL_SHADER_VERTEX});
	start.add(VIRGL_CCMD_BIND_SHADER, 0, {colour_shader, VIRGL_SHADER_FRAGMENT});
	start.add(VIRGL_CCMD_SET_FRAMEBUFFER_STATE, 0, {1, 0, surface});
	start.add(VIRGL_CCMD_SET_VIEWPORT_STATE, 0, {0, word(width / 2.0F), word(height / 2.0F),
		word(0.5F), word(width / 2.0F), word(height / 2.0F), word(0.5F)});
	start.add(VIRGL_CCMD_SET_VERTEX_BUFFERS, 0, {sizeof(Corner), 0, corners});
	start.add(VIRGL_CCMD_SET_SAMPLER_VIEWS, 0, {VIRGL_SHADER_FRAGMENT, 0, view});
	start.add(VIRGL_CCMD_BIND_SAMPLER_STATES, 0, {VIRGL_SHADER_FRAGMENT, 0, sampler});
	start.turn(0);
	good = renderer.submit(context, start.words());

	constexpr std::uint32_t strip = 5, triangles = 4;
	Commands drawing;
	drawing.clear(0, 1, 1);
	drawing.draw(0, 4, strip);
	drawing.add(VIRGL_CCMD_BIND_SHADER, 0, {texture_shader, VIRGL_SHADER_FRAGMENT});
	drawing.draw(4, 4, strip);
	drawing.add(VIRGL_CCMD_BIND_SHADER, 0, {colour_shader, VIRGL_SHADER_FRAGMENT});
	drawing.add(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, {blend_on});
	drawing.draw(8, 4, strip);
	drawing.add(VIRGL_CCMD_BIND_OBJECT, VIRGL_OBJECT_BLEND, {blend_off});
	good = renderer.submit(context, drawing.words()) && good;
	good = renderer.transfer(context, {.resource = picture, .box = {.width = width,
		.height = height, .depth = 1}, .to_host = false}) && good;
	wait_for(renderer);

	/* Each colour, half of it, and half of blue. */
	const struct {
		const char *name;
		unsigned x, y;
		Colour colour;
	} expected[] = {
		{"red", width / 8, height / 2, {128, 0, 128, 255}},
		{"cleared", width * 7 / 8, height / 2, {0, 128, 255, 255}},
		{"texture, top left", width * 3 / 8, height * 3 / 8, {128, 128, 255, 255}},
		{"texture, top right", width * 5 / 8, height * 3 / 8, {0, 128, 128, 255}},
		{"texture, bottom left", width * 3 / 8, height * 5 / 8, {128, 128, 128, 255}},
		{"texture, bottom right", width * 5 / 8, height * 5 / 8, {0, 0, 128, 255}},
	};
	for (const auto &[name, x, y, colour] : expected) {
		const auto &found = pixels[std::size_t{y} * width + x];
		const bool right = std::ranges::equal(std::span{found}.first(3),
			std::span{colour}.first(3), [](int one, int other) {
				return std::abs(one - other) <= 2;
			});
		tell("%-22s %3d %3d %3d: %s", name, found[0], found[1], found[2],
			right ? "right" : "WRONG");
		if (!right)
			tell("%-22s %3d %3d %3d expected", "", colour[0], colour[1], colour[2]);
		good = good && right;
	}

	good = check_films(renderer, pixels, [&say](const std::string &text) {
		say(text.c_str());
	}) && good;
	good = check_newer(renderer, pixels, [&say](const std::string &text) {
		say(text.c_str());
	}) && good;

	const auto begin = ounce_monotonic_ns();
	const auto spent = [begin] {
		return static_cast<double>(ounce_monotonic_ns() - begin) / 1e9;
	};
	unsigned pictures = 0;
	for (double now = 0; now < seconds; now = spent()) {
		Commands next;
		next.clear(0.1F, 0.1F, 0.15F);
		next.turn(static_cast<float>(now) * 2);
		next.draw(12, 3, triangles);
		good = renderer.submit(context, next.words()) &&
			renderer.show(picture, width, height) && good;
		wait_for(renderer);
		++pictures;
	}
	tell("%u pictures of a triangle, %.0f per second", pictures, pictures / spent());
	/* A small grey picture says whether the screen still takes any. */
	const std::vector<Colour> grey(64 * 36, Colour{0x55, 0x55, 0x55, 0xff});
	if (!renderer.cover({64, 36, 64 * sizeof(Colour), std::as_bytes(std::span{grey}).data()})) {
		say("the screen takes no pictures: WRONG");
		good = false;
	}
	renderer.reset();
	return good;
}

} // namespace ouncarium::graphics

// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/graphics/planes.hpp"

#include <algorithm>
#include <cstring>

namespace ouncarium::graphics {
namespace {

/* Brightness, then pairs of both colours (NV12, NV21); or then one colour after the
 * other, with half as many bytes in a row (YV12). */
constexpr std::uint32_t pairs = 1U << 8U, separate = 1U << 9U;
/* The picture may be narrower than its rows. */
constexpr unsigned width_shift = 16;
constexpr unsigned largest = 16384;

Texture make_texture(pipe_context &pipe, pipe_format format, unsigned width, unsigned height,
	unsigned bind)
{
	pipe_resource wanted{};
	wanted.target = PIPE_TEXTURE_2D;
	wanted.format = format;
	wanted.width0 = width;
	wanted.height0 = static_cast<std::uint16_t>(height);
	wanted.depth0 = wanted.array_size = 1;
	wanted.usage = PIPE_USAGE_DEFAULT;
	wanted.bind = bind;
	auto *const made = pipe.screen->resource_create(pipe.screen, &wanted);
	if (made == nullptr) {
		complain("no texture of %ux%u for a film", width, height);
		return nullptr;
	}
	return {made, [](pipe_resource *old) { pipe_resource_reference(&old, nullptr); }};
}

void write(pipe_context &pipe, pipe_resource &texture, unsigned first, unsigned end,
	const std::byte *bytes, unsigned stride)
{
	pipe_box box{};
	u_box_2d(0, static_cast<int>(first), static_cast<int>(texture.width0),
		static_cast<int>(end - first), &box);
	pipe.texture_subdata(&pipe, &texture, 0, PIPE_MAP_WRITE, &box, bytes, stride, 0);
}

} // namespace

void Planes::Area::change(unsigned from, unsigned to) noexcept
{
	from = std::min(from, rows);
	to = std::min(to, rows);
	if (from >= to)
		return;
	first = first < end ? std::min(first, from) : from;
	end = std::max(end, to);
}

bool Planes::asked_for(const Shape &shape) noexcept
{
	return (shape.flags & (pairs | separate)) != 0;
}

std::shared_ptr<Planes> Planes::make(const Shape &shape)
{
	const auto layout = shape.flags & ((1U << width_shift) - 1);
	const unsigned width = shape.flags >> width_shift, half = (width + 1) / 2;
	const unsigned height = shape.height * 2 / 3, below = (height + 1) / 2;
	if ((layout != pairs && layout != separate) || shape.target != PIPE_TEXTURE_2D ||
	    shape.format != VIRGL_FORMAT_R8_UNORM || shape.depth > 1 || shape.layers > 1 ||
	    shape.last_level != 0 || shape.samples > 1 || width == 0 || width > shape.width ||
	    shape.width > largest || shape.height > largest || height == 0 ||
	    height + below != shape.height || 2 * half > shape.width ||
	    (layout == separate && shape.width % 2 != 0))
		return nullptr;
	auto made = std::make_shared<Planes>();
	made->stride_ = shape.width;
	made->rows_ = shape.height;
	made->bytes_.resize(std::size_t{shape.width} * shape.height);
	made->areas_.push_back({.stride = shape.width, .width = width, .rows = height});
	const auto start = std::size_t{shape.width} * height;
	if (layout == pairs) {
		made->areas_.push_back({.start = start, .stride = shape.width, .width = half,
			.rows = below, .format = PIPE_FORMAT_R8G8_UNORM});
	} else {
		const auto stride = shape.width / 2;
		for (unsigned index = 0; index < 2; ++index)
			made->areas_.push_back({.start = start + std::size_t{stride} * below * index,
				.stride = stride, .width = half, .rows = below});
	}
	return made;
}

bool Planes::transfer(const Transfer &transfer, const GuestMemory &memory)
{
	const auto &box = transfer.box;
	if (transfer.level != 0 || box.z != 0 || box.depth != 1 || box.x > stride_ ||
	    box.width > stride_ - box.x || box.y > rows_ || box.height > rows_ - box.y) {
		complain("a transfer of %ux%ux%u at %u,%u,%u of a film's %ux%u", box.width, box.height,
			box.depth, box.x, box.y, box.z, stride_, rows_);
		return false;
	}
	const std::uint64_t stride = transfer.stride != 0 ? transfer.stride : stride_;
	const auto copy = [&](std::uint64_t place, std::span<std::byte> bytes) {
		return transfer.to_host ? memory.read(place, bytes) : memory.write(place, bytes);
	};
	const std::span all{bytes_};
	bool fits = true;
	if (stride == stride_ && box.width == stride_)
		fits = copy(transfer.offset,
			all.subspan(std::size_t{box.y} * stride_, std::size_t{box.height} * stride_));
	else
		for (std::uint64_t row = 0; row < box.height && fits; ++row)
			fits = copy(transfer.offset + row * stride,
				all.subspan((box.y + row) * stride_ + box.x, box.width));
	if (!fits)
		complain("a transfer beyond a film's memory");
	if (transfer.to_host) {
		const auto from = std::size_t{box.y} * stride_;
		const auto to = std::size_t{box.y + box.height} * stride_;
		for (auto &area : areas_)
			if (to > area.start) {
				const auto first = static_cast<unsigned>(
					(std::max(from, area.start) - area.start) / area.stride);
				const auto end = static_cast<unsigned>(
					(to - area.start + area.stride - 1) / area.stride);
				area.change(first, end);
				give(static_cast<std::size_t>(&area - areas_.data()), first, end);
			}
	}
	return fits;
}

Planes::~Planes()
{
	if (film_.block != nullptr)
		venus::drop(*film_.block);
}

venus::Block *Planes::lend()
{
	if (film_.block == nullptr) {
		film_ = venus::lend_film(areas_.size() == 2, areas_[0].width, areas_[0].rows);
		if (film_.block == nullptr)
			return nullptr;
		for (std::size_t number = 0; number < areas_.size(); ++number)
			give(number, 0, areas_[number].rows);
	}
	venus::hold(*film_.block);
	return film_.block;
}

/* Some rows to the memory for Vulkan programs. */
void Planes::give(std::size_t number, unsigned first, unsigned end)
{
	if (film_.block == nullptr)
		return;
	const auto &area = areas_[number];
	/* Android has red before blue when each has its own area, Vulkan has blue first. */
	const auto &there = film_.areas[areas_.size() == 3 && number != 0 ? 3 - number : number];
	const std::size_t length = std::size_t{area.width} * util_format_get_blocksize(area.format);
	for (unsigned row = first; row < std::min(end, area.rows); ++row)
		std::memcpy(film_.block->pointer + there.start + row * there.stride,
			&bytes_[area.start + std::size_t{row} * area.stride], length);
}

void Planes::upload(pipe_context &pipe)
{
	for (auto &area : areas_) {
		if (area.texture == nullptr || area.first >= area.end)
			continue;
		write(pipe, *area.texture, area.first, area.end,
			&bytes_[area.start + std::size_t{area.first} * area.stride], area.stride);
		area.first = area.end = 0;
	}
}

Texture Planes::area(pipe_context &pipe, unsigned number)
{
	if (number >= areas_.size())
		return nullptr;
	auto &area = areas_[number];
	if (area.texture == nullptr) {
		area.texture = make_texture(pipe, area.format, area.width, area.rows,
			PIPE_BIND_SAMPLER_VIEW);
		area.change(0, area.rows);
	}
	upload(pipe);
	return area.texture;
}

Texture Planes::image(pipe_context &pipe) const
{
	auto made = make_texture(pipe, PIPE_FORMAT_R8_UNORM, stride_, rows_,
		PIPE_BIND_SAMPLER_VIEW | PIPE_BIND_RENDER_TARGET);
	if (made != nullptr)
		write(pipe, *made, 0, rows_, bytes_.data(), stride_);
	return made;
}

} // namespace ouncarium::graphics

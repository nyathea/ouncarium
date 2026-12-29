// SPDX-License-Identifier: GPL-2.0-or-later
/* A picture of a film: brightness and colour each have their own area, one after the
 * other in the same memory. Android's allocator (minigbm) describes such a buffer as an
 * image of single bytes that holds all areas, and says in the resource's flags how
 * they lie. A shader asks for one of them by its number, and gets a texture that holds
 * only that. For the sources in this directory only. */
#pragma once

#include "runtime/graphics/gallium.hpp"
#include "runtime/venus/door.hpp"

namespace ouncarium::graphics {

/* The capability that makes the guest send those flags. Kernarium's, as they are. */
inline constexpr std::uint32_t knows_planes = 1U << 20U;

class Planes final {
public:
	Planes() = default;
	Planes(const Planes &) = delete;
	Planes &operator=(const Planes &) = delete;
	~Planes();

	/* Null when the flags do not fit the shape. */
	[[nodiscard]] static std::shared_ptr<Planes> make(const Shape &shape);
	[[nodiscard]] static bool asked_for(const Shape &shape) noexcept;

	/* Between the guest's memory and the copy in here. */
	bool transfer(const Transfer &transfer, const GuestMemory &memory);
	/* Brings what changed since the last time to the textures there are. */
	void upload(pipe_context &pipe);
	/* The texture of one area, with its content. Null when there is no such area, or
	 * when the driver has no room. */
	[[nodiscard]] Texture area(pipe_context &pipe, unsigned number);
	/* All of them in one image of bytes, for every other use. */
	[[nodiscard]] Texture image(pipe_context &pipe) const;
	/* Memory for Vulkan programs, which always has what is in here. Null when there is none. */
	[[nodiscard]] venus::Block *lend();

private:
	struct Area final {
		std::size_t start{};
		unsigned stride{};
		unsigned width{};
		unsigned rows{};
		pipe_format format{PIPE_FORMAT_R8_UNORM};
		Texture texture;
		/* The rows that changed. */
		unsigned first{};
		unsigned end{};

		void change(unsigned from, unsigned to) noexcept;
	};

	/* Bytes in a row, and rows, of the image. */
	unsigned stride_{};
	unsigned rows_{};
	std::vector<std::byte> bytes_;
	std::vector<Area> areas_;
	venus::Film film_;

	void give(std::size_t number, unsigned first, unsigned end);
};

} // namespace ouncarium::graphics

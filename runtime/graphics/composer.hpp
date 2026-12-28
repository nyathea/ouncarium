// SPDX-License-Identifier: GPL-2.0-or-later
/* Puts the guest's windows together, as a display does that has several planes: each
 * is a texture, drawn over the ones below. */
#pragma once

#include "runtime/graphics/gallium.hpp"

namespace ouncarium::graphics {

class Composer final {
public:
	/* A layer and what it shows. */
	struct Piece final {
		Layer layer;
		Texture texture;
	};

	/* The driver's context must outlive it. */
	explicit Composer(pipe_context &pipe);
	~Composer();
	Composer(const Composer &) = delete;
	Composer &operator=(const Composer &) = delete;

	/* From the lowest up, on black. Null when there is no memory for the picture. */
	[[nodiscard]] pipe_resource *draw(std::span<const Piece> pieces, unsigned width,
		unsigned height);

private:
	bool prepare(unsigned width, unsigned height);

	pipe_context &pipe_;
	cso_context *cso_{};
	void *vertex_shader_{};
	void *fragment_shader_{};
	Texture picture_, corners_;
};

} // namespace ouncarium::graphics

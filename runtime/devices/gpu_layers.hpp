// SPDX-License-Identifier: GPL-2.0-or-later
/* The command with which our guest kernel hands over all windows on the screen at once.
 * Its description is the kernel's (drivers/gpu/drm/virtio/virtgpu_layers.h, which
 * kernel/patches/0005 adds). */
#pragma once

#include "device/gpu/protocol.hpp"

#include <cstdint>

namespace ouncarium::devices {

inline constexpr std::uint64_t gpu_feature_layers = 1ULL << 19U;
inline constexpr std::uint32_t gpu_set_layers = 0x0f10;
inline constexpr unsigned most_layers = 8;

struct GpuLayer final {
	std::uint32_t resource;
	std::uint32_t blend;
	/* In 1/65536 pixels. */
	std::uint32_t from_x, from_y, from_width, from_height;
	std::int32_t to_x, to_y;
	std::uint32_t to_width, to_height;
	std::uint32_t alpha;
	std::uint32_t padding;
};
static_assert(sizeof(GpuLayer) == 48);

struct GpuSetLayers final {
	uml::gpu::protocol::GpuControlHeader header;
	std::uint32_t scanout;
	std::uint32_t count;
	std::uint32_t width, height;
};
static_assert(sizeof(GpuSetLayers) == 40);

} // namespace ouncarium::devices

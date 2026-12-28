// SPDX-License-Identifier: GPL-2.0-or-later
/* Whether the host's own decoder makes the same pictures as FFmpeg, and how fast. */
#pragma once

#include "runtime/video/decoder.hpp"

#include <span>

namespace ouncarium::video {

/* The clip is one of tools/make-clips.sh. Says what it finds. */
bool check(Codec codec, std::span<const std::uint8_t> clip,
	const std::function<void(const char *)> &say);

} // namespace ouncarium::video

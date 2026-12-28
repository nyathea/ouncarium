// SPDX-License-Identifier: GPL-2.0-or-later
/* Reads what a stream says about its pictures, without decoding it. The reading of
 * each header is Kernarium's. */
#pragma once

#include "runtime/video/decoder.hpp"

#include "platform/apple/h264_stream.hpp"
#include "platform/apple/hevc_stream.hpp"

namespace ouncarium::video {

class Headers final {
public:
	explicit Headers(Codec codec) : codec_{codec} {}

	/* Of the packet, or of the one before it when this one says nothing. */
	const Format &read(std::span<const std::uint8_t> packet);
	[[nodiscard]] const Format &format() const noexcept { return format_; }

private:
	Codec codec_;
	Format format_;
	uml::platform::h264::ParameterSets h264_;
	uml::platform::hevc::ParameterSets hevc_;
};

} // namespace ouncarium::video

// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/video/headers.hpp"

#include "platform/apple/vp9_stream.hpp"

#include <algorithm>

namespace ouncarium::video {
namespace {

namespace h264 = uml::platform::h264;
namespace hevc = uml::platform::hevc;
namespace vp9 = uml::platform::vp9;
using uml::platform::bitstream::splitAnnexB;

/* The head of a slice is in here; the rest is the picture. */
constexpr std::size_t slice_head = 512;

Format describe(const h264::Sps &sps)
{
	return {.width = sps.visibleWidth(), .height = sps.visibleHeight(), .bits = sps.bitDepth,
		.usual_colours = sps.chromaFormat == 1, .reorder = sps.reorderFrames()};
}

Format describe(const hevc::Sps &sps)
{
	return {.width = sps.visibleWidth(), .height = sps.visibleHeight(), .bits = sps.bitDepth,
		.usual_colours = sps.chromaFormat == 1, .reorder = sps.maxNumReorder};
}

} // namespace

const char *name_of(Codec codec) noexcept
{
	switch (codec) {
	case Codec::h264: return "H.264";
	case Codec::hevc: return "HEVC";
	case Codec::vp9: return "VP9";
	}
	return "video";
}

const Format &Headers::read(std::span<const std::uint8_t> packet)
{
	const auto adopt = [this](const auto *sps) {
		if (sps != nullptr)
			format_ = describe(*sps);
	};
	switch (codec_) {
	case Codec::h264:
		for (const auto unit : splitAnnexB(packet)) {
			const auto type = h264::nalType(unit);
			if (type == h264::nalSps || type == h264::nalPps) {
				if (h264_.store(unit) != h264::ParameterSets::Result::rejected &&
				    type == h264::nalSps)
					adopt(h264_.sps(h264::parseSps(unit)->id));
			} else if (h264::isPicture(type)) {
				if (const auto slice = h264::parseSliceHeader(
					    unit.first(std::min(unit.size(), slice_head)), h264_))
					adopt(h264_.sps(slice->spsId));
				break;
			}
		}
		break;
	case Codec::hevc:
		for (const auto unit : splitAnnexB(packet)) {
			const auto type = hevc::nalType(unit);
			if (type == hevc::nalVps || type == hevc::nalSps || type == hevc::nalPps) {
				if (hevc_.store(unit) != hevc::ParameterSets::Result::rejected &&
				    type == hevc::nalSps)
					adopt(hevc_.sps(hevc::parseSps(unit)->id));
			} else if (hevc::isPicture(type)) {
				if (const auto slice = hevc::parseSliceStart(
					    unit.first(std::min(unit.size(), slice_head)), hevc_);
				    slice && slice->firstInPicture)
					adopt(hevc_.sps(slice->spsId));
				break;
			}
		}
		break;
	case Codec::vp9:
		if (const auto parsed = vp9::parsePacket(packet))
			for (const auto &frame : parsed->frames)
				if (frame.size)
					/* The profiles say it: only 0 and 2 have the usual colours. */
					format_ = {.width = frame.size->width, .height = frame.size->height,
						.bits = frame.bitDepth, .usual_colours = frame.profile % 2 == 0};
		break;
	}
	return format_;
}

} // namespace ouncarium::video

// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/video/decoder.hpp"

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/pixdesc.h>
}
#pragma clang diagnostic pop

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <thread>

namespace ouncarium::video {
namespace {

AVCodecID id_of(Codec codec) noexcept
{
	switch (codec) {
	case Codec::h264: return AV_CODEC_ID_H264;
	case Codec::hevc: return AV_CODEC_ID_HEVC;
	case Codec::vp9: return AV_CODEC_ID_VP9;
	}
	return AV_CODEC_ID_NONE;
}

class SoftwarePicture final : public Picture {
public:
	explicit SoftwarePicture(AVFrame &frame) : frame_{av_frame_alloc()}
	{
		av_frame_move_ref(frame_, &frame);
		width = static_cast<unsigned>(frame_->width);
		height = static_cast<unsigned>(frame_->height);
		timestamp = static_cast<std::uint64_t>(frame_->pts);
		const auto *const format = av_pix_fmt_desc_get(static_cast<AVPixelFormat>(frame_->format));
		bytes_ = format->comp[0].depth > 8 ? 2 : 1;
		shift_ = static_cast<unsigned>(format->comp[0].depth) - 8;
		grey_ = format->nb_components < 3;
		/* Colours may be there for each pixel, and are for each two in here. */
		across_ = format->log2_chroma_w == 0 ? 2 : 1;
		down_ = format->log2_chroma_h == 0 ? 2 : 1;
	}
	~SoftwarePicture() override { av_frame_free(&frame_); }

	void read(unsigned part, unsigned row, std::span<std::byte> to) const override
	{
		auto *const out = reinterpret_cast<std::uint8_t *>(to.data());
		if (part == 0) {
			copy(line(0, row), out, to.size(), 1, 1);
		} else if (grey_) {
			std::memset(out, 128, to.size());
		} else {
			copy(line(1, row * down_), out, to.size() / 2, across_, 2);
			copy(line(2, row * down_), out + 1, to.size() / 2, across_, 2);
		}
	}

private:
	[[nodiscard]] const std::uint8_t *line(unsigned plane, unsigned row) const noexcept
	{
		return frame_->data[plane] + static_cast<std::ptrdiff_t>(row) * frame_->linesize[plane];
	}
	void copy(const std::uint8_t *__restrict from, std::uint8_t *__restrict to, std::size_t count,
		unsigned step, unsigned apart) const noexcept
	{
		if (bytes_ == 1 && step == 1 && apart == 1) {
			std::memcpy(to, from, count);
		} else if (bytes_ == 1 && step == 1) {
			for (std::size_t index = 0; index < count; ++index)
				to[index * 2] = from[index];
		} else if (bytes_ == 1) {
			for (std::size_t index = 0; index < count; ++index)
				to[index * apart] = from[index * step];
		} else {
			const auto *const wide = reinterpret_cast<const std::uint16_t *>(from);
			for (std::size_t index = 0; index < count; ++index)
				to[index * apart] = static_cast<std::uint8_t>(
					std::min(255, (wide[index * step] + (1 << shift_ >> 1)) >> shift_));
		}
	}

	AVFrame *frame_;
	unsigned bytes_{1};
	unsigned shift_{};
	unsigned across_{1};
	unsigned down_{1};
	bool grey_{};
};

class Software final : public Decoder {
public:
	explicit Software(const Needs &needs) : needs_{needs} {}
	~Software() override
	{
		avcodec_free_context(&context_);
		av_frame_free(&frame_);
		av_packet_free(&packet_);
	}

	bool open()
	{
		av_log_set_level(AV_LOG_FATAL);
		const auto *const codec = avcodec_find_decoder(id_of(needs_.codec));
		context_ = codec == nullptr ? nullptr : avcodec_alloc_context3(codec);
		frame_ = av_frame_alloc();
		packet_ = av_packet_alloc();
		if (context_ == nullptr || frame_ == nullptr || packet_ == nullptr)
			return false;
		/* The guest's CPUs need the others. The console does not say how many it has. */
		const auto cpus = std::thread::hardware_concurrency();
		context_->thread_count = static_cast<int>(cpus == 0 ? 3U : std::clamp(cpus / 2, 1U, 3U));
		context_->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
		return avcodec_open2(context_, codec, nullptr) == 0;
	}

	bool decode(const Packet &packet) override
	{
		const auto &bytes = packet.bytes;
		if (av_new_packet(packet_, static_cast<int>(bytes.size())) < 0)
			return false;
		std::ranges::copy(bytes, packet_->data);
		packet_->pts = static_cast<std::int64_t>(packet.timestamp);
		int sent;
		/* A bad packet costs its picture only. */
		while ((sent = avcodec_send_packet(context_, packet_)) == AVERROR(EAGAIN) &&
		       !needs_.interrupted)
			take();
		av_packet_unref(packet_);
		take();
		return sent != AVERROR(ENOMEM);
	}

	bool end() override
	{
		(void)avcodec_send_packet(context_, nullptr);
		take();
		avcodec_flush_buffers(context_);
		return true;
	}

	void forget() override { avcodec_flush_buffers(context_); }

private:
	void take()
	{
		while (!needs_.interrupted && avcodec_receive_frame(context_, frame_) == 0) {
			const auto *const format = av_pix_fmt_desc_get(
				static_cast<AVPixelFormat>(frame_->format));
			if (format == nullptr || (format->flags & AV_PIX_FMT_FLAG_RGB) != 0) {
				av_frame_unref(frame_);
				continue;
			}
			needs_.show(std::make_unique<SoftwarePicture>(*frame_));
		}
	}

	const Needs needs_;
	AVCodecContext *context_{};
	AVFrame *frame_{};
	AVPacket *packet_{};
};

} // namespace

std::unique_ptr<Decoder> make_software_decoder(const Decoder::Needs &needs)
{
	auto made = std::make_unique<Software>(needs);
	if (made->open())
		return made;
	(void)std::fprintf(stderr, "video: FFmpeg has no %s\n", name_of(needs.codec));
	return nullptr;
}

} // namespace ouncarium::video

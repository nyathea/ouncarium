// SPDX-License-Identifier: GPL-2.0-or-later
#include "apps/boot/speaker.hpp"

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

using ouncarium::devices::Speaker;

constexpr std::size_t page = 0x1000;
constexpr unsigned buffer_count = 5;

class Console final : public Speaker {
public:
	~Console() override
	{
		if (started_)
			(void)audoutStopAudioOut();
		if (open_)
			audoutExit();
		std::free(memory_);
	}

	bool open()
	{
		memory_ = static_cast<std::byte *>(std::aligned_alloc(page, page * buffer_count));
		if (memory_ == nullptr)
			return false;
		std::memset(memory_, 0, page * buffer_count);
		Result result = audoutInitialize();
		open_ = R_SUCCEEDED(result);
		if (open_ && (audoutGetChannelCount() != 2 || audoutGetSampleRate() != 48000 ||
				audoutGetPcmFormat() != PcmFormat_Int16)) {
			(void)std::fprintf(stderr, "sound: the console wants %u channels and %u Hz\n",
				audoutGetChannelCount(), audoutGetSampleRate());
			return false;
		}
		if (open_)
			result = audoutStartAudioOut();
		started_ = open_ && R_SUCCEEDED(result);
		(void)std::fprintf(stderr, "sound: the console's output: %#x\n", result);
		for (unsigned index = 0; index < buffer_count; ++index)
			buffers_[index].buffer = memory_ + index * page;
		return started_;
	}

	unsigned waiting() override
	{
		AudioOutBuffer *over = nullptr;
		u32 count = 0;
		(void)audoutGetReleasedAudioOutBuffer(&over, &count);
		unsigned waiting = 0;
		for (unsigned index = 0; index < buffer_count; ++index) {
			bool there = false;
			if (used_[index] && R_SUCCEEDED(audoutContainsAudioOutBuffer(&buffers_[index], &there)))
				used_[index] = there;
			waiting += used_[index] ? 1U : 0U;
		}
		return waiting;
	}

	void wait() override
	{
		AudioOutBuffer *over = nullptr;
		u32 count = 0;
		(void)audoutWaitPlayFinish(&over, &count, 10'000'000);
	}

	void play(const Piece &piece) override
	{
		const auto unused = std::ranges::find(used_, false);
		if (unused == std::end(used_))
			return;
		auto &buffer = buffers_[unused - std::begin(used_)];
		std::memcpy(buffer.buffer, piece.data(), sizeof(piece));
		static_assert(sizeof(piece) <= page);
		buffer.next = nullptr;
		buffer.buffer_size = page;
		buffer.data_size = sizeof(piece);
		buffer.data_offset = 0;
		const Result result = audoutAppendAudioOutBuffer(&buffer);
		*unused = R_SUCCEEDED(result);
		if (R_FAILED(result) && !told_) {
			told_ = true;
			(void)std::fprintf(stderr, "sound: the console does not take it: %#x\n", result);
		}
		/* So that the guest does not run away. */
		if (R_FAILED(result))
			svcSleepThread(10'000'000);
	}

private:
	std::byte *memory_{};
	AudioOutBuffer buffers_[buffer_count]{};
	bool used_[buffer_count]{};
	bool open_{}, started_{}, told_{};
};

} // namespace

std::unique_ptr<Speaker> open_speaker()
{
	auto console = std::make_unique<Console>();
	return console->open() ? std::move(console) : nullptr;
}

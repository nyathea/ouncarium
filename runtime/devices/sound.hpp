// SPDX-License-Identifier: GPL-2.0-or-later
/* A sound card for the guest: virtio-snd with two streams to play, as Android opens a
 * second one at times. No microphone. Players of videos take their time from it, so it
 * goes on in step with the clock even when nobody can hear it. */
#pragma once

#include "runtime/devices/virtio.hpp"

#include <array>
#include <condition_variable>
#include <deque>
#include <functional>
#include <thread>

namespace ouncarium::devices {

/* What the sound comes out of: 48,000 times a second a number for the left and one for the
 * right. All calls come from one thread. */
class Speaker {
public:
	/* It takes pieces of 10 ms. */
	static constexpr std::size_t piece_frames = 480;
	using Piece = std::array<std::int16_t, piece_frames * 2>;

	virtual ~Speaker() = default;
	/* How many pieces it has that are not over. */
	virtual unsigned waiting() = 0;
	/* Until one is over, or for some 10 ms. */
	virtual void wait() = 0;
	virtual void play(const Piece &piece) = 0;
};
/* Nothing when there is none. */
using OpenSpeaker = std::function<std::unique_ptr<Speaker>()>;

struct SoundUse final {
	unsigned pieces{};
	/* It ran out of sound while the guest was playing. */
	unsigned gaps{};
};

class Sound final : public Device {
public:
	/* `open` is called when something is played for the first time. */
	explicit Sound(OpenSpeaker open);
	~Sound() override;

	/* Since the last call. On any thread. */
	SoundUse take_use();

private:
	struct Sent final {
		Request request;
		std::size_t used{};
	};
	struct Stream final {
		bool ready{}, running{};
		std::uint32_t buffer{}, period{};
		std::deque<Sent> sent;
		/* Of the sound in those, what is not played. */
		std::size_t bytes{};
	};
	struct Done final {
		Request request;
		std::uint32_t latency{};
	};

	void handle(Request &&request) override;
	void run() override;
	void reset() override;
	void read_config(std::size_t offset, std::span<std::byte> bytes) override;

	void control(const Request &request);
	std::uint32_t set(std::uint32_t code, std::uint32_t id, const Request &request);
	void mix();
	/* Adds the stream's next piece, or what there is of it. */
	void add_to(std::array<std::int32_t, Speaker::piece_frames * 2> &sum, Stream &stream,
		std::uint32_t latency);

	const OpenSpeaker open_;
	std::mutex mutex_;
	std::condition_variable changed_;
	std::array<Stream, 2> streams_;
	std::vector<Done> done_;
	SoundUse use_;
	bool stopping_{};
	std::thread thread_;
};

} // namespace ouncarium::devices

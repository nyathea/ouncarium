// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/devices/sound.hpp"

#include "device/audio/protocol.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>

namespace ouncarium::devices {
namespace {

namespace protocol = uml::audio::protocol;
using protocol::Status;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr std::uint32_t stream_count = 2;
constexpr unsigned most_waiting = 4;
constexpr std::size_t piece_bytes = Speaker::piece_frames * protocol::frameBytes;

/* Nobody hears it, but it takes as long. */
class Silence final : public Speaker {
public:
	unsigned waiting() override
	{
		const auto left = end_ - Clock::now();
		return left <= 0ns ? 0 : static_cast<unsigned>((left + length - 1ns) / length);
	}
	void wait() override { std::this_thread::sleep_for(5ms); }
	void play(const Piece &) override { end_ = std::max(end_, Clock::now()) + length; }

private:
	static constexpr std::chrono::nanoseconds length = 10ms;
	Clock::time_point end_{};
};

template<typename Value>
bool load(const Request &request, Value &value)
{
	return request.read(0, std::as_writable_bytes(std::span{&value, 1})) == sizeof(value);
}

} // namespace

Sound::Sound(OpenSpeaker open)
	: Device{protocol::deviceId, protocol::queueCount, 1024, 0}, open_{std::move(open)},
	  thread_{[this] { mix(); }}
{
	/* The guest's empty buffers for events stay there. */
	set_handled(protocol::eventQueue, false);
	set_handled(protocol::receiveQueue, false);
}

Sound::~Sound()
{
	{
		const std::lock_guard lock{mutex_};
		stopping_ = true;
	}
	changed_.notify_one();
	thread_.join();
}

SoundUse Sound::take_use()
{
	const std::lock_guard lock{mutex_};
	return std::exchange(use_, {});
}

void Sound::read_config(std::size_t offset, std::span<std::byte> bytes)
{
	const protocol::Configuration config{.jacks = 0, .streams = stream_count, .channelMaps = 1,
		.controls = 0};
	const auto all = std::as_bytes(std::span{&config, 1});
	std::ranges::fill(bytes, std::byte{});
	if (offset < all.size())
		std::ranges::copy(all.subspan(offset, std::min(bytes.size(), all.size() - offset)),
			bytes.begin());
}

void Sound::reset()
{
	const std::lock_guard lock{mutex_};
	streams_ = {};
	done_.clear();
}

void Sound::run()
{
	std::vector<Done> done;
	{
		const std::lock_guard lock{mutex_};
		done.swap(done_);
	}
	for (const auto &one : done) {
		const protocol::PcmStatus status{Status::ok, one.latency};
		complete(one.request, one.request.write(0, std::as_bytes(std::span{&status, 1})));
	}
}

void Sound::handle(Request &&request)
{
	if (request.queue == protocol::controlQueue) {
		control(request);
		return;
	}
	protocol::PcmTransfer head{};
	if (!load(request, head) || head.streamId >= stream_count) {
		const protocol::PcmStatus status{Status::badMessage, 0};
		complete(request, request.write(0, std::as_bytes(std::span{&status, 1})));
		return;
	}
	{
		const std::lock_guard lock{mutex_};
		auto &stream = streams_[head.streamId];
		stream.bytes += request.input_bytes() - sizeof(head);
		stream.sent.push_back({std::move(request), 0});
	}
	changed_.notify_one();
}

void Sound::control(const Request &request)
{
	const auto answer = [&](Status status, std::span<const std::byte> more = {}) {
		auto written = request.write(0, std::as_bytes(std::span{&status, 1}));
		written += request.write(sizeof(status), more);
		complete(request, written);
	};
	protocol::Header head{};
	if (!load(request, head))
		return answer(Status::badMessage);
	using enum protocol::Request;
	const auto code = static_cast<protocol::Request>(head.code);
	if (code == pcmInfo) {
		protocol::QueryInfo asked{};
		if (!load(request, asked) || asked.size != sizeof(protocol::PcmInfo) ||
		    asked.startId > stream_count || asked.count > stream_count - asked.startId)
			return answer(Status::badMessage);
		std::vector<protocol::PcmInfo> all(asked.count);
		for (auto &one : all) {
			one.formats = std::uint64_t{1} << static_cast<unsigned>(protocol::PcmFormat::signed16);
			one.rates = std::uint64_t{1} << static_cast<unsigned>(protocol::PcmRate::rate48000);
			one.direction = protocol::Direction::output;
			one.minimumChannels = one.maximumChannels = protocol::channelCount;
		}
		return answer(Status::ok, std::as_bytes(std::span{all}));
	}
	if (code == channelMapInfo) {
		protocol::QueryInfo asked{};
		if (!load(request, asked) || asked.size != sizeof(protocol::ChannelMapInfo) ||
		    asked.startId != 0 || asked.count != 1)
			return answer(Status::badMessage);
		protocol::ChannelMapInfo map{};
		map.direction = protocol::Direction::output;
		map.channels = protocol::channelCount;
		map.positions[0] = static_cast<std::uint8_t>(protocol::ChannelPosition::frontLeft);
		map.positions[1] = static_cast<std::uint8_t>(protocol::ChannelPosition::frontRight);
		return answer(Status::ok, std::as_bytes(std::span{&map, 1}));
	}
	protocol::PcmHeader asked{};
	if (!load(request, asked) || asked.streamId >= stream_count)
		return answer(Status::badMessage);
	const auto status = static_cast<Status>(set(head.code, asked.streamId, request));
	/* A stream that is let go has nothing any more when the guest hears of it. */
	run();
	changed_.notify_one();
	answer(status);
}

std::uint32_t Sound::set(std::uint32_t code, std::uint32_t id, const Request &request)
{
	using enum protocol::Request;
	constexpr auto good = static_cast<std::uint32_t>(Status::ok);
	constexpr auto bad = static_cast<std::uint32_t>(Status::badMessage);
	const std::lock_guard lock{mutex_};
	auto &stream = streams_[id];
	switch (static_cast<protocol::Request>(code)) {
	case pcmSetParameters: {
		protocol::PcmSetParameters asked{};
		if (!load(request, asked) || asked.periodBytes == 0 || asked.periodBytes > asked.bufferBytes ||
		    asked.periodBytes % protocol::frameBytes != 0)
			return bad;
		if (asked.channels != protocol::channelCount || asked.format != protocol::PcmFormat::signed16 ||
		    asked.rate != protocol::PcmRate::rate48000)
			return static_cast<std::uint32_t>(Status::notSupported);
		if (stream.buffer != asked.bufferBytes || stream.period != asked.periodBytes)
			(void)std::fprintf(stderr, "sound: stream %u, %u ms in parts of %.1f ms\n", id,
				asked.bufferBytes / (protocol::sampleRate / 1000 * protocol::frameBytes),
				asked.periodBytes / (protocol::sampleRate / 1000.0 * protocol::frameBytes));
		stream.buffer = asked.bufferBytes;
		stream.period = asked.periodBytes;
		stream.ready = true;
		return good;
	}
	case pcmPrepare: return stream.ready ? good : bad;
	case pcmStart:
		if (!stream.ready)
			return bad;
		stream.running = true;
		return good;
	case pcmStop:
		stream.running = false;
		return good;
	case pcmRelease:
		stream.running = false;
		for (auto &one : stream.sent)
			done_.push_back({std::move(one.request), 0});
		stream.sent.clear();
		stream.bytes = 0;
		return good;
	default: return static_cast<std::uint32_t>(Status::notSupported);
	}
}

void Sound::add_to(std::array<std::int32_t, Speaker::piece_frames * 2> &sum, Stream &stream,
	std::uint32_t latency)
{
	std::array<std::int16_t, Speaker::piece_frames * 2> own{};
	const auto bytes = std::as_writable_bytes(std::span{own});
	for (std::size_t filled = 0; filled < bytes.size() && !stream.sent.empty();) {
		auto &one = stream.sent.front();
		constexpr std::size_t head = sizeof(protocol::PcmTransfer);
		const auto count = one.request.read(head + one.used, bytes.subspan(filled));
		filled += count;
		one.used += count;
		stream.bytes -= std::min(stream.bytes, count);
		if (head + one.used >= one.request.input_bytes()) {
			done_.push_back({std::move(one.request), latency});
			stream.sent.pop_front();
		}
	}
	for (std::size_t at = 0; at < own.size(); ++at)
		sum[at] += own[at];
}

void Sound::mix()
{
	std::unique_ptr<Speaker> speaker;
	const auto is_running = [this] { return std::ranges::any_of(streams_, &Stream::running); };
	bool dry = true;
	std::unique_lock lock{mutex_};
	for (;;) {
		if (stopping_)
			return;
		if (!is_running()) {
			dry = true;
			changed_.wait(lock, [&] { return stopping_ || is_running(); });
			continue;
		}
		lock.unlock();
		if (speaker == nullptr) {
			speaker = open_ ? open_() : nullptr;
			if (speaker == nullptr) {
				(void)std::fprintf(stderr, "sound: nothing can be heard\n");
				speaker = std::make_unique<Silence>();
			}
		}
		const auto waiting = speaker->waiting();
		if (waiting >= most_waiting) {
			speaker->wait();
			lock.lock();
			continue;
		}
		lock.lock();
		/* While there is sound left to play, the guest may still bring the rest. */
		const bool all = std::ranges::all_of(streams_, [](const Stream &one) {
			return !one.running || one.bytes >= piece_bytes;
		});
		const bool any = std::ranges::any_of(streams_, [](const Stream &one) {
			return one.running && one.bytes != 0;
		});
		if (!any || (!all && waiting > 1)) {
			if (!any && waiting == 0 && !std::exchange(dry, true))
				++use_.gaps;
			changed_.wait_for(lock, 2ms);
			continue;
		}
		dry = false;
		std::array<std::int32_t, Speaker::piece_frames * 2> sum{};
		for (auto &one : streams_)
			if (one.running)
				add_to(sum, one, static_cast<std::uint32_t>((waiting + 1) * piece_bytes));
		++use_.pieces;
		lock.unlock();
		Speaker::Piece piece;
		std::ranges::transform(sum, piece.begin(), [](std::int32_t one) {
			return static_cast<std::int16_t>(std::clamp(one, -32768, 32767));
		});
		speaker->play(piece);
		wake();
		lock.lock();
	}
}

} // namespace ouncarium::devices

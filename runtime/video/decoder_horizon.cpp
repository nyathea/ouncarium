// SPDX-License-Identifier: GPL-2.0-or-later
/* The console's own decoder, through libounce, with FFmpeg for what it does not take.
 * How it wants its input is KaiVideo's experience (https://github.com/mizuiroame/kaivideo, source/video.c). */
#include "runtime/video/decoder.hpp"

#include "platform/apple/h264_stream.hpp"
#include "platform/apple/vp9_stream.hpp"

#include <switch.h>
#include <switch2/video/decoder.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace ouncarium::video {
namespace {

namespace h264 = uml::platform::h264;
namespace vp9 = uml::platform::vp9;
using uml::platform::bitstream::splitAnnexB;
using Bytes = std::vector<std::uint8_t>;

/* It takes no H.264 or VP9 beyond this. */
constexpr unsigned largest_width = 1920, largest_height = 1088;
/* Each has some 100 MiB, and all of them share its speed. */
constexpr int most_at_once = 2;
/* Pictures that are decoded or wait to be shown. */
constexpr unsigned image_count = 6;
constexpr u64 millisecond = 1000000;
/* It takes nothing for this long, with room for pictures: it is stuck. */
constexpr u64 stuck_after = 3000 * millisecond;
/* The last pictures come within this. */
constexpr u64 last_within = 300 * millisecond;
/* Between two pictures, as far as it is told. It does not learn the guest's times, whose
 * order may be another; these only grow. They come back in whole microseconds. */
constexpr s64 step = 16667 * 1000;
/* It took enough packets for a picture, and there is none for this long. */
constexpr u64 silent_after = 1000 * millisecond;

std::atomic<int> open_now{0};

u64 nanoseconds() { return armTicksToNs(armGetSystemTick()); }

/* The images that the guest is done with. The decoder's thread gives them back. */
struct Images final {
	std::mutex mutex;
	std::vector<VideoFrame> returned;
	/* With the guest. */
	std::atomic<unsigned> out{0};
};

class ConsolePicture final : public Picture {
public:
	/* What is to be seen begins there. */
	ConsolePicture(std::shared_ptr<Images> images, const VideoFrame &frame, unsigned left, unsigned top)
		: images_{std::move(images)}, frame_{frame}, left_{left}, top_{top}
	{
		++images_->out;
	}
	~ConsolePicture() override
	{
		{
			const std::lock_guard lock{images_->mutex};
			images_->returned.push_back(frame_);
		}
		--images_->out;
	}

	void read(unsigned part, unsigned row, std::span<std::byte> bytes) const override
	{
		std::memcpy(bytes.data(), frame_.planes[part] +
			static_cast<std::size_t>(row + (part == 0 ? top_ : top_ / 2)) * frame_.pitches[part] +
			left_, bytes.size());
	}

private:
	const std::shared_ptr<Images> images_;
	const VideoFrame frame_;
	const unsigned left_, top_;
};

class Console final {
public:
	explicit Console(const Decoder::Needs &needs) : needs_{needs} {}
	~Console() { close(); }

	bool decode(const Packet &packet);
	bool end();
	void forget();
	bool poll();
	void close();
	/* It takes packets, and nothing comes of them. */
	[[nodiscard]] bool is_silent() const;
	/* What H.264 needs before its first picture. */
	[[nodiscard]] Bytes start_of_stream() const;

private:
	struct Sent final {
		s64 time{};
		std::uint64_t timestamp{};
		u64 when{};
		unsigned width{};
		unsigned height{};
	};
	struct Sample final {
		Bytes bytes;
		std::uint64_t timestamp{};
		Format format;
	};

	bool open(const Format &format);
	bool decode_h264(const Packet &packet);
	bool decode_vp9(const Packet &packet);
	bool put(Sample &&sample);
	bool submit(const Sample &sample, bool last);
	/* Shows what is ready. Returns how many there were. */
	unsigned collect(u64 wait);
	void give_back();
	void wait_for_images();
	void start_anew();

	const Decoder::Needs needs_;
	const std::shared_ptr<Images> images_{std::make_shared<Images>()};
	VideoDecoder decoder_{};
	bool open_{};
	Format format_;
	unsigned left_{}, top_{};
	/* H.264's descriptions of the pictures, each after a start code: those of the
	 * stream first, in order. */
	std::map<unsigned, Bytes> sets_;
	bool stream_changed_{};
	/* What came without a picture. */
	Bytes loose_;
	/* The last one has to be known as such when it is sent. */
	std::optional<Sample> kept_;
	std::deque<Sent> sent_;
	s64 time_{};
	/* Of the first after the start or a jump. Older ones may still come out. */
	s64 first_time_{};
	bool ended_{};
	u64 last_change_{};
	/* Since the start or a jump. */
	unsigned new_packets_{}, new_pictures_{};
	/* For the log. */
	unsigned packets_{}, pictures_{}, errors_{}, unknown_{};
	u64 waited_{}, longest_{};
};

Bytes Console::start_of_stream() const
{
	Bytes bytes;
	for (const auto &[key, unit] : sets_)
		bytes.insert(bytes.end(), unit.begin(), unit.end());
	return bytes;
}

Bytes without_cropping(std::span<const std::uint8_t> bytes);

bool Console::open(const Format &format)
{
	if (open_now.fetch_add(1) >= most_at_once) {
		--open_now;
		(void)std::fprintf(stderr, "video: the console's decoder is busy with %d videos\n",
			most_at_once);
		return false;
	}
	const bool is_h264 = needs_.codec == Codec::h264;
	const auto start = without_cropping(start_of_stream());
	/* H.264's pictures are made of squares of 16; told less, it runs out of memory for
	 * those that others are made from, and stops. */
	const auto whole = [is_h264](unsigned size) { return is_h264 ? (size + 15) / 16 * 16 : size; };
	unsigned width = whole(format.width), height = whole(format.height);
	left_ = top_ = 0;
	if (const auto set = sets_.begin(); is_h264 && set != sets_.end() && set->first < 256)
		if (const auto sps = h264::parseSps(std::span{set->second}.subspan(4))) {
			width = sps->width();
			height = sps->height();
			left_ = sps->window.left;
			top_ = sps->window.top;
		}
	VideoDecoderConfig config{};
	config.codec = is_h264 ? ViddecCodec_H264 : ViddecCodec_Vp9;
	config.width = width;
	config.height = height;
	config.image_count = image_count;
	config.max_sample_size = 8U << 20U;
	config.codec_config = is_h264 ? start.data() : nullptr;
	config.codec_config_size = is_h264 ? start.size() : 0;
	const auto begin = nanoseconds();
	Result result{};
	/* The rate of a video is not known here. All that decode at the same time share
	 * what the decoder can do. */
	for (const u32 rate : {60U, 30U}) {
		config.frame_rate = rate;
		result = videoDecoderCreate(&decoder_, &config);
		if (R_SUCCEEDED(result))
			break;
	}
	const auto spent = static_cast<double>(nanoseconds() - begin) / 1e6;
	if (R_FAILED(result)) {
		--open_now;
		(void)std::fprintf(stderr, "video: the console's decoder refuses %s of %ux%u: %#x, after %.0f ms\n",
			name_of(needs_.codec), format.width, format.height, result, spent);
		return false;
	}
	(void)std::fprintf(stderr, "video: %s of %ux%u with the console's decoder, for %u pictures per "
		"second, ready after %.0f ms\n", name_of(needs_.codec), format.width, format.height,
		config.frame_rate, spent);
	open_ = true;
	format_ = format;
	stream_changed_ = false;
	packets_ = pictures_ = errors_ = unknown_ = 0;
	waited_ = longest_ = 0;
	start_anew();
	return true;
}

void Console::start_anew()
{
	kept_.reset();
	sent_.clear();
	ended_ = false;
	first_time_ = time_ + step;
	new_packets_ = new_pictures_ = 0;
	last_change_ = nanoseconds();
}

void Console::close()
{
	if (!open_)
		return;
	wait_for_images();
	kept_.reset();
	sent_.clear();
	const auto begin = nanoseconds();
	videoDecoderClose(&decoder_);
	const auto spent = static_cast<double>(nanoseconds() - begin) / 1e6;
	open_ = false;
	--open_now;
	(void)std::fprintf(stderr, "video: the console's decoder made %u pictures of %u packets, each in "
		"%.1f ms, the longest %.0f; %u errors, %u not shown; closed in %.0f ms\n", pictures_, packets_,
		pictures_ == 0 ? 0 : static_cast<double>(waited_) / pictures_ / 1e6,
		static_cast<double>(longest_) / 1e6, errors_, unknown_, spent);
}

/* The console's decoder shows the part of a picture that the stream wants seen, and makes it
 * as large as the whole: 1080 rows become 1088, by way of RGB. That blurs it and changes its
 * colours. Without the wish it hands out the picture as it is, and the part is cut out here. */
Bytes without_cropping(std::span<const std::uint8_t> bytes)
{
	Bytes result;
	result.reserve(bytes.size() + 16);
	for (const auto unit : splitAnnexB(bytes)) {
		constexpr std::uint8_t start[] = {0, 0, 0, 1};
		result.insert(result.end(), std::begin(start), std::end(start));
		if (h264::nalType(unit) == h264::nalSps)
			if (const auto whole = h264::withoutCropping(unit)) {
				result.insert(result.end(), whole->begin(), whole->end());
				continue;
			}
		result.insert(result.end(), unit.begin(), unit.end());
	}
	return result;
}

void Console::give_back()
{
	std::vector<VideoFrame> returned;
	{
		const std::lock_guard lock{images_->mutex};
		returned.swap(images_->returned);
	}
	for (auto &frame : returned)
		videoDecoderReleaseFrame(&decoder_, &frame);
}

/* Before what they are part of changes. The guest takes them, or lets go of them. */
void Console::wait_for_images()
{
	while (images_->out != 0)
		svcSleepThread(static_cast<s64>(millisecond));
	give_back();
}

unsigned Console::collect(u64 wait)
{
	unsigned count = 0;
	for (;; ++count) {
		give_back();
		VideoFrame frame;
		const auto result = videoDecoderGetFrame(&decoder_, &frame, count == 0 ? wait : 0);
		if (result == KERNELRESULT(TimedOut))
			break;
		last_change_ = nanoseconds();
		if (R_FAILED(result)) {
			if (errors_++ == 0)
				(void)std::fprintf(stderr, "video: the console's decoder has a picture with an "
					"error: %#x\n", result);
			break;
		}
		ended_ = ended_ || frame.end_of_stream;
		const auto found = std::ranges::find(sent_, frame.timestamp_ns, &Sent::time);
		if (frame.timestamp_ns < first_time_ || found == sent_.end() || needs_.interrupted) {
			/* A few are from before a jump. The end is the last picture once more. */
			if (!frame.end_of_stream && unknown_++ == 0)
				(void)std::fprintf(stderr, "video: a picture of %lld ns is not shown; the first "
					"wanted has %lld\n", static_cast<long long>(frame.timestamp_ns),
					static_cast<long long>(first_time_));
			videoDecoderReleaseFrame(&decoder_, &frame);
			continue;
		}
		auto picture = std::make_unique<ConsolePicture>(images_, frame, left_, top_);
		picture->width = std::min(found->width, frame.width - std::min(frame.width, left_));
		picture->height = std::min(found->height, frame.height - std::min(frame.height, top_));
		if (pictures_ == 0)
			(void)std::fprintf(stderr, "video: its pictures have %ux%u, and %ux%u of it from %u, %u are shown\n",
				frame.width, frame.height, picture->width, picture->height, left_, top_);
		picture->timestamp = found->timestamp;
		const auto took = last_change_ - found->when;
		waited_ += took;
		longest_ = std::max(longest_, took);
		sent_.erase(found);
		++pictures_;
		++new_pictures_;
		needs_.show(std::move(picture));
	}
	return count;
}

bool Console::submit(const Sample &sample, bool last)
{
	time_ += step;
	sent_.push_back({time_, sample.timestamp, nanoseconds(), sample.format.width,
		sample.format.height});
	/* Some are never seen. */
	if (sent_.size() > 64)
		sent_.pop_front();
	last_change_ = nanoseconds();
	while (!needs_.interrupted) {
		(void)collect(0);
		const auto result = videoDecoderSubmit(&decoder_, sample.bytes.data(), sample.bytes.size(),
			time_, last, 2 * millisecond);
		if (R_SUCCEEDED(result)) {
			++packets_;
			++new_packets_;
			return true;
		}
		if (result != KERNELRESULT(TimedOut) && result != VIDDEC_RESULT_SUBMIT_BUSY) {
			(void)std::fprintf(stderr, "video: the console's decoder does not take packet %u: %#x\n",
				packets_, result);
			return false;
		}
		/* While the guest has the pictures, it has a reason. */
		if (images_->out != 0)
			last_change_ = nanoseconds();
		if (nanoseconds() - last_change_ > stuck_after) {
			(void)std::fprintf(stderr, "video: the console's decoder is stuck at packet %u\n",
				packets_);
			return false;
		}
	}
	return true;
}

bool Console::is_silent() const
{
	return open_ && new_pictures_ == 0 && new_packets_ > format_.reorder + 2 &&
		nanoseconds() - last_change_ > silent_after;
}

bool Console::put(Sample &&sample)
{
	const auto before = std::exchange(kept_, std::move(sample));
	return !before || submit(*before, false);
}

bool Console::decode(const Packet &packet)
{
	return needs_.codec == Codec::h264 ? decode_h264(packet) : decode_vp9(packet);
}

bool Console::decode_h264(const Packet &packet)
{
	bool picture = false, key = false, described = false;
	for (const auto unit : splitAnnexB(packet.bytes)) {
		const auto type = h264::nalType(unit);
		std::optional<unsigned> number;
		if (type == h264::nalSps) {
			if (const auto sps = h264::parseSps(unit))
				number = sps->id;
			described = true;
		} else if (type == h264::nalPps) {
			if (const auto pps = h264::parsePps(unit))
				number = 256 + pps->id;
		}
		if (number) {
			Bytes whole{0, 0, 0, 1};
			whole.insert(whole.end(), unit.begin(), unit.end());
			auto &set = sets_[*number];
			if (set != whole) {
				stream_changed_ = stream_changed_ || type == h264::nalSps;
				set = std::move(whole);
			}
		}
		picture = picture || h264::isPicture(type);
		key = key || type == h264::nalIdr;
	}
	if (!picture) {
		loose_.insert(loose_.end(), packet.bytes.begin(), packet.bytes.end());
		return true;
	}
	if (open_ && (stream_changed_ || packet.format != format_)) {
		if (!end())
			return false;
		close();
	}
	if (!open_ && !open(packet.format))
		return false;
	Sample sample{.bytes = {}, .timestamp = packet.timestamp, .format = packet.format};
	/* After a jump, too, it wants to know what the pictures are like. */
	if (key && !described)
		sample.bytes = start_of_stream();
	else
		sample.bytes = std::move(loose_);
	loose_.clear();
	sample.bytes.insert(sample.bytes.end(), packet.bytes.begin(), packet.bytes.end());
	if (key || described)
		sample.bytes = without_cropping(sample.bytes);
	return put(std::move(sample));
}

bool Console::decode_vp9(const Packet &packet)
{
	const auto parsed = vp9::parsePacket(packet.bytes);
	if (!parsed)
		return true;
	const bool key = !parsed->frames.empty() && parsed->frames.front().key;
	if (open_ && key && packet.format != format_) {
		if (!end())
			return false;
		close();
	}
	if (!open_ && !open(packet.format))
		return false;
	/* It wants each one of a group by itself. */
	for (const auto frame : parsed->data)
		if (!put({.bytes = {frame.begin(), frame.end()}, .timestamp = packet.timestamp,
			    .format = packet.format}))
			return false;
	return true;
}

bool Console::end()
{
	if (!open_ || !kept_)
		return true;
	if (!submit(*std::exchange(kept_, std::nullopt), true))
		return false;
	while (!ended_ && !needs_.interrupted && nanoseconds() - last_change_ < last_within) {
		(void)collect(5 * millisecond);
		/* There may be no room for them. */
		if (images_->out > 2) {
			last_change_ = nanoseconds();
			svcSleepThread(static_cast<s64>(millisecond));
		}
	}
	if (new_pictures_ == 0 && !needs_.interrupted) {
		(void)std::fprintf(stderr, "video: the console's decoder has no picture of %u packets\n",
			new_packets_);
		return false;
	}
	close();
	return true;
}

/* With a new decoder each time, which is there after 6 to 14 ms. After a flush, the
 * console's versions 22 to 25 lost the first picture or showed what was in its image before. */
void Console::forget()
{
	loose_.clear();
	close();
}

bool Console::poll()
{
	if (!open_ || sent_.empty())
		return false;
	const auto idle = nanoseconds() - last_change_;
	const bool active = idle < 200 * millisecond;
	const auto wait = (active ? 4 : 20) * millisecond;
	const auto begin = nanoseconds();
	if (collect(wait) != 0)
		return true;
	/* It does not wait when it has no image at all. */
	if (const auto spent = nanoseconds() - begin; spent < wait / 2)
		svcSleepThread(static_cast<s64>(wait - spent));
	/* The guest may let it have an image again. */
	return active || images_->out != 0 || (new_pictures_ == 0 && idle < 2 * silent_after);
}

/* The console's while it can, and else FFmpeg's. */
class Both final : public Decoder {
public:
	explicit Both(const Needs &needs) : needs_{needs},
		console_{{.codec = needs.codec,
			.show = [this](std::unique_ptr<Picture> picture) {
				shown_.push_back(picture->timestamp);
				needs_.show(std::move(picture));
			},
			.interrupted = needs.interrupted}}
	{
	}

	bool decode(const Packet &packet) override
	{
		const auto &format = packet.format;
		const bool fits = !refused_ && needs_.codec != Codec::hevc && format.bits == 8 &&
			format.usual_colours && format.width <= largest_width && format.height <= largest_height;
		if (fits) {
			if (software_ != nullptr) {
				(void)software_->end();
				software_ = nullptr;
			}
			remember(packet);
			if (console_.decode(packet))
				return true;
			return give_up(format);
		}
		if (software_ == nullptr) {
			(void)console_.end();
			if (!begin_software(format))
				return false;
		}
		return software_->decode(packet);
	}
	bool end() override
	{
		if (software_ != nullptr)
			return software_->end();
		if (console_.end()) {
			remember_nothing();
			return true;
		}
		return give_up(since_key_.empty() ? Format{} : since_key_.back().format) && software_->end();
	}
	void forget() override
	{
		remember_nothing();
		if (software_ != nullptr)
			software_->forget();
		else
			console_.forget();
	}
	bool poll() override
	{
		if (software_ != nullptr)
			return false;
		if (!console_.is_silent())
			return console_.poll();
		(void)std::fprintf(stderr, "video: the console's decoder makes no pictures\n");
		(void)give_up(since_key_.empty() ? Format{} : since_key_.back().format);
		return false;
	}
	[[nodiscard]] bool by_hardware() const override { return software_ == nullptr; }

private:
	/* A video goes on in the other decoder from its last whole picture, or the one before:
	 * the decoder may still have some of those in between. */
	void remember(const Packet &packet)
	{
		constexpr std::size_t most = 16U << 20U;
		if (is_whole(packet)) {
			/* Without a picture all of it is still wanted. */
			if (!shown_.empty()) {
				const auto old = since_key_.begin() + static_cast<std::ptrdiff_t>(last_key_);
				for (auto one = since_key_.begin(); one != old; ++one) {
					remembered_ -= one->bytes.size();
					std::erase(shown_, one->timestamp);
				}
				since_key_.erase(since_key_.begin(), old);
			}
			last_key_ = since_key_.size();
		} else if (since_key_.empty()) {
			return;
		}
		if ((remembered_ += packet.bytes.size()) > most)
			remember_nothing();
		else
			since_key_.push_back(packet);
	}
	void remember_nothing()
	{
		since_key_.clear();
		shown_.clear();
		remembered_ = last_key_ = 0;
	}
	[[nodiscard]] bool is_whole(const Packet &packet) const
	{
		if (needs_.codec == Codec::h264)
			return std::ranges::any_of(splitAnnexB(packet.bytes),
				[](auto unit) { return h264::nalType(unit) == h264::nalIdr; });
		const auto parsed = vp9::parsePacket(packet.bytes);
		return parsed && !parsed->frames.empty() && parsed->frames.front().key;
	}
	bool give_up(const Format &format)
	{
		refused_ = true;
		console_.forget();
		return begin_software(format) && again();
	}
	bool begin_software(const Format &format)
	{
		console_.close();
		software_ = make_software_decoder({.codec = needs_.codec,
			.show = [this](std::unique_ptr<Picture> picture) {
				if (const auto found = std::ranges::find(shown_, picture->timestamp);
				    found != shown_.end())
					shown_.erase(found);
				else
					needs_.show(std::move(picture));
			},
			.interrupted = needs_.interrupted});
		if (software_ == nullptr)
			return false;
		(void)std::fprintf(stderr, "video: %s of %ux%u, %u bits, with FFmpeg\n", name_of(needs_.codec),
			format.width, format.height, format.bits);
		if (needs_.codec == Codec::h264)
			if (auto start = console_.start_of_stream(); !start.empty())
				return software_->decode({.bytes = std::move(start), .timestamp = 0, .format = format});
		return true;
	}
	bool again()
	{
		for (const auto &packet : std::exchange(since_key_, {}))
			if (needs_.interrupted || !software_->decode(packet))
				break;
		return true;
	}

	const Needs needs_;
	std::vector<Packet> since_key_;
	std::size_t remembered_{};
	std::size_t last_key_{};
	/* Of those, the ones that were pictures already. */
	std::vector<std::uint64_t> shown_;
	Console console_;
	std::unique_ptr<Decoder> software_;
	bool refused_{};
};

} // namespace

std::unique_ptr<Decoder> make_decoder(const Decoder::Needs &needs)
{
	return std::make_unique<Both>(needs);
}

} // namespace ouncarium::video

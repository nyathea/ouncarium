// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/video/check.hpp"

#include "runtime/video/headers.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <utility>
#include <vector>

namespace ouncarium::video {
namespace {

struct Seen final {
	std::uint64_t timestamp{};
	unsigned width{}, height{};
	/* As they were, and 20 ms later if they were not right. */
	std::vector<std::uint8_t> pixels, later;
};

using Pixels = std::vector<std::uint8_t>;

/* The luma's rows, and then those of both colours. */
Pixels pixels_of(const Picture &picture)
{
	const std::size_t wide = (picture.width + 1) / 2 * 2, rows = picture.height + (picture.height + 1) / 2;
	Pixels pixels(wide * rows);
	for (unsigned part = 0, at = 0; part < 2; ++part)
		for (unsigned y = 0; y < (part == 0 ? picture.height : (picture.height + 1) / 2); ++y, ++at)
			picture.read(part, y, std::as_writable_bytes(std::span{pixels}.subspan(at * wide, wide)));
	return pixels;
}

struct Difference final {
	unsigned most{};
	double mean{};
	std::size_t count{}, first{}, last{};
};

Difference difference(std::span<const std::uint8_t> one, std::span<const std::uint8_t> other)
{
	Difference result;
	std::uint64_t sum = 0;
	for (std::size_t at = 0; at < std::min(one.size(), other.size()); ++at) {
		const auto by = static_cast<unsigned>(one[at] > other[at] ? one[at] - other[at] : other[at] - one[at]);
		if (by == 0)
			continue;
		if (result.count++ == 0)
			result.first = at;
		result.last = at;
		result.most = std::max(result.most, by);
		sum += by;
	}
	result.mean = one.empty() ? 0 : static_cast<double>(sum) / static_cast<double>(one.size());
	return result;
}

} // namespace

bool check(Codec codec, std::span<const std::uint8_t> clip,
	const std::function<void(const char *)> &say)
{
	const auto tell = [&say]<typename... Values>(const char *text, Values... values) {
		char line[320];
		(void)std::snprintf(line, sizeof(line), text, values...);
		say(line);
	};
	Headers headers{codec};
	std::vector<Packet> packets;
	while (clip.size() > 4) {
		std::uint32_t size{};
		std::memcpy(&size, clip.data(), sizeof(size));
		clip = clip.subspan(4);
		if (size > clip.size())
			break;
		Packet packet{.bytes = {clip.begin(), clip.begin() + size}, .timestamp = packets.size() + 1,
			.format = {}};
		packet.format = headers.read(packet.bytes);
		packets.push_back(std::move(packet));
		clip = clip.subspan(size);
	}
	const std::atomic<bool> interrupted{false};
	std::vector<Seen> seen, expected;
	const Decoder::Needs needs{.codec = codec,
		.show = [&](std::unique_ptr<Picture> picture) {
			Seen one{picture->timestamp, picture->width, picture->height, pixels_of(*picture), {}};
			const auto at = seen.size();
			if (at < expected.size() && expected[at].pixels != one.pixels) {
				std::this_thread::sleep_for(std::chrono::milliseconds{20});
				one.later = pixels_of(*picture);
			}
			seen.push_back(std::move(one));
		},
		.interrupted = interrupted};
	double seconds = 0;
	const auto run = [&](Decoder &decoder) {
		seen.clear();
		const auto start = std::chrono::steady_clock::now();
		bool good = true;
		for (const auto &packet : packets)
			good = good && decoder.decode(packet);
		good = good && decoder.end();
		seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		return good;
	};
	/* Parts, and a jump back to the start after each: nothing of them may come later, and
	 * nothing may be missing. First as fast as it goes, then as a player does it. */
	const auto jump = [&](Decoder &decoder) {
		constexpr std::size_t part = 12, jumps = 4;
		bool good = true;
		for (std::size_t count = 0; count < jumps; ++count) {
			for (std::size_t at = 0; at < std::min(part + count, packets.size()); ++at) {
				good = good && decoder.decode(packets[at]);
				if (count % 2 != 0)
					(void)decoder.poll();
			}
			decoder.forget();
		}
		return good;
	};
	const auto software = make_software_decoder(needs), own = make_decoder(needs);
	if (software == nullptr || own == nullptr || packets.empty()) {
		tell("video: %s: there is no decoder, or no clip", name_of(codec));
		return false;
	}
	bool good = run(*software);
	const double software_seconds = seconds;
	expected = std::exchange(seen, {});
	if (!good || expected.size() != packets.size()) {
		tell("video: %s: FFmpeg does not decode the clip", name_of(codec));
		return false;
	}
	const auto compare = [&](const char *when, bool decoded) {
		std::size_t wrong = 0, late = 0, slightly = 0, told = 0, order = 0;
		for (std::size_t at = 0; at < seen.size(); ++at) {
			const auto &one = seen[at];
			if (at >= expected.size()) {
				++order;
				continue;
			}
			const auto &right = expected[at];
			if (one.timestamp != right.timestamp && order++ == 0)
				tell("video: picture %zu says it is packet %llu, not %llu; its pixels are %s", at + 1,
					static_cast<unsigned long long>(one.timestamp),
					static_cast<unsigned long long>(right.timestamp),
					one.pixels == right.pixels ? "right" : "other");
			if (one.pixels == right.pixels)
				continue;
			if (one.width != right.width || one.height != right.height) {
				++wrong;
				if (told++ < 3)
					tell("video: picture %zu has %ux%u, not %ux%u", at + 1, one.width, one.height,
						right.width, right.height);
				continue;
			}
			const auto by = difference(right.pixels, one.pixels);
			const std::size_t wide = (one.width + 1) / 2 * 2, luma = wide * one.height;
			const auto light = difference(std::span{right.pixels}.first(luma), std::span{one.pixels}.first(luma));
			const auto colours = difference(std::span{right.pixels}.subspan(luma),
				std::span{one.pixels}.subspan(luma));
			/* Nobody sees that: the console's decoder smooths the colours' edges a little. */
			if (light.most <= 4 && colours.mean < 1)
				++slightly;
			else
				++wrong;
			late += one.later == right.pixels ? 1U : 0U;
			if (told++ >= 3)
				continue;
			/* Which one it is most like. */
			std::size_t like = 0;
			double least = 1e9;
			for (std::size_t other = 0; other < expected.size(); ++other)
				if (const double mean = difference(expected[other].pixels, one.pixels).mean; mean < least) {
					least = mean;
					like = other + 1;
				}
			tell("video: picture %zu: %.2f%% of it is other, by %.2f on average; light %u at most, colours %u; "
				"rows %zu to %zu of %zu, first in column %zu",
				at + 1, 100.0 * static_cast<double>(by.count) / static_cast<double>(right.pixels.size()),
				by.mean, light.most, colours.most, by.first / wide, by.last / wide,
				right.pixels.size() / wide, by.first % wide);
			tell("video:   most like picture %zu, %.2f from it; 20 ms later %s; starts %u %u %u %u, should %u %u %u %u",
				like, least, one.later == right.pixels ? "right" : one.later == one.pixels ? "the same" : "other again",
				one.pixels[0], one.pixels[1], one.pixels[2], one.pixels[3], right.pixels[0], right.pixels[1],
				right.pixels[2], right.pixels[3]);
		}
		const bool all = decoded && wrong == 0 && order == 0 && seen.size() == expected.size();
		tell("video: %s, %s: %zu of %zu pictures by %s, %.1f ms each; FFmpeg %.1f ms each; %zu wrong (%zu right "
			"20 ms later), %zu slightly other, %zu with the wrong time: %s", name_of(codec), when, seen.size(), expected.size(),
			own->by_hardware() ? "the console's decoder" : "FFmpeg", seconds * 1000 / static_cast<double>(packets.size()),
			software_seconds * 1000 / static_cast<double>(packets.size()), wrong, late, slightly, order,
			!all ? "WRONG" : own->by_hardware() ? "right" : "right, but WITHOUT the console's decoder");
		return all;
	};
	good = compare("from the start", run(*own));
	const bool jumped = jump(*own);
	good = compare("after jumps", run(*own) && jumped) && good;
	return good;
}

} // namespace ouncarium::video

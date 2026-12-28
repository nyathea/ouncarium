// SPDX-License-Identifier: GPL-2.0-or-later
/* Decodes the videos of the guest: with the console's decoder where that can do it
 * (runtime/video/decoder_horizon.cpp), and else with FFmpeg on the CPU, which is still
 * many times faster than the guest's own decoders in the engine. */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

namespace ouncarium::video {

enum class Codec { h264, hevc, vp9 };
[[nodiscard]] const char *name_of(Codec codec) noexcept;

/* What the stream says about its pictures. */
struct Format final {
	/* What is to be seen of them; 0 before it is known. */
	unsigned width{};
	unsigned height{};
	unsigned bits{8};
	/* Colours in half the width and height, as nearly all videos have them. */
	bool usual_colours{true};
	/* How many pictures may come between one and its turn to be shown. */
	unsigned reorder{};

	bool operator==(const Format &) const = default;
};

/* One coded picture, or what comes before the first. */
struct Packet final {
	std::vector<std::uint8_t> bytes;
	/* The guest's, which the picture gets. */
	std::uint64_t timestamp{};
	/* Of the picture in it. */
	Format format;
};

/* A decoded picture. It ends on any thread. */
class Picture {
public:
	Picture() = default;
	virtual ~Picture() = default;
	Picture(const Picture &) = delete;
	Picture &operator=(const Picture &) = delete;

	unsigned width{};
	unsigned height{};
	std::uint64_t timestamp{};
	/* A row of brightness (part 0, `width` bytes), or of colours for two rows (part 1,
	 * a byte of blue and one of red for each two pixels). */
	virtual void read(unsigned part, unsigned row, std::span<std::byte> bytes) const = 0;
};

/* All of it is used on one thread, which may wait in it. */
class Decoder {
public:
	/* Takes the pictures, in the order to show them. */
	using Show = std::function<void(std::unique_ptr<Picture>)>;
	struct Needs final {
		Codec codec{};
		Show show;
		/* True when nobody wants the rest: every call returns soon then. */
		const std::atomic<bool> &interrupted;
	};

	Decoder() = default;
	/* After the last of its pictures. */
	virtual ~Decoder() = default;
	Decoder(const Decoder &) = delete;
	Decoder &operator=(const Decoder &) = delete;

	/* False when this decoder cannot go on. */
	virtual bool decode(const Packet &packet) = 0;
	/* Shows whatever is left. What comes next begins anew. */
	virtual bool end() = 0;
	/* Drops whatever is left. */
	virtual void forget() = 0;
	/* Shows what got ready meanwhile, and may wait a moment for it. False when nothing
	 * will come without another packet. */
	virtual bool poll() { return false; }
	/* Whether it is the host's own and not FFmpeg. */
	[[nodiscard]] virtual bool by_hardware() const { return false; }
};
using MakeDecoder = std::function<std::unique_ptr<Decoder>(const Decoder::Needs &)>;

/* FFmpeg's. */
[[nodiscard]] std::unique_ptr<Decoder> make_software_decoder(const Decoder::Needs &needs);
/* The best of this host. */
[[nodiscard]] std::unique_ptr<Decoder> make_decoder(const Decoder::Needs &needs);

} // namespace ouncarium::video

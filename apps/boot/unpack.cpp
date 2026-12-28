// SPDX-License-Identifier: GPL-2.0-or-later
#include "unpack.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

#include <zlib.h>

extern "C" {
#include "third_party/xz/xz.h"
}

namespace {

constexpr std::size_t buffer_bytes = std::size_t{1} << 20;
/* What xz -9 needs. */
constexpr std::uint32_t largest_dictionary = std::uint32_t{64} << 20;

std::uint64_t octal(const unsigned char *text, std::size_t length)
{
	std::uint64_t value = 0;
	for (std::size_t index = 0; index < length; ++index)
		if (text[index] >= '0' && text[index] <= '7')
			value = value * 8 + (text[index] - '0');
	return value;
}

} // namespace

struct TarGz::Stream final {
	z_stream z{};
};

TarGz::TarGz(Choose choose)
	: stream_{std::make_unique<Stream>()}, buffer_(buffer_bytes), choose_{std::move(choose)}
{
	/* With a gzip header. */
	(void)inflateInit2(&stream_->z, 15 + 16);
}

TarGz::~TarGz()
{
	(void)inflateEnd(&stream_->z);
}

bool TarGz::add(const unsigned char *data, std::size_t bytes)
{
	z_stream &z = stream_->z;
	z.next_in = const_cast<unsigned char *>(data);
	z.avail_in = static_cast<uInt>(bytes);
	for (;;) {
		z.next_out = buffer_.data();
		z.avail_out = static_cast<uInt>(buffer_.size());
		const int result = inflate(&z, Z_NO_FLUSH);
		if (result != Z_OK && result != Z_STREAM_END && result != Z_BUF_ERROR)
			return false;
		if (!add_unpacked(buffer_.data(), buffer_.size() - z.avail_out))
			return false;
		if (result == Z_STREAM_END || z.avail_out != 0)
			return true;
	}
}

bool TarGz::add_unpacked(const unsigned char *data, std::size_t bytes)
{
	while (bytes > 0) {
		std::size_t now;
		if (left_ > 0) {
			now = static_cast<std::size_t>(std::min<std::uint64_t>(left_, bytes));
			if (sink_ && !sink_(data, now))
				return false;
			left_ -= now;
		} else if (padding_ > 0) {
			now = static_cast<std::size_t>(std::min<std::uint64_t>(padding_, bytes));
			padding_ -= now;
		} else {
			now = std::min(sizeof(header_) - in_header_, bytes);
			std::memcpy(header_ + in_header_, data, now);
			in_header_ += now;
			if (in_header_ == sizeof(header_)) {
				in_header_ = 0;
				sink_ = {};
				/* The archive ends with zeros. */
				if (header_[0] != 0) {
					if (std::memcmp(header_ + 257, "ustar", 5) != 0)
						return false;
					const auto *const name = reinterpret_cast<const char *>(header_);
					left_ = octal(header_ + 124, 12);
					padding_ = (512 - left_ % 512) % 512;
					if (header_[156] == '0' || header_[156] == 0)
						sink_ = choose_({name, strnlen(name, 100)}, left_);
				}
			}
		}
		data += now;
		bytes -= now;
	}
	return true;
}

Xz::Xz(Sink sink) : buffer_(buffer_bytes), sink_{std::move(sink)}
{
	xz_crc32_init();
	decoder_ = xz_dec_init(XZ_DYNALLOC, largest_dictionary);
}

Xz::~Xz()
{
	xz_dec_end(decoder_);
}

bool Xz::add(const unsigned char *data, std::size_t bytes)
{
	if (decoder_ == nullptr)
		return false;
	xz_buf buffer{.in = data, .in_pos = 0, .in_size = bytes, .out = buffer_.data(),
		.out_pos = 0, .out_size = buffer_.size()};
	for (;;) {
		const auto result = xz_dec_run(decoder_, &buffer);
		if (result != XZ_OK && result != XZ_STREAM_END && result != XZ_UNSUPPORTED_CHECK)
			return false;
		const bool was_full = buffer.out_pos == buffer.out_size;
		if (buffer.out_pos > 0 && !sink_(buffer_.data(), buffer.out_pos))
			return false;
		buffer.out_pos = 0;
		if (result == XZ_STREAM_END || (buffer.in_pos == buffer.in_size && !was_full))
			return true;
	}
}

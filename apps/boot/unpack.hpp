// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

/* Gets the next bytes of something. False when it does not want more of them. */
using Sink = std::function<bool(const unsigned char *data, std::size_t bytes)>;

/* Unpacks a .tar.gz while it comes in. */
class TarGz final {
public:
	/* Is asked about each file. An empty answer skips it. */
	using Choose = std::function<Sink(std::string_view name, std::uint64_t bytes)>;
	explicit TarGz(Choose choose);
	~TarGz();
	TarGz(const TarGz &) = delete;
	TarGz &operator=(const TarGz &) = delete;

	/* False when the archive is damaged, or a sink refused. */
	bool add(const unsigned char *data, std::size_t bytes);

private:
	bool add_unpacked(const unsigned char *data, std::size_t bytes);

	struct Stream;
	std::unique_ptr<Stream> stream_;
	std::vector<unsigned char> buffer_;
	Choose choose_;
	unsigned char header_[512];
	std::size_t in_header_{};
	/* Of the file that comes now, and of the zeros after it. */
	std::uint64_t left_{}, padding_{};
	Sink sink_;
};

/* Unpacks an .xz while it comes in. */
class Xz final {
public:
	explicit Xz(Sink sink);
	~Xz();
	Xz(const Xz &) = delete;
	Xz &operator=(const Xz &) = delete;

	bool add(const unsigned char *data, std::size_t bytes);

private:
	struct xz_dec *decoder_;
	std::vector<unsigned char> buffer_;
	Sink sink_;
};

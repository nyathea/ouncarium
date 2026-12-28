// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include <switch.h>

/* All functions that return a string return what went wrong, or nothing. */

/* Whether a file is at `path`. Only a whole one ever gets its name. */
[[nodiscard]] bool has_disk(const std::string &path);
/* Its size, 0 without one. */
[[nodiscard]] std::uint64_t disk_bytes(const std::string &path);
/* So much stays free on the SD card. */
constexpr std::uint64_t spare_room = std::uint64_t{64} << 20;
/* What is free on the SD card. */
[[nodiscard]] std::uint64_t free_bytes();

/* A disk for Android to write to. */
[[nodiscard]] std::string make_android_disk(const std::string &path, std::uint64_t bytes);
/* Makes one larger. What is on it stays. */
[[nodiscard]] std::string enlarge_android_disk(const std::string &path, std::uint64_t bytes);
/* A disk that Linux moves memory to. */
[[nodiscard]] std::string make_swap_disk(const std::string &path, std::uint64_t bytes);

/* A file of a known size that is written from its start to its end. It is `path`.part until
 * all of it is there and right. */
class NewFile final {
public:
	NewFile() = default;
	~NewFile();
	NewFile(const NewFile &) = delete;
	NewFile &operator=(const NewFile &) = delete;

	[[nodiscard]] std::string open(const std::string &path, std::uint64_t bytes);
	/* False when the card does not take it, or it is too much. */
	bool add(const unsigned char *data, std::size_t bytes);
	/* All of it was added. */
	[[nodiscard]] bool is_whole() const { return file_ >= 0 && done_ == bytes_; }
	/* Its name while it is no more than a .part. */
	[[nodiscard]] std::string part() const { return path_ + ".part"; }
	/* Writes the rest and compares the SHA-256 (hexadecimal). */
	[[nodiscard]] std::string check(std::string_view sha256);
	/* After that. */
	[[nodiscard]] std::string give_name();

private:
	bool write_buffer();

	std::string path_;
	int file_{-1};
	std::uint64_t bytes_{}, done_{};
	std::unique_ptr<unsigned char, void (*)(void *)> buffer_{nullptr, nullptr};
	std::size_t buffered_{};
	Sha256Context hash_{};
};
[[nodiscard]] std::string sha256_of(const void *data, std::size_t bytes);

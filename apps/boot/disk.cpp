// SPDX-License-Identifier: GPL-2.0-or-later
#include "disk.hpp"

#include "partitions.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t piece = std::size_t{4} << 20;

std::string failure(const char *what)
{
	return std::string{what} + ": " + std::strerror(errno);
}

class File final {
public:
	File(const char *path, int flags) : descriptor_{open(path, flags, 0666)} {}
	File(const File &) = delete;
	File &operator=(const File &) = delete;
	~File() { (void)finish(); }

	[[nodiscard]] int get() const { return descriptor_; }
	bool finish()
	{
		const int descriptor = descriptor_;
		descriptor_ = -1;
		return descriptor < 0 || close(descriptor) == 0;
	}

private:
	int descriptor_;
};

bool write_all(int file, const unsigned char *data, std::size_t bytes)
{
	while (bytes > 0) {
		const auto length = write(file, data, bytes);
		if (length <= 0)
			return false;
		data += length;
		bytes -= static_cast<std::size_t>(length);
	}
	return true;
}

std::string text_of(const unsigned char (&hash)[SHA256_HASH_SIZE])
{
	std::string text;
	for (const unsigned char byte : hash) {
		text += "0123456789abcdef"[byte >> 4];
		text += "0123456789abcdef"[byte & 15];
	}
	return text;
}

/* What stands in the way of so much more on the card, or nothing. */
std::string need_room(std::uint64_t bytes)
{
	const std::uint64_t free = free_bytes();
	if (free != 0 && free < bytes + spare_room)
		return "the SD card has " + std::to_string(free >> 20) + " MiB free, and this needs " +
			std::to_string(bytes >> 20);
	return {};
}

/* Makes a file of this size at once. There is old data of the card in it. */
std::string make_file(const std::string &path, std::uint64_t bytes)
{
	(void)unlink(path.c_str());
	if (std::string trouble = need_room(bytes); !trouble.empty())
		return trouble;
	/* A card with FAT32 has no files of 4 GiB, but the system can make one that
	 * it keeps in pieces. */
	Result made = fsdevCreateFile(path.c_str(), bytes, 0);
	if (R_FAILED(made))
		made = fsdevCreateFile(path.c_str(), bytes, FsCreateOption_BigFile);
	if (R_SUCCEEDED(made))
		return {};
	char text[64];
	std::snprintf(text, sizeof(text), "making the file: %#x", made);
	return text;
}

/* Each is on the card before the next one begins. */
std::string write_pieces(int file, const std::vector<DiskPiece> &pieces)
{
	const std::vector<unsigned char> zeros(piece);
	for (const auto &next : pieces) {
		if (lseek(file, static_cast<off_t>(next.offset), SEEK_SET) < 0 ||
		    !write_all(file, next.data.data(), next.data.size()))
			return failure("writing the disk");
		for (std::uint64_t left = next.zeros; left > 0;) {
			const auto bytes = static_cast<std::size_t>(std::min<std::uint64_t>(left, piece));
			if (!write_all(file, zeros.data(), bytes))
				return failure("writing the disk");
			left -= bytes;
		}
		if (fsync(file) != 0)
			return failure("writing the disk");
	}
	return {};
}

std::string make_disk(const std::string &path, std::uint64_t bytes, const std::vector<DiskPiece> &pieces)
{
	const std::string part = path + ".part";
	std::string result = make_file(part, bytes);
	if (result.empty()) {
		File to{part.c_str(), O_WRONLY};
		result = to.get() < 0 ? failure("opening the disk's file") : write_pieces(to.get(), pieces);
		if (!to.finish() && result.empty())
			result = failure("writing the disk");
	}
	if (result.empty() && rename(part.c_str(), path.c_str()) != 0)
		result = failure("naming the disk");
	if (!result.empty())
		(void)unlink(part.c_str());
	return result;
}

} // namespace

bool has_disk(const std::string &path)
{
	struct stat status;
	return stat(path.c_str(), &status) == 0;
}

std::uint64_t disk_bytes(const std::string &path)
{
	struct stat status;
	return stat(path.c_str(), &status) == 0 ? static_cast<std::uint64_t>(status.st_size) : 0;
}

std::uint64_t free_bytes()
{
	struct statvfs space;
	return statvfs("sdmc:/", &space) == 0 ? std::uint64_t{space.f_bavail} * space.f_frsize : 0;
}

std::string make_android_disk(const std::string &path, std::uint64_t bytes)
{
	return make_disk(path, bytes, new_android_disk(bytes));
}

std::string enlarge_android_disk(const std::string &path, std::uint64_t bytes)
{
	const std::uint64_t before = disk_bytes(path);
	if (before == 0 || bytes < before)
		return "a disk cannot be made smaller";
	if (std::string trouble = need_room(bytes - before); !trouble.empty())
		return trouble;
	File disk{path.c_str(), O_RDWR};
	std::vector<unsigned char> table(table_bytes);
	if (disk.get() < 0 || read(disk.get(), table.data(), table.size()) != static_cast<ssize_t>(table.size()))
		return failure("reading the disk");
	const auto pieces = enlarge_disk(table, bytes);
	if (pieces.empty())
		return "the disk has no partition table that this program knows";
	/* If the power goes off in between, the disk is still the old one. */
	if (ftruncate(disk.get(), static_cast<off_t>(bytes)) != 0 || fsync(disk.get()) != 0)
		return failure("making the file larger");
	std::string result = write_pieces(disk.get(), pieces);
	if (!disk.finish() && result.empty())
		result = failure("writing the disk");
	return result;
}

std::string make_swap_disk(const std::string &path, std::uint64_t bytes)
{
	/* What mkswap writes: version 1, the last page, and the name at the end of the first. */
	constexpr std::size_t page = 4096;
	std::vector<unsigned char> first(page);
	const std::uint32_t numbers[] = {1, static_cast<std::uint32_t>(bytes / page - 1), 0};
	std::memcpy(&first[1024], numbers, sizeof(numbers));
	std::memcpy(&first[page - 10], "SWAPSPACE2", 10);
	return make_disk(path, bytes, {{0, std::move(first), 0}});
}

std::string sha256_of(const void *data, std::size_t bytes)
{
	unsigned char hash[SHA256_HASH_SIZE];
	sha256CalculateHash(hash, data, bytes);
	return text_of(hash);
}

std::string NewFile::open(const std::string &path, std::uint64_t bytes)
{
	path_ = path;
	bytes_ = bytes;
	done_ = 0;
	buffered_ = 0;
	buffer_ = {static_cast<unsigned char *>(std::aligned_alloc(4096, piece)), std::free};
	if (!buffer_)
		return "no memory";
	if (std::string trouble = make_file(part(), bytes); !trouble.empty())
		return trouble;
	file_ = ::open(part().c_str(), O_RDWR);
	sha256ContextCreate(&hash_);
	return file_ < 0 ? failure("opening the file") : std::string{};
}

NewFile::~NewFile()
{
	if (file_ >= 0)
		(void)close(file_);
	if (!path_.empty())
		(void)unlink(part().c_str());
}

bool NewFile::write_buffer()
{
	const auto bytes = std::exchange(buffered_, 0);
	sha256ContextUpdate(&hash_, buffer_.get(), bytes);
	return write_all(file_, buffer_.get(), bytes);
}

bool NewFile::add(const unsigned char *data, std::size_t bytes)
{
	if (file_ < 0 || bytes > bytes_ - done_)
		return false;
	done_ += bytes;
	while (bytes > 0) {
		const std::size_t now = std::min(bytes, piece - buffered_);
		std::memcpy(buffer_.get() + buffered_, data, now);
		buffered_ += now;
		data += now;
		bytes -= now;
		if (buffered_ == piece && !write_buffer())
			return false;
	}
	return true;
}

std::string NewFile::check(std::string_view sha256)
{
	if (!is_whole())
		return "a part is missing";
	if (!write_buffer() || fsync(file_) != 0)
		return failure("writing to the SD card");
	unsigned char hash[SHA256_HASH_SIZE];
	sha256ContextGetHash(&hash_, hash);
	return text_of(hash) == sha256 ? std::string{} : "what came is damaged";
}

std::string NewFile::give_name()
{
	const int file = std::exchange(file_, -1);
	if (close(file) != 0)
		return failure("writing to the SD card");
	/* Horizon does not rename over a file. */
	(void)unlink(path_.c_str());
	if (rename(part().c_str(), path_.c_str()) != 0)
		return failure("naming the file");
	path_.clear();
	return {};
}

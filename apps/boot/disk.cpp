// SPDX-License-Identifier: GPL-2.0-or-later
#include "disk.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <switch.h>

namespace {

constexpr std::size_t piece = std::size_t{4} << 20;

struct Free final {
	void operator()(void *memory) const { std::free(memory); }
};
using Buffer = std::unique_ptr<unsigned char, Free>;

Buffer buffer_of(std::size_t bytes)
{
	return Buffer{static_cast<unsigned char *>(std::aligned_alloc(4096, bytes))};
}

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

/* What stands in the way of a new disk, or nothing. */
std::string need_room(const std::string &path, std::uint64_t bytes)
{
	const auto directory = path.substr(0, path.rfind('/') + 1);
	struct statvfs space;
	if (statvfs(directory.c_str(), &space) == 0) {
		const std::uint64_t free = std::uint64_t{space.f_bavail} * space.f_frsize;
		if (free < bytes + (std::uint64_t{64} << 20))
			return "the SD card has " + std::to_string(free >> 20) +
				" MiB free, and the disk needs " +
				std::to_string(bytes >> 20);
	}
	return {};
}

bool read_all(int file, void *data, std::size_t bytes)
{
	auto *to = static_cast<unsigned char *>(data);
	while (bytes > 0) {
		const auto length = read(file, to, bytes);
		if (length <= 0)
			return false;
		to += length;
		bytes -= static_cast<std::size_t>(length);
	}
	return true;
}

struct RecipePiece final {
	std::uint64_t offset, bytes, stored;
};

std::string follow_recipe(int recipe, int disk, std::uint64_t disk_size)
{
	const Buffer data = buffer_of(piece);
	if (!data)
		return "no memory";
	RecipePiece next;
	while (read_all(recipe, &next, sizeof(next))) {
		if (next.offset > disk_size || next.bytes > disk_size - next.offset ||
		    next.stored > next.bytes)
			return "the disk's recipe is damaged";
		if (lseek(disk, static_cast<off_t>(next.offset), SEEK_SET) < 0)
			return failure("writing the disk");
		while (next.bytes > 0) {
			const auto bytes = std::min<std::uint64_t>(next.bytes, piece);
			const auto stored = std::min<std::uint64_t>(next.stored, bytes);
			std::memset(data.get(), 0, bytes);
			if (!read_all(recipe, data.get(), stored))
				return "the disk's recipe is not whole";
			if (!write_all(disk, data.get(), bytes))
				return failure("writing the disk");
			next.bytes -= bytes;
			next.stored -= stored;
		}
	}
	return fsync(disk) != 0 ? failure("writing the disk") : std::string{};
}

} // namespace

bool has_disk(const std::string &path)
{
	struct stat status;
	return stat(path.c_str(), &status) == 0;
}

std::string make_disk_from(const std::string &recipe, const std::string &path)
{
	const std::string part = path + ".part";
	(void)unlink(part.c_str());
	File from{recipe.c_str(), O_RDONLY};
	std::uint64_t size = 0;
	if (from.get() < 0 || !read_all(from.get(), &size, sizeof(size)))
		return failure("reading the disk's recipe");
	if (std::string trouble = need_room(path, size); !trouble.empty())
		return trouble;
	/* A card with FAT32 has no files of 4 GiB, but the system can make one that
	 * it keeps in pieces. */
	Result made = fsdevCreateFile(part.c_str(), size, 0);
	if (R_FAILED(made))
		made = fsdevCreateFile(part.c_str(), size, FsCreateOption_BigFile);
	if (R_FAILED(made)) {
		char text[64];
		std::snprintf(text, sizeof(text), "making the disk's file: %#x", made);
		return text;
	}
	std::string result;
	{
		File to{part.c_str(), O_WRONLY};
		result = to.get() < 0 ? failure("opening the disk's file") :
			follow_recipe(from.get(), to.get(), size);
		if (!to.finish() && result.empty())
			result = failure("writing the disk");
	}
	if (result.empty() && rename(part.c_str(), path.c_str()) != 0)
		result = failure("naming the disk");
	if (!result.empty())
		(void)unlink(part.c_str());
	return result;
}

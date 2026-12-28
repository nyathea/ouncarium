// SPDX-License-Identifier: GPL-2.0-or-later
#include "kernel_files.hpp"
#include "kernel_console.hpp"
#include "runtime/kernel/run.hpp"
#include "uml_ounce_host.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace ouncarium {

namespace {

/* newlib numbers most errors above 34 in its own way. */
int linux_error(int error) noexcept
{
	switch (error) {
	case EDEADLK: return 35;
	case ENAMETOOLONG: return 36;
	case ENOLCK: return 37;
	case ENOSYS: return 38;
	case ENOTEMPTY: return 39;
	case ELOOP: return 40;
	case EOVERFLOW: return 75;
	case ENOTSUP: return 95;
	case ETIMEDOUT: return 110;
	default: return error > 0 && error <= 34 ? error : 5;
	}
}

struct Pipe final {
	std::mutex mutex;
	std::array<std::byte, 4096> bytes;
	std::size_t first{};
	std::size_t count{};
	bool reader{true};
	bool writer{true};
};

enum class Kind { none, console_in, console_out, pipe_in, pipe_out, file };

struct Descriptor final {
	Kind kind{Kind::none};
	bool nonblocking{};
	/* A file of the C library's. */
	int file{-1};
	std::shared_ptr<Pipe> pipe;
};

constexpr int descriptor_count = 128;

struct Table final {
	std::mutex mutex;
	std::array<Descriptor, descriptor_count> entries;
	/* The kernel's console asks for input. There never is any. */
	std::shared_ptr<Pipe> typed{std::make_shared<Pipe>()};
	std::shared_ptr<Pipe> power{std::make_shared<Pipe>()};
	/* Horizon's files have one position each and no pread(). */
	std::mutex positions;

	Table()
	{
		entries[0] = {Kind::console_in, true, -1, typed};
		entries[1].kind = Kind::console_out;
		entries[2].kind = Kind::console_out;
	}

	Descriptor find(int fd)
	{
		std::lock_guard lock{mutex};
		return fd >= 0 && fd < descriptor_count ?
			entries[static_cast<std::size_t>(fd)] : Descriptor{};
	}

	int add(Descriptor descriptor)
	{
		std::lock_guard lock{mutex};
		for (int fd = 3; fd < descriptor_count; ++fd) {
			auto &entry = entries[static_cast<std::size_t>(fd)];
			if (entry.kind == Kind::none) {
				entry = std::move(descriptor);
				return fd;
			}
		}
		return -EMFILE;
	}
};

Table &table()
{
	[[clang::no_destroy]] static Table instance;
	return instance;
}

/* Every change of a pipe's state is a step of this counter, which everything
 * that waits for a pipe waits on. */
unsigned int pipe_changes;

void pipe_changed() noexcept
{
	__atomic_fetch_add(&pipe_changes, 1U, __ATOMIC_SEQ_CST);
	ounce_wake(&pipe_changes, INT_MAX);
}

int pipe_read(Pipe &pipe, std::byte *to, std::size_t length) noexcept
{
	std::size_t taken = 0;
	{
		std::lock_guard lock{pipe.mutex};
		if (pipe.count == 0)
			return pipe.writer ? -EAGAIN : 0;
		for (; taken < length && pipe.count != 0; ++taken, --pipe.count) {
			to[taken] = pipe.bytes[pipe.first];
			pipe.first = (pipe.first + 1) % pipe.bytes.size();
		}
	}
	pipe_changed();
	return static_cast<int>(taken);
}

/* Like Linux's: a write of up to a page goes in whole or not at all. */
int pipe_write(Pipe &pipe, const std::byte *from, std::size_t length) noexcept
{
	std::size_t given = 0;
	{
		std::lock_guard lock{pipe.mutex};
		if (!pipe.reader)
			return -EPIPE;
		const std::size_t room = pipe.bytes.size() - pipe.count;
		if (room == 0 || (length <= pipe.bytes.size() && room < length))
			return -EAGAIN;
		for (; given < std::min(length, room); ++given, ++pipe.count)
			pipe.bytes[(pipe.first + pipe.count) % pipe.bytes.size()] =
				from[given];
	}
	pipe_changed();
	return static_cast<int>(given);
}

int readiness(const Descriptor &descriptor) noexcept
{
	switch (descriptor.kind) {
	case Kind::none:
		return OUNCE_POLLERR;
	case Kind::console_out:
		return OUNCE_POLLOUT;
	case Kind::file:
		return OUNCE_POLLIN | OUNCE_POLLOUT;
	case Kind::console_in:
	case Kind::pipe_in: {
		std::lock_guard lock{descriptor.pipe->mutex};
		return (descriptor.pipe->count != 0 ? OUNCE_POLLIN : 0) |
			(descriptor.pipe->writer ? 0 : OUNCE_POLLHUP);
	}
	case Kind::pipe_out: {
		std::lock_guard lock{descriptor.pipe->mutex};
		if (!descriptor.pipe->reader)
			return OUNCE_POLLERR;
		return descriptor.pipe->count < descriptor.pipe->bytes.size() ?
			OUNCE_POLLOUT : 0;
	}
	}
	return OUNCE_POLLERR;
}

/* Repeats an operation until it does not have to wait, unless the descriptor
 * says not to. */
template<typename Operation>
int blocking(bool nonblocking, Operation operation) noexcept
{
	for (;;) {
		const unsigned int seen =
			__atomic_load_n(&pipe_changes, __ATOMIC_SEQ_CST);
		const int result = operation();
		if (result != -EAGAIN || nonblocking)
			return result;
		(void)ounce_wait(&pipe_changes, seen, OUNCE_FOREVER);
	}
}

/* One call never moves more than an int can count. */
std::size_t limited(std::size_t length) noexcept
{
	return std::min(length, std::size_t{1} << 30);
}

int answer(ssize_t result) noexcept
{
	return result < 0 ? -linux_error(errno) : static_cast<int>(result);
}

std::mutex console_mutex;
void (*console_output)(std::string_view);

} // namespace

void write_console(const void *text, std::size_t length) noexcept
{
	std::lock_guard lock{console_mutex};
	if (console_output != nullptr)
		console_output({static_cast<const char *>(text), length});
}

void set_console_output(void (*output)(std::string_view)) noexcept
{
	std::lock_guard lock{console_mutex};
	console_output = output;
}

int file_open(const char *path, int linux_flags, int mode) noexcept
{
	/* The kernel's flags are Linux's; only the access mode is the same in
	 * every C library. */
	constexpr int create = 0100, exclusive = 0200, truncate = 01000;
	constexpr int append = 02000;
	int flags = linux_flags & 3;
	flags |= (linux_flags & create) != 0 ? O_CREAT : 0;
	flags |= (linux_flags & exclusive) != 0 ? O_EXCL : 0;
	flags |= (linux_flags & truncate) != 0 ? O_TRUNC : 0;
	flags |= (linux_flags & append) != 0 ? O_APPEND : 0;
	/* The kernel's options for disks use the colon for something else, so
	 * /sdmc/x is its name for sdmc:/x. */
	std::string name{path};
	if (name.starts_with("/sdmc/"))
		name = "sdmc:" + name.substr(5);
	const int file = open(name.c_str(), flags, mode);
	if (file < 0)
		return -linux_error(errno);
	const int fd = table().add({Kind::file, false, file, nullptr});
	if (fd < 0)
		(void)close(file);
	return fd;
}

int file_close(int fd) noexcept
{
	Descriptor closed;
	{
		Table &files = table();
		std::lock_guard lock{files.mutex};
		if (fd < 0 || fd >= descriptor_count ||
		    files.entries[static_cast<std::size_t>(fd)].kind == Kind::none)
			return -EBADF;
		std::swap(closed, files.entries[static_cast<std::size_t>(fd)]);
	}
	if (closed.kind == Kind::file)
		return close(closed.file) != 0 ? -linux_error(errno) : 0;
	if (closed.kind == Kind::pipe_in || closed.kind == Kind::pipe_out) {
		{
			std::lock_guard lock{closed.pipe->mutex};
			(closed.kind == Kind::pipe_in ? closed.pipe->reader :
				closed.pipe->writer) = false;
		}
		pipe_changed();
	}
	return 0;
}

int file_read(int fd, void *buffer, std::size_t length) noexcept
{
	const Descriptor from = table().find(fd);
	length = limited(length);
	if (from.kind == Kind::file) {
		std::lock_guard lock{table().positions};
		return answer(read(from.file, buffer, length));
	}
	if (from.kind != Kind::pipe_in && from.kind != Kind::console_in)
		return -EBADF;
	return blocking(from.nonblocking, [&] {
		return pipe_read(*from.pipe, static_cast<std::byte *>(buffer), length);
	});
}

int file_write(int fd, const void *buffer, std::size_t length) noexcept
{
	const Descriptor to = table().find(fd);
	length = limited(length);
	if (to.kind == Kind::file) {
		std::lock_guard lock{table().positions};
		return answer(write(to.file, buffer, length));
	}
	if (to.kind == Kind::console_out) {
		write_console(buffer, length);
		return static_cast<int>(length);
	}
	if (to.kind != Kind::pipe_out)
		return -EBADF;
	return blocking(to.nonblocking, [&] {
		return pipe_write(*to.pipe,
			static_cast<const std::byte *>(buffer), length);
	});
}

int file_pread(int fd, void *buffer, std::size_t length,
	std::uint64_t offset) noexcept
{
	const Descriptor from = table().find(fd);
	if (from.kind != Kind::file)
		return -ESPIPE;
	std::lock_guard lock{table().positions};
	if (lseek(from.file, static_cast<off_t>(offset), SEEK_SET) < 0)
		return -linux_error(errno);
	return answer(read(from.file, buffer, limited(length)));
}

int file_pwrite(int fd, const void *buffer, std::size_t length,
	std::uint64_t offset) noexcept
{
	const Descriptor to = table().find(fd);
	if (to.kind != Kind::file)
		return -ESPIPE;
	std::lock_guard lock{table().positions};
	if (lseek(to.file, static_cast<off_t>(offset), SEEK_SET) < 0)
		return -linux_error(errno);
	return answer(write(to.file, buffer, limited(length)));
}

/* The system's file service cannot reach guest RAM, which is mapped as a program's
 * memory (kaihenMapJitImage), and each call of it costs far more than copying a
 * page. So the pieces go through one buffer of the heap's. */
namespace {
CardUse used; /* under the lock that the transfers take */
} // namespace

CardUse card_use() noexcept
{
	std::lock_guard lock{table().positions};
	return used;
}

int file_transfer(int fd, bool writing, const ounce_piece *pieces,
	unsigned count, std::uint64_t offset) noexcept
{
	constexpr std::size_t buffer_bytes = 512 << 10;
	static std::byte *const buffer =
		static_cast<std::byte *>(std::aligned_alloc(4096, buffer_bytes));
	const Descriptor file = table().find(fd);
	if (file.kind != Kind::file)
		return -ESPIPE;
	std::size_t wanted = 0;
	for (unsigned index = 0; index < count; ++index)
		wanted += pieces[index].length;
	if (buffer == nullptr || wanted > buffer_bytes)
		return -ENOMEM;
	std::lock_guard lock{table().positions};
	const auto began = std::chrono::steady_clock::now();
	if (lseek(file.file, static_cast<off_t>(offset), SEEK_SET) < 0)
		return -linux_error(errno);
	if (writing) {
		std::byte *to = buffer;
		for (unsigned index = 0; index < count; ++index) {
			std::memcpy(to, pieces[index].memory, pieces[index].length);
			to += pieces[index].length;
		}
	}
	std::size_t moved = 0;
	while (moved < wanted) {
		const auto length = writing ?
			write(file.file, buffer + moved, wanted - moved) :
			read(file.file, buffer + moved, wanted - moved);
		if (length < 0)
			return -linux_error(errno);
		if (length == 0)
			break;
		moved += static_cast<std::size_t>(length);
	}
	auto &sum = writing ? used.writes : wanted <= (32 << 10) ? used.small_reads : used.reads;
	++sum.count;
	sum.bytes += moved;
	sum.nanoseconds += static_cast<std::uint64_t>(std::chrono::nanoseconds{
		std::chrono::steady_clock::now() - began}.count());
	if (writing)
		return moved == wanted ? static_cast<int>(moved) : -EIO;
	std::size_t taken = 0;
	for (unsigned index = 0; index < count && taken < moved; ++index) {
		const auto length = std::min<std::size_t>(
			pieces[index].length, moved - taken);
		std::memcpy(pieces[index].memory, buffer + taken, length);
		taken += length;
	}
	return static_cast<int>(moved);
}

int power_button() noexcept
{
	static const int fd =
		table().add({Kind::pipe_in, true, -1, table().power});
	return fd;
}

void press_power_button() noexcept
{
	const std::byte press{1};
	(void)pipe_write(*table().power, &press, 1);
}

int file_sync(int fd) noexcept
{
	const Descriptor file = table().find(fd);
	if (file.kind != Kind::file)
		return -EINVAL;
	return answer(fsync(file.file));
}

int file_size(int fd, unsigned long long *size) noexcept
{
	const Descriptor file = table().find(fd);
	struct stat status;
	if (file.kind != Kind::file)
		return -EINVAL;
	if (fstat(file.file, &status) != 0)
		return -linux_error(errno);
	*size = static_cast<unsigned long long>(status.st_size);
	return 0;
}

int file_pipe(int fds[2]) noexcept
{
	auto pipe = std::make_shared<Pipe>();
	fds[0] = table().add({Kind::pipe_in, false, -1, pipe});
	if (fds[0] < 0)
		return fds[0];
	fds[1] = table().add({Kind::pipe_out, false, -1, pipe});
	if (fds[1] < 0) {
		const int error = fds[1];
		(void)file_close(fds[0]);
		return error;
	}
	return 0;
}

int file_nonblocking(int fd, bool nonblocking) noexcept
{
	Table &files = table();
	std::lock_guard lock{files.mutex};
	if (fd < 0 || fd >= descriptor_count ||
	    files.entries[static_cast<std::size_t>(fd)].kind == Kind::none)
		return -EBADF;
	files.entries[static_cast<std::size_t>(fd)].nonblocking = nonblocking;
	return 0;
}

int file_poll(ounce_pollfd *fds, unsigned count, int timeout_ms) noexcept
{
	const unsigned long long end = timeout_ms < 0 ? OUNCE_FOREVER :
		ounce_monotonic_ns() +
			static_cast<unsigned long long>(timeout_ms) * 1'000'000;
	for (;;) {
		const unsigned int seen =
			__atomic_load_n(&pipe_changes, __ATOMIC_SEQ_CST);
		int ready = 0;
		for (unsigned index = 0; index < count; ++index) {
			constexpr int always = OUNCE_POLLERR | OUNCE_POLLHUP;
			ounce_pollfd &entry = fds[index];
			entry.revents = static_cast<short>(
				readiness(table().find(entry.fd)) &
				(entry.events | always));
			ready += entry.revents != 0 ? 1 : 0;
		}
		if (ready != 0)
			return ready;
		unsigned long long left = OUNCE_FOREVER;
		if (end != OUNCE_FOREVER) {
			const auto now = ounce_monotonic_ns();
			if (now >= end)
				return 0;
			left = end - now;
		}
		(void)ounce_wait(&pipe_changes, seen, left);
	}
}

} // namespace ouncarium

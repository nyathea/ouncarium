// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

struct ounce_pollfd;
struct ounce_piece;

namespace ouncarium {

/* The kernel's descriptors: the console, pipes, and files of the SD card and
 * the program's romfs. Horizon has nothing that can be polled, so they are not
 * the C library's. Every int is a value or a negative Linux errno. */
int file_open(const char *path, int linux_flags, int mode) noexcept;
int file_close(int fd) noexcept;
int file_read(int fd, void *buffer, std::size_t length) noexcept;
int file_write(int fd, const void *buffer, std::size_t length) noexcept;
int file_pread(int fd, void *buffer, std::size_t length,
	std::uint64_t offset) noexcept;
int file_pwrite(int fd, const void *buffer, std::size_t length,
	std::uint64_t offset) noexcept;
/* ounce_transfer() */
/* How long the guest's disks took since the start of the program. */
struct CardUse final {
	struct Sum final {
		std::uint64_t count{}, bytes{}, nanoseconds{};
	};
	/* Reads of up to 32 KiB show how long the card takes to begin. */
	Sum small_reads, reads, writes;
};
[[nodiscard]] CardUse card_use() noexcept;
int file_transfer(int fd, bool writing, const ounce_piece *pieces,
	unsigned count, std::uint64_t offset) noexcept;
/* ounce_power_button() */
int power_button() noexcept;
int file_sync(int fd) noexcept;
int file_size(int fd, unsigned long long *size) noexcept;
int file_pipe(int fds[2]) noexcept;
int file_nonblocking(int fd, bool nonblocking) noexcept;
int file_poll(ounce_pollfd *fds, unsigned count, int timeout_ms) noexcept;

void write_console(const void *text, std::size_t length) noexcept;

} // namespace ouncarium

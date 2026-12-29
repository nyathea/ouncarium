// SPDX-License-Identifier: GPL-2.0-or-later
#include "host/port/ahead_code.hpp"

#include <libkern/OSCacheControl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

namespace ouncarium {

AheadMemory make_ahead_memory(std::size_t bytes,
	const std::function<bool(std::span<std::byte>)> &fill)
{
	const int fd = memfd_create("ouncarium-ahead", 0);
	if (fd < 0)
		return {.code = nullptr, .failure = "no memory"};
	AheadMemory result{.code = nullptr, .failure = "no memory"};
	if (ftruncate(fd, static_cast<off_t>(bytes)) == 0) {
		void *const data = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
			MAP_SHARED, fd, 0);
		void *const code = mmap(nullptr, bytes, PROT_READ | PROT_EXEC,
			MAP_SHARED, fd, 0);
		if (data != MAP_FAILED && code != MAP_FAILED) {
			if (fill({static_cast<std::byte *>(data), bytes})) {
				sys_icache_invalidate(code, bytes);
				result = {.code = static_cast<const std::byte *>(code), .failure = {},
					.bytes = bytes};
			} else {
				result.failure = "it cannot be read";
			}
		}
		if (data != MAP_FAILED)
			munmap(data, bytes);
		if (code != MAP_FAILED && result.code == nullptr)
			munmap(code, bytes);
	}
	close(fd);
	return result;
}

void free_ahead_memory(const AheadMemory &memory)
{
	if (memory.code != nullptr)
		(void)munmap(const_cast<std::byte *>(memory.code), memory.bytes);
}

void work_behind_guest(bool behind)
{
	(void)setpriority(PRIO_PROCESS, static_cast<id_t>(gettid()), behind ? 19 : 0);
}

} // namespace ouncarium

// SPDX-License-Identifier: GPL-2.0-or-later
/* The test host: a file in memory, which the software driver takes as its own too. */
#include "host/port/window_memory.hpp"

#include <linux/memfd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace ouncarium {

/* The console's memory layer has its own descriptors (host/horizon/host_memory.cpp). */
[[gnu::weak]] int name_memory(void *data, std::size_t size) noexcept;

const WindowMemory &window_memory()
{
	static const WindowMemory memory = [] {
		constexpr std::size_t size = std::size_t{9} << 30;
		WindowMemory made;
		const long file = syscall(SYS_memfd_create, "window", MFD_CLOEXEC);
		if (file < 0 || syscall(SYS_ftruncate, file, size) != 0)
			return made;
		const long address = syscall(SYS_mmap, nullptr, size, PROT_READ | PROT_WRITE,
			MAP_SHARED | MAP_NORESERVE, file, 0);
		if (address < 0 && address > -4096)
			return made;
		made.base = reinterpret_cast<std::byte *>(address);
		made.size = size;
		made.descriptor = name_memory != nullptr ? name_memory(made.base, size) :
			static_cast<int>(file);
		made.separate = true;
		return made;
	}();
	return memory;
}

} // namespace ouncarium

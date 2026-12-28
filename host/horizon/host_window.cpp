// SPDX-License-Identifier: GPL-2.0-or-later
/* All memory of the program's and of the GPU driver's is the heap. */
#include "host/port/window_memory.hpp"
#include "memory_object.hpp"

#include <cstdint>

extern "C" {
#include <switch2/memory/heap.h>
extern char *fake_heap_end;
}

namespace ouncarium {

const WindowMemory &window_memory()
{
	static const WindowMemory memory = [] {
		WindowMemory made;
		/* libounce's malloc has the heap, and says that newlib's starts at its end. Its own
		 * pages end there, after a part of one at the most. */
		constexpr std::uintptr_t page = 64 << 10;
		const auto end = reinterpret_cast<std::uintptr_t>(fake_heap_end);
		const std::uint64_t total = heapGetTotalSize();
		if (total == 0 || total > end)
			return made;
		const std::uintptr_t start = (end - total) & ~(page - 1);
		made.base = reinterpret_cast<std::byte *>(start);
		made.size = end - start;
		made.descriptor = name_memory(made.base, made.size);
		if (made.descriptor < 0)
			made = {};
		return made;
	}();
	return memory;
}

} // namespace ouncarium

// SPDX-License-Identifier: GPL-2.0-or-later
/* Half a gigabyte of heap that becomes code. kaiHEN's RO maps it like the guest's
 * kernel (apps/boot/main.cpp), and it stays until the program ends, when the loader
 * takes it away with the JIT's. */
#include "host/port/ahead_code.hpp"

#include "code_address.hpp"

#include <cstdio>
#include <cstdlib>

#include <kaihen.h>
#include <switch.h>

namespace ouncarium {

AheadMemory make_ahead_memory(std::size_t bytes,
	const std::function<bool(std::span<std::byte>)> &fill)
{
	/* The heap's largest alignment for large blocks (executable_memory.cpp). */
	constexpr std::size_t alignment = 0x10000;
	const std::size_t size = (bytes + alignment - 1) & ~(alignment - 1);
	auto *const source = static_cast<std::byte *>(aligned_alloc(alignment, size));
	if (source == nullptr)
		return {nullptr, "no memory"};
	if (!fill({source, bytes})) {
		std::free(source);
		return {nullptr, "it cannot be read"};
	}
	armDCacheFlush(source, size);
	const auto [code, reservation] = reserve_code_address(source, size);
	if (code == nullptr) {
		std::free(source);
		return {nullptr, "no address"};
	}
	const KaihenJitImageRange range{0, size, Perm_Rx, 0};
	const Result rc = kaihenMapJitImage(code, source, size, &range, 1);
	if (R_FAILED(rc)) {
		release_code_address(reservation);
		/* RO may hold the pages still when it could not undo what it began, so the
		 * heap does not get them back. */
		char text[48];
		std::snprintf(text, sizeof(text), "it cannot be mapped: %#x", rc);
		return {nullptr, text};
	}
	armICacheInvalidate(code, size);
	return {code, {}};
}

} // namespace ouncarium

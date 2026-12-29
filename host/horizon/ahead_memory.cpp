// SPDX-License-Identifier: GPL-2.0-or-later
/* Heap that becomes code: half a gigabyte for Android's own. kaiHEN's RO maps it like the
 * guest's kernel (apps/boot/main.cpp). What is there when the program ends, the loader
 * takes away with the JIT's. */
#include "host/port/ahead_code.hpp"

#include "code_address.hpp"

#include <cstdio>
#include <cstdlib>

#include <kaihen.h>
#include <switch.h>

namespace ouncarium {
namespace {

/* The heap's largest alignment for large blocks (executable_memory.cpp). */
constexpr std::size_t alignment = 0x10000;

} // namespace

AheadMemory make_ahead_memory(std::size_t bytes,
	const std::function<bool(std::span<std::byte>)> &fill)
{
	const std::size_t size = (bytes + alignment - 1) & ~(alignment - 1);
	auto *const source = static_cast<std::byte *>(aligned_alloc(alignment, size));
	if (source == nullptr)
		return {.code = nullptr, .failure = "no memory"};
	if (!fill({source, bytes})) {
		std::free(source);
		return {.code = nullptr, .failure = "it cannot be read"};
	}
	armDCacheFlush(source, size);
	const auto [code, reservation] = reserve_code_address(source, size);
	if (code == nullptr) {
		std::free(source);
		return {.code = nullptr, .failure = "no address"};
	}
	const KaihenJitImageRange range{0, size, Perm_Rx, 0};
	const Result rc = kaihenMapJitImage(code, source, size, &range, 1);
	if (R_FAILED(rc)) {
		release_code_address(reservation);
		/* RO may hold the pages still when it could not undo what it began, so the
		 * heap does not get them back. */
		char text[48];
		std::snprintf(text, sizeof(text), "it cannot be mapped: %#x", rc);
		return {.code = nullptr, .failure = text};
	}
	armICacheInvalidate(code, size);
	return {.code = code, .failure = {}, .bytes = bytes, .source = source,
		.reservation = reservation};
}

void free_ahead_memory(const AheadMemory &memory)
{
	if (memory.code == nullptr)
		return;
	const std::size_t size = (memory.bytes + alignment - 1) & ~(alignment - 1);
	/* If it stays mapped, the heap does not get it back either. */
	if (R_FAILED(kaihenUnmapJitImage(const_cast<std::byte *>(memory.code), memory.source, size)))
		return;
	release_code_address(static_cast<VirtmemReservation *>(memory.reservation));
	std::free(memory.source);
}

void work_behind_guest(bool behind)
{
	/* The guest's CPUs have 0x2C. At 0x3B Horizon has threads take turns. */
	(void)svcSetThreadPriority(CUR_THREAD_HANDLE, behind ? 0x3B : 0x2B);
	u64 cores = 0;
	if (R_SUCCEEDED(svcGetInfo(&cores, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)))
		(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, -1, static_cast<u32>(cores));
}

} // namespace ouncarium

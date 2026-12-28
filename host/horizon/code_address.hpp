// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

#include <switch.h>

namespace ouncarium {

/* The console's kernel maps memory in blocks of up to 2 MiB, but only where the address
 * and the memory behind it are equally far into such a block. libounce's search returns
 * any page, and then the CPU looks up each 4 KiB of the guest's RAM and code anew. */
constexpr std::size_t large_block = std::size_t{2} << 20;

[[nodiscard]] inline bool in_large_blocks(const void *address, const void *source)
{
	return (reinterpret_cast<std::uintptr_t>(address) -
		reinterpret_cast<std::uintptr_t>(source)) % large_block == 0;
}

struct CodeAddress final {
	std::byte *address; /* null if there is none */
	VirtmemReservation *reservation;
};

/* An address at which kaiHEN's RO can map `source`, not below `lowest`. */
[[nodiscard]] inline CodeAddress reserve_code_address(
	const void *source, std::size_t bytes, std::uintptr_t lowest = 0)
{
	constexpr std::size_t guard = 0x10000;
	const auto within = reinterpret_cast<std::uintptr_t>(source) % large_block;
	CodeAddress result{};
	virtmemLock();
	for (int attempt = 0; attempt < 200 && result.address == nullptr; ++attempt) {
		void *const found = virtmemFindCodeMemory(bytes + large_block, guard);
		if (found == nullptr)
			break;
		const auto start = reinterpret_cast<std::uintptr_t>(found);
		const auto address =
			start + (within + large_block - start % large_block) % large_block;
		if (address >= lowest)
			result.address = reinterpret_cast<std::byte *>(address);
	}
	if (result.address != nullptr)
		result.reservation = virtmemAddReservation(result.address, bytes);
	virtmemUnlock();
	if (result.reservation == nullptr)
		result.address = nullptr;
	return result;
}

inline void release_code_address(VirtmemReservation *reservation)
{
	if (reservation == nullptr)
		return;
	virtmemLock();
	virtmemRemoveReservation(reservation);
	virtmemUnlock();
}

} // namespace ouncarium

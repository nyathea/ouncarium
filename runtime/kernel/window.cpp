// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/window.hpp"

#include "host/port/guest_ram.hpp"
#include "runtime/kernel/lending.hpp"
#include "host/port/window_memory.hpp"
#include "uml_ounce_host.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <vector>

namespace ouncarium {
namespace {

struct Window final {
	std::shared_mutex mutex;
	std::map<std::uint64_t, std::span<std::byte>> pieces;
};

Window &window()
{
	[[clang::no_destroy]] static Window made;
	return made;
}

/* Only where the window's memory is separate. */
struct Pool final {
	std::mutex mutex;
	/* What is free: where it starts and its size. */
	std::map<std::size_t, std::size_t> free;
	bool filled{};
};

Pool &pool()
{
	[[clang::no_destroy]] static Pool made;
	return made;
}

constexpr std::size_t whole(std::size_t size)
{
	return (size + window_alignment - 1) & ~(window_alignment - 1);
}

std::byte *find(std::uint64_t distance) noexcept
{
	std::shared_lock lock{window().mutex};
	const auto &pieces = window().pieces;
	auto entry = pieces.upper_bound(distance);
	if (entry == pieces.begin())
		return nullptr;
	--entry;
	const std::uint64_t inside = distance - entry->first;
	return inside < entry->second.size() ? entry->second.data() + inside : nullptr;
}

} // namespace

bool window_memory_is_separate() noexcept
{
	return window_memory().separate;
}

std::byte *allocate_window_memory(std::size_t size) noexcept
{
	size = whole(size);
	const WindowMemory &memory = window_memory();
	if (!memory.separate)
		return static_cast<std::byte *>(std::aligned_alloc(window_alignment, size));
	std::lock_guard lock{pool().mutex};
	auto &free = pool().free;
	if (!pool().filled) {
		pool().filled = true;
		free[0] = memory.size;
	}
	const auto found = std::ranges::find_if(free,
		[&](const auto &entry) { return entry.second >= size; });
	if (found == free.end())
		return nullptr;
	const auto [start, room] = *found;
	free.erase(found);
	/* From the end: as far from the start as the console's heap has it. */
	if (room > size)
		free[start] = room - size;
	return memory.base + start + room - size;
}

void free_window_memory(std::byte *data, std::size_t size) noexcept
{
	const WindowMemory &memory = window_memory();
	if (!memory.separate) {
		std::free(data);
		return;
	}
	std::lock_guard lock{pool().mutex};
	auto &free = pool().free;
	auto entry = free.emplace(static_cast<std::size_t>(data - memory.base), whole(size)).first;
	if (const auto next = std::next(entry);
	    next != free.end() && entry->first + entry->second == next->first) {
		entry->second += next->second;
		free.erase(next);
	}
	if (entry != free.begin()) {
		const auto before = std::prev(entry);
		if (before->first + before->second == entry->first) {
			before->second += entry->second;
			free.erase(entry);
		}
	}
}

bool put_in_window(std::uint64_t distance, std::span<std::byte> piece)
{
	const WindowMemory &memory = window_memory();
	const auto start = reinterpret_cast<std::uintptr_t>(piece.data());
	const auto base = reinterpret_cast<std::uintptr_t>(memory.base);
	if (distance % window_page != 0 || start % window_page != 0 || piece.empty() ||
	    distance >= window_bytes || piece.size() > window_bytes - distance)
		return false;
	/* RAM that Linux lent, or the program's own memory. */
	if (lending::distance_in_ram(piece.data(), piece.size()) < 0 &&
	    (memory.base == nullptr || start < base || start - base > memory.size ||
	     piece.size() > memory.size - (start - base)))
		return false;
	std::unique_lock lock{window().mutex};
	return window().pieces.emplace(distance, piece).second;
}

void take_out_of_window(std::uint64_t distance)
{
	std::unique_lock lock{window().mutex};
	window().pieces.erase(distance);
}

void empty_window()
{
	std::unique_lock lock{window().mutex};
	window().pieces.clear();
}

int open_window()
{
	const WindowMemory &memory = window_memory();
	if (memory.base == nullptr || memory.size == 0 ||
	    !set_window_memory(memory.descriptor, memory.base, memory.size))
		return -1;
	(void)std::fprintf(stderr, "kernel: the guest can see the GPU's memory between %p and %p\n",
		static_cast<void *>(memory.base), static_cast<void *>(memory.base + memory.size));
	return memory.descriptor;
}

} // namespace ouncarium

extern "C" {

int ounce_window(unsigned long long distance, unsigned long long *offset)
{
	constexpr int nothing = -14;
	const std::byte *const found = ouncarium::find(distance);
	if (found == nullptr)
		return nothing;
	if (const auto place = ouncarium::lending::distance_in_ram(found, 1); place >= 0) {
		*offset = static_cast<unsigned long long>(place);
		return OUNCE_RAM_FD;
	}
	*offset = static_cast<unsigned long long>(found - ouncarium::window_memory().base);
	return OUNCE_WINDOW_FD;
}

void *ounce_window_pointer(unsigned long long distance)
{
	return ouncarium::find(distance);
}

} // extern "C"

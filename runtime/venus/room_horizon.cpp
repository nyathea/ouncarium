// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Room for the driver's submissions.
 *
 * OunceVK has one block of 64 MiB for small memory that the CPU can see, for all programs. Each
 * submission needs a few KiB of it as well (nvkmd_nvgpu_native_batch.c), up to some 10 KiB in
 * one piece when another program's work was the last. Allocations fill it to the last byte
 * before they go elsewhere. A submission that then finds no room fails, and Vulkan has only
 * "device lost" for that, although nothing is wrong with the GPU. So allocations leave the
 * block's end alone here.
 *
 * tools/build-mesa.sh makes the two functions of the driver replaceable, and keeps their own
 * code as ouncevk_mem_create and ouncevk_queue_set_lost.
 */
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include <switch.h>

namespace {

constexpr std::uint64_t block_size = std::uint64_t{64} << 20; /* NVKMD_NVGPU_NATIVE_PRIMARY_B */
constexpr std::uint64_t largest_small = std::uint64_t{8} << 20; /* ..._DEDICATED_MIN_B */
constexpr std::uint64_t kept = std::uint64_t{1} << 20;
constexpr std::uint64_t page = 4096;
constexpr int out_of_device_memory = -2; /* VK_ERROR_OUT_OF_DEVICE_MEMORY */

/* nvkmd_nvgpu_native_arena.c */
struct Record {
	std::uint64_t offset, length, serial;
	bool pinned, released;
	Record *next;
};

/* nvkmd_nvgpu_native_arena.h */
struct Arena {
	const Arena *self;
	void *owner;
	std::uint64_t generation, cpu_base, gpu_base, length, cursor;
	bool coherent_eligible, host_mappable, cpu_cached, recycle_poisoned, retiring;
	std::uint64_t next_serial, reused_bytes;
	Record *live_records, *free_ranges;
};
static_assert(offsetof(Arena, length) == 40 && offsetof(Arena, coherent_eligible) == 56 &&
	offsetof(Arena, retiring) == 60);

std::atomic<const Arena *> block;
std::atomic<unsigned> sent_elsewhere;
std::atomic<std::uint32_t> channel;
std::atomic<std::uint64_t> finished;

constexpr std::uint32_t channel_health = 0xc0104817;
struct Health {
	std::uint64_t time;
	std::uint32_t info32;
	std::uint16_t info16, status;
};

/* Where nvkmd_nvgpu_native_arena_alloc_reclaimable() would put it: the end of that. */
std::uint64_t end_of(const Arena &arena, std::uint64_t size, std::uint64_t alignment)
{
	const auto padding = [&](std::uint64_t offset) {
		return (alignment - ((arena.gpu_base + offset) & (alignment - 1))) & (alignment - 1);
	};
	size = (size + page - 1) & ~(page - 1);
	for (const Record *range = arena.free_ranges; range != nullptr; range = range->next)
		if (const auto pad = padding(range->offset);
		    pad <= range->length && size <= range->length - pad)
			return range->offset + pad + size;
	return arena.cursor + padding(arena.cursor) + size;
}

} // namespace

extern "C" {

int ouncevk_mem_create(void *device, Arena *arena, std::uint64_t size, std::uint64_t alignment,
	unsigned flags, std::uint8_t kind, std::uint16_t tiles, const void *reserved, void **made);
int ouncevk_queue_set_lost(void *queue, const char *file, int line, const char *message, ...);

/* The driver holds its lock. "No memory" from this block sends it to the next. */
int nvkmd_nvgpu_native_mem_create(void *device, Arena *arena, std::uint64_t size,
	std::uint64_t alignment, unsigned flags, std::uint8_t kind, std::uint16_t tiles,
	const void *reserved, void **made)
{
	/* A block of the same size for one large allocation gets no small ones. */
	if (arena != nullptr && arena->self == arena && arena->length == block_size &&
	    size <= largest_small && reserved == nullptr) {
		block.store(arena, std::memory_order_relaxed);
		if (end_of(*arena, size, alignment < page ? page : alignment) > block_size - kept) {
			if (sent_elsewhere.fetch_add(1, std::memory_order_relaxed) == 0)
				(void)std::fprintf(stderr, "vulkan: the driver's first 64 MiB are full; "
					"without the room kept there, submissions could fail now\n");
			if (made != nullptr)
				*made = nullptr;
			return out_of_device_memory;
		}
	}
	return ouncevk_mem_create(device, arena, size, alignment, flags, kind, tiles, reserved, made);
}

/* The driver asks this after each piece of work that the GPU finished. */
Result ouncarium_gpu_ioctl(u32 file, u32 request, void *argument)
{
	const Result result = nvIoctl(file, request, argument);
	if (request == channel_health) {
		channel.store(file, std::memory_order_relaxed);
		finished.store(armGetSystemTick(), std::memory_order_relaxed);
	}
	return result;
}

/* Says what is known: the GPU stopped, or the driver refused. */
int _vk_queue_set_lost(void *queue, const char *file, int line, const char *format, ...)
{
	char message[160];
	va_list arguments;
	va_start(arguments, format);
	(void)std::vsnprintf(message, sizeof(message), format, arguments);
	va_end(arguments);

	Health health{};
	const std::uint32_t gpu = channel.load(std::memory_order_relaxed);
	const Result asked = gpu != 0 ? nvIoctl(gpu, channel_health, &health) : 0;
	const std::uint64_t last = finished.load(std::memory_order_relaxed);
	(void)std::fprintf(stderr, "vulkan: a queue is lost: %s (%s:%d); the GPU's last finished work "
		"was %llu ms ago; channel: asked %#x, error %#x, %#x, status %#x\n", message, file, line,
		static_cast<unsigned long long>(armTicksToNs(armGetSystemTick() - last) / 1'000'000),
		asked, health.info32, health.info16, health.status);
	/* Only plain numbers: this thread may not hold the driver's lock. */
	if (const Arena *const arena = block.load(std::memory_order_relaxed); arena != nullptr)
		(void)std::fprintf(stderr, "vulkan: the driver's first 64 MiB: used up to %llu KiB, "
			"poisoned %d; %u allocations went elsewhere\n",
			static_cast<unsigned long long>(arena->cursor >> 10), arena->recycle_poisoned,
			sent_elsewhere.load(std::memory_order_relaxed));
	return ouncevk_queue_set_lost(queue, file, line, "%s", message);
}

} // extern "C"

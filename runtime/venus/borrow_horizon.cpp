// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/venus/borrow.hpp"

#include "runtime/kernel/lending.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <vector>

#include <switch.h>

namespace ouncarium::venus {
namespace {

constexpr std::size_t large = std::size_t{4} << 20;
/* The driver aligns its blocks itself and asks for that much more, or for more than that.
 * Borrowed memory is aligned to this already. */
constexpr std::size_t alignment = std::size_t{64} << 10;

thread_local bool borrowing;

/* Below this much heap, large blocks come from Linux. The rest is for what cannot be borrowed:
 * the video decoder, the engine, the code of apps, and everything small. One game took 300 MiB
 * for that. */
constexpr std::size_t little = std::size_t{512} << 20, enough = little + (std::size_t{128} << 20);
/* Down to this the heap helps out until Linux has cleared some, which takes seconds while it
 * writes much to the disk. Only then do pictures wait for it. */
constexpr std::size_t helping = std::size_t{224} << 20;
/* The driver puts what is smaller than half of this in blocks of this size, and a larger picture
 * in one of its own. */
constexpr std::size_t usual_block = std::size_t{16} << 20;
/* find_room() found little in the heap. */
std::atomic<bool> heap_is_short;
/* But what the driver wants next is there. */
std::atomic<bool> heap_helps;

/* A block from Linux for the driver. */
bool get_block(std::size_t bytes)
{
	if (!heap_helps.load(std::memory_order_relaxed))
		return lending::prepare(bytes, true);
	lending::expect(bytes);
	return true;
}

/* Memory for which the kernel did not turn the CPU's cache off. That is right for memory which
 * only the GPU sees, once nothing of it is in the cache. */
struct Cached final {
	std::mutex mutex;
	std::vector<const void *> blocks;
};
Cached &cached()
{
	[[clang::no_destroy]] static Cached made;
	return made;
}

} // namespace

std::size_t smallest_borrowed(bool visible) noexcept
{
	/* NVKMD_NVGPU_NATIVE_CHUNK_B; and what has a segment of its own. */
	return visible ? (std::size_t{8} << 20) + 1 : large;
}

bool can_borrow_visible() noexcept
{
	static std::mutex mutex;
	static bool known, can;
	const std::lock_guard lock{mutex};
	if (known)
		return can;
	/* Linux may have none just now, which says nothing about the next time. */
	if (!lending::prepare(lending::piece, true))
		return false;
	std::byte *const memory = lending::take(lending::piece);
	if (memory == nullptr)
		return false;
	known = true;
	can = [memory] {
		const Result on = svcSetMemoryAttribute(memory, lending::piece, MemAttr_IsUncached,
			MemAttr_IsUncached);
		const Result off = R_SUCCEEDED(on) ?
			svcSetMemoryAttribute(memory, lending::piece, MemAttr_IsUncached, 0) : 0;
		MemoryInfo info{};
		u32 page{};
		(void)svcQueryMemory(&info, &page, reinterpret_cast<u64>(memory));
		(void)std::fprintf(stderr, "lending: Linux's RAM without the CPU's cache: %#x, back: %#x "
			"(0 and 0 are right); kind %#x, attributes %#x, access %u\n", on, off, info.type,
			info.attr, info.perm);
		if (R_SUCCEEDED(off))
			(void)lending::give(memory);
		return R_SUCCEEDED(on) && R_SUCCEEDED(off);
	}();
	return can;
}

void find_room(std::size_t bytes) noexcept
{
	/* With what the GPU's order of pixels adds to a picture. */
	const std::size_t block = std::max(usual_block, bytes + bytes / 4);
	const bool was_short = heap_is_short.load(std::memory_order_relaxed);
	/* The question goes through every free piece, so not before each drawing. */
	static std::atomic<u64> asked;
	const u64 now = armGetSystemTick();
	if (bytes < large && now - asked.load(std::memory_order_relaxed) < armGetSystemTickFreq() / 10) {
		if (was_short)
			(void)get_block(block);
		return;
	}
	asked.store(now, std::memory_order_relaxed);
	const std::size_t free = heapGetFreeSize();
	const bool has_much = free >= (was_short ? enough : little);
	bool has_block = false;
	if (has_much || free >= helping + block) {
		/* It can be free in small pieces only. Without the line of assembly the compiler leaves
		 * both calls out, and says that there is a block. */
		void *const piece = std::malloc(block + alignment);
		asm volatile("" : : "r"(piece) : "memory");
		has_block = piece != nullptr;
		std::free(piece);
	}
	if (has_much && has_block) {
		if (was_short) {
			heap_is_short.store(false, std::memory_order_relaxed);
			lending::return_all();
		}
		return;
	}
	heap_helps.store(has_block, std::memory_order_relaxed);
	if (!can_borrow_visible() || !get_block(block))
		return;
	heap_is_short.store(true, std::memory_order_relaxed);
	static std::atomic<unsigned> said;
	if (!was_short && said.fetch_add(1, std::memory_order_relaxed) < 8)
		(void)std::fprintf(stderr, "lending: the heap has %zu MiB left%s; large pictures come from "
			"Linux's RAM now\n", free >> 20, has_block || !has_much ? "" : ", but no large block");
}

Borrowing::Borrowing() noexcept
{
	borrowing = true;
}

Borrowing::~Borrowing()
{
	borrowing = false;
}

} // namespace ouncarium::venus

/* What the driver calls. */
extern "C" {

void *ouncarium_gpu_malloc(std::size_t size)
{
	using namespace ouncarium;
	const bool is_short = venus::heap_is_short.load(std::memory_order_relaxed);
	if ((venus::borrowing || is_short) && size >= venus::large + venus::alignment)
		if (void *const memory = lending::take(size - venus::alignment); memory != nullptr)
			return memory;
	return std::malloc(size);
}

void ouncarium_gpu_free(void *memory)
{
	if (memory != nullptr && !ouncarium::lending::give(memory))
		std::free(memory);
}

/* The driver wants its own memory to be the heap's. The GPU takes this kind too, which the test
 * of the graphics shows (borrow_check.cpp). */
Result ouncarium_gpu_query(MemoryInfo *info, u32 *page, u64 address)
{
	using namespace ouncarium;
	const Result result = svcQueryMemory(info, page, address);
	const auto kind = info->type & MemState_Type;
	if (R_FAILED(result) || (kind != MemType_CodeMutable && kind != MemType_ModuleCodeMutable))
		return result;
	const auto *const memory = reinterpret_cast<const void *>(address);
	if (!lending::is_lent(memory))
		return result;
	info->type = (info->type & ~static_cast<u32>(MemState_Type)) | MemType_Heap;
	auto &cached = venus::cached();
	const std::lock_guard lock{cached.mutex};
	if (std::ranges::find(cached.blocks, memory) != cached.blocks.end())
		info->attr |= MemAttr_IsUncached;
	return result;
}

Result ouncarium_gpu_attribute(void *memory, u64 size, u32 mask, u32 value)
{
	using namespace ouncarium;
	auto &cached = venus::cached();
	if (value == 0) {
		const std::lock_guard lock{cached.mutex};
		if (std::erase(cached.blocks, memory) != 0) {
			armDCacheFlush(memory, size);
			return 0;
		}
	}
	const Result result = svcSetMemoryAttribute(memory, size, mask, value);
	/* Only for memory that no program sees: can_borrow_visible() says no otherwise. */
	if (R_SUCCEEDED(result) || value == 0 || !lending::is_lent(memory))
		return result;
	armDCacheFlush(memory, size);
	const std::lock_guard lock{cached.mutex};
	cached.blocks.push_back(memory);
	return 0;
}

} // extern "C"

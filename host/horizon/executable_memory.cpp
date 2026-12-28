// SPDX-License-Identifier: GPL-2.0-or-later
/* JIT memory on the console, in place of upstream's
 * darwin/cpu/jit_memory/executable_memory.cpp.
 *
 * kaiHEN's RO maps heap pages read-execute at a second address and keeps a
 * writable view of them for itself. The program writes code to a staging
 * buffer and publishes ranges of it through RO. The engine's gadgets do not
 * use any of this: they run from the program's own text.
 *
 * This calls kaiHEN's hooks for libounce's Jit API and not jitCreate(), which
 * prefers svcCreateCodeMemory whenever the loader hints that the call exists.
 * The hints do not know the host game's rights, and the call would end it. */
#include "cpu/jit_memory/executable_memory.hpp"
#include "host/port/code_publisher.hpp"
#include "host/port/jit_memory.hpp"
#include "code_address.hpp"
#include "jit_status.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>
#include <span>
#include <sys/mman.h>

#include <kaihen.h>
#include <switch.h>

extern "C" {
Result __nx_jit_map_code(void *rx_addr, void *src_addr, size_t size);
Result __nx_jit_unmap_code(void *rx_addr, void *src_addr, size_t size);
Result __nx_jit_map_alias(void *rx_addr, size_t size);
}

namespace uml::cpu::jit_memory {

namespace {

/* The sizes to try. Each costs twice as much of the heap. The console grants
 * 128 MiB too; six minutes of Android filled 72. */
constexpr std::size_t region_sizes[] = {96U << 20, 64U << 20};
/* The heap serves a block of larger alignment from a small pool beside its
 * main arena (libounce's switch2/malloc/malloc.c), which has no room for it. */
constexpr std::size_t block_alignment = 0x10000;

const char *status_stage = "not tried";
Result status_result;

class Region final {
public:
	Region() noexcept
	{
		Service ro;
		if (!passed("kaiHEN's RO session", kaihenGetRoSession(&ro)))
			return;
		for (const auto bytes : region_sizes)
			if (map(bytes))
				return;
	}

	[[nodiscard]] bool ready() const noexcept { return executable_ != nullptr; }
	[[nodiscard]] std::size_t bytes() const noexcept { return jit_.size; }

	[[nodiscard]] void *allocate(std::size_t size) noexcept
	{
		const auto bytes = round(size);
		std::lock_guard lock{mutex_};
		for (auto entry = free_.begin(); entry != free_.end(); ++entry) {
			if (entry->second < bytes)
				continue;
			const auto [offset, length] = *entry;
			free_.erase(entry);
			if (length > bytes)
				free_.emplace(offset + bytes, length - bytes);
			return executable_ + offset;
		}
		return nullptr;
	}

	void release(void *mapping, std::size_t size)
	{
		const auto offset = offset_of(mapping);
		auto bytes = round(size);
		std::lock_guard lock{mutex_};
		auto next = free_.lower_bound(offset);
		if (next != free_.end() && next->first == offset + bytes) {
			bytes += next->second;
			next = free_.erase(next);
		}
		if (next != free_.begin()) {
			const auto previous = std::prev(next);
			if (previous->first + previous->second == offset) {
				previous->second += bytes;
				return;
			}
		}
		free_.emplace(offset, bytes);
	}

	[[nodiscard]] void *alias(void *executable) const noexcept
	{
		return writable_ + offset_of(executable);
	}

	/* One request to RO, which costs about the same for four bytes as for a few
	 * hundred. */
	void publish(std::span<const ouncarium::code::Range> ranges)
	{
		static_assert(sizeof(ouncarium::code::Range) == sizeof(KaihenJitRange));
		std::lock_guard lock{publish_mutex_};
		++requests_.count;
		requests_.ranges += ranges.size();
		for (const auto &range : ranges)
			requests_.bytes += range.size;
		const u64 start = armGetSystemTick();
		const Result rc = kaihenJitPublishRanges(&jit_,
			reinterpret_cast<const KaihenJitRange *>(ranges.data()),
			ranges.size());
		requests_.ticks += armGetSystemTick() - start;
		/* Stale instructions at an address the engine is about to enter:
		 * nothing safe is left to do. */
		if (R_FAILED(rc))
			std::abort();
	}

	/* A single B instruction. */
	[[nodiscard]] bool is_link(const void *code, std::size_t size) const noexcept
	{
		if (size != 4)
			return false;
		const auto word = __atomic_load_n(
			reinterpret_cast<const std::uint32_t *>(
				writable_ + offset_of(code)), __ATOMIC_RELAXED);
		return (word & 0xfc00'0000U) == 0x1400'0000U;
	}

	[[nodiscard]] std::size_t offset_of(const void *executable) const noexcept
	{
		return static_cast<std::size_t>(
			static_cast<const std::byte *>(executable) - executable_);
	}

	[[nodiscard]] ouncarium::JitRequests requests() noexcept
	{
		std::lock_guard lock{publish_mutex_};
		return requests_;
	}

private:
	/* False when a region of this size cannot be had. */
	bool map(std::size_t region_bytes) noexcept
	{
		void *const backing = aligned_alloc(block_alignment, region_bytes);
		void *const staging = aligned_alloc(block_alignment, region_bytes);
		const auto [code, reservation] =
			ouncarium::reserve_code_address(backing, region_bytes);
		const Result no_memory = MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
		if (passed("heap", backing != nullptr && staging != nullptr ? 0 : no_memory) &&
		    passed("address space", reservation != nullptr ? 0 : no_memory) &&
		    passed("mapping code", __nx_jit_map_code(code, backing, region_bytes))) {
			if (passed("RO's writable view", __nx_jit_map_alias(code, region_bytes))) {
				jit_.type = JitType_SetProcessMemoryPermission;
				jit_.size = region_bytes;
				jit_.src_addr = backing;
				jit_.rx_addr = code;
				jit_.rw_addr = staging;
				jit_.rv = reservation;
				executable_ = code;
				writable_ = static_cast<std::byte *>(staging);
				free_.emplace(0, region_bytes);
				return true;
			}
			/* A backing RO still holds is not the heap's to reuse. */
			if (R_FAILED(__nx_jit_unmap_code(code, backing, region_bytes)))
				return false;
		}
		ouncarium::release_code_address(reservation);
		std::free(staging);
		std::free(backing);
		return false;
	}

	static bool passed(const char *stage, Result result) noexcept
	{
		status_stage = stage;
		status_result = result;
		return R_SUCCEEDED(result);
	}
	[[nodiscard]] static std::size_t round(std::size_t size) noexcept
	{
		return (size + host_page_bytes - 1) & ~(host_page_bytes - 1);
	}

	Jit jit_{};
	std::byte *executable_{};
	std::byte *writable_{};
	std::mutex mutex_;
	std::map<std::size_t, std::size_t> free_;

	std::mutex publish_mutex_;
	ouncarium::JitRequests requests_{};
};

[[nodiscard]] Region &region() noexcept
{
	[[clang::no_destroy]] static Region instance;
	return instance;
}

} // namespace

bool available() noexcept
{
	return region().ready();
}

void *allocate(std::size_t size) noexcept
{
	return available() ? region().allocate(size) : nullptr;
}

void release(void *mapping, std::size_t size)
{
	region().release(mapping, size);
}

void set_writable(bool) {}

void *writable_alias(void *executable) noexcept
{
	return region().alias(executable);
}

void invalidate_instruction_cache(void *code, std::size_t size)
{
	ouncarium::code::hand_over(region().offset_of(code), size,
		region().is_link(code, size),
		[](std::span<const ouncarium::code::Range> ranges) {
			region().publish(ranges);
		});
}

void retire_written_pages(void *, std::size_t) {}

void *reserve_guarded(std::size_t size) noexcept
{
	void *mapping = mmap(nullptr, size + 2 * host_page_bytes,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mapping == MAP_FAILED)
		return nullptr;
	auto *data = static_cast<std::byte *>(mapping) + host_page_bytes;
	if (mprotect(mapping, host_page_bytes, PROT_NONE) != 0 ||
	    mprotect(data + size, host_page_bytes, PROT_NONE) != 0) {
		(void)munmap(mapping, size + 2 * host_page_bytes);
		return nullptr;
	}
	return data;
}

void release_guarded(void *data, std::size_t size)
{
	(void)munmap(static_cast<std::byte *>(data) - host_page_bytes,
		size + 2 * host_page_bytes);
}

bool debugger_route() noexcept { return false; }
bool self_prepared_route() noexcept { return false; }
bool debugger_attached() noexcept { return false; }
RegionStatus prepare_debugger_region(std::size_t) noexcept
{
	return RegionStatus::unsupported;
}
void release_debugger() noexcept {}
std::size_t prepared_region_bytes() noexcept { return 0; }

} // namespace uml::cpu::jit_memory

namespace ouncarium {

std::size_t jit_memory_bytes() noexcept
{
	return uml::cpu::jit_memory::region().bytes();
}

JitRequests jit_requests() noexcept
{
	return uml::cpu::jit_memory::region().requests();
}

JitStatus jit_status() noexcept
{
	(void)uml::cpu::jit_memory::available();
	return {uml::cpu::jit_memory::status_stage, uml::cpu::jit_memory::status_result};
}

} // namespace ouncarium

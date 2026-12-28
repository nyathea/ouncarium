// SPDX-License-Identifier: GPL-2.0-or-later
/* JIT memory for the verification host, in place of upstream's
 * darwin/cpu/jit_memory/executable_memory.cpp.
 *
 * It works like the console's (host/horizon): the engine writes to a buffer of
 * its own, and code appears at its executable address only when the engine
 * publishes it. Code that it forgets to publish is missing here too. */
#include "cpu/jit_memory/executable_memory.hpp"
#include "host/port/code_publisher.hpp"
#include "host/port/jit_memory.hpp"

#include <cstdlib>
#include <libkern/OSCacheControl.h>

#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <sys/mman.h>
#include <unistd.h>

namespace uml::cpu::jit_memory {

namespace {

/* The size the console asks for first. OUNCARIUM_JIT_MIB sets another. */
constexpr std::size_t default_region_bytes = std::size_t{96} << 20;

class Region final {
public:
	Region() noexcept
	{
		const char *const setting = std::getenv("OUNCARIUM_JIT_MIB");
		const std::size_t region_bytes = setting != nullptr ?
			std::strtoull(setting, nullptr, 10) << 20 :
			default_region_bytes;
		const int fd = memfd_create("ouncarium-jit", 0);
		if (fd < 0)
			return;
		if (ftruncate(fd, static_cast<off_t>(region_bytes)) == 0) {
			void *code = mmap(nullptr, region_bytes,
				PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
			void *view = mmap(nullptr, region_bytes,
				PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			void *data = mmap(nullptr, region_bytes, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
			if (code != MAP_FAILED && view != MAP_FAILED &&
			    data != MAP_FAILED) {
				executable_ = static_cast<std::byte *>(code);
				published_ = static_cast<std::byte *>(view);
				writable_ = static_cast<std::byte *>(data);
				free_.emplace(0, region_bytes);
				bytes_ = region_bytes;
			}
		}
		close(fd);
	}

	[[nodiscard]] bool ready() const noexcept { return executable_ != nullptr; }
	[[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }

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
		auto offset = static_cast<std::size_t>(
			static_cast<std::byte *>(mapping) - executable_);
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
		return writable_ + (static_cast<std::byte *>(executable) - executable_);
	}

	[[nodiscard]] void *at(std::uint64_t offset) const noexcept
	{
		return executable_ + offset;
	}
	[[nodiscard]] std::uint64_t offset(const void *executable) const noexcept
	{
		return static_cast<std::uint64_t>(
			static_cast<const std::byte *>(executable) - executable_);
	}

	/* The second address of the code after the copy. */
	void *publish(void *executable, std::size_t size) const noexcept
	{
		std::byte *const to =
			published_ + (static_cast<std::byte *>(executable) - executable_);
		std::memcpy(to, alias(executable), size);
		return to;
	}

private:
	[[nodiscard]] static std::size_t round(std::size_t size) noexcept
	{
		return (size + host_page_bytes - 1) & ~(host_page_bytes - 1);
	}

	std::byte *executable_{};
	std::byte *published_{};
	std::byte *writable_{};
	std::size_t bytes_{};
	std::mutex mutex_;
	std::map<std::size_t, std::size_t> free_;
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

namespace {

void send(std::span<const ouncarium::code::Range> ranges)
{
	for (const auto [offset, size] : ranges) {
		void *const code = region().at(offset);
		void *const published = region().publish(code, size);
		sys_dcache_flush(published, size);
		sys_icache_invalidate(code, size);
	}
}

} // namespace

void invalidate_instruction_cache(void *code, std::size_t size)
{
	const auto word = *static_cast<const std::uint32_t *>(region().alias(code));
	const bool link = size == sizeof(word) &&
		(word & 0xfc00'0000U) == 0x1400'0000U;
	ouncarium::code::hand_over(region().offset(code), size, link, &send);
}

void retire_written_pages(void *, std::size_t) {}

void *reserve_guarded(std::size_t size) noexcept
{
	void *mapping = mmap(nullptr, size + 2 * host_page_bytes, PROT_NONE,
		MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (mapping == MAP_FAILED)
		return nullptr;
	auto *data = static_cast<std::byte *>(mapping) + host_page_bytes;
	if (mprotect(data, size, PROT_READ | PROT_WRITE) != 0) {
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

} // namespace ouncarium

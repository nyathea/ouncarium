// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/venus/memory.hpp"

#include "runtime/kernel/window.hpp"
#include "runtime/venus/include/port.h"

#include <cerrno>
#include <cstring>
#include <mutex>
#include <vector>

namespace ouncarium::venus {
namespace {

/* Far from the numbers of real descriptors. */
constexpr int first = 0x10000;

struct Table final {
	std::mutex mutex;
	std::vector<Block *> entries;
	Figures figures;
};

Table &table()
{
	[[clang::no_destroy]] static Table instance;
	return instance;
}

} // namespace

void hold(Block &block) noexcept
{
	block.users.fetch_add(1, std::memory_order_relaxed);
}

void drop(Block &block) noexcept
{
	if (block.users.fetch_sub(1, std::memory_order_acq_rel) != 1)
		return;
	if (block.release)
		block.release(block);
	delete &block;
}

int describe(Block &block)
{
	Table &all = table();
	std::lock_guard lock{all.mutex};
	hold(block);
	++all.figures.descriptors;
	for (std::size_t i = 0; i < all.entries.size(); ++i)
		if (all.entries[i] == nullptr) {
			all.entries[i] = &block;
			return first + static_cast<int>(i);
		}
	all.entries.push_back(&block);
	return first + static_cast<int>(all.entries.size()) - 1;
}

Block *described(int descriptor) noexcept
{
	Table &all = table();
	std::lock_guard lock{all.mutex};
	const auto index = static_cast<std::size_t>(descriptor - first);
	if (descriptor < first || index >= all.entries.size() || all.entries[index] == nullptr) {
		errno = EBADF;
		return nullptr;
	}
	hold(*all.entries[index]);
	return all.entries[index];
}

Block *make_shared_memory(std::size_t size)
{
	size = (size + window_page - 1) & ~(window_page - 1);
	std::byte *const data = allocate_window_memory(size);
	if (data == nullptr)
		return nullptr;
	std::memset(data, 0, size);
	auto *const block = new Block;
	block->pointer = data;
	block->size = size;
	block->release = [](Block &gone) {
		free_window_memory(gone.pointer, gone.size);
		Table &all = table();
		std::lock_guard lock{all.mutex};
		--all.figures.blocks;
		all.figures.bytes -= gone.size;
	};
	Table &all = table();
	std::lock_guard lock{all.mutex};
	++all.figures.blocks;
	all.figures.bytes += size;
	return block;
}

Figures figures() noexcept
{
	Table &all = table();
	std::lock_guard lock{all.mutex};
	return all.figures;
}

} // namespace ouncarium::venus

using namespace ouncarium::venus;

extern "C" {

int venus_dup(int fd)
{
	Block *const block = described(fd);
	if (block == nullptr)
		return -1;
	const int made = describe(*block);
	drop(*block);
	return made;
}

int venus_close(int fd)
{
	Block *block{};
	{
		Table &all = table();
		std::lock_guard lock{all.mutex};
		const auto index = static_cast<std::size_t>(fd - first);
		if (fd < first || index >= all.entries.size() || all.entries[index] == nullptr) {
			errno = EBADF;
			return -1;
		}
		block = all.entries[index];
		all.entries[index] = nullptr;
		--all.figures.descriptors;
	}
	drop(*block);
	return 0;
}

off_t venus_size(int fd)
{
	Block *const block = described(fd);
	if (block == nullptr)
		return -1;
	const auto size = static_cast<off_t>(block->size);
	drop(*block);
	return size;
}

/* The mapping holds the block, and there is one address for all. */
struct Mapped final {
	void *address;
	Block *block;
};
static std::mutex mapped_mutex;
[[clang::no_destroy]] static std::vector<Mapped> mapped;

void *venus_map(int fd, size_t size)
{
	Block *const block = described(fd);
	if (block == nullptr)
		return reinterpret_cast<void *>(-1);
	if (block->pointer == nullptr || size > block->size) {
		drop(*block);
		errno = EINVAL;
		return reinterpret_cast<void *>(-1);
	}
	std::lock_guard lock{mapped_mutex};
	mapped.push_back({block->pointer, block});
	return block->pointer;
}

int venus_unmap(void *address, size_t)
{
	Block *block{};
	{
		std::lock_guard lock{mapped_mutex};
		for (auto &entry : mapped)
			if (entry.address == address) {
				block = entry.block;
				entry = mapped.back();
				mapped.pop_back();
				break;
			}
	}
	if (block == nullptr) {
		errno = EINVAL;
		return -1;
	}
	drop(*block);
	return 0;
}

int venus_create_file(off_t size, const char *)
{
	Block *const block = make_shared_memory(static_cast<std::size_t>(size));
	if (block == nullptr) {
		errno = ENOMEM;
		return -1;
	}
	const int made = describe(*block);
	drop(*block);
	return made;
}

int venus_create_other_file(off_t, const char *)
{
	errno = ENOSYS;
	return -1;
}

void venus_rest(unsigned nanoseconds)
{
	const timespec time{0, static_cast<long>(nanoseconds)};
	(void)nanosleep(&time, nullptr);
}

} // extern "C"

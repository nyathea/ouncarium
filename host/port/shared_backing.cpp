// SPDX-License-Identifier: GPL-2.0-or-later
/* Guest RAM and shared mappings, in place of upstream's
 * darwin/memory/shared_backing.cpp.
 *
 * Upstream can map any page of guest RAM at a second address with vm_remap.
 * Horizon offers a game process no such call that is known to work, so this
 * port never makes one: guest RAM has one host address, and every view of it
 * is a pointer into that block. The software MMU needs nothing more. */
#include "memory/shared_backing.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <limits>
#include <mutex>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "host/port/guest_ram.hpp"

namespace uml::memory {

namespace {

constexpr std::size_t host_page = 4096;

struct GuestRam final {
	std::mutex mutex;
	std::byte *base{};
	std::size_t size{};
	dev_t device{};
	ino_t inode{};
	bool registered{};
	std::size_t borrowed_views{};
};

[[clang::no_destroy]] constinit GuestRam guest_ram;
/* Set before the guest starts, and never changed. */
[[clang::no_destroy]] constinit GuestRam window_ram;

/* The one address of memory in the window's block, or null for another descriptor. */
[[nodiscard]] std::byte *in_window(
	const struct stat &status, std::uint64_t offset, std::size_t length) noexcept
{
	if (!window_ram.registered || status.st_dev != window_ram.device ||
	    status.st_ino != window_ram.inode || length == 0 || offset > window_ram.size ||
	    length > window_ram.size - offset)
		return nullptr;
	return window_ram.base + offset;
}
std::atomic<unsigned> failure_reports{0};

[[nodiscard]] bool is_guest_ram_locked(const struct stat &status) noexcept
{
	return guest_ram.registered && status.st_dev == guest_ram.device &&
		status.st_ino == guest_ram.inode;
}

[[nodiscard]] bool in_guest_ram_locked(
	std::uint64_t offset, std::size_t length) noexcept
{
	return guest_ram.base != nullptr && length != 0 &&
		offset % host_page == 0 && offset <= guest_ram.size &&
		length <= guest_ram.size - offset;
}

} // namespace

SharedBackingView::SharedBackingView(
	void *data, std::size_t size, bool owns_mapping) noexcept
	: data_(data), size_(size), owns_mapping_(owns_mapping)
{
}

SharedBackingView::SharedBackingView(SharedBackingView &&other) noexcept
	: data_(other.data_), size_(other.size_),
	  owns_mapping_(other.owns_mapping_)
{
	other.data_ = nullptr;
	other.size_ = 0;
	other.owns_mapping_ = false;
}

SharedBackingView &SharedBackingView::operator=(
	SharedBackingView &&other) noexcept
{
	if (this == &other)
		return *this;
	reset();
	data_ = other.data_;
	size_ = other.size_;
	owns_mapping_ = other.owns_mapping_;
	other.data_ = nullptr;
	other.size_ = 0;
	other.owns_mapping_ = false;
	return *this;
}

SharedBackingView::~SharedBackingView()
{
	reset();
}

void SharedBackingView::reset() noexcept
{
	if (data_ != nullptr) {
		if (owns_mapping_) {
			(void)munmap(data_, size_);
		} else {
			std::lock_guard lock{guest_ram.mutex};
			if (guest_ram.borrowed_views != 0)
				--guest_ram.borrowed_views;
		}
	}
	data_ = nullptr;
	size_ = 0;
	owns_mapping_ = false;
}

bool register_anonymous_shared_backing(int fd) noexcept
{
	struct stat status {};
	if (fd < 0 || fstat(fd, &status) != 0)
		return false;
	std::lock_guard lock{guest_ram.mutex};
	if (guest_ram.registered) {
		errno = EBUSY;
		return false;
	}
	guest_ram.device = status.st_dev;
	guest_ram.inode = status.st_ino;
	guest_ram.registered = true;
	return true;
}

bool anonymous_shared_backing_registered() noexcept
{
	std::lock_guard lock{guest_ram.mutex};
	return guest_ram.registered;
}

bool is_anonymous_shared_backing(int fd) noexcept
{
	struct stat status {};
	if (fd < 0 || fstat(fd, &status) != 0)
		return false;
	std::lock_guard lock{guest_ram.mutex};
	return is_guest_ram_locked(status);
}

AnonymousBackingMemory anonymous_shared_backing_memory(
	std::uint64_t device, std::uint64_t inode) noexcept
{
	if (window_ram.registered &&
	    static_cast<std::uint64_t>(window_ram.device) == device &&
	    static_cast<std::uint64_t>(window_ram.inode) == inode)
		return {true, {window_ram.base, window_ram.size}};
	std::lock_guard lock{guest_ram.mutex};
	if (!guest_ram.registered ||
	    static_cast<std::uint64_t>(guest_ram.device) != device ||
	    static_cast<std::uint64_t>(guest_ram.inode) != inode)
		return {};
	return {true, {guest_ram.base, guest_ram.size}};
}

SharedBackingView acquire_shared_backing_view(int fd, std::uint64_t offset,
	std::size_t length, int protection) noexcept
{
	struct stat status {};
	if (fd < 0 || fstat(fd, &status) != 0)
		return {};
	if (std::byte *const data = in_window(status, offset, length); data != nullptr) {
		std::lock_guard lock{guest_ram.mutex};
		++guest_ram.borrowed_views;
		return SharedBackingView{data, length, false};
	}
	{
		std::lock_guard lock{guest_ram.mutex};
		if (is_guest_ram_locked(status)) {
			if (guest_ram.base == nullptr) {
				errno = EAGAIN;
				return {};
			}
			if (!in_guest_ram_locked(offset, length)) {
				errno = EINVAL;
				return {};
			}
			++guest_ram.borrowed_views;
			return SharedBackingView{
				guest_ram.base + offset, length, false};
		}
	}
	void *mapping = map_shared_backing(
		nullptr, length, protection, MAP_SHARED, fd, offset);
	if (mapping == MAP_FAILED)
		return {};
	return SharedBackingView{mapping, length, true};
}

void *map_shared_backing(void *address, std::size_t length, int protection,
	int flags, int fd, std::uint64_t offset) noexcept
{
	struct stat status {};
	if (fstat(fd, &status) != 0)
		return MAP_FAILED;
	if (std::byte *const data = in_window(status, offset, length); data != nullptr) {
		if ((flags & MAP_FIXED) == 0 || address == data)
			return data;
		errno = ENOTSUP;
		return MAP_FAILED;
	}
	{
		std::lock_guard lock{guest_ram.mutex};
		if (is_guest_ram_locked(status)) {
			if (!in_guest_ram_locked(offset, length)) {
				errno = EINVAL;
				return MAP_FAILED;
			}
			std::byte *const identity = guest_ram.base + offset;
			/* The one address this memory has. A caller that needs it
			 * somewhere else hears so instead of getting a copy. */
			if ((flags & MAP_FIXED) != 0 && address != identity) {
				errno = ENOTSUP;
				return MAP_FAILED;
			}
			return identity;
		}
	}
	if (offset > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) {
		errno = EOVERFLOW;
		return MAP_FAILED;
	}
	return mmap(address, length, protection, flags, fd,
		static_cast<off_t>(offset));
}

bool guest_ram_borrowed() noexcept
{
	std::lock_guard lock{guest_ram.mutex};
	return guest_ram.borrowed_views != 0;
}

int hand_back_anonymous_guest_ram(void *, std::size_t) noexcept
{
	std::lock_guard lock{guest_ram.mutex};
	if (guest_ram.borrowed_views != 0) {
		errno = EBUSY;
		return -1;
	}
	guest_ram.base = nullptr;
	guest_ram.size = 0;
	guest_ram.registered = false;
	return 0;
}

/* Guest RAM stays mapped for the life of the guest, so there is never a hole
 * to reserve, a range to keep, or a page to retain for a borrower. */
int reserve_host_range(void *, std::size_t) noexcept
{
	return 0;
}

bool keep_host_range(void *, std::size_t) noexcept
{
	return true;
}

bool host_range_kept(const void *, std::size_t) noexcept
{
	return false;
}

bool host_range_kept_within(const void *, std::size_t) noexcept
{
	return false;
}

bool retain_borrowed_guest_ram(void *, std::size_t) noexcept
{
	return true;
}

int mach_failure_errno(int result) noexcept
{
	return result == KERN_NO_SPACE || result == KERN_RESOURCE_SHORTAGE ?
		ENOMEM : EFAULT;
}

void report_mapping_failure(const char *what, const void *address,
	std::size_t length, int error) noexcept
{
	if (failure_reports.fetch_add(1, std::memory_order_relaxed) >= 16)
		return;
	std::fprintf(stderr, "guest memory: %s failed for %zu bytes at %p, errno=%d\n",
		what, length, address, error);
}

/* Horizon has no swap: every mapped page is resident. */
int wire_host_range(void *, std::size_t) noexcept
{
	return 0;
}

} // namespace uml::memory

namespace ouncarium {

bool set_guest_ram(void *base, std::size_t size) noexcept
{
	using uml::memory::guest_ram;
	if (base == nullptr || size == 0 ||
	    reinterpret_cast<std::uintptr_t>(base) % uml::memory::host_page != 0 ||
	    size % uml::memory::host_page != 0)
		return false;
	std::lock_guard lock{guest_ram.mutex};
	if (!guest_ram.registered || guest_ram.base != nullptr)
		return false;
	guest_ram.base = static_cast<std::byte *>(base);
	guest_ram.size = size;
	return true;
}

bool set_window_memory(int descriptor, void *base, std::size_t size) noexcept
{
	using uml::memory::window_ram;
	struct stat status {};
	if (window_ram.registered || base == nullptr || fstat(descriptor, &status) != 0 ||
	    static_cast<std::size_t>(status.st_size) != size)
		return false;
	window_ram.device = status.st_dev;
	window_ram.inode = status.st_ino;
	window_ram.base = static_cast<std::byte *>(base);
	window_ram.size = size;
	window_ram.registered = true;
	return true;
}

} // namespace ouncarium

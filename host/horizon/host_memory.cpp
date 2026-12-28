// SPDX-License-Identifier: GPL-2.0-or-later
/* mmap() for the engine, from Horizon's heap.
 *
 * A game process may not call svcMapPhysicalMemory, so every byte comes from
 * the heap that the loader gave the program. */
#include <sys/mman.h>

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <fcntl.h>
#include <map>
#include <new>
#include <mutex>

#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

#include "memory_object.hpp"

namespace {

constexpr std::size_t page = 0x1000;
/* The engine aligns some blocks to Apple's 16 KiB page. */
constexpr std::size_t block_alignment = 0x4000;

struct MemoryObject final {
	std::byte *data{};
	std::size_t size{};
	unsigned descriptors{};
	unsigned mappings{};
	std::uint64_t inode{};
	/* The memory belongs to somebody else (name_memory). */
	bool borrowed{};
};

struct Mapping final {
	std::size_t size{};
	MemoryObject *object{};
	/* Some pages do not have the heap's read-write permission. */
	bool restricted{};
};

struct State final {
	std::mutex mutex;
	std::map<std::uintptr_t, Mapping> mappings;
	std::uint64_t next_inode{1};
	int device{-1};
};

State &state()
{
	[[clang::no_destroy]] static State instance;
	return instance;
}

std::size_t round_up(std::size_t size)
{
	return (size + page - 1) & ~(page - 1);
}

void drop_object_locked(MemoryObject *object)
{
	if (object->descriptors != 0 || object->mappings != 0)
		return;
	if (!object->borrowed)
		std::free(object->data);
	delete object;
}

std::map<std::uintptr_t, Mapping>::iterator containing_locked(
	State &memory, std::uintptr_t address, std::size_t length)
{
	auto entry = memory.mappings.upper_bound(address);
	if (entry == memory.mappings.begin())
		return memory.mappings.end();
	--entry;
	if (address + length > entry->first + entry->second.size)
		return memory.mappings.end();
	return entry;
}

int set_permission(std::uintptr_t address, std::size_t length, int protection)
{
	const u32 permission = (protection & PROT_WRITE) != 0 ? Perm_Rw :
		(protection & PROT_READ) != 0 ? Perm_R : Perm_None;
	const Result rc = svcSetMemoryPermission(
		reinterpret_cast<void *>(address), length, permission);
	if (R_SUCCEEDED(rc))
		return 0;
	errno = EACCES;
	return -1;
}

/* --- memory objects as newlib descriptors --------------------------------- */

MemoryObject *object_of(void *file)
{
	return *static_cast<MemoryObject **>(file);
}

int object_open(struct _reent *, void *file, const char *, int, int)
{
	auto *object = new (std::nothrow) MemoryObject;
	if (object == nullptr) {
		errno = ENOMEM;
		return -1;
	}
	State &memory = state();
	std::lock_guard lock{memory.mutex};
	object->descriptors = 1;
	object->inode = memory.next_inode++;
	*static_cast<MemoryObject **>(file) = object;
	return 0;
}

int object_close(struct _reent *, void *file)
{
	std::lock_guard lock{state().mutex};
	MemoryObject *object = object_of(file);
	--object->descriptors;
	drop_object_locked(object);
	return 0;
}

int object_stat(struct _reent *, void *file, struct stat *status)
{
	std::lock_guard lock{state().mutex};
	const MemoryObject *object = object_of(file);
	std::memset(status, 0, sizeof(*status));
	status->st_dev = 0x6f64;
	status->st_ino = static_cast<ino_t>(object->inode);
	status->st_mode = S_IFREG | 0600;
	status->st_size = static_cast<off_t>(object->size);
	return 0;
}

/* An object gets its size once, before anything maps it. */
int object_truncate(struct _reent *reent, void *file, off_t length)
{
	std::lock_guard lock{state().mutex};
	MemoryObject *object = object_of(file);
	if (length <= 0 || object->data != nullptr) {
		reent->_errno = EINVAL;
		return -1;
	}
	const std::size_t size = round_up(static_cast<std::size_t>(length));
	object->data = static_cast<std::byte *>(aligned_alloc(
		block_alignment, (size + block_alignment - 1) & ~(block_alignment - 1)));
	if (object->data == nullptr) {
		reent->_errno = ENOMEM;
		return -1;
	}
	std::memset(object->data, 0, size);
	object->size = static_cast<std::size_t>(length);
	return 0;
}

const devoptab_t object_device = [] {
	devoptab_t device{};
	device.name = "ouncemem";
	device.structSize = sizeof(MemoryObject *);
	device.open_r = object_open;
	device.close_r = object_close;
	device.fstat_r = object_stat;
	device.ftruncate_r = object_truncate;
	return device;
}();

} // namespace

extern "C" {

int shm_open(const char *, int flags, mode_t mode)
{
	State &memory = state();
	{
		std::lock_guard lock{memory.mutex};
		if (memory.device < 0)
			memory.device = AddDevice(&object_device);
		if (memory.device < 0) {
			errno = ENFILE;
			return -1;
		}
	}
	return open("ouncemem:object", flags, mode);
}

int shm_unlink(const char *) /* objects have no names */
{
	return 0;
}

/* Upstream's run context makes a pipe to tell a watcher that it was asked to
 * stop. Nothing watches here, so two descriptors that hold nothing do. */
int pipe(int fds[2])
{
	fds[0] = shm_open("", O_RDWR, 0600);
	if (fds[0] < 0)
		return -1;
	fds[1] = shm_open("", O_RDWR, 0600);
	if (fds[1] >= 0)
		return 0;
	close(fds[0]);
	return -1;
}

/* The flags it sets on them mean nothing for a descriptor that never blocks and
 * is never inherited. The link takes this for every fcntl(): libounce's is for
 * sockets only, for which it matters (runtime/network). */
int __real_fcntl(int fd, int command, ...);
int __wrap_fcntl(int fd, int command, ...)
{
	if (__get_handle(fd) == nullptr) {
		errno = EBADF;
		return -1;
	}
	if (command == F_GETFL || command == F_SETFL) {
		va_list arguments;
		va_start(arguments, command);
		const int flags = command == F_SETFL ? va_arg(arguments, int) : 0;
		va_end(arguments);
		const int result = __real_fcntl(fd, command, flags);
		/* It is a descriptor, but not a socket. */
		return result < 0 && (errno == ENOTSOCK || errno == EBADF) ? 0 : result;
	}
	if (command == F_GETFD || command == F_SETFD)
		return 0;
	errno = ENOSYS;
	return -1;
}

void *mmap(void *address, size_t length, int protection, int flags, int fd,
	off_t offset)
{
	const std::size_t size = round_up(length);
	const auto target = reinterpret_cast<std::uintptr_t>(address);
	State &memory = state();
	if (size == 0 || size < length) {
		errno = EINVAL;
		return MAP_FAILED;
	}
	if ((flags & MAP_ANONYMOUS) != 0 && (flags & MAP_FIXED) != 0) {
		std::lock_guard lock{memory.mutex};
		const auto entry = containing_locked(memory, target, size);
		if (entry == memory.mappings.end() || target % page != 0) {
			errno = EINVAL;
			return MAP_FAILED;
		}
		if (protection == PROT_NONE)
			return address;
		if (entry->second.restricted &&
		    set_permission(target, size, PROT_READ | PROT_WRITE) != 0)
			return MAP_FAILED;
		std::memset(address, 0, size);
		return address;
	}
	if ((flags & MAP_ANONYMOUS) != 0) {
		void *data = aligned_alloc(block_alignment,
			(size + block_alignment - 1) & ~(block_alignment - 1));
		if (data == nullptr) {
			errno = ENOMEM;
			return MAP_FAILED;
		}
		/* A reservation is cleared as parts of it are taken. */
		if (protection != PROT_NONE)
			std::memset(data, 0, size);
		std::lock_guard lock{memory.mutex};
		memory.mappings.emplace(
			reinterpret_cast<std::uintptr_t>(data), Mapping{size});
		return data;
	}

	__handle *const handle = __get_handle(fd);
	std::lock_guard lock{memory.mutex};
	if (handle == nullptr || memory.device < 0 ||
	    handle->device != static_cast<unsigned>(memory.device)) {
		errno = EBADF;
		return MAP_FAILED;
	}
	MemoryObject *object = object_of(handle->fileStruct);
	if (offset < 0 || offset % page != 0 || object->data == nullptr ||
	    static_cast<std::size_t>(offset) + size > round_up(object->size) ||
	    (flags & (MAP_FIXED | MAP_PRIVATE)) != 0) {
		errno = EINVAL;
		return MAP_FAILED;
	}
	++object->mappings;
	/* Views of one object share an address, so they are counted on it and
	 * not listed as mappings of their own. */
	auto &entry = memory.mappings[reinterpret_cast<std::uintptr_t>(object->data)];
	entry.size = round_up(object->size);
	entry.object = object;
	return object->data + offset;
}

int munmap(void *address, size_t length)
{
	const auto target = reinterpret_cast<std::uintptr_t>(address);
	State &memory = state();
	std::lock_guard lock{memory.mutex};
	const auto entry = containing_locked(memory, target, round_up(length));
	if (entry == memory.mappings.end()) {
		errno = EINVAL;
		return -1;
	}
	if (MemoryObject *object = entry->second.object; object != nullptr) {
		if (--object->mappings == 0)
			memory.mappings.erase(entry);
		drop_object_locked(object);
		return 0;
	}
	/* The heap takes back whole blocks only. */
	if (entry->first != target || entry->second.size != round_up(length)) {
		errno = EINVAL;
		return -1;
	}
	if (entry->second.restricted &&
	    set_permission(target, entry->second.size, PROT_READ | PROT_WRITE) != 0)
		return -1;
	memory.mappings.erase(entry);
	std::free(address);
	return 0;
}

int mprotect(void *address, size_t length, int protection)
{
	const auto target = reinterpret_cast<std::uintptr_t>(address);
	State &memory = state();
	std::lock_guard lock{memory.mutex};
	const auto entry = containing_locked(memory, target, round_up(length));
	if (entry == memory.mappings.end() || target % page != 0 ||
	    (protection & PROT_EXEC) != 0) {
		errno = EINVAL;
		return -1;
	}
	if (!entry->second.restricted && protection == (PROT_READ | PROT_WRITE))
		return 0;
	if (set_permission(target, round_up(length), protection) != 0)
		return -1;
	entry->second.restricted = true;
	return 0;
}

int madvise(void *address, size_t length, int advice)
{
	if (advice == MADV_DONTNEED)
		std::memset(address, 0, length);
	return 0;
}

int mlock(const void *, size_t)
{
	return 0;
}

int munlock(const void *, size_t)
{
	return 0;
}

} // extern "C"

namespace ouncarium {

int name_memory(void *data, std::size_t size) noexcept
{
	const int fd = shm_open("", O_RDWR | O_CREAT, 0600);
	if (fd < 0)
		return -1;
	std::lock_guard lock{state().mutex};
	MemoryObject *object = object_of(__get_handle(fd)->fileStruct);
	object->data = static_cast<std::byte *>(data);
	object->size = size;
	object->borrowed = true;
	return fd;
}

} // namespace ouncarium

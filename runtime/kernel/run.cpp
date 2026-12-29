// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/run.hpp"

#include "runtime/kernel/lending.hpp"

#include "cpu/engine_factory.hpp"
#include "host/port/guest_ram.hpp"
#include "memory/mmu/address_layout.hpp"
#include "memory/shared_backing.hpp"
#include "runtime/context.hpp"
#include "runtime/devices/virtio.hpp"
#include "runtime/jit_cache.hpp"
#include "runtime/kernel/window.hpp"
#include "host/port/code_publisher.hpp"
#include "uml_darwin_cpu.h"
#include "uml_darwin_host.h"
#include "uml_darwin_memory.h"
#include "uml_ounce_host.h"

#include <cstdio>
#include <cstring>
#include <string_view>
#include <sys/stat.h>

namespace ouncarium {

namespace {

int ram_descriptor = -1;
int window_descriptor = -1;
std::size_t ram_bytes = 0;
std::uintptr_t ram_start = 0;

[[nodiscard]] int host_descriptor(int fd) noexcept
{
	if (fd == OUNCE_WINDOW_FD)
		return window_descriptor;
	return fd == OUNCE_RAM_FD ? ram_descriptor : fd;
}

int map_generation(unsigned long generation, void *address, int fd,
	unsigned long long offset, unsigned long length, int protection,
	int guest_code, int guest_writable)
{
	return darwin_uml_vm_map_generation(generation, address,
		host_descriptor(fd), offset, length, protection, guest_code,
		guest_writable);
}

int invalidate_code_frame(unsigned long generation, unsigned long address,
	unsigned long length, int fd, unsigned long long offset)
{
	return darwin_uml_vm_invalidate_code_frame(generation, address, length,
		host_descriptor(fd), offset);
}

int discard_if_stale(unsigned long address, int fd, unsigned long long offset)
{
	return darwin_uml_vm_discard_if_stale(
		address, host_descriptor(fd), offset);
}

int physmem(unsigned long long start, unsigned long long length)
{
	constexpr int invalid = -22;
	return start == ram_start && length == ram_bytes ? 0 : invalid;
}

void guest_shutdown(int kind, const char *command)
{
	auto *const context = uml::runtime::current_context();
	if (context != nullptr)
		(void)context->record_guest_shutdown(
			static_cast<uml::runtime::GuestShutdownKind>(kind),
			command == nullptr ? std::string_view{} : command);
}

const void *find_byte(const void *from, int byte, std::size_t length)
{
	return std::memchr(from, byte, length);
}

const char *find_character(const char *text, int character)
{
	return std::strchr(text, character);
}

struct Import final {
	std::string_view name;
	void *function;
};

#define SERVICE(name) {#name, reinterpret_cast<void *>(name)}

const Import imports[] = {
	{"darwin_uml_vm_map_generation", reinterpret_cast<void *>(map_generation)},
	{"darwin_uml_vm_invalidate_code_frame",
		reinterpret_cast<void *>(invalidate_code_frame)},
	{"darwin_uml_vm_discard_if_stale",
		reinterpret_cast<void *>(discard_if_stale)},
	{"darwin_uml_guest_shutdown", reinterpret_cast<void *>(guest_shutdown)},
	{"ounce_physmem", reinterpret_cast<void *>(physmem)},
	SERVICE(darwin_uml_enter_guest),
	SERVICE(darwin_uml_guest_compat_hwcap),
	SERVICE(darwin_uml_guest_compat_hwcap2),
	SERVICE(darwin_uml_guest_cpu_model_name),
	SERVICE(darwin_uml_guest_hwcap),
	SERVICE(darwin_uml_guest_hwcap2),
	SERVICE(darwin_uml_guest_sme_vector_length),
	SERVICE(darwin_uml_guest_top_byte_ignore),
	SERVICE(darwin_uml_static_guest_interrupt_sequence),
	SERVICE(darwin_uml_vm_activate),
	SERVICE(darwin_uml_vm_batch_begin),
	SERVICE(darwin_uml_vm_batch_end),
	SERVICE(darwin_uml_vm_destroy),
	SERVICE(darwin_uml_vm_flush_generation),
	SERVICE(darwin_uml_vm_invalidate_code),
	SERVICE(darwin_uml_vm_retry_fault),
	SERVICE(darwin_uml_vm_sync_from_backing),
	SERVICE(darwin_uml_vm_sync_from_buffer),
	SERVICE(darwin_uml_vm_unmap_generation),
	SERVICE(darwin_uml_vm_walker_lock),
	SERVICE(darwin_uml_vm_walker_unlock),
	SERVICE(ounce_abort),
	SERVICE(ounce_app_code_done),
	SERVICE(ounce_app_code_found),
	SERVICE(ounce_app_code_next),
	SERVICE(ounce_app_code_ran),
	SERVICE(ounce_app_code_reader),
	SERVICE(ounce_close),
	SERVICE(ounce_console),
	SERVICE(ounce_cpu_count),
	SERVICE(ounce_device_describe),
	SERVICE(ounce_device_config),
	SERVICE(ounce_device_config_changed),
	SERVICE(ounce_device_notify),
	SERVICE(ounce_device_reset),
	SERVICE(ounce_device_start),
	SERVICE(ounce_exit),
	SERVICE(ounce_lend_area),
	SERVICE(ounce_lend_done),
	SERVICE(ounce_lend_next),
	SERVICE(ounce_lender),
	SERVICE(ounce_memory_is),
	SERVICE(ounce_monotonic_ns),
	SERVICE(ounce_nonblocking),
	SERVICE(ounce_open),
	SERVICE(ounce_pipe),
	SERVICE(ounce_poll),
	SERVICE(ounce_pread),
	SERVICE(ounce_pwrite),
	SERVICE(ounce_transfer),
	SERVICE(ounce_power_button),
	SERVICE(ounce_watch_spins),
	SERVICE(ounce_watch_tasks),
	SERVICE(ounce_ran_code),
	SERVICE(ounce_random),
	SERVICE(ounce_screen_step),
	SERVICE(ounce_read),
	SERVICE(ounce_realtime_ns),
	SERVICE(ounce_size),
	SERVICE(ounce_sync),
	SERVICE(ounce_thread_create),
	SERVICE(ounce_thread_join),
	SERVICE(ounce_thread_word),
	SERVICE(ounce_wait),
	SERVICE(ounce_window),
	SERVICE(ounce_window_pointer),
	SERVICE(ounce_counter_frequency),
	SERVICE(ounce_wake),
	SERVICE(ounce_write),
	SERVICE(memcmp),
	SERVICE(memcpy),
	SERVICE(memmove),
	SERVICE(memset),
	SERVICE(strcmp),
	SERVICE(strlen),
	SERVICE(strncmp),
	SERVICE(strnlen),
	/* C++ overloads these two, differently in each C library. */
	{"memchr", reinterpret_cast<void *>(find_byte)},
	{"strchr", reinterpret_cast<void *>(find_character)},
};

} // namespace

void *kernel_import(std::string_view name) noexcept
{
	for (const auto &entry : imports)
		if (entry.name == name)
			return entry.function;
	return nullptr;
}

int run_kernel(std::uintptr_t entry, const KernelMemory &memory,
	const KernelOptions &options, std::string &failure)
{
	using namespace uml::runtime;
	constexpr std::size_t stub_bytes = 3 * 4096;
	const auto start = reinterpret_cast<std::uintptr_t>(memory.run);
	if (!uml::memory::configure_native_address_window(
		    start, start + memory.bytes + stub_bytes)) {
		failure = "the kernel's memory is at an address it cannot use";
		return -1;
	}
	/* The software MMU maps guest pages by this descriptor and trusts its
	 * size. With a wrong one every page fault would repeat for ever. */
	struct stat described {};
	if (fstat(memory.descriptor, &described) != 0 ||
	    static_cast<std::size_t>(described.st_size) != memory.bytes) {
		failure = "the descriptor of guest RAM does not have its size";
		return -1;
	}
	if (!uml::memory::register_anonymous_shared_backing(memory.descriptor) ||
	    !set_guest_ram(memory.run, memory.bytes)) {
		failure = "guest RAM is already registered";
		return -1;
	}
	ram_descriptor = memory.descriptor;
	ram_bytes = memory.bytes;
	ouncarium::devices::set_memory(
		{reinterpret_cast<std::byte *>(start), memory.bytes});
	ram_start = start;
	lending::set_ram({reinterpret_cast<std::byte *>(start), memory.bytes});
	window_descriptor = open_window();
	if (window_descriptor < 0)
		(void)std::fprintf(stderr, "kernel: no window for the GPU's memory\n");

	Context context;
	const bool jit = options.engine == uml::cpu::EngineKind::jit;
	if (context.set_execution_engine(jit ? ExecutionEngine::jit :
			ExecutionEngine::gadgets) != 0) {
		failure = "this host has no such engine";
		return -1;
	}
	context.set_top_byte_ignore(true);
	if (jit) {
		constexpr std::size_t per_cpu = std::size_t{128} << 20;
		if (!fit_jit_cache(options.cpus, per_cpu) ||
		    !uml::cpu::acquire_translation_cache_run_session()) {
			failure = "cannot set up the JIT's code cache";
			return -1;
		}
	}
	const ActiveRunRouteScope route{context, nullptr};
	const RunScope run{context};
	if (!run.entered()) {
		failure = "a kernel already ran";
		return -1;
	}

	std::vector<std::string> arguments{"linux",
		"mem=" + std::to_string(memory.bytes >> 20) + "M",
		"ncpus=" + std::to_string(options.cpus)};
	arguments.insert(arguments.end(), options.arguments.begin(),
		options.arguments.end());
	std::vector<char *> vector;
	for (auto &argument : arguments)
		vector.push_back(argument.data());
	vector.push_back(nullptr);
	char *environment[] = {nullptr};
	const auto kernel = reinterpret_cast<int (*)(int, char **, char **)>(entry);
	const int status = kernel(static_cast<int>(arguments.size()),
		vector.data(), environment);
	lending::stop();
	devices::stop_all();
	if (jit) {
		uml::cpu::release_translation_cache_run_session();
		code::stop();
	}
	return status;
}

} // namespace ouncarium

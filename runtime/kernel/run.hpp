// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "cpu/engine.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ouncarium {

struct KernelOptions final {
	uml::cpu::EngineKind engine{uml::cpu::EngineKind::gadgets};
	unsigned cpus{1};
	/* The kernel's command line, one option in each string. */
	std::vector<std::string> arguments;
};

/* The memory that holds the kernel's image and, directly after it, the rest of
 * guest RAM. The host provides it: `write` is where the loader writes the
 * image, `run` is where the kernel uses all of it. */
struct KernelMemory final {
	std::byte *write{};
	std::byte *run{};
	std::size_t bytes{};
	/* Names the same memory to the software MMU. */
	int descriptor{-1};
};

/* Runs a loaded kernel to its end on the calling thread, which is its first
 * CPU. One run per process. Returns the kernel's exit status, or a negative
 * number with `failure` set when it did not start. */
[[nodiscard]] int run_kernel(std::uintptr_t entry, const KernelMemory &memory,
	const KernelOptions &options, std::string &failure);

/* Asks the running kernel to end in good order: process 1 of the guest gets a
 * SIGINT, or everything stops at once when it has not asked for that. Each host
 * has its own. Usable in a signal handler. */
void press_power_button() noexcept;

/* The function that a kernel import names, or null. */
[[nodiscard]] void *kernel_import(std::string_view name) noexcept;

} // namespace ouncarium

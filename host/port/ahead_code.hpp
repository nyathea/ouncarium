// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <span>
#include <string>

/* The code of Android's own libraries, translated ahead of time by Kernarium's
 * rewriter (tools/convert-android.py makes the file). Upstream has it in the program. Here it
 * is a file beside Android's disk, and it may come while the guest runs already. */
namespace ouncarium {

inline std::atomic<bool> ahead_code_loaded{false};

/* Whether guest code may enter it. */
[[nodiscard]] inline bool ahead_code_ready() noexcept
{
	return ahead_code_loaded.load(std::memory_order_acquire);
}

/* Reads the file and has the engine use it from then on, for the rest of the process.
 * Returns what went wrong. Everything works without it, only slower. */
[[nodiscard]] std::string load_ahead_code(const char *path,
	const std::atomic<bool> &stop);

/* Fills memory that the program can write, then makes it one that it can run and
 * read. `fill` says whether it did. Returns an address of null, and why, when it
 * cannot be done (host/HOST/ahead_memory.cpp). */
struct AheadMemory final {
	const std::byte *code{};
	std::string failure;
	std::size_t bytes{};
	/* The host's own. */
	void *source{};
	void *reservation{};
};
[[nodiscard]] AheadMemory make_ahead_memory(std::size_t bytes,
	const std::function<bool(std::span<std::byte>)> &fill);
/* Nothing runs or reads it any more. */
void free_ahead_memory(const AheadMemory &memory);
/* A file in such memory. */
[[nodiscard]] AheadMemory read_ahead_code(const char *path, const std::atomic<bool> &stop);

/* Whether the calling thread only gets what the guest leaves of the CPUs, or comes before it. */
void work_behind_guest(bool behind);

/* The file in memory once load_ahead_code() has succeeded. */
[[nodiscard]] std::span<const std::byte> ahead_code() noexcept;
/* Whether it is one of tools/convert-android.py, whose code does with less. */
[[nodiscard]] bool ahead_code_is_lean() noexcept;

} // namespace ouncarium

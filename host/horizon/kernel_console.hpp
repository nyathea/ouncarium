// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>
#include <string_view>

namespace ouncarium {

/* Where the kernel's console output goes. The function is called from any of
 * the kernel's threads, one call at a time. Set it before the kernel runs. */
void set_console_output(void (*output)(std::string_view)) noexcept;

/* Called, once, when the kernel gives up instead of returning from main(). The
 * calling thread never runs again. */
void set_kernel_end(void (*ended)(const char *how)) noexcept;

/* Makes the calling thread one that runs guest CPU `cpu`, on a core of its
 * own. The kernel does this for every CPU but the first, whose thread the
 * program provides. */
void become_guest_cpu(int cpu) noexcept;

/* How often a thread of the kernel slept on although what it waited for had happened. */
[[nodiscard]] unsigned long late_wakes() noexcept;

/* What a guest CPU did since the kernel began. */
struct CpuUse final {
	double asleep{};          /* seconds */
	double ran{};             /* seconds that its thread had a core */
	std::uint64_t sleeps{};
	std::uint32_t spins{};    /* may start again at 0 */
};
constexpr int most_cpus = 8;
[[nodiscard]] CpuUse cpu_use(int cpu) noexcept;
[[nodiscard]] bool cpu_sleeps(int cpu) noexcept;
/* What it runs now. False while the kernel starts. */
struct Running final {
	std::uint32_t thread{};
	std::uint32_t process{};
	char name[16]{};
};
[[nodiscard]] bool cpu_runs(int cpu, Running &task) noexcept;
/* How many times any thread woke another one with a system call. */
[[nodiscard]] std::uint64_t wakes() noexcept;

} // namespace ouncarium

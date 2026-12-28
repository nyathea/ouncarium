// SPDX-License-Identifier: GPL-2.0-or-later
/* The graphics card's window: guest-physical addresses above all RAM, at which the guest finds
 * memory that the GPU's driver made. Every page has the one address that the driver knows. The
 * window itself takes no memory. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace ouncarium {

inline constexpr std::size_t window_page = 4096;
/* The guest's graphics driver puts whole pieces of this in the window. */
inline constexpr std::size_t window_alignment = 16384;
inline constexpr std::uint64_t window_bytes = std::uint64_t{4} << 30;

/* Memory that can be in the window, in whole pages; null without any left. */
[[nodiscard]] std::byte *allocate_window_memory(std::size_t size) noexcept;
void free_window_memory(std::byte *data, std::size_t size) noexcept;
/* Whether only that can be. */
[[nodiscard]] bool window_memory_is_separate() noexcept;

/* The caller keeps the memory until it is out of the window. False when it cannot be there. */
[[nodiscard]] bool put_in_window(std::uint64_t distance, std::span<std::byte> memory);
void take_out_of_window(std::uint64_t distance);
void empty_window();

/* For run_kernel(): the descriptor behind OUNCE_WINDOW_FD, after the engine knows it. */
[[nodiscard]] int open_window();

} // namespace ouncarium

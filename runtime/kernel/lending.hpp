// SPDX-License-Identifier: GPL-2.0-or-later
/* RAM that Linux does not need just now, for the GPU's large pieces of memory (the kernel's side
 * is arch/um/os-Ounce/lend.c). What the guest's Vulkan programs draw comes from it, and it goes
 * back to Linux when they are done. Nobody has to keep that much memory back for them. */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace ouncarium::lending {

/* Linux lends and takes back whole pieces of this. */
inline constexpr std::size_t piece = std::size_t{4} << 20;

/* How much of RAM Linux keeps free of what it cannot move. Before the kernel starts; without it
 * nothing is lent. */
void allow(std::size_t bytes) noexcept;
void set_ram(std::span<std::byte> ram) noexcept;
/* The kernel has ended: nobody waits for it any more. */
void stop() noexcept;

/* Asks Linux, and waits, until take() has `bytes`: in one block, or in pieces. Never with a lock
 * held that a thread of the guest's could want. False when Linux has not that much. */
[[nodiscard]] bool prepare(std::size_t bytes, bool one_block);
/* Asks for one block as well, but does not wait: take() may have it later. */
void expect(std::size_t bytes) noexcept;
/* Of what is lent already, at a multiple of 64 KiB; null without a block of that size. What is in
 * it is old. Neither this nor give() waits. */
[[nodiscard]] std::byte *take(std::size_t bytes) noexcept;
/* False for memory that take() did not give. */
bool give(void *memory) noexcept;
/* Whether it is in the part of RAM that is lent. */
[[nodiscard]] bool is_lent(const void *memory) noexcept;
/* Where RAM has it, or a negative number for memory that is not RAM. */
[[nodiscard]] std::int64_t distance_in_ram(const void *memory, std::size_t bytes) noexcept;

/* No program is left that borrows: everything goes back that nobody has. */
void return_all() noexcept;
/* Now and then: what nobody wanted for a while goes back, but for a block for the next picture. */
void settle() noexcept;

/* Whether somebody still has any: then RAM has to stay where it is. */
[[nodiscard]] bool in_use() noexcept;

/* What the GPU has of Linux's RAM now. */
[[nodiscard]] std::size_t lent() noexcept;
/* A line for the log; empty when nothing was ever lent. */
[[nodiscard]] std::string describe();

} // namespace ouncarium::lending

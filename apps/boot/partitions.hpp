// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

/* The partition tables of Android's disks (GPT). */

/* Something to write to a disk, and how many zeros come after it. */
struct DiskPiece final {
	std::uint64_t offset;
	std::vector<unsigned char> data;
	std::uint64_t zeros;
};

/* The first bytes of a disk that have the whole table. */
constexpr std::size_t table_bytes = 34 * 512;

/* An empty disk for Android to write to, as Kernarium's app makes it. What no piece has
 * can be anything, such as old data of the SD card: Android makes its file systems itself at
 * its first start. */
[[nodiscard]] std::vector<DiskPiece> new_android_disk(std::uint64_t bytes);

/* The new tables of a disk that has become larger: its last partition gets the room. If they are written
 * in this order, one of the two tables is good at any time. Empty when the disk has no good
 * table. Android makes the file system larger at its next start. */
[[nodiscard]] std::vector<DiskPiece> enlarge_disk(std::span<const unsigned char> table,
	std::uint64_t bytes);

/* Where a partition starts, or 0. */
[[nodiscard]] std::uint64_t find_partition(std::span<const unsigned char> table, std::string_view name);

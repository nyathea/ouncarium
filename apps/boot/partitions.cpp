// SPDX-License-Identifier: GPL-2.0-or-later
#include "partitions.hpp"

#include <algorithm>
#include <cstring>
#include <string>

#include <zlib.h>

namespace {

constexpr std::uint64_t sector = 512, mebibyte = std::uint64_t{1} << 20;
constexpr std::size_t entries = 128, entry_bytes = 128;
constexpr std::uint64_t entry_sectors = entries * entry_bytes / sector;
/* What stays free at the end of Android's disk. */
constexpr std::uint64_t free_end = mebibyte;

using Bytes = std::vector<unsigned char>;

template <typename Number>
void put(unsigned char *to, Number value)
{
	std::memcpy(to, &value, sizeof(value));
}
template <typename Number>
Number get(const unsigned char *from)
{
	Number value;
	std::memcpy(&value, from, sizeof(value));
	return value;
}

/* The first three fields of a GUID are numbers, with the low byte first. */
void put_guid(unsigned char *to, std::string_view text)
{
	constexpr int places[] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
	const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
	std::size_t at = 0;
	for (const int place : places) {
		if (text[at] == '-')
			++at;
		to[place] = static_cast<unsigned char>(digit(text[at]) << 4 | digit(text[at + 1]));
		at += 2;
	}
}

void put_entry(unsigned char *to, std::string_view name, std::string_view guid,
	std::uint64_t start, std::uint64_t end)
{
	put_guid(to, "0fc63daf-8483-4772-8e79-3d69d8477de4");
	put_guid(to + 16, guid);
	put(to + 32, start / sector);
	put(to + 40, end / sector - 1);
	for (std::size_t index = 0; index < name.size(); ++index)
		to[56 + 2 * index] = static_cast<unsigned char>(name[index]);
}

Bytes header(const unsigned char *disk_guid, const Bytes &table, std::uint64_t own, std::uint64_t other,
	std::uint64_t table_at, std::uint64_t last)
{
	Bytes made(sector);
	std::memcpy(made.data(), "EFI PART", 8);
	put<std::uint32_t>(&made[8], 0x10000);
	put<std::uint32_t>(&made[12], 92);
	put(&made[24], own);
	put(&made[32], other);
	put<std::uint64_t>(&made[40], 2 + entry_sectors);
	put<std::uint64_t>(&made[48], last - entry_sectors - 1);
	std::memcpy(&made[56], disk_guid, 16);
	put(&made[72], table_at);
	put<std::uint32_t>(&made[80], entries);
	put<std::uint32_t>(&made[84], entry_bytes);
	put(&made[88], static_cast<std::uint32_t>(crc32(0, table.data(), static_cast<uInt>(table.size()))));
	put(&made[16], static_cast<std::uint32_t>(crc32(0, made.data(), 92)));
	return made;
}

/* The table at the end first. */
std::vector<DiskPiece> tables(const unsigned char *disk_guid, const Bytes &table, std::uint64_t bytes)
{
	const std::uint64_t last = bytes / sector - 1;
	/* For programs that do not know this kind of table: all of the disk is taken. */
	Bytes old_kind(sector);
	const unsigned char start[] = {0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF};
	std::memcpy(&old_kind[446], start, sizeof(start));
	put<std::uint32_t>(&old_kind[454], 1);
	put(&old_kind[458], static_cast<std::uint32_t>(std::min<std::uint64_t>(last, 0xFFFFFFFF)));
	old_kind[510] = 0x55;
	old_kind[511] = 0xAA;
	std::vector<DiskPiece> pieces;
	pieces.push_back({(last - entry_sectors) * sector, table, 0});
	pieces.push_back({last * sector, header(disk_guid, table, last, 1, last - entry_sectors, last), 0});
	pieces.push_back({2 * sector, table, 0});
	pieces.push_back({sector, header(disk_guid, table, 1, last, 2, last), 0});
	pieces.push_back({0, old_kind, 0});
	return pieces;
}

bool is_good(std::span<const unsigned char> table)
{
	if (table.size() < table_bytes)
		return false;
	Bytes first{table.begin() + sector, table.begin() + sector + 92};
	const auto sum = get<std::uint32_t>(&first[16]);
	put<std::uint32_t>(&first[16], 0);
	return std::memcmp(first.data(), "EFI PART", 8) == 0 && crc32(0, first.data(), 92) == sum &&
		get<std::uint64_t>(&first[72]) == 2 && get<std::uint32_t>(&first[80]) == entries &&
		get<std::uint32_t>(&first[84]) == entry_bytes &&
		crc32(0, table.data() + 2 * sector, entries * entry_bytes) == get<std::uint32_t>(&first[88]);
}

} // namespace

std::vector<DiskPiece> new_android_disk(std::uint64_t bytes)
{
	/* From partition-layout.json of Kernarium's release, layout version 1. */
	struct Partition final {
		std::string_view name, guid;
		std::uint64_t start, end;
	};
	const Partition partitions[] = {
		{"misc", "0c75e9c7-83e5-5561-b210-8392111fdb97", mebibyte, 2 * mebibyte},
		{"metadata", "936c6b70-34c2-5de7-94cf-ea7180856311", 2 * mebibyte, 18 * mebibyte},
		{"userdata", "523abb36-1f98-5d08-92d0-31c3c8a47304", 64 * mebibyte, bytes - free_end},
	};
	unsigned char guid[16];
	put_guid(guid, "6917c8fc-d2af-5438-8fec-68f845a8d595");
	Bytes table(entries * entry_bytes);
	std::size_t at = 0;
	for (const auto &partition : partitions) {
		put_entry(&table[at], partition.name, partition.guid, partition.start, partition.end);
		at += entry_bytes;
	}
	auto pieces = tables(guid, table, bytes);
	/* Without its start, a file system that was there once is gone. */
	for (const auto &partition : partitions)
		pieces.push_back({partition.start, {}, std::min(partition.end - partition.start, 4 * mebibyte)});
	return pieces;
}

std::vector<DiskPiece> enlarge_disk(std::span<const unsigned char> old, std::uint64_t bytes)
{
	if (!is_good(old))
		return {};
	Bytes table{old.begin() + 2 * sector, old.begin() + table_bytes};
	unsigned char *last = nullptr;
	for (std::size_t at = 0; at < table.size(); at += entry_bytes)
		if (get<std::uint64_t>(&table[at + 32]) != 0 &&
		    (last == nullptr || get<std::uint64_t>(&table[at + 40]) > get<std::uint64_t>(last + 40)))
			last = &table[at];
	const std::uint64_t end = (bytes - free_end) / sector - 1;
	if (last == nullptr || end < get<std::uint64_t>(last + 40))
		return {};
	put(last + 40, end);
	return tables(&old[sector + 56], table, bytes);
}

std::uint64_t find_partition(std::span<const unsigned char> table, std::string_view name)
{
	if (!is_good(table))
		return 0;
	for (std::size_t index = 0; index < entries; ++index) {
		const unsigned char *const entry = &table[2 * sector + index * entry_bytes];
		std::string own;
		for (std::size_t at = 56; at < entry_bytes && entry[at] != 0; at += 2)
			own += static_cast<char>(entry[at]);
		if (own == name)
			return get<std::uint64_t>(entry + 32) * sector;
	}
	return 0;
}

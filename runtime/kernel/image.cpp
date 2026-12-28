// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/image.hpp"

#include <algorithm>
#include <cstring>
#include <limits>

namespace ouncarium {

namespace {

constexpr std::uint64_t page = 4096;

struct Header final {
	unsigned char ident[16];
	std::uint16_t type, machine;
	std::uint32_t version;
	std::uint64_t entry, phoff, shoff;
	std::uint32_t flags;
	std::uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Segment final {
	std::uint32_t type, flags;
	std::uint64_t offset, vaddr, paddr, filesz, memsz, align;
};
struct Dynamic final {
	std::uint64_t tag, value;
};
struct Relocation final {
	std::uint64_t offset, info;
	std::int64_t addend;
};
struct Symbol final {
	std::uint32_t name;
	unsigned char info, other;
	std::uint16_t section;
	std::uint64_t value, size;
};

template<typename T>
bool read(std::span<const std::byte> from, std::uint64_t offset, T &value)
{
	if (offset > from.size() || sizeof(T) > from.size() - offset)
		return false;
	std::memcpy(&value, from.data() + offset, sizeof(T));
	return true;
}

} // namespace

KernelImage::KernelImage(std::span<const std::byte> file) : file_{file}
{
	Header header;
	if (!read(file, 0, header) ||
	    std::memcmp(header.ident, "\177ELF\2\1", 6) != 0 ||
	    header.type != 3 || header.machine != 183 ||
	    header.phentsize != sizeof(Segment)) {
		failure_ = "not a position-independent arm64 ELF file";
		return;
	}
	std::uint64_t first = std::numeric_limits<std::uint64_t>::max();
	std::uint64_t last = 0;
	std::uint64_t code_end = 0;
	std::uint64_t data_start = std::numeric_limits<std::uint64_t>::max();
	for (unsigned index = 0; index < header.phnum; ++index) {
		Segment segment;
		if (!read(file, header.phoff + index * sizeof(segment), segment)) {
			failure_ = "truncated program headers";
			return;
		}
		if (segment.type != 1 || segment.memsz == 0)
			continue;
		if (segment.filesz > segment.memsz || segment.offset > file.size() ||
		    segment.filesz > file.size() - segment.offset ||
		    segment.memsz > (std::uint64_t{1} << 30) ||
		    segment.vaddr > (std::uint64_t{1} << 48)) {
			failure_ = "bad segment";
			return;
		}
		first = std::min(first, segment.vaddr & ~(page - 1));
		last = std::max(last, segment.vaddr + segment.memsz);
		constexpr std::uint32_t writable = 2;
		if ((segment.flags & writable) == 0)
			code_end = std::max(code_end, segment.vaddr + segment.memsz);
		else
			data_start = std::min(data_start, segment.vaddr & ~(page - 1));
		constexpr std::uint32_t executable = 1;
		if ((segment.flags & writable) != 0 &&
		    (segment.flags & executable) != 0) {
			failure_ = "the kernel has code in writable memory";
			return;
		}
	}
	if (last <= first || last - first > (std::uint64_t{1} << 30) ||
	    header.entry < first || header.entry >= last) {
		failure_ = "no loadable segments";
		return;
	}
	if (code_end > data_start || data_start > last) {
		failure_ = "the kernel's code is not in front of its data";
		return;
	}
	first_ = first;
	code_bytes_ = data_start - first;
	entry_ = header.entry;
	bytes_ = (last - first + page - 1) & ~(page - 1);
}

std::uintptr_t KernelImage::entry(std::uintptr_t run) const noexcept
{
	return run + (entry_ - first_);
}

std::string KernelImage::load(std::byte *write, std::uintptr_t run,
	const std::function<void *(std::string_view)> &import) const
{
	Header header;
	if (!failure_.empty() || !read(file_, 0, header))
		return failure_;
	Segment dynamic{};
	for (unsigned index = 0; index < header.phnum; ++index) {
		Segment segment;
		if (!read(file_, header.phoff + index * sizeof(segment), segment))
			return "truncated program headers";
		if (segment.type == 1)
			std::memcpy(write + (segment.vaddr - first_),
				file_.data() + segment.offset, segment.filesz);
		else if (segment.type == 2)
			dynamic = segment;
	}
	const std::span<const std::byte> image{write, bytes_};
	std::uint64_t rela = 0, rela_bytes = 0, plt = 0, plt_bytes = 0;
	std::uint64_t symbols = 0, strings = 0;
	for (std::uint64_t offset = 0; offset + sizeof(Dynamic) <= dynamic.memsz;
	     offset += sizeof(Dynamic)) {
		Dynamic entry;
		if (!read(image, dynamic.vaddr - first_ + offset, entry))
			return "bad dynamic section";
		switch (entry.tag) {
		case 2: plt_bytes = entry.value; break;
		case 5: strings = entry.value - first_; break;
		case 6: symbols = entry.value - first_; break;
		case 7: rela = entry.value - first_; break;
		case 8: rela_bytes = entry.value; break;
		case 23: plt = entry.value - first_; break;
		default: break;
		}
		if (entry.tag == 0)
			break;
	}

	std::string missing;
	const auto resolve = [&](std::uint64_t index, std::uint64_t &value) {
		Symbol symbol;
		if (!read(image, symbols + index * sizeof(symbol), symbol))
			return false;
		if (symbol.section != 0) {
			value = run + (symbol.value - first_);
			return true;
		}
		if (strings + symbol.name >= image.size())
			return false;
		const auto *const name = reinterpret_cast<const char *>(
			image.data() + strings + symbol.name);
		const std::string_view text{name, strnlen(name,
			image.size() - strings - symbol.name)};
		void *const found = import(text);
		constexpr unsigned weak = 2;
		if (found == nullptr && symbol.info >> 4 != weak)
			missing += " " + std::string{text};
		value = reinterpret_cast<std::uintptr_t>(found);
		return true;
	};
	const auto relocate = [&](std::uint64_t table, std::uint64_t length) {
		for (std::uint64_t at = 0; at < length; at += sizeof(Relocation)) {
			Relocation entry;
			if (!read(image, table + at, entry))
				return false;
			const auto type = static_cast<std::uint32_t>(entry.info);
			if (type == 0)
				continue;
			std::uint64_t value = 0;
			switch (type) {
			case 1027: /* R_AARCH64_RELATIVE */
				value = run + (static_cast<std::uint64_t>(entry.addend) -
					first_);
				break;
			case 257: /* R_AARCH64_ABS64 */
			case 1025: /* R_AARCH64_GLOB_DAT */
			case 1026: /* R_AARCH64_JUMP_SLOT */
				if (!resolve(entry.info >> 32, value))
					return false;
				value += static_cast<std::uint64_t>(entry.addend);
				break;
			default:
				return false;
			}
			const auto offset = entry.offset - first_;
			if (offset > image.size() ||
			    sizeof(value) > image.size() - offset)
				return false;
			std::memcpy(write + offset, &value, sizeof(value));
		}
		return true;
	};
	if (!relocate(rela, rela_bytes) || !relocate(plt, plt_bytes))
		return "bad relocation";
	if (!missing.empty())
		return "the kernel needs functions this program lacks:" + missing;
	return {};
}

} // namespace ouncarium

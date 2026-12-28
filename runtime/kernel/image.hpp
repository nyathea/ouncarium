// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace ouncarium {

/* The kernel is one position-independent ELF image whose undefined symbols
 * are the functions of the program that runs it. */
class KernelImage final {
public:
	/* Checks the file, which must outlive this object. */
	explicit KernelImage(std::span<const std::byte> file);

	/* Empty when the file is a kernel this program can load. */
	[[nodiscard]] const std::string &failure() const noexcept { return failure_; }
	/* What the image takes from its first byte on, in whole pages. */
	[[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
	/* How much of it, from the first byte on, is read-only and holds all the
	 * code. The rest is data, and so is the guest RAM behind it. */
	[[nodiscard]] std::size_t code_bytes() const noexcept { return code_bytes_; }

	/* Copies the image to `write` and relocates it to run at `run`: the same
	 * memory by one address, or two views of it. Memory that no segment
	 * covers must be zero already. Returns what is wrong, or nothing. */
	[[nodiscard]] std::string load(std::byte *write, std::uintptr_t run,
		const std::function<void *(std::string_view)> &import) const;

	[[nodiscard]] std::uintptr_t entry(std::uintptr_t run) const noexcept;

private:
	std::span<const std::byte> file_;
	std::uint64_t first_{};
	std::uint64_t entry_{};
	std::size_t bytes_{};
	std::size_t code_bytes_{};
	std::string failure_;
};

} // namespace ouncarium

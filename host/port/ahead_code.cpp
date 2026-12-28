// SPDX-License-Identifier: GPL-2.0-or-later
#include "host/port/ahead_code.hpp"

#include "cpu/arm64/aot/aot_runtime.hpp"

#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
const std::uint8_t *uml_aot_blob;
const std::uint8_t *uml_aot_blob_end;
}

namespace ouncarium {

namespace {

[[nodiscard]] AheadMemory read_code(const char *path, std::size_t &bytes,
	const std::atomic<bool> &stop)
{
	const int file = open(path, O_RDONLY);
	if (file < 0)
		return {nullptr, "there is no " + std::string{path}};
	struct stat status {};
	constexpr off_t most = off_t{1} << 30;
	if (fstat(file, &status) != 0 || status.st_size <= 0 ||
	    status.st_size > most || status.st_size % 4096 != 0) {
		close(file);
		return {nullptr, std::string{path} + " does not have the size of such a file"};
	}
	bytes = static_cast<std::size_t>(status.st_size);
	auto memory = make_ahead_memory(bytes, [&](std::span<std::byte> into) {
		/* A piece at a time, for other threads' reads to get their turn. */
		constexpr std::size_t piece = std::size_t{4} << 20;
		while (!into.empty() && !stop.load(std::memory_order_relaxed)) {
			const auto length =
				read(file, into.data(), std::min(piece, into.size()));
			if (length <= 0)
				return false;
			into = into.subspan(static_cast<std::size_t>(length));
		}
		return into.empty();
	});
	close(file);
	return memory;
}

} // namespace

std::string load_ahead_code(const char *path, const std::atomic<bool> &stop)
{
	std::size_t bytes = 0;
	const auto memory = read_code(path, bytes, stop);
	if (memory.code == nullptr)
		return memory.failure;
	uml_aot_blob = reinterpret_cast<const std::uint8_t *>(memory.code);
	uml_aot_blob_end = uml_aot_blob + bytes;
	/* The engine compares each page of the guest's code with the hash of the one that
	 * this was made from before it runs it, so a file of another release does no
	 * harm.
	 * Upstream's select() is not for this: it decides before the first CPU starts, once
	 * for all, and the guest has run for a while when the file is here. The tiered
	 * engine asks ahead_code_ready() instead. */
	if (!uml::cpu::arm64::aot::embedded_release())
		return std::string{path} + " is not a file of ahead-of-time code";
	ahead_code_loaded.store(true, std::memory_order_release);
	return {};
}

std::string add_app_code(const char *path)
{
	static const std::atomic<bool> stop{false};
	std::size_t bytes = 0;
	const auto memory = read_code(path, bytes, stop);
	if (memory.code == nullptr)
		return memory.failure;
	namespace aot = uml::cpu::arm64::aot;
	if (aot::add_blob(reinterpret_cast<const std::uint8_t *>(memory.code), bytes) ==
	    aot::no_blob)
		return std::string{path} + " does not go with Android's code";
	return {};
}

std::span<const std::byte> ahead_code() noexcept
{
	return std::as_bytes(std::span{uml_aot_blob, uml_aot_blob_end});
}

bool ahead_code_is_lean() noexcept
{
	return uml_aot_blob_end - uml_aot_blob > 8 &&
		std::memcmp(uml_aot_blob, "OUNAOT30", 8) == 0;
}

} // namespace ouncarium

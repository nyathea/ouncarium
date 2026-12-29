// SPDX-License-Identifier: GPL-2.0-or-later
#include "android.hpp"

#include "disk.hpp"
#include "fetch.hpp"
#include "partitions.hpp"
#include "unpack.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <span>
#include <sstream>
#include <sys/stat.h>
#include <vector>

namespace {

/* tools/get-android.py has the same. */
constexpr const char *system_url = "https://github.com/imxieyi/Kernarium/releases/download/andarium-1.4/"
	"lineage24-mainline6.18-4k-20261224-los24-r44.tar.gz";
constexpr std::uint64_t system_download = 1'097'631'652;
constexpr const char *system_sha256 = "f3b3f5ff05f5d9fd19d3fe1de285d8ddd201c6fc102687d219fb6fe43b264e84";
constexpr const char *command_line_sha256 = "4204d28f1ef1f71a869830c86f2d0547477e8220e682769f084fa24e31ff85fa";
constexpr const char *code_url = "https://github.com/nyathea/ouncarium/releases/download/android-los24-r44/"
	"aot-20261229.bin.xz";
constexpr std::uint64_t code_download = 130'908'108, code_bytes = 575'045'632;
constexpr const char *code_sha256 = "9d481da334f8b7ccb346efd8bc5a43a542b97d9a320e581850e77299fbd6d552";

/* Of the system disk: its partition table, and the header of init_boot at 20 KiB. */
constexpr std::size_t beginning_bytes = 65536;

constexpr const char *directory = "sdmc:/switch/ouncarium/android";
constexpr const char *system_file = "sdmc:/switch/ouncarium/android/system.img";
constexpr const char *options_file = "sdmc:/switch/ouncarium/android/options.txt";
constexpr const char *code_file = "sdmc:/switch/ouncarium/android/aot.bin";

/* The kernel's options that start Android, but for the names of its disks. Its ramdisk is in
 * the system disk's partition init_boot, behind a header that has its size (boot
 * image version 4). `disk` is the start of the system disk. */
std::string kernel_options(std::span<const unsigned char> disk, const std::string &command_line)
{
	const std::uint64_t start = find_partition(disk, "init_boot");
	constexpr std::size_t header_bytes = 44;
	if (start == 0 || start + header_bytes > disk.size())
		return {};
	const unsigned char *const header = &disk[start];
	std::uint32_t ramdisk = 0, version = 0;
	std::memcpy(&ramdisk, header + 12, 4);
	std::memcpy(&version, header + 40, 4);
	if (std::memcmp(header, "ANDROID!", 8) != 0 || version != 4)
		return {};
	std::string options = "initrd_offset=" + std::to_string(start + 4096) + " initrd_size=" +
		std::to_string(ramdisk) + " root=/dev/ram0 rootfstype=ramfs";
	std::istringstream words{command_line};
	/* audit=1 logs every system call that SELinux looks at. Refusals are logged without it. */
	for (std::string word; words >> word;)
		if (word != "audit=1")
			options += " " + word;
	return options + "\n";
}

std::string write_options(const std::string &options)
{
	if (options.empty())
		return "its system disk is not as expected";
	std::FILE *const file = std::fopen(options_file, "wb");
	bool written = file != nullptr;
	if (written) {
		written = std::fwrite(options.data(), 1, options.size(), file) == options.size();
		written = std::fclose(file) == 0 && written;
	}
	return written ? std::string{} : "options.txt cannot be written (" + std::string{std::strerror(errno)} + ")";
}

const char *text_of(Fetch::End end)
{
	return end == Fetch::End::missing ? "GitHub does not have this file" :
		"there is no connection to GitHub";
}

} // namespace

AndroidFiles find_android_files()
{
	AndroidFiles files{};
	files.system = has_disk(system_file) && has_disk(options_file);
	/* An older one has another size. It works too, but what runs from it is less. */
	files.code = disk_bytes(code_file) == code_bytes;
	files.missing_bytes = (files.system ? 0 : system_download) + (files.code ? 0 : code_download);
	return files;
}

AndroidDownload::AndroidDownload(std::function<void(const std::string &)> log)
	: log_{std::move(log)}, all_{find_android_files().missing_bytes}
{
	thread_ = std::thread{[this] {
		(void)mkdir(directory, 0777);
		const auto files = find_android_files();
		std::string trouble;
		if (!files.system)
			trouble = get_system();
		if (trouble.empty() && !files.code)
			trouble = get_code();
		result_ = cancel_ ? "It was stopped." : trouble.empty() ? "Android is ready." : trouble;
		finished_.store(true, std::memory_order_release);
	}};
}

AndroidDownload::~AndroidDownload()
{
	cancel();
	thread_.join();
}

std::string AndroidDownload::get_system()
{
	NewFile system;
	std::string command_line, trouble;
	/* Horizon does not open a file again while it is being written, so what is needed of it is
	 * kept as it comes. */
	std::vector<unsigned char> beginning;
	bool has_command_line = false;
	TarGz archive{[&](std::string_view name, std::uint64_t bytes) -> Sink {
		if (name.ends_with("/guest/system.img")) {
			trouble = system.open(system_file, bytes);
			return [&](const unsigned char *data, std::size_t length) {
				if (beginning.size() < beginning_bytes)
					beginning.insert(beginning.end(), data,
						data + std::min(length, beginning_bytes - beginning.size()));
				if (trouble.empty() && !system.add(data, length))
					trouble = "the SD card does not take it";
				return trouble.empty();
			};
		}
		if (name.ends_with("/boot/kernel-command-line.txt") && bytes < 65536) {
			has_command_line = true;
			return [&](const unsigned char *data, std::size_t length) {
				command_line.append(reinterpret_cast<const char *>(data), length);
				return true;
			};
		}
		return {};
	}};
	const auto end = Fetch{system_url, [&](const unsigned char *data, std::size_t bytes) {
		done_.fetch_add(bytes, std::memory_order_relaxed);
		return archive.add(data, bytes);
	}, cancel_, log_}.run();
	if (cancel_)
		return "stopped";
	if (trouble.empty() && end == Fetch::End::refused)
		trouble = "what came is damaged";
	else if (trouble.empty() && end != Fetch::End::whole)
		trouble = text_of(end);
	if (trouble.empty())
		trouble = system.check(system_sha256);
	if (trouble.empty() && (!has_command_line ||
			sha256_of(command_line.data(), command_line.size()) != command_line_sha256))
		trouble = "what came is damaged";
	if (trouble.empty())
		trouble = system.give_name();
	if (trouble.empty())
		trouble = write_options(kernel_options(beginning, command_line));
	return trouble.empty() ? trouble : "Android did not come: " + trouble + ".";
}

std::string AndroidDownload::get_code()
{
	NewFile code;
	std::string trouble = code.open(code_file, code_bytes);
	if (trouble.empty()) {
		Xz archive{[&](const unsigned char *data, std::size_t bytes) {
			return code.add(data, bytes);
		}};
		const auto end = Fetch{code_url, [&](const unsigned char *data, std::size_t bytes) {
			done_.fetch_add(bytes, std::memory_order_relaxed);
			return archive.add(data, bytes);
		}, cancel_, log_}.run();
		if (cancel_)
			return "stopped";
		trouble = end == Fetch::End::whole ? code.check(code_sha256) :
			end == Fetch::End::refused ? "it is damaged, or the SD card does not take it" :
			text_of(end);
	}
	if (trouble.empty())
		trouble = code.give_name();
	return trouble.empty() ? trouble : "The code of Android's libraries did not come: " + trouble +
		". Android starts without it, but is slower.";
}

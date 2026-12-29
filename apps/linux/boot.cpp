// SPDX-License-Identifier: GPL-2.0-or-later
/* Boots the kernel on arm64 Linux, to try things without a console.
 *   boot [--jit [--compile-after N]] [--cpus N] [--ram MiB]
 *        [--ahead FILE [--ahead-after SECONDS]] [--at ADDRESS] [--gpu DRIVER]
 *        [--picture FILE] [--net] [--screen WIDTHxHEIGHT] [--shell FILE]
 *        vmlinux [kernel options...]
 * host/port/tiering.hpp has the setting of the JIT.
 * DRIVER is one of Mesa's (runtime/graphics/screen_linux.cpp), or "blank" to draw
 * nothing. FILE gets the last picture, as RGBA pixels, once a second.
 * --ahead names a file of tools/make-aot.py, which comes two seconds after the start,
 * or --ahead-after seconds: on the console it comes late too.
 * --shell runs a script in Android as "adb shell" does, when Android is up, and prints
 * what it says.
 * SIGTERM presses the machine's power button.
 * As on the console, no page of memory is both writable and executable. */
#include "host/port/ahead_code.hpp"
#include "host/port/marks.hpp"
#include "host/port/tiering.hpp"
#include "runtime/adb/shell.hpp"
#include "runtime/devices/gpu.hpp"
#include "runtime/devices/network.hpp"
#include "runtime/devices/socket.hpp"
#include "runtime/kernel/app_code.hpp"
#include "runtime/kernel/beat.hpp"
#include "runtime/kernel/image.hpp"
#include "runtime/kernel/run.hpp"
#include "uml_ounce_host.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <sys/mman.h>
#include <sys/random.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>

namespace {

/* Where the block goes: any address that the guest's own programs can spare,
 * which the kernel then keeps them away from. */
std::uintptr_t block_address = 0xc'0000'0000;
std::uintptr_t image_start;
std::size_t image_bytes;

extern "C" const char __executable_start;

/* A fault of the kernel or the engine is a bug. Say where it was. */
void report_fault(int signal, siginfo_t *info, void *context)
{
	const auto &machine =
		static_cast<const ucontext_t *>(context)->uc_mcontext;
	char text[4096];
	int length = std::snprintf(text, sizeof(text),
		"\nhost signal %d at address %p, pc %#llx lr %#llx sp %#llx, "
		"kernel image at %#lx, program at %p\n", signal, info->si_addr,
		machine.pc, machine.regs[30], machine.sp, image_start,
		static_cast<const void *>(&__executable_start));
	const auto in_image = [](unsigned long long value) {
		return value >= image_start && value < image_start + image_bytes;
	};
	/* Return addresses along the frame chain. */
	unsigned long long frame = machine.regs[29];
	for (int depth = 0; depth < 40 && frame >= 4096 && frame % 8 == 0; ++depth) {
		unsigned long long record[2];
		int pipe_ends[2];
		if (pipe(pipe_ends) != 0)
			break;
		/* write() reports an unreadable frame instead of faulting. */
		const bool readable = write(pipe_ends[1],
			reinterpret_cast<const void *>(frame), 16) == 16 &&
			read(pipe_ends[0], record, 16) == 16;
		close(pipe_ends[0]);
		close(pipe_ends[1]);
		if (!readable || length > static_cast<int>(sizeof(text)) - 64)
			break;
		length += std::snprintf(text + length, sizeof(text) - length,
			in_image(record[1]) ? "  kernel+%#llx\n" : "  %#llx\n",
			in_image(record[1]) ? record[1] - image_start : record[1]);
		frame = record[0];
	}
	for (int index = 0; index < 31 && length < static_cast<int>(sizeof(text)) - 64; ++index)
		length += std::snprintf(text + length, sizeof(text) - length, "%sx%d %#llx",
			index % 6 == 0 ? "\n  " : " ", index, machine.regs[index]);
	length += std::snprintf(text + length, sizeof(text) - length, "\n");
	(void)!write(STDERR_FILENO, text, length);
	_exit(139);
}

/* Keeps the last picture in a file. */
class PictureFile final {
public:
	explicit PictureFile(std::string path) : path_{std::move(path)}
	{
		std::thread{[this] { write(); }}.detach();
	}
	void show(const ouncarium::graphics::Picture &picture)
	{
		const std::lock_guard lock{mutex_};
		pixels_.assign(picture.pixels, picture.pixels + picture.stride * picture.height);
		++count_;
	}

private:
	void write()
	{
		for (unsigned long written = 0;;) {
			std::this_thread::sleep_for(std::chrono::seconds{1});
			std::vector<std::byte> pixels;
			{
				const std::lock_guard lock{mutex_};
				if (count_ == written)
					continue;
				written = count_;
				pixels = pixels_;
			}
			std::ofstream{path_ + ".new", std::ios::binary}.write(
				reinterpret_cast<const char *>(pixels.data()),
				static_cast<std::streamsize>(pixels.size()));
			(void)std::rename((path_ + ".new").c_str(), path_.c_str());
			std::fprintf(stderr, "picture %lu\n", written);
		}
	}

	const std::string path_;
	std::mutex mutex_;
	std::vector<std::byte> pixels_;
	unsigned long count_{};
};

/* Runs a script in Android when that is up. Everything stays until the program ends. */
class AndroidShell final {
public:
	explicit AndroidShell(const char *path)
	{
		std::ifstream stream{path, std::ios::binary};
		script_ = "until [ \"$(getprop sys.boot_completed)\" = 1 ]; do sleep 1; done\n" +
			std::string{std::istreambuf_iterator<char>{stream}, {}} + "\necho done\n";
		auto socket = std::make_unique<ouncarium::devices::Socket>();
		socket_ = socket.get();
		ouncarium::devices::add(std::move(socket));
		std::thread{[this] { run(); }}.detach();
	}
	[[nodiscard]] std::string option() const
	{
		return "androidboot.kernarium.adb_key=" + key_.public_text();
	}

private:
	static constexpr unsigned long long second = 1'000'000'000;
	class Call final : public ouncarium::adb::Line {
	public:
		explicit Call(ouncarium::devices::Socket &socket) : socket_{socket} {}
		~Call() override { socket_.hang_up(); }
		bool send(std::string_view bytes) override { return socket_.send(bytes, until_); }
		std::optional<std::string> receive(std::size_t length) override
		{
			return socket_.receive(length, until_);
		}

	private:
		ouncarium::devices::Socket &socket_;
		const unsigned long long until_{ounce_monotonic_ns() + 600 * second};
	};
	void run()
	{
		/* adbd starts late, and Android starts it a second time. */
		for (;;) {
			std::this_thread::sleep_for(std::chrono::milliseconds{500});
			if (!socket_->call(ouncarium::adb::port, ounce_monotonic_ns() + second))
				continue;
			Call call{*socket_};
			const auto said = ouncarium::adb::run(call, key_, script_);
			if (!said || !said->ends_with("done\n"))
				continue;
			std::fprintf(stderr, "== shell\n%s== end of shell\n", said->c_str());
			return;
		}
	}

	const ouncarium::adb::Key key_{[](std::span<std::byte> bytes) {
		if (getrandom(bytes.data(), bytes.size(), 0) != static_cast<ssize_t>(bytes.size()))
			std::abort();
	}};
	std::string script_;
	ouncarium::devices::Socket *socket_{};
};

} // namespace

int main(int argc, char **argv)
{
	ouncarium::KernelOptions options;
	std::size_t ram = std::size_t{512} << 20;
	const char *driver{};
	PictureFile *picture{};
	const char *ahead{};
	const char *app_code = nullptr;
	std::chrono::seconds ahead_after{2};
	bool network = false;
	const char *script{};
	ouncarium::devices::ScreenSize screen = ouncarium::devices::console_screen;
	int index = 1;
	for (; index < argc && std::strncmp(argv[index], "--", 2) == 0; ++index) {
		const std::string_view option{argv[index]};
		if (option == "--jit")
			options.engine = uml::cpu::EngineKind::jit;
		else if (option == "--compile-after" && index + 1 < argc)
			ouncarium::set_compile_after(
				std::strtoull(argv[++index], nullptr, 10));
		else if (option == "--cpus" && index + 1 < argc)
			options.cpus = std::strtoul(argv[++index], nullptr, 10);
		else if (option == "--ram" && index + 1 < argc)
			ram = std::strtoull(argv[++index], nullptr, 10) << 20;
		else if (option == "--ahead" && index + 1 < argc)
			ahead = argv[++index];
		else if (option == "--app-code" && index + 1 < argc)
			app_code = argv[++index];
		else if (option == "--ahead-after" && index + 1 < argc)
			ahead_after = std::chrono::seconds{
				std::strtoul(argv[++index], nullptr, 10)};
		else if (option == "--at" && index + 1 < argc)
			block_address = std::strtoull(argv[++index], nullptr, 0);
		else if (option == "--gpu" && index + 1 < argc)
			driver = argv[++index];
		else if (option == "--picture" && index + 1 < argc)
			picture = new PictureFile{argv[++index]};
		else if (option == "--net")
			network = true;
		else if (option == "--shell" && index + 1 < argc)
			script = argv[++index];
		else if (option == "--screen" && index + 1 < argc &&
				std::sscanf(argv[index + 1], "%ux%u", &screen.width, &screen.height) == 2)
			++index;
		else
			break;
	}
	if (index >= argc) {
		std::fprintf(stderr, "usage: boot [--jit [--compile-after N]] "
			"[--cpus N] [--ram MiB] [--ahead FILE [--ahead-after SECONDS]] [--at ADDRESS] [--gpu DRIVER] "
			"[--picture FILE] [--net] [--screen WIDTHxHEIGHT] [--shell FILE] vmlinux [kernel options...]\n");
		return 125;
	}
	/* Android's rules know the graphics card as the first device. */
	static ouncarium::devices::Gpu *card;
	if (driver != nullptr) {
		using namespace ouncarium;
		auto renderer = std::string_view{driver} == "blank" ? graphics::make_blank_renderer() :
			graphics::make_renderer(driver, [picture](const graphics::Picture &shown) {
				if (picture != nullptr)
					picture->show(shown);
			});
		if (renderer == nullptr)
			return 125;
		auto made = std::make_unique<devices::Gpu>(screen, std::move(renderer));
		card = made.get();
		devices::add(std::move(made));
	}
	if (network)
		ouncarium::devices::add(std::make_unique<ouncarium::devices::Network>(
			ouncarium::devices::HardwareAddress{2, 0, 0, 0, 0, 1}));
	std::ifstream stream{argv[index++], std::ios::binary};
	const std::vector<char> file{std::istreambuf_iterator<char>{stream}, {}};
	options.arguments.assign(argv + index, argv + argc);
	if (script != nullptr)
		options.arguments.push_back((new AndroidShell{script})->option());

	const ouncarium::KernelImage image{std::as_bytes(std::span{file})};
	if (!image.failure().empty() || image.bytes() > ram) {
		std::fprintf(stderr, "boot: %s\n", image.failure().empty() ?
			"too little memory" : image.failure().c_str());
		return 125;
	}
	const int descriptor = memfd_create("guest-ram", MFD_CLOEXEC);
	if (descriptor < 0 || ftruncate(descriptor, static_cast<off_t>(ram)) != 0) {
		std::perror("boot: guest RAM");
		return 125;
	}
	void *const block = mmap(reinterpret_cast<void *>(block_address), ram,
		PROT_READ | PROT_WRITE,
		MAP_SHARED | MAP_FIXED_NOREPLACE, descriptor, 0);
	if (block == MAP_FAILED) {
		std::perror("boot: mapping guest RAM");
		return 125;
	}
	auto *const memory = static_cast<std::byte *>(block);
	auto failure = image.load(memory, block_address, ouncarium::kernel_import);
	if (!failure.empty()) {
		std::fprintf(stderr, "boot: %s\n", failure.c_str());
		return 125;
	}
	__builtin___clear_cache(reinterpret_cast<char *>(memory),
		reinterpret_cast<char *>(memory + image.code_bytes()));
	if (mprotect(memory, image.code_bytes(), PROT_READ | PROT_EXEC) != 0) {
		std::perror("boot: protecting the kernel's code");
		return 125;
	}

	image_start = block_address;
	image_bytes = image.bytes();
	static char stack[65536];
	const stack_t alternate{.ss_sp = stack, .ss_flags = 0,
		.ss_size = sizeof(stack)};
	sigaltstack(&alternate, nullptr);
	struct sigaction action {};
	action.sa_sigaction = report_fault;
	action.sa_flags = SA_SIGINFO | SA_ONSTACK;
	for (const int signal : {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGQUIT})
		sigaction(signal, &action, nullptr);
	std::signal(SIGTERM, [](int) { ouncarium::press_power_button(); });

	if (ahead != nullptr)
		std::thread{[ahead, ahead_after, app_code] {
			std::this_thread::sleep_for(ahead_after);
			static const std::atomic<bool> stop{false};
			const auto failure = ouncarium::load_ahead_code(ahead, stop);
			std::fprintf(stderr, "boot: %s\n", failure.empty() ?
				"code made ahead of time is ready" : ("FAILED: " + failure).c_str());
			if (app_code != nullptr)
				ouncarium::app_code::start({.folder = app_code,
					.tell = [](std::string_view text) {
						std::fprintf(stderr, "%.*s", static_cast<int>(text.size()),
							text.data());
					}});
			std::this_thread::sleep_for(std::chrono::seconds{5});
			if (failure.empty())
				std::fprintf(stderr, "boot: %s\n", ouncarium::engine_use().ahead != 0 ?
					"code made ahead of time runs" : "FAILED: it does not run");
		}}.detach();
	if (std::getenv("OUNCARIUM_USE") != nullptr)
		std::thread{[] {
			for (ouncarium::EngineUse before{};;) {
				std::this_thread::sleep_for(std::chrono::seconds{2});
				const auto use = ouncarium::engine_use();
				std::fprintf(stderr, "use: %.1f M interpreted, %.1f M translated, "
					"%.1f M ahead, %.2f s\n",
					static_cast<double>(use.interpreted - before.interpreted) / 1e6,
					static_cast<double>(use.translated - before.translated) / 1e6,
					static_cast<double>(use.ahead - before.ahead) / 1e6,
					use.seconds - before.seconds);
				before = use;
				if (const auto beat = ouncarium::beat::describe(); !beat.empty())
					std::fprintf(stderr, "%s", beat.c_str());
				if (card == nullptr)
					continue;
				if (const auto vulkan = card->describe_vulkan(); !vulkan.empty())
					std::fprintf(stderr, "%s\n", vulkan.c_str());
			}
		}}.detach();
	ouncarium::own_mark = &ouncarium::marks[0];
	const int status = ouncarium::run_kernel(image.entry(block_address),
		{memory, memory, ram, descriptor}, options, failure);
	ouncarium::app_code::stop();
	if (!failure.empty())
		std::fprintf(stderr, "boot: %s\n", failure.c_str());
	std::fprintf(stderr, "kernel ended with status %d\n", status);
	return status;
}

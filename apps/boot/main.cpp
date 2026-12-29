// SPDX-License-Identifier: GPL-2.0-or-later
/* Starts Android on the console, and tests the graphics and videos.
 *
 * The log of what runs goes to the SD card. A start that hangs can be ended by a fault
 * made on purpose: kaiHEN's crash report then has the place where every thread is.
 * tools/symbolize.py names both. */
#include "android.hpp"
#include "battery.hpp"
#include "clocks.hpp"
#include "console_check.hpp"
#include "disk.hpp"
#include "menu.hpp"
#include "display.hpp"
#include "overlay.hpp"
#include "host/horizon/kernel_files.hpp"
#include "internet.hpp"
#include "profile.hpp"
#include "programs.hpp"
#include "speed.hpp"
#include "touches.hpp"
#include "host/port/ahead_code.hpp"
#include "host/port/code_publisher.hpp"
#include "host/horizon/code_address.hpp"
#include "host/horizon/jit_status.hpp"
#include "host/port/marks.hpp"
#include "host/port/tiering.hpp"
#include "host/horizon/kernel_console.hpp"
#include "host/horizon/memory_object.hpp"
#include "host/port/jit_memory.hpp"
#include "runtime/devices/gpu.hpp"
#include "apps/boot/speaker.hpp"
#include "memory/domain_heap.hpp"
#include "runtime/devices/sound.hpp"
#include "runtime/devices/network.hpp"
#include "runtime/devices/touchscreen.hpp"
#include "runtime/devices/video.hpp"
#include "runtime/video/check.hpp"
#include "runtime/graphics/check.hpp"
#include "runtime/graphics/renderer.hpp"
#include "runtime/kernel/app_code.hpp"
#include "runtime/kernel/beat.hpp"
#include "runtime/kernel/image.hpp"
#include "runtime/kernel/lending.hpp"
#include "runtime/kernel/run.hpp"
#include "uml_ounce_host.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cxxabi.h>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <typeinfo>
#include <unistd.h>
#include <utility>
#include <vector>

#include <kaihen.h>
#include <switch.h>
#include <switch2/memory/heap.h>

/* host/horizon/heap.c */
extern "C" void ouncarium_describe_heap(char *text, size_t size);

namespace {

/* From CMakeLists.txt. */
constexpr const char *version = OUNCARIUM_VERSION;
constexpr const char *directory = "sdmc:/switch/ouncarium";
constexpr const char *settings_file = "sdmc:/switch/ouncarium/settings.txt";
/* Its name before version 51. */
constexpr const char *old_directory = "sdmc:/switch/ouncedroid";
/* What AndroidDownload puts together, and the disk that Android writes to. */
constexpr const char *android_directory = "sdmc:/switch/ouncarium/android";
constexpr const char *android_options = "sdmc:/switch/ouncarium/android/options.txt";
/* Which of its programs are turned off, and what it was told of that last. */
constexpr const char *android_programs = "sdmc:/switch/ouncarium/android/off.txt";
constexpr const char *android_programs_done = "sdmc:/switch/ouncarium/android/off.done";
/* How many MiB stay with the GPU and everything else outside of Android, for who wants
 * another number than choose_ram() has. */
constexpr const char *android_gpu_memory = "sdmc:/switch/ouncarium/android/gpu-memory.txt";
/* There while a PC may install apps. */
constexpr const char *android_apps = "sdmc:/switch/ouncarium/android/pc-apps.on";
/* There when Android shall draw its windows with OpenGL ES, as before version 20261228-test12. */
constexpr const char *android_opengl = "sdmc:/switch/ouncarium/android/opengl.on";
constexpr const char *android_data = "sdmc:/switch/ouncarium/android/data.img";
/* There while Linux may move memory to the SD card. */
constexpr const char *android_swap = "sdmc:/switch/ouncarium/android/swap.img";
/* The code of Android's libraries, made ahead of time. Android starts without it too. */
constexpr const char *android_code = "sdmc:/switch/ouncarium/android/aot.bin";
constexpr const char *android_app_code = "sdmc:/switch/ouncarium/android/apps";
constexpr const char *android_disks[] = {
	"initrd=/sdmc/switch/ouncarium/android/system.img",
	"ubd0rt=/sdmc/switch/ouncarium/android/system.img",
	"ubd1dt=/sdmc/switch/ouncarium/android/data.img",
};
/* The numbers are those that Linux knows the third disk by (kernel/patches/0012). */
constexpr const char *swap_options[] = {
	"ubd2dt=/sdmc/switch/ouncarium/android/swap.img",
	"swap_disk=98:32",
};
constexpr std::uint64_t gibibyte = std::uint64_t{1} << 30;
/* GiB. */
constexpr unsigned usual_disk = 8;
constexpr unsigned disk_sizes[] = {8, 12, 16, 24, 32, 48, 64, 96, 128, 192, 256};
constexpr unsigned swap_sizes[] = {0, 1, 2, 4, 6, 8};
/* Until Android starts by itself, in seconds. */
constexpr unsigned countdown = 5;
/* What the kernel prints when Android is up. */
constexpr std::string_view android_is_up = "(sys.boot_completed=1)";
/* Where Android listens for a PC, and the console for Android. */
constexpr std::uint16_t apps_port = 5555;
constexpr ouncarium::network::Address android_address = ouncarium::network::address(10, 0, 2, 15);
/* All that the console gives an application: the threads of the GPU's driver and of the
 * devices need a twentieth of a core, and go first where a guest CPU runs as well. */
unsigned guest_cpus = 0;
constexpr unsigned few_cpus = 4;
unsigned all_cpus()
{
	return static_cast<unsigned>(std::clamp(ounce_cpu_count(), 1, ouncarium::most_cpus));
}

/* What can be started. */
struct Choice final {
	const char *description;
	const char *log;
	bool android;
	/* The kernel's options. */
	std::vector<std::string> arguments;
};
const Choice start_android{"start Android", "linux-android.txt", true, {"logcat=I"}};
const Choice test_hardware{"test the graphics and the videos", "linux-graphics.txt", false, {}};

/* The kernel aligns its first stack by the image's address, and the heap has
 * large blocks of this alignment only (host/horizon/executable_memory.cpp). */
constexpr std::size_t alignment = 0x10000;

Display display;
Clocks clocks{Speed::megahertz};
/* Together with guest_cpus, what the menu remembers in the file of settings. */
bool fast_clocks = true;
/* The X button changes it while Android runs. */
bool shows_overlay = false;

/* A copy on the SD card of what is on the screen. */
class Log final {
public:
	/* Either each text is on the card before the call returns, or, with a
	 * time between them, a thread writes: Android says too much to wait for the
	 * card each time. */
	void open(const std::string &path, std::chrono::milliseconds between = {})
	{
		const bool at_once = between.count() == 0;
		between_ = between;
		std::string before;
		{
			std::lock_guard lock{mutex_};
			file_ = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
			at_once_ = at_once;
			before.swap(waiting_);
			opened_ = true;
			if (file_ >= 0)
				put(before);
		}
		if (file_ < 0 || at_once)
			return;
		at_once_ = pthread_create(&thread_, nullptr,
			[](void *log) -> void * {
				static_cast<Log *>(log)->write_often();
				return nullptr;
			}, this) != 0;
		has_thread_ = !at_once_;
	}

	void add(std::string_view text)
	{
		std::lock_guard lock{mutex_};
		/* What the menu has to say waits for the file. */
		if (!opened_)
			waiting_ += text;
		if (file_ < 0)
			return;
		if (at_once_)
			put(text);
		else
			waiting_ += text;
	}

	/* For what may be the last thing that the program says. */
	void add_now(std::string_view text)
	{
		add(text);
		std::lock_guard lock{mutex_};
		if (file_ >= 0 && !waiting_.empty())
			put(std::exchange(waiting_, {}));
	}

	/* When the program must end at once. It takes no memory, and the lock's owner may be the
	 * one who failed. */
	void add_last(std::string_view text)
	{
		bool is_mine = false;
		for (unsigned tries = 0; tries < 50 && !(is_mine = mutex_.try_lock()); ++tries)
			svcSleepThread(10'000'000);
		if (file_ < 0)
			return;
		if (is_mine)
			(void)!::write(file_, waiting_.data(), waiting_.size());
		put(text);
	}

	void close()
	{
		{
			std::lock_guard lock{mutex_};
			ending_ = true;
		}
		changed_.notify_all();
		if (has_thread_)
			pthread_join(thread_, nullptr);
		has_thread_ = false;
		if (file_ >= 0)
			::close(file_);
		file_ = -1;
	}

private:
	void put(std::string_view text)
	{
		(void)!::write(file_, text.data(), text.size());
		(void)fsync(file_);
	}

	void write_often()
	{
		(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, 5, u32{1} << 5);
		std::unique_lock lock{mutex_};
		for (;;) {
			changed_.wait_for(lock, between_,
				[this] { return ending_; });
			const bool last = ending_;
			std::string text;
			text.swap(waiting_);
			lock.unlock();
			if (!text.empty())
				put(text);
			if (last)
				return;
			lock.lock();
		}
	}

	std::mutex mutex_;
	std::condition_variable changed_;
	std::string waiting_;
	std::chrono::milliseconds between_{};
	pthread_t thread_{};
	int file_{-1};
	bool opened_{};
	bool at_once_{true};
	bool has_thread_{};
	bool ending_{};
};
Log log_file;
Profile profile;

std::atomic<bool> android_up{false};

/* From any thread. */
void output(std::string_view text)
{
	if (text.find(android_is_up) != text.npos)
		android_up.store(true, std::memory_order_relaxed);
	log_file.add(text);
	display.write(text);
}

/* From the GPU's driver. */
void driver_message(std::string_view text)
{
	log_file.add_now(text);
	std::string shown;
	for (const char character : text) {
		if (character == '\n')
			shown += '\r';
		shown += character;
	}
	display.write(shown);
}

[[gnu::format(printf, 1, 2)]] void say(const char *format, ...)
{
	char text[512];
	va_list arguments;
	va_start(arguments, format);
	std::vsnprintf(text, sizeof(text), format, arguments);
	va_end(arguments);
	log_file.add(std::string{text} + "\n");
	/* Linux's terminal does not return by itself. */
	display.write(std::string{text} + "\r\n");
}

/* One frame; what there is to say about the input is for the log only. */
bool frame()
{
	const bool open_program = display.frame();
	if (const std::string report = display.take_report(); !report.empty())
		log_file.add(report);
	return open_program;
}

/* What the disks of the guest cost up to now. */
std::string describe_card()
{
	const ouncarium::CardUse use = ouncarium::card_use();
	std::string line = "SD card so far:";
	const auto add = [&](const char *name, const ouncarium::CardUse::Sum &sum) {
		char text[120];
		const double seconds = static_cast<double>(sum.nanoseconds) / 1e9;
		std::snprintf(text, sizeof(text), " %llu %s, %.1f MB, %.2f s, %.2f ms each;",
			static_cast<unsigned long long>(sum.count), name,
			static_cast<double>(sum.bytes) / 1e6, seconds,
			sum.count != 0 ? seconds * 1e3 / static_cast<double>(sum.count) : 0.0);
		line += text;
	};
	add("small reads", use.small_reads);
	add("reads", use.reads);
	add("writes", use.writes);
	line.back() = '\n';
	return line;
}

std::vector<char> read_file(const char *path)
{
	std::vector<char> data;
	struct stat status;
	const int file = open(path, O_RDONLY);
	if (file < 0)
		return data;
	if (fstat(file, &status) == 0) {
		data.resize(static_cast<std::size_t>(status.st_size));
		std::size_t done = 0;
		while (done < data.size()) {
			const auto length = read(file, data.data() + done, data.size() - done);
			if (length <= 0)
				break;
			done += static_cast<std::size_t>(length);
		}
		data.resize(done);
	}
	close(file);
	return data;
}

/* Most of the heap is zero already, and what is not touched costs nothing. */
void clear(std::byte *memory, std::size_t bytes)
{
	constexpr std::size_t page = 4096;
	for (std::size_t at = 0; at < bytes; at += page) {
		const auto *const words =
			reinterpret_cast<const std::uint64_t *>(memory + at);
		std::uint64_t any = 0;
		for (std::size_t index = 0; index < page / sizeof(*words); ++index)
			any |= words[index];
		if (any != 0)
			std::memset(memory + at, 0, page);
	}
}

/* The kernel's image and guest RAM behind it, in one mapping. */
class Memory final {
public:
	explicit Memory(std::size_t bytes) : bytes_(bytes) {}
	Memory(const Memory &) = delete;
	Memory &operator=(const Memory &) = delete;

	bool allocate()
	{
		source_ = static_cast<std::byte *>(aligned_alloc(alignment, bytes_));
		if (source_ == nullptr) {
			say("no memory for %zu MiB of guest RAM", bytes_ >> 20);
			return false;
		}
		clear(source_, bytes_);
		/* The engine's lowest address for the kernel. */
		constexpr std::uintptr_t lowest = 0xc'0000'0000;
		const auto found = ouncarium::reserve_code_address(source_, bytes_, lowest);
		run_ = found.address;
		reservation_ = found.reservation;
		if (reservation_ == nullptr)
			say("no address for guest RAM");
		return reservation_ != nullptr;
	}

	bool map(std::size_t code_bytes, std::size_t image_bytes)
	{
		armDCacheFlush(source_, image_bytes);
		const KaihenJitImageRange ranges[] = {
			{0, code_bytes, Perm_Rx, 0},
			{code_bytes, bytes_ - code_bytes, Perm_Rw, 0},
		};
		const Result rc =
			kaihenMapJitImage(run_, source_, bytes_, ranges, 2);
		if (R_FAILED(rc)) {
			say("mapping the kernel: %#x", rc);
			return false;
		}
		mapped_ = true;
		armICacheInvalidate(run_, code_bytes);
		return true;
	}

	~Memory()
	{
		/* The GPU's driver keeps some blocks for the next program until it ends itself. */
		if (mapped_ && ouncarium::lending::in_use())
			return;
		if (mapped_ && R_FAILED(kaihenUnmapJitImage(run_, source_, bytes_)))
			return; /* the loader tries again; the heap must not have it */
		ouncarium::release_code_address(reservation_);
		std::free(source_);
	}

	[[nodiscard]] std::byte *source() const { return source_; }
	[[nodiscard]] std::byte *run() const { return run_; }

private:
	const std::size_t bytes_;
	std::byte *source_{};
	std::byte *run_{};
	VirtmemReservation *reservation_{};
	bool mapped_{};
};

/* What it costs that one core wakes another that sleeps: there and back, with the calls
 * that the guest's CPUs use. */
void time_a_wake()
{
	constexpr int rounds = 1000;
	static unsigned int turn = 0;
	const auto take_turns = [](unsigned int own) {
		(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, static_cast<s32>(own),
			u32{1} << own);
		for (int round = 0; round < rounds; ++round) {
			while (__atomic_load_n(&turn, __ATOMIC_ACQUIRE) != own)
				(void)ounce_wait(&turn, own ^ 1U, 20'000'000);
			__atomic_store_n(&turn, own ^ 1U, __ATOMIC_SEQ_CST);
			ounce_wake(&turn, 1);
		}
	};
	const auto start = ounce_monotonic_ns();
	std::thread other{take_turns, 1U};
	std::thread one{take_turns, 0U};
	one.join();
	other.join();
	say("one core wakes another and is woken by it in %.1f us",
		static_cast<double>(ounce_monotonic_ns() - start) / rounds / 1e3);
}

void wait_for_ahead_code();

/* Android's pictures, its programs' textures, the video decoder and the engine come from the
 * same heap as guest RAM, and take what they need and no more (docs/ARCHITECTURE.md, "Memory").
 * The log says how little was free at the worst. */
std::size_t choose_ram()
{
	constexpr std::size_t most = std::size_t{8} << 30, least = std::size_t{2} << 30, step = std::size_t{64} << 20;
	std::size_t others = std::size_t{1500} << 20;
	if (std::ifstream file{android_gpu_memory}; file) {
		std::size_t wanted = 0;
		if (file >> wanted && wanted >= 1400 && wanted <= 5000)
			others = wanted << 20;
		say("gpu-memory.txt: %zu MiB stay outside of Android", others >> 20);
	}
	const std::size_t free = heapGetFreeSize();
	std::size_t bytes = most;
	while (bytes > least && bytes + others > free)
		bytes -= step;
	say("%zu MiB of RAM for Linux, of %zu MiB free", bytes >> 20, free >> 20);
	return bytes;
}

enum class State { running, ended, gave_up };
std::atomic<State> state{State::running};

void *run_linux(void *argument)
{
	const Choice &choice = *static_cast<const Choice *>(argument);
	const auto finish = [](State how) {
		state.store(how, std::memory_order_release);
		return nullptr;
	};
	time_a_wake();
	ouncarium::become_guest_cpu(0);
	s32 priority = -1;
	(void)svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
	say("guest CPU 0: core %u, priority %d", svcGetCurrentProcessorNumber(),
		priority);

	const auto file = read_file("romfs:/vmlinux");
	const ouncarium::KernelImage image{std::as_bytes(std::span{file})};
	if (!image.failure().empty()) {
		say("romfs:/vmlinux: %s", image.failure().c_str());
		return finish(State::ended);
	}
	/* The code's memory comes first, so that what is free then is free. */
	wait_for_ahead_code();
	std::size_t ram_bytes = choose_ram();
	/* What games may borrow of it. Linux uses it like the rest until then, but not for what
	 * it cannot move, and of that it has less than this leaves. Not when the user set aside
	 * memory for the GPU in gpu-memory.txt. */
	if (!std::ifstream{android_gpu_memory})
		ouncarium::lending::allow(ram_bytes / 5 * 2);
	std::optional<Memory> space;
	std::uintptr_t address = 0;
	const auto prepare = [&] {
		space.emplace(ram_bytes);
		if (!space->allocate())
			return false;
		address = reinterpret_cast<std::uintptr_t>(space->run());
		const std::string failure =
			image.load(space->source(), address, ouncarium::kernel_import);
		if (!failure.empty()) {
			say("%s", failure.c_str());
			return false;
		}
		/* tools/symbolize.py reads this line. */
		say("kernel at %#" PRIxPTR ", code %#zx, image %#zx, RAM %zu MiB", address,
			image.code_bytes(), image.bytes(), ram_bytes >> 20);
		return space->map(image.code_bytes(), image.bytes());
	};
	while (!prepare()) {
		/* What versions before 25 had. */
		constexpr std::size_t proven = std::size_t{3} << 30;
		space.reset();
		if (ram_bytes <= proven)
			return finish(State::ended);
		ram_bytes = proven;
	}
	const Memory &memory = *space;
	std::string failure;
	say("guest RAM %s; a read from anywhere in 512 MiB of it takes %.0f ns",
		ouncarium::in_large_blocks(memory.run(), memory.source()) ?
			"can have large blocks" : "is in small pages",
		Speed::read_nanoseconds(memory.run(),
			std::min(ram_bytes, std::size_t{512} << 20)));
	const std::size_t jit_bytes = ouncarium::jit_memory_bytes();
	const auto status = ouncarium::jit_status();
	say("JIT memory: %zu MiB (%s, result %#x)", jit_bytes >> 20, status.stage, status.result);

	const int descriptor = ouncarium::name_memory(memory.run(), ram_bytes);
	ouncarium::KernelOptions options;
	options.engine = uml::cpu::EngineKind::jit;
	options.cpus = guest_cpus;
	options.arguments = choice.arguments;
	options.arguments.emplace_back("console=ttyS0");
	const u64 start = armGetSystemTick();
	const int result = ouncarium::run_kernel(image.entry(address),
		{memory.source(), memory.run(), ram_bytes, descriptor}, options, failure);
	profile.stop();
	ouncarium::app_code::stop();
	if (!failure.empty())
		say("%s", failure.c_str());
	say("kernel ended with status %d after %.2f s", result,
		static_cast<double>(armGetSystemTick() - start) /
			static_cast<double>(armGetSystemTickFreq()));
	const auto requests = ouncarium::jit_requests();
	say("JIT code: %" PRIu64 " requests with %" PRIu64 " KiB and %" PRIu64
		" pieces, %.2f s", requests.count, requests.bytes >> 10,
		requests.ranges, static_cast<double>(requests.ticks) /
			static_cast<double>(armGetSystemTickFreq()));
	const auto waits = ouncarium::code::use();
	say("CPUs waited %" PRIu64 " times for code, %.2f s", waits.waits,
		static_cast<double>(waits.wait_nanoseconds) / 1e9);
	const auto use = ouncarium::engine_use();
	say("guest code: %" PRIu64 " M instructions interpreted, %" PRIu64
		" M translated, %" PRIu64 " M ahead of time, %.2f s on all CPUs",
		use.interpreted / 1'000'000, use.translated / 1'000'000,
		use.ahead / 1'000'000, use.seconds);
	close(descriptor);
	return finish(State::ended);
}

/* Waits for one of the buttons; 0 when the system wants the program to end. */
u64 wait_for(u64 buttons)
{
	while (frame())
		if (const u64 down = display.pressed() & buttons; down != 0)
			return down;
	return 0;
}

bool takes_apps()
{
	return has_disk(android_apps);
}

void set_takes_apps(bool on)
{
	if (!on) {
		(void)unlink(android_apps);
		return;
	}
	const int file = open(android_apps, O_WRONLY | O_CREAT, 0666);
	if (file >= 0)
		(void)close(file);
}

std::string gigabytes(std::uint64_t bytes)
{
	char text[32];
	std::snprintf(text, sizeof(text), "%.1f GB", static_cast<double>(bytes) / 1e9);
	return text;
}
std::string size_of(std::uint64_t disk)
{
	return std::to_string(disk / gibibyte) + " GB";
}

void load_settings()
{
	std::ifstream file{settings_file};
	for (std::string setting; file >> setting;) {
		if (setting == "clocks=off")
			fast_clocks = false;
		else if (setting == "overlay=on")
			shows_overlay = true;
		else if (setting == "cpus=" + std::to_string(few_cpus))
			guest_cpus = std::min(few_cpus, all_cpus());
	}
}

void save_settings()
{
	/* What is not in it is as it comes, so that all CPUs stay all of them. */
	std::ofstream file{settings_file, std::ios::trunc};
	file << "clocks=" << (fast_clocks ? "on" : "off") << "\noverlay=" <<
		(shows_overlay ? "on" : "off") << "\ncpus=";
	if (guest_cpus == all_cpus())
		file << "all\n";
	else
		file << guest_cpus << "\n";
}

/* What the user did with a page of the menu. */
enum class Answer { take, back, leave, closed };
constexpr const char *move_keys = "Use the ▲ and ▼ keys or the stick to select which entry is highlighted.";

void show(const Menu &menu)
{
	display.write(menu.draw(display.rows(), display.columns()));
}

/* While the menu has seconds left, they run; the first button or a push of the stick ends that. */
Answer ask(Menu &menu)
{
	const u64 begin = armGetSystemTick(), second = armGetSystemTickFreq();
	const unsigned seconds = menu.seconds.value_or(0);
	for (;;) {
		show(menu);
		for (bool same = true; same;) {
			if (!frame())
				return Answer::closed;
			const u64 down = display.pressed();
			if (menu.seconds) {
				const u64 passed = (armGetSystemTick() - begin) / second;
				if (down != 0) {
					menu.seconds.reset();
					same = false;
				} else if (passed >= seconds) {
					return Answer::take;
				} else if (seconds - passed != *menu.seconds) {
					menu.seconds = static_cast<unsigned>(seconds - passed);
					same = false;
				}
			}
			const bool is_switch = menu.at < menu.entries.size() && menu.entries[menu.at].is_switch;
			if ((down & HidNpadButton_A) != 0 || (is_switch && (down & (HidNpadButton_Left |
					HidNpadButton_Right | HidNpadButton_StickLLeft | HidNpadButton_StickLRight)) != 0))
				return Answer::take;
			if ((down & HidNpadButton_B) != 0)
				return Answer::back;
			if ((down & HidNpadButton_Plus) != 0)
				return Answer::leave;
			/* The right stick is the log's. */
			if ((down & (HidNpadButton_Up | HidNpadButton_StickLUp)) != 0 && menu.move(-1))
				same = false;
			if ((down & (HidNpadButton_Down | HidNpadButton_StickLDown)) != 0 && menu.move(1))
				same = false;
		}
	}
}

/* Something to read. False when the system wants the program to end. */
bool tell(const std::string &title, const std::string &text)
{
	Menu page{.title = title, .text = {text}, .keys = {"Press A to go on."}};
	for (;;)
		switch (ask(page)) {
		case Answer::closed:
			return false;
		case Answer::take:
		case Answer::back:
			return true;
		case Answer::leave:
			break;
		}
}

/* While something goes on that cannot be stopped. */
void show_work(const std::string &title, const std::string &text)
{
	show({.title = title, .text = {text}});
	(void)frame();
}

/* Lets the user choose a number of GB. Nothing when the user wants none of them. */
std::optional<unsigned> choose_size(const std::string &title, const std::vector<std::string> &text,
	const std::vector<unsigned> &sizes, std::size_t at)
{
	Menu page{.title = title, .text = text,
		.keys = {move_keys, "Press A to take it or B to go back. The SD card has " +
			gigabytes(free_bytes()) + " free."}, .at = at};
	for (const unsigned size : sizes)
		page.entries.push_back({size == 0 ? "Off" : std::to_string(size) + " GB"});
	if (ask(page) != Answer::take)
		return {};
	return sizes[page.at];
}

void change_disk()
{
	const std::string title = "Android's disk";
	const auto now = disk_bytes(android_data);
	std::vector<unsigned> sizes;
	for (const unsigned size : disk_sizes)
		if (size * gibibyte > now && size * gibibyte - now + spare_room <= free_bytes())
			sizes.push_back(size);
	if (sizes.empty()) {
		(void)tell(title, "The SD card has no room for a larger disk (" + gigabytes(free_bytes()) + " free).");
		return;
	}
	const auto wanted = now == 0 ?
		choose_size(title, {"How large should it be?", "The file takes all of that on the SD card at "
			"once. It can be made larger later, but not smaller."}, sizes, 0) :
		choose_size(title, {"It has " + size_of(now) + ". How large should it be?", "What is on it stays. "
			"It cannot be made smaller again. Android's next start takes longer."}, sizes, 0);
	if (!wanted)
		return;
	show_work(title, "One moment. Do not turn the console off.");
	if (const auto trouble = now == 0 ? make_android_disk(android_data, *wanted * gibibyte) :
			enlarge_android_disk(android_data, *wanted * gibibyte); !trouble.empty())
		(void)tell(title, "That did not work: " + trouble + ".");
}

void change_swap()
{
	const std::string title = "Swap on the SD card";
	const auto now = disk_bytes(android_swap) / gibibyte;
	std::vector<unsigned> sizes;
	for (const unsigned size : swap_sizes)
		if (size <= now || (size - now) * gibibyte + spare_room <= free_bytes())
			sizes.push_back(size);
	const auto place = std::ranges::find(sizes, now);
	const auto wanted = choose_size(title, {"How much of the SD card may Android use as memory?",
		"When its RAM is full, Android moves what it has not used for long to the card. More apps stay open, "
		"but coming back to them is slow, and writing wears the card. Android packs some of its "
		"memory in the RAM already, and the card comes after that."},
		sizes, place == sizes.end() ? 0 : static_cast<std::size_t>(place - sizes.begin()));
	if (!wanted || *wanted == now)
		return;
	show_work(title, "One moment.");
	(void)unlink(android_swap);
	if (*wanted == 0)
		return;
	if (const auto trouble = make_swap_disk(android_swap, *wanted * gibibyte); !trouble.empty())
		(void)tell(title, "That did not work: " + trouble + ".");
}

/* False when the system wants the program to end. */
bool download_android()
{
	/* What the menu had to say so far is for the log of what is started later. */
	Log log;
	log.open(std::string{directory} + "/linux-download.txt");
	Menu page{.title = "Getting Android from GitHub",
		.text = {progress_bar(0, 60), "", "Connecting"},
		.keys = {"Leave the console on. Press B to stop."}};
	show(page);
	bool open_program = true;
	std::string result = "The console has no network.";
	if (open_internet()) {
		log.add("version " + std::string{version} + ", " + describe_internet());
		(void)appletSetAutoSleepDisabled(true);
		AndroidDownload download{[&log](const std::string &text) { log.add(text); }};
		u64 since = armGetSystemTick();
		std::uint64_t before = 0;
		for (;;) {
			const auto now = download.progress();
			if (now.finished)
				break;
			const double passed = static_cast<double>(armGetSystemTick() - since) /
				static_cast<double>(armGetSystemTickFreq());
			if (passed >= 1) {
				const double part = static_cast<double>(now.done) /
					static_cast<double>(std::max<std::uint64_t>(now.all, 1));
				char text[160];
				std::snprintf(text, sizeof(text), "%.0f%%, %.0f of %.0f MB, %.1f MB per second", 100 * part,
					static_cast<double>(now.done) / 1e6, static_cast<double>(now.all) / 1e6,
					static_cast<double>(now.done - before) / 1e6 / passed);
				page.text = {progress_bar(part, 60), "", text};
				show(page);
				before = now.done;
				since = armGetSystemTick();
			}
			if (!frame()) {
				open_program = false;
				download.cancel();
			}
			if ((display.pressed() & HidNpadButton_B) != 0)
				download.cancel();
		}
		result = download.result();
		(void)appletSetAutoSleepDisabled(false);
	}
	log.add(result + "\n");
	log.close();
	return open_program && tell(page.title, result);
}

/* False when the system wants the program to end. */
bool check_what_is_allowed()
{
	const std::string title = "What the console allows";
	const std::string path = std::string{directory} + "/linux-console";
	Log log;
	log.open(path + ".txt");
	log.add("version " + std::string{version} + "\n");
	bool open_program = true;
	const std::string result = check_console([&log](const std::string &text) { log.add(text); },
		[&](const std::string &text) {
			show({.title = title, .text = {text}});
			return open_program = frame();
		}, (path + ".bin").c_str());
	log.close();
	return open_program && tell(title, result + " The log is /switch/ouncarium/linux-console.txt.");
}

/* Returns what to start, if it is one of the options, and nothing otherwise. */
const Choice *change_options(bool &open_program)
{
	enum class Option { clocks, cpus, overlay, disk, swap, apps, code, test, check, back };
	std::size_t at = 0;
	for (;;) {
		const auto files = find_android_files();
		Menu menu{.title = "Ouncarium options",
			.keys = {move_keys, "Press A to change the selected option or B to go back."}, .at = at};
		std::vector<Option> options;
		const auto add = [&](Option option, Menu::Entry entry) {
			options.push_back(option);
			menu.entries.push_back(std::move(entry));
		};
		const auto disk = disk_bytes(android_data), swap = disk_bytes(android_swap);
		add(Option::clocks, {"Higher clocks", fast_clocks ? "On" : "Off",
			"With a charger or in the dock, the CPU and the RAM run faster while Android runs. The console "
			"gets warmer. On battery nothing changes.", true});
		if (all_cpus() > few_cpus)
			add(Option::cpus, {"CPU cores for Android", std::to_string(guest_cpus) + " of " +
				std::to_string(all_cpus()), "All of them are the fastest.", true});
		add(Option::overlay, {"Performance overlay", shows_overlay ? "On" : "Off",
			"Frames per second, load, memory, clocks and more in a corner of Android's picture. "
			"The X button turns it on and off at any time.", true});
		add(Option::disk, {"Android's disk", disk == 0 ? size_of(usual_disk * gibibyte) : size_of(disk),
			disk == 0 ? "It is made at the first start." : "It can be made larger."});
		add(Option::swap, {"Swap on the SD card", swap == 0 ? "Off" : size_of(swap),
			"More apps stay open when Android's RAM is full."});
		if (files.system) {
			std::string help = "A PC on your network may install apps with adb.";
			if (takes_apps()) {
				const std::string own = open_internet() ? own_address() : std::string{};
				help = own.empty() ? "The console is not connected to a network now." :
					"When Android is up, on the PC: adb connect " + own +
					". Android asks once whether it may. Then: adb install APP.apk";
			}
			add(Option::apps, {"Apps from a PC", takes_apps() ? "On" : "Off", help, true});
			if (!files.code)
				add(Option::code, {"Get aot.bin from GitHub", gigabytes(files.missing_bytes),
					"The code that makes Android fast. The one on the SD card is another one than "
					"GitHub's, and is replaced."});
		}
		add(Option::test, {"Test the graphics and the video decoder", "",
			"It takes a minute, and the program ends after it."});
		add(Option::check, {"Check what the console allows", "",
			"For new ideas: rights of programs, memory, and faults on purpose. It changes nothing on the "
			"console. It may end the program with a crash report, which is a result too."});
		add(Option::back, {"Back"});
		menu.at = std::min(at, menu.entries.size() - 1);
		const Answer answer = ask(menu);
		at = menu.at;
		open_program = answer != Answer::closed;
		if (answer != Answer::take)
			return nullptr;
		switch (options[at]) {
		case Option::clocks:
			fast_clocks = !fast_clocks;
			save_settings();
			break;
		case Option::cpus:
			guest_cpus = guest_cpus == few_cpus ? all_cpus() : few_cpus;
			save_settings();
			break;
		case Option::overlay:
			shows_overlay = !shows_overlay;
			save_settings();
			break;
		case Option::disk:
			(void)mkdir(android_directory, 0777);
			change_disk();
			break;
		case Option::swap:
			(void)mkdir(android_directory, 0777);
			change_swap();
			break;
		case Option::apps:
			set_takes_apps(!takes_apps());
			break;
		case Option::code:
			open_program = download_android();
			if (!open_program)
				return nullptr;
			break;
		case Option::test:
			return &test_hardware;
		case Option::check:
			open_program = check_what_is_allowed();
			if (!open_program)
				return nullptr;
			break;
		case Option::back:
			return nullptr;
		}
	}
}

/* Null when there is nothing to start. */
const Choice *choose()
{
	enum class What { android, download, options, leave };
	/* A button that was held down from before means nothing here. */
	show({.title = "Ouncarium version " + std::string{version}});
	if (!frame())
		return nullptr;
	std::size_t at = 0;
	for (bool first = true;; first = false) {
		const auto files = find_android_files();
		const bool whole = files.system && has_disk(android_code);
		Menu menu{.title = "Ouncarium version " + std::string{version},
			.keys = {move_keys, "Press A to start the selected entry or + to leave."}};
		std::vector<What> list;
		const auto add = [&](What what, std::string name) {
			list.push_back(what);
			menu.entries.push_back({std::move(name)});
		};
		if (files.system)
			add(What::android, "Android");
		if (!whole)
			add(What::download, (files.system ? "Get the rest of Android from GitHub (" :
				"Install Android from GitHub (") + gigabytes(files.missing_bytes) + ")");
		add(What::options, "Options");
		add(What::leave, "Return to the homebrew menu");
		menu.at = std::min(at, menu.entries.size() - 1);
		if (first && whole)
			menu.seconds = countdown;
		const Answer answer = ask(menu);
		at = menu.at;
		if (answer == Answer::closed || answer == Answer::leave)
			return nullptr;
		if (answer != Answer::take)
			continue;
		switch (list[at]) {
		case What::android:
			return &start_android;
		case What::download:
			if (!download_android())
				return nullptr;
			at = 0;
			break;
		case What::options: {
			bool open_program = true;
			if (const Choice *const chosen = change_options(open_program); chosen != nullptr || !open_program)
				return chosen;
			break;
		}
		case What::leave:
			return nullptr;
		}
	}
}

/* kaiHEN's crash report then says where every thread is. */
[[noreturn]] void end_by_fault()
{
	log_file.add(clocks.restore());
	say("ended by a fault made on purpose");
	log_file.close();
	asm volatile("udf #0x0ddc");
	__builtin_unreachable();
}

/* What + does. It takes two presses to end anything. */
class PowerButton final {
public:
	static constexpr const char *help =
		"-: Android's picture or this log   X: performance overlay   + twice: end Android";

	/* Somebody should read what it says. */
	[[nodiscard]] bool is_pressed() const { return stage_ != Stage::idle; }

	void press()
	{
		if (stage_ == Stage::idle) {
			stage_ = Stage::warned;
			until_ = armGetSystemTick() + 5 * armGetSystemTickFreq();
			display.set_help(
				"Press + again to end Android at once. Its own power menu also saves "
				"what changed in the last ten seconds: swipe down from the top left "
				"of the screen and touch the power sign.");
		} else if (stage_ == Stage::warned) {
			stage_ = Stage::ending;
			until_ = armGetSystemTick() + 8 * armGetSystemTickFreq();
			log_file.add("power button\n");
			display.set_help("Linux is ending. If it hangs, press + again: the "
				"program ends with a crash report that shows where it hangs.");
			ouncarium::press_power_button();
		} else if (stage_ != Stage::ending || armGetSystemTick() > until_) {
			/* An end takes a second or two; one more press in that time means nothing. */
			end_by_fault();
		}
	}

	void frame()
	{
		if (stage_ == Stage::warned && armGetSystemTick() > until_) {
			stage_ = Stage::idle;
			display.set_help(help);
		}
	}

private:
	enum class Stage { idle, warned, ending };
	Stage stage_{Stage::idle};
	u64 until_{};
};

/* What draws while the GPU is in use, and the text over it. */
std::shared_ptr<ouncarium::graphics::Renderer> renderer;
/* The guest's, when it has a picture to touch. */
ouncarium::devices::Touchscreen *touchscreen;
ouncarium::devices::Gpu *graphics_card;
ouncarium::devices::Network *network_card;
ouncarium::devices::Sound *sound_card;
std::optional<Programs> programs;

/* Hands the console's screen to the GPU. Without one the screen stays as it is. */
bool open_graphics()
{
	const u64 start = armGetSystemTick();
	say("Opening the GPU; heap %" PRIu64 " MiB free", heapGetFreeSize() >> 20);
	(void)frame();
	u64 resources = 0, used = 0;
	(void)svcGetInfo(&resources, InfoType_SystemResourceSizeTotal, CUR_PROCESS_HANDLE, 0);
	(void)svcGetInfo(&used, InfoType_SystemResourceSizeUsed, CUR_PROCESS_HANDLE, 0);
	log_file.add("system resource: " + std::to_string(used >> 10) + " of " +
		std::to_string(resources >> 10) + " KiB used\n");
	ouncarium::graphics::set_message_output(driver_message);
	display.lend_screen();
	renderer = ouncarium::graphics::make_renderer({}, {});
	if (renderer == nullptr) {
		(void)display.take_screen_back();
		say("The GPU cannot be used.");
		return false;
	}
	display.show_with([](unsigned width, unsigned height, const std::byte *pixels) {
		return renderer->cover({width, height, std::size_t{width} * 4, pixels});
	});
	say("The GPU is open after %.2f s; heap %" PRIu64 " MiB free",
		static_cast<double>(armGetSystemTick() - start) /
			static_cast<double>(armGetSystemTickFreq()), heapGetFreeSize() >> 20);
	return true;
}

/* On the thread that opened it, and when nobody draws any more. */
void close_graphics()
{
	if (renderer == nullptr)
		return;
	log_file.add_now("closing the GPU\n");
	display.show_with(nullptr);
	programs.reset();
	touchscreen = nullptr;
	graphics_card = nullptr;
	network_card = nullptr;
	sound_card = nullptr;
	ouncarium::devices::remove_all();
	renderer = nullptr;
	log_file.add("the GPU is closed\n");
}

void test_graphics()
{
	if (!open_graphics())
		return;
	say("Five seconds of a turning triangle come next. If this takes longer than ten,");
	say("press +: the program ends with a crash report that shows where it hangs.");
	(void)frame();
	/* The text would hide it. */
	display.set_visible(false);
	(void)renderer->uncover();
	/* On another thread, like a guest. */
	std::atomic<bool> ended{false};
	bool good = false;
	std::thread test{[&] {
		good = ouncarium::graphics::check(*renderer, 5, [](const char *text) {
			say("%s", text);
		});
		ended.store(true, std::memory_order_release);
	}};
	const u64 start = armGetSystemTick();
	while (!ended.load(std::memory_order_acquire)) {
		(void)frame();
		if ((display.pressed() & HidNpadButton_Plus) != 0 &&
		    armGetSystemTick() - start > 10 * armGetSystemTickFreq())
			end_by_fault();
	}
	test.join();
	display.set_visible(true);
	say("The graphics are %s.", good ? "right" : "WRONG");
	/* Whether the GPU could use RAM that Android has and does not need: memory that is
	 * mapped as Linux's is. */
	constexpr std::size_t code = 64 << 10, before = 4 << 20, lent = 32 << 20;
	Memory memory{before + lent};
	if (!memory.allocate() || !memory.map(code, code))
		return;
	const bool borrows = renderer->check_borrowing({memory.run() + before, lent},
		[](const std::string &text) { say("%s", text.c_str()); });
	say("The GPU %s use Android's memory.", borrows ? "can" : "CANNOT");
}

/* Two short videos, with the console's decoder and with FFmpeg. */
void test_video()
{
	using ouncarium::video::Codec;
	struct Clip final {
		Codec codec;
		const char *path;
	};
	say("Two short videos are decoded next, twice each. This takes some seconds.");
	bool good = true;
	for (const auto &clip : {Clip{Codec::h264, "romfs:/h264.clip"}, Clip{Codec::vp9, "romfs:/vp9.clip"}}) {
		const auto file = read_file(clip.path);
		std::atomic<bool> ended{false};
		std::thread test{[&] {
			good = ouncarium::video::check(clip.codec,
				{reinterpret_cast<const std::uint8_t *>(file.data()), file.size()},
				[](const char *text) { say("%s", text); }) && good;
			ended.store(true, std::memory_order_release);
		}};
		const u64 start = armGetSystemTick();
		while (!ended.load(std::memory_order_acquire)) {
			(void)frame();
			if ((display.pressed() & HidNpadButton_Plus) != 0 &&
			    armGetSystemTick() - start > 20 * armGetSystemTickFreq())
				end_by_fault();
		}
		test.join();
	}
	say("The videos are %s.", good ? "right" : "WRONG");
}

/* Reads the code of Android's libraries while everything else goes on: it is half a
 * gigabyte, and useful from the moment it is there. */
class AheadCode final {
public:
	void start()
	{
		pthread_attr_t attributes;
		pthread_attr_init(&attributes);
		pthread_attr_setstacksize(&attributes, 256 << 10);
		started_ = pthread_create(&thread_, &attributes, [](void *self) -> void * {
			static_cast<AheadCode *>(self)->load();
			return nullptr;
		}, this) == 0;
		pthread_attr_destroy(&attributes);
	}

	/* For the kernel's start: with half a gigabyte being mapped at the same time, the
	 * graphics card's first answer did not arrive once. */
	void wait()
	{
		if (std::exchange(started_, false))
			pthread_join(thread_, nullptr);
	}

	void finish()
	{
		stop_.store(true, std::memory_order_relaxed);
		if (std::exchange(started_, false))
			pthread_join(thread_, nullptr);
	}

private:
	void load()
	{
		(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, 5, u32{1} << 5);
		const u64 start = armGetSystemTick();
		const std::string failure =
			ouncarium::load_ahead_code(android_code, stop_);
		if (failure.empty())
			say("Android's libraries (aot.bin of version %s) are ready to run after "
			    "%.1f s; a read from anywhere in them takes %.0f ns",
				ouncarium::ahead_code_is_lean() ? "29" : "11: the new one is faster",
				static_cast<double>(armGetSystemTick() - start) /
					static_cast<double>(armGetSystemTickFreq()),
				Speed::read_nanoseconds(ouncarium::ahead_code().data(),
					ouncarium::ahead_code().size()));
		else
			say("Android's libraries are translated as they run, which is slower: %s",
				failure.c_str());
	}

	pthread_t thread_{};
	std::atomic<bool> stop_{false};
	bool started_{};
};
AheadCode ahead_code;

void wait_for_ahead_code()
{
	ahead_code.wait();
}

/* Gets what Android needs from the SD card. */
bool prepare_android(Choice &choice)
{
	const bool new_disk = !has_disk(android_data);
	if (new_disk) {
		say("Making the disk that Android writes to. This happens once.");
		const u64 start = armGetSystemTick();
		if (const std::string failure = make_android_disk(android_data, usual_disk * gibibyte);
		    !failure.empty()) {
			say("There is no disk: %s.", failure.c_str());
			return false;
		}
		say("The disk is ready after %.1f s.",
			static_cast<double>(armGetSystemTick() - start) /
				static_cast<double>(armGetSystemTickFreq()));
	}
	const auto file = read_file(android_options);
	std::istringstream options{std::string{file.begin(), file.end()}};
	for (std::string option; options >> option;)
		choice.arguments.push_back(option);
	if (choice.arguments.size() < 2) {
		say("%s cannot be read.", android_options + 5);
		return false;
	}
	choice.arguments.insert(choice.arguments.end(), std::begin(android_disks),
		std::end(android_disks));
	if (const auto bytes = disk_bytes(android_swap); bytes != 0) {
		choice.arguments.insert(choice.arguments.end(), std::begin(swap_options),
			std::end(swap_options));
		say("Android's disk has %" PRIu64 " GiB, and %" PRIu64 " GiB are for swap.",
			disk_bytes(android_data) / gibibyte, bytes / gibibyte);
	}
	/* Android's C library then leaves the top byte of its pointers alone, which it only
	 * marks to find programs that do the same. The code made ahead of time is quicker
	 * for addresses without a mark. */
	choice.arguments.push_back("sysctl.abi.tagged_addr_disabled=1");
	/* Dots per inch: everything is as large as with 213, Android's own guess, at 1280x720. */
	choice.arguments.push_back("androidboot.lcd_density=320");
	programs.emplace(android_programs, android_programs_done, new_disk, takes_apps());
	if (programs->needed())
		choice.arguments.push_back(programs->option());
	ahead_code.start();
	using namespace ouncarium::devices;
	/* Without the GPU, Android's log still says a lot. */
	const bool draws = open_graphics();
	/* What Android draws its windows with. Vulkan goes to the driver as it is, OpenGL ES is
	 * decoded and made anew on the way. */
	const bool with_vulkan = draws && renderer->vulkan() != nullptr && access(android_opengl, F_OK) != 0;
	for (std::string &option : choice.arguments)
		if (option == "androidboot.hardware.guest_hwui_renderer=skiagl" && with_vulkan)
			option.replace(option.size() - 2, 2, "vk");
	say("Android draws its windows with %s.", with_vulkan ? "Vulkan" : "OpenGL ES");
	/* The guest's rules for the graphics card are for the first device. */
	auto card = std::make_unique<Gpu>(console_screen,
		draws ? renderer : ouncarium::graphics::make_blank_renderer());
	graphics_card = card.get();
	add(std::move(card));
	add(std::make_unique<Battery>(read_battery));
	add(std::make_unique<Video>(ouncarium::video::make_decoder));
	auto sound = std::make_unique<Sound>(open_speaker);
	sound_card = sound.get();
	add(std::move(sound));
	constexpr HardwareAddress address{2, 0, 0, 0, 0, 1};
	std::unique_ptr<Network> network;
	if (open_internet()) {
		std::optional<ouncarium::network::Door> door;
		if (takes_apps())
			door = {apps_port, android_address, apps_port};
		network = std::make_unique<Network>(address, find_outside, door);
		network_card = network.get();
	} else {
		network = std::make_unique<Network>(address);
	}
	log_file.add(describe_internet());
	add(std::move(network));
	if (draws) {
		auto screen = std::make_unique<Touchscreen>();
		touchscreen = screen.get();
		add(std::move(screen));
	}
	if (programs->needed())
		add(programs->device());
	return true;
}

/* What held the pictures up: the guest's CPUs, the graphics card, or neither. */
class Use final {
public:
	/* Since the last call. */
	std::string describe()
	{
		const u64 now = armGetSystemTick();
		const double seconds = static_cast<double>(now - since_) /
			static_cast<double>(armGetSystemTickFreq());
		since_ = now;
		char text[900];
		int length = 0;
		const auto put = [&](const char *format, auto... values) {
			if (length < static_cast<int>(sizeof(text)))
				length += std::snprintf(text + length, sizeof(text) -
					static_cast<std::size_t>(length), format, values...);
		};
		put("%s", "CPUs awake:");
		std::uint64_t sleeps = 0;
		std::uint32_t spins = 0;
		double held_up = 0;
		for (unsigned cpu = 0; cpu < guest_cpus; ++cpu) {
			const auto use = ouncarium::cpu_use(static_cast<int>(cpu));
			auto &old = cpus_[cpu];
			put(" %.0f", std::max(0.0, 100 * (1 - (use.asleep - old.asleep) / seconds)));
			sleeps += use.sleeps - old.sleeps;
			spins += use.spins - old.spins;
			held_up += std::max(0.0, seconds - (use.asleep - old.asleep) - (use.ran - old.ran));
			old = use;
		}
		const double guest = ouncarium::engine_use().seconds;
		const auto wakes = ouncarium::wakes();
		put("%%, held up by other threads %.0f%% of one, in guest code %.0f%% of one; per second %.0f sleeps, %.0f wakes, %.0f k spins\n",
			100 * held_up / seconds, 100 * (guest - guest_) / seconds, static_cast<double>(sleeps) / seconds,
			static_cast<double>(wakes - wakes_) / seconds, spins / seconds / 1e3);
		guest_ = guest;
		wakes_ = wakes;
		const auto code = ouncarium::code::use();
		put("translated code: per second %.0f requests with %.0f pieces and %.0f links; %" PRIu64 " waits, %.1f ms\n",
			static_cast<double>(code.requests - code_.requests) / seconds,
			static_cast<double>(code.codes - code_.codes) / seconds,
			static_cast<double>(code.links - code_.links) / seconds,
			code.waits - code_.waits,
			static_cast<double>(code.wait_nanoseconds - code_.wait_nanoseconds) / 1e6);
		code_ = code;
		if (graphics_card != nullptr) {
			const auto card = graphics_card->take_use(ouncarium::devices::Gpu::Reader::log);
			put("late pictures: %u over 25 ms, %u over 50, %u over 150, longest %.0f; "
				"drawing %.0f%%, longest %.0f ms; GPU %.1f ms for a picture, longest %.0f\n",
				card.over_25, card.over_50, card.over_150, card.longest_gap,
				card.drawing / seconds / 10, card.longest_drawing,
				card.pictures == 0 ? 0 : card.waiting / card.pictures,
				card.longest_waiting);
		}
		return text;
	}

private:
	ouncarium::code::Use code_{};
	u64 since_{armGetSystemTick()};
	ouncarium::CpuUse cpus_[ouncarium::most_cpus]{};
	double guest_{};
	std::uint64_t wakes_{};
};

/* Runs what was chosen. Returns when Linux has ended. */
void run(const Choice &chosen)
{
	using namespace std::chrono_literals;
	const std::string path = std::string{directory} + "/" + chosen.log;
	/* Android says too much to wait for the card each time. */
	log_file.open(path, chosen.android ? 100ms : 0ms);
	/* With the cursor, which the menu hides. */
	display.write("\x1b[?25h\x1b[m\x1b[H\x1b[J");
	say("version %s: %s, %u CPUs; heap %" PRIu64 " MiB free", version, chosen.description, guest_cpus,
		heapGetFreeSize() >> 20);
	if (!chosen.android) {
		test_graphics();
		test_video();
		say("done; press + to leave. Log: %s", path.c_str() + 5);
		(void)wait_for(HidNpadButton_Plus);
		close_graphics();
		log_file.close();
		return;
	}
	if (fast_clocks)
		log_file.add(clocks.raise());
	else
		log_file.add("clocks: not raised\n");
	Choice choice = chosen;
	if (!prepare_android(choice)) {
		log_file.add(clocks.restore());
		say("Press + to leave. Log: %s", path.c_str() + 5);
		(void)wait_for(HidNpadButton_Plus);
		close_graphics();
		log_file.close();
		return;
	}

	ouncarium::set_console_output(output);
	ouncarium::set_kernel_end([](const char *how) {
		say("%s", how);
		state.store(State::gave_up, std::memory_order_release);
	});

	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, 1 << 20);
	pthread_t thread;
	const bool started =
		pthread_create(&thread, &attributes, run_linux, &choice) == 0;
	if (!started) {
		say("no thread for the kernel");
		state = State::ended;
	}

	PowerButton power;
	display.set_help(PowerButton::help);
	bool open_program = true;
	/* Frames that are left for Linux when the system ends the program. */
	int left = 5 * 60;
	const auto largest_block = [] {
		std::size_t megabytes = 128;
		void *block = nullptr;
		while (megabytes != 0 && (block = std::malloc(megabytes << 20)) == nullptr)
			megabytes /= 2;
		std::free(block);
		return megabytes;
	};
	const u64 start = armGetSystemTick();
	bool told_android_up = false;
	Speed speed;
	u64 least_free = heapGetFreeSize();
	{
		const auto cost = Speed::overhead();
		char text[200];
		std::snprintf(text, sizeof(text), "cycles: read %.1f, checked %.1f; alone %.1f, checked "
			"%.1f; call and return %.1f, through the table %.1f\n", cost.read,
			cost.checked_read, cost.read_alone, cost.checked_read_alone, cost.call,
			cost.table_call);
		log_file.add(text);
	}
	std::array<std::uint64_t, static_cast<unsigned>(ouncarium::Count::count)> told_counts{};
	const auto tell_speed = [&] {
		const auto now = speed.measure();
		const auto use = ouncarium::engine_use();
		char text[300];
		std::snprintf(text, sizeof(text), "speed: CPU at %.0f MHz, memory %.0f ns; "
			"guest: %" PRIu64 " M interpreted, %" PRIu64 " M translated, %" PRIu64
			" M ahead, %.1f s; %lu late wakes; heap %" PRIu64 " MiB free, %" PRIu64
			" at the least, a block of %zu MiB is there; engine %zu of %zu MiB\n",
			now.megahertz, now.memory_nanoseconds, use.interpreted / 1'000'000,
			use.translated / 1'000'000, use.ahead / 1'000'000, use.seconds,
			ouncarium::late_wakes(), heapGetFreeSize() >> 20,
			std::min(least_free, heapGetFreeSize()) >> 20, largest_block(),
			uml::memory::HeapRegion::instance().committed() >> 20,
			uml::memory::HeapRegion::reservation() >> 20);
		log_file.add(text);
		char heap[400];
		ouncarium_describe_heap(heap, sizeof(heap));
		log_file.add(std::string{heap} + '\n');
		if (fast_clocks)
			log_file.add("clocks: " + clocks.describe() + "\n");
		using ouncarium::Count;
		std::array<std::uint64_t, static_cast<unsigned>(Count::count)> counts{};
		for (unsigned what = 0; what < counts.size(); ++what)
			counts[what] = ouncarium::counted(static_cast<Count>(what));
		const auto since = [&](Count what) {
			const auto index = static_cast<unsigned>(what);
			return counts[index] - told_counts[index];
		};
		std::snprintf(text, sizeof(text), "engine: %" PRIu64 " K dispatches, %" PRIu64 " K changes between interpreter and JIT, %" PRIu64
			" K slow atomics; %" PRIu64 " changes of program kept their addresses, %"
			PRIu64 " did not; code thrown away %" PRIu64 " times; store-exclusives by the value %" PRIu64 " times\n",
			since(Count::dispatches) / 1000, since(Count::changes) / 1000,
			since(Count::atomics) / 1000,
			since(Count::tables_kept), since(Count::tables_new), since(Count::thrown_away),
			since(Count::impatient));
		log_file.add(text);
		told_counts = counts;
	};
	std::uint64_t told_bytes = 0;
	const auto tell_network = [&] {
		if (network_card == nullptr)
			return;
		const auto use = network_card->use();
		if (use.bytes_in + use.bytes_out == std::exchange(told_bytes, use.bytes_in + use.bytes_out))
			return;
		char text[200];
		std::snprintf(text, sizeof(text), "network: %u connections now, %" PRIu64 " made, %" PRIu64
			" failed; %.1f MB in, %.1f MB out%s\n", use.connections, use.connected, use.failed,
			static_cast<double>(use.bytes_in) / 1e6, static_cast<double>(use.bytes_out) / 1e6,
			use.door_is_open ? "; open for a PC" : "");
		log_file.add(text);
	};
	std::string told_battery;
	const auto tell_battery = [&] {
		std::string battery = describe_battery();
		if (battery != told_battery)
			log_file.add(battery);
		told_battery = std::move(battery);
	};
	tell_speed();
	u64 told_speed = start, checked_clocks = start;
	/* The guest's picture is on the screen from the first on, but what the
	 * power button says goes before. */
	bool wants_log = false, shows_log = true;
	std::uint64_t pictures = 0;
	u64 counted = start;
	Use use;
	GpuLoad gpu_load;
	std::optional<PerformanceOverlay> overlay;
	if (renderer != nullptr) {
		overlay.emplace(PerformanceOverlay::Sources{.renderer = *renderer, .clocks = clocks, .gpu = gpu_load,
			.card = graphics_card, .network = network_card, .cpus = guest_cpus});
		overlay->set_on(shows_overlay);
	}
	bool told_gpu_failure = false;
	std::string vulkan_use, lent;
	std::optional<TouchReader> touches;
	if (touchscreen != nullptr)
		touches.emplace(*touchscreen, display.touch_range());
	if (started && programs)
		programs->start([](const std::string &text) { say("%s", text.c_str()); }, [] {
			if (network_card == nullptr || !takes_apps())
				return;
			network_card->open_door();
			const std::string own = own_address();
			say("Android is ready for a PC: adb connect %s",
				own.empty() ? "(the console has no network)" : own.c_str());
		});
	/* When memory gets short, the log has who has it, while it is so. */
	u64 told_free = u64{160} << 20, told_shortage = 0;
	std::uint32_t told_shortages = 0;
	const auto watch_memory = [&] {
		const u64 free = heapGetFreeSize();
		least_free = std::min(least_free, free);
		const auto shortages = ouncarium::memory_shortages.load(std::memory_order_relaxed);
		const u64 now = armGetSystemTick();
		const bool waits = shortages != told_shortages &&
			now - told_shortage >= 2 * armGetSystemTickFreq();
		if (free + (u64{24} << 20) > told_free && !waits)
			return;
		if (waits) {
			told_shortages = shortages;
			told_shortage = now;
		}
		told_free = std::min(told_free, free);
		char heap[400];
		ouncarium_describe_heap(heap, sizeof(heap));
		log_file.add("memory gets short: " + std::to_string(free >> 20) + " MiB free" +
			(waits ? ", and Android waits for some" : "") + "; engine " +
			std::to_string(uml::memory::HeapRegion::reservation() >> 20) + " MiB; " + heap + "\n");
		log_file.add(ouncarium::lending::describe() + "\n");
		if (graphics_card != nullptr)
			log_file.add(graphics_card->describe_vulkan() + "\n");
	};
	for (unsigned round = 0; state.load(std::memory_order_acquire) == State::running; ++round) {
		if (round % 8 == 0)
			watch_memory();
		if (round % 64 == 0)
			ouncarium::lending::settle();
		if (!frame()) {
			if (open_program)
				ouncarium::press_power_button();
			open_program = false;
			/* The system may end the program at any time now. */
			log_file.add(clocks.restore());
			if (left-- <= 0)
				break;
		}
		if ((display.pressed() & HidNpadButton_Plus) != 0)
			power.press();
		power.frame();
		if (renderer != nullptr) {
			if ((display.pressed() & HidNpadButton_Minus) != 0)
				wants_log = !wants_log;
			const bool log = wants_log || power.is_pressed() || renderer->pictures() == 0;
			if (log != std::exchange(shows_log, log)) {
				display.set_visible(log);
				if (!log && !renderer->uncover())
					shows_log = true;
			}
			if (touches)
				touches->set_covered(shows_log);
			if ((display.pressed() & HidNpadButton_X) != 0) {
				shows_overlay = !shows_overlay;
				overlay->set_on(shows_overlay);
				save_settings();
				log_file.add(shows_overlay ? "overlay: on\n" : "overlay: off\n");
			}
			const u64 now = armGetSystemTick();
			if (round % (shows_overlay ? 4 : 16) == 0)
				gpu_load.sample();
			overlay->frame();
			if (now - counted >= 10 * armGetSystemTickFreq()) {
				const auto count = renderer->pictures();
				if (const auto load = gpu_load.take(GpuLoad::Reader::log); load && count != pictures) {
					char text[60];
					std::snprintf(text, sizeof(text), "GPU: %.0f%% busy, %.0f%% at the most\n",
						load->average, load->most);
					log_file.add(text);
				}
				if (gpu_load.failure() != 0 && !std::exchange(told_gpu_failure, true)) {
					char text[60];
					std::snprintf(text, sizeof(text), "GPU: its load cannot be read (0x%x)\n",
						gpu_load.failure());
					log_file.add(text);
				}
				if (count != pictures)
					log_file.add("pictures: " + std::to_string(count) + ", " +
						std::to_string((count - pictures) / 10) +
						" per second\n");
				if (count != pictures)
					log_file.add(use.describe());
				else
					(void)use.describe();
				log_file.add(ouncarium::beat::describe());
				if (graphics_card != nullptr)
					if (auto text = graphics_card->describe_vulkan(); text != vulkan_use) {
						log_file.add(text + "\n");
						vulkan_use = std::move(text);
					}
				if (auto text = ouncarium::lending::describe(); text != lent) {
					log_file.add(text + "\n");
					lent = std::move(text);
				}
				if (sound_card != nullptr)
					if (const auto heard = sound_card->take_use(); heard.pieces != 0 || heard.gaps != 0)
						log_file.add("sound: " + std::to_string(heard.pieces / 100) + "." +
							std::to_string(heard.pieces / 10 % 10) + " s, " +
							std::to_string(heard.gaps) + " gaps\n");
				if (touches) {
					const auto touched = touches->take_use();
					char text[100];
					std::snprintf(text, sizeof(text), "touch: %.1f s, %.0f "
						"samples per second\n", touched.seconds,
						touched.samples / std::max(touched.seconds, 0.001));
					if (touched.samples != 0)
						log_file.add(text);
				}
				pictures = count;
				counted = now;
			}
		}
		if (const u64 now = armGetSystemTick();
		    now - checked_clocks >= armGetSystemTickFreq() / 4) {
			checked_clocks = now;
			if (const std::string said = clocks.check(); !said.empty())
				log_file.add(said);
		}
		if (const u64 now = armGetSystemTick();
		    now - told_speed >= 30 * armGetSystemTickFreq()) {
			told_speed = now;
			tell_speed();
			tell_network();
			tell_battery();
		}
		if (!told_android_up && android_up.load(std::memory_order_relaxed)) {
			told_android_up = true;
			say("Android is up after %.1f s",
				static_cast<double>(armGetSystemTick() - start) /
					static_cast<double>(armGetSystemTickFreq()));
			log_file.add(describe_card());
			profile.start(guest_cpus);
			ouncarium::app_code::start({.folder = android_app_code, .left = heapGetFreeSize,
				.tell = [](std::string_view text) { log_file.add(text); }});
		}
	}
	gpu_load.close();
	touches.reset();
	programs.reset();
	const State how = state.load(std::memory_order_acquire);
	if (started && how == State::ended)
		pthread_join(thread, nullptr);
	log_file.add(clocks.restore());
	log_file.add(profile.finish("sdmc:/switch/ouncarium/cpu-profile.bin"));
	ouncarium::app_code::stop();
	ahead_code.finish();
	display.set_help("");
	display.set_visible(true);
	if (open_program) {
		say("done; press + to leave. Log: %s", path.c_str() + 5);
		(void)wait_for(HidNpadButton_Plus);
	}
	if (how == State::ended) {
		close_graphics();
		/* Without a picture they are still there. */
		network_card = nullptr;
		sound_card = nullptr;
		ouncarium::devices::remove_all();
		close_internet();
	}
	log_file.close();
	/* The kernel's threads never end after it gave up, so only the process
	 * can. */
	if (how != State::ended)
		svcExitProcess();
}

} // namespace

/* The link takes this for every abort(), which also ends the program after an exception that
 * nobody expects. The usual one says nothing, and kaiHEN makes no crash report of it. */
extern "C" [[noreturn]] void __wrap_abort()
{
	static std::atomic<bool> is_ending;
	while (is_ending.exchange(true))
		svcSleepThread(1'000'000'000);
	const std::type_info *const thrown = abi::__cxa_current_exception_type();
	MemoryInfo code{};
	u32 page{};
	(void)svcQueryMemory(&code, &page, reinterpret_cast<u64>(&__wrap_abort));
	char text[700];
	int length = std::snprintf(text, sizeof(text), "\nThe program ends itself%s%s; heap %" PRIu64
		" MiB free; at", thrown != nullptr ? " because of " : "",
		thrown != nullptr ? thrown->name() : "", heapGetFreeSize() >> 20);
	/* Each function's frame has the place of the one before, and where it goes on. */
	auto frame = reinterpret_cast<u64>(__builtin_frame_address(0));
	for (unsigned depth = 0; depth < 20 && frame != 0 && frame % 16 == 0; ++depth) {
		MemoryInfo stack{};
		if (R_FAILED(svcQueryMemory(&stack, &page, frame)) || (stack.perm & Perm_R) == 0)
			break;
		const auto *const words = reinterpret_cast<const u64 *>(frame);
		if (words[1] - code.addr < code.size && length < static_cast<int>(sizeof(text)) - 32)
			length += std::snprintf(text + length, sizeof(text) - static_cast<std::size_t>(length),
				" program+%#" PRIx64, words[1] - code.addr);
		if (words[0] <= frame)
			break;
		frame = words[0];
	}
	text[length++] = '\n';
	log_file.add_last({text, static_cast<std::size_t>(length)});
	/* This makes the report, with the places of all threads. */
	diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen));
}

int main(int, char **)
{
	mkdir("sdmc:/switch", 0777);
	/* With Android in it. */
	if (!has_disk(directory) && has_disk(old_directory) && rename(old_directory, directory) != 0)
		say("%s cannot be renamed: %s.", old_directory + 5, std::strerror(errno));
	mkdir(directory, 0777);
	if (!display.open()) {
		log_file.open(std::string{directory} + "/linux-screen.txt");
		log_file.add(display.take_report());
		log_file.close();
		return 0;
	}
	if (const Result romfs = romfsInit(); R_FAILED(romfs)) {
		say("The program's own files cannot be read: %#x. Press + to leave.", romfs);
		(void)wait_for(HidNpadButton_Plus);
		display.close();
		return 0;
	}
	guest_cpus = all_cpus();
	load_settings();
	/* This thread draws and reads the input, above the guest CPUs, and on the core of
	 * the last. */
	(void)svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2B);
	(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, 5, u32{1} << 5);
	if (const Choice *const chosen = choose(); chosen != nullptr)
		run(*chosen);
	romfsExit();
	display.close();
	return 0;
}

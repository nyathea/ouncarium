// SPDX-License-Identifier: GPL-2.0-or-later
#include "runtime/kernel/app_code.hpp"

#include "convert/library.hpp"
#include "cpu/arm64/aot/aot_runtime.hpp"
#include "host/port/ahead_code.hpp"
#include "host/port/ran_code.hpp"
#include "host/port/tiering.hpp"
#include "uml_ounce_host.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <pthread.h>
#include <span>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace ouncarium::app_code {
namespace {

namespace aot = uml::cpu::arm64::aot;
using Clock = std::chrono::steady_clock;

constexpr auto tick = std::chrono::milliseconds{500};
/* In ticks. */
constexpr unsigned between_looks = 4;
constexpr unsigned quiet_before_making = 30;
constexpr unsigned longest_before_making = 180;
constexpr unsigned kept_behind = 60;
/* Each CPU leaves the engine many times in this. */
constexpr unsigned before_free = 20;
constexpr unsigned before_free_in_need = 4;
/* So much of the program's memory stays free for others when there is new code, and below this
 * the code goes. */
constexpr std::size_t left_for_others = std::size_t{128} << 20;
constexpr std::size_t too_little = std::size_t{64} << 20;

/* New code that is worth making a file again for. */
constexpr std::size_t least_new = 2000;
constexpr std::size_t least_new_behind = 500;
/* What making a file takes besides what it takes for each instruction. */
constexpr std::size_t making_takes = std::size_t{6} << 20;
/* What a file has for each instruction, at most: 18 to 31 in games. */
constexpr std::size_t file_bytes_per_instruction = 32;
constexpr std::size_t most_noted = 16384;
constexpr std::size_t most_loaded = 16;
constexpr unsigned files = 64;

[[nodiscard]] double megabytes(std::size_t bytes)
{
	return static_cast<double>(bytes) / (1 << 20);
}

[[nodiscard]] double seconds_since(Clock::time_point start)
{
	return std::chrono::duration<double>(Clock::now() - start).count();
}

[[nodiscard]] std::size_t instructions_in(std::span<const convert::Range> functions)
{
	std::size_t sum = 0;
	for (const auto &one : functions)
		sum += (one.end - one.start) / 4;
	return sum;
}

/* What Linux and the engine leave for the thread, and its questions for Linux. */
struct Found final {
	unsigned file;
	std::string path;
	std::array<std::uint64_t, 6> starts;
	unsigned count;
};
struct Ran final {
	unsigned file;
	std::uint64_t place;
};
struct Shared final {
	std::mutex mutex;
	std::condition_variable news, answered;
	std::vector<Found> found;
	std::vector<Ran> ran;
	int interrupt[2]{-1, -1};
	std::optional<ounce_code_request> request;
	std::optional<long long> answer;
	bool ending{};
};

Shared &shared()
{
	[[clang::no_destroy]] static Shared made;
	return made;
}

struct Code final {
	AheadMemory memory;
	std::uint32_t number{};
	/* Ticks until nothing uses it any more, once it is retired. */
	unsigned left{};
};

struct Entry final {
	convert::Library library;
	/* For the log. */
	std::string name;
	std::string file;
	/* The functions in the file, and those that ran and are not. */
	std::vector<convert::Range> made;
	std::map<std::uint32_t, std::uint32_t> wanted;
	std::size_t wanted_instructions{};
	std::optional<Code> code;
	bool has_file{};
	/* The file has more than what is loaded. That is for the next process: this one has the
	 * JIT's code of the same functions. */
	bool newer{};
	long long process{}, made_for{};
	bool given_up{};
	bool told_no_room{};
	int use{OUNCE_CODE_USED};
	unsigned since_new{}, since_first{}, behind{};
};

class Maker final {
public:
	explicit Maker(Options options) : options_{std::move(options)} {}
	void run();

private:
	[[nodiscard]] long long ask(ounce_code_request request);
	[[nodiscard]] convert::Reader reader_of(unsigned file);
	void open_library(const Found &found);
	void note(const Ran &ran);
	void look();
	void step(Entry &entry);
	void load(Entry &entry);
	void unload(Entry &entry);
	[[nodiscard]] bool wants_making(const Entry &entry) const;
	void make(Entry &entry);
	void free_retired(bool all);
	void help_out();
	[[nodiscard]] std::size_t spare() const;
	[[nodiscard]] std::size_t taken() const;
	[[nodiscard]] std::size_t loaded() const;
	void tell(const char *format, ...) const __attribute__((format(printf, 2, 3)));

	Options options_;
	std::map<std::string, Entry> entries_;
	/* By Linux's number: which one it is, or none for a file without a library. */
	struct File final {
		bool open{};
		Entry *entry{};
		unsigned unused{};
	};
	std::array<File, files> files_{};
	std::vector<Code> retired_;
	unsigned ticks_{};
	std::uint32_t shortages_{};
};

void Maker::tell(const char *format, ...) const
{
	char text[320];
	va_list arguments;
	va_start(arguments, format);
	const int length = std::vsnprintf(text, sizeof(text) - 1, format, arguments);
	va_end(arguments);
	if (length < 0 || !options_.tell)
		return;
	const auto end = std::min<std::size_t>(static_cast<std::size_t>(length), sizeof(text) - 2);
	text[end] = '\n';
	options_.tell({text, end + 1});
}

long long Maker::ask(ounce_code_request request)
{
	auto &all = shared();
	std::unique_lock lock{all.mutex};
	if (all.ending)
		return -ESHUTDOWN;
	all.request = request;
	all.answer.reset();
	const char byte = 1;
	(void)ounce_write(all.interrupt[1], &byte, 1);
	all.answered.wait(lock, [&] { return all.answer || all.ending; });
	return all.answer.value_or(-ESHUTDOWN);
}

convert::Reader Maker::reader_of(unsigned file)
{
	return [this, file](std::uint64_t at, std::span<std::byte> into) {
		return ask({.what = OUNCE_CODE_READ, .file = file, .at = at, .into = into.data(),
			.length = into.size()}) == static_cast<long long>(into.size());
	};
}

/* "/app/~~letters==/com.example.app-letters==/lib/arm64/libexample.so" */
std::string name_of(const std::string &path, const std::string &library)
{
	std::string package = path;
	for (int folders = 0; folders < 2; ++folders)
		if (const auto next = package.find('/', 1); next != std::string::npos)
			package.erase(0, next);
	package.erase(0, 1);
	package.resize(std::min(package.find('/'), package.size()));
	package.resize(std::min(package.find('-'), package.size()));
	return (library.empty() ? path.substr(path.rfind('/') + 1) : library) + " of " + package;
}

void Maker::open_library(const Found &found)
{
	auto &file = files_[found.file];
	file = {.open = true, .entry = nullptr, .unused = 0};
	const auto reader = reader_of(found.file);
	std::uint64_t place = found.starts[0];
	for (unsigned one = 0; one < found.count; ++one) {
		auto library = convert::Library::open(reader, found.starts[one], place);
		if (!library)
			continue;
		const auto key = library->key();
		auto entry = entries_.find(key);
		if (entry == entries_.end()) {
			Entry made{.library = std::move(*library), .name = {},
				.file = options_.folder + "/" + key + ".bin", .made = {}, .wanted = {},
				.code = {}};
			made.name = name_of(found.path, made.library.name());
			struct stat status {};
			made.has_file = stat(made.file.c_str(), &status) == 0;
			entry = entries_.emplace(key, std::move(made)).first;
		}
		file.entry = &entry->second;
		file.entry->use = OUNCE_CODE_USED;
		file.entry->behind = 0;
		load(*file.entry);
		return;
	}
}

void Maker::note(const Ran &ran)
{
	auto *const entry = files_[ran.file].entry;
	if (!files_[ran.file].open || entry == nullptr || entry->given_up)
		return;
	const auto address = entry->library.address_of(ran.place);
	if (!address)
		return;
	const auto function = entry->library.function_of(*address);
	const auto after = std::upper_bound(entry->made.begin(), entry->made.end(), *address,
		[](std::uint32_t place, const convert::Range &one) { return place < one.start; });
	if (after != entry->made.begin() && *address < std::prev(after)->end)
		return;
	if (!entry->wanted.emplace(function.start, function.end).second)
		return;
	if (entry->wanted_instructions == 0)
		entry->since_first = 0;
	entry->wanted_instructions += (function.end - function.start) / 4;
	entry->since_new = 0;
}

std::size_t Maker::loaded() const
{
	std::size_t sum = 0;
	for (const auto &[key, entry] : entries_)
		sum += entry.code ? entry.code->memory.bytes : 0;
	for (const auto &code : retired_)
		sum += code.memory.bytes;
	return sum;
}

std::size_t Maker::taken() const
{
	/* What a node of a map takes. */
	constexpr std::size_t node = 64;
	std::size_t sum = loaded();
	for (const auto &[key, entry] : entries_)
		sum += entry.library.bytes() + entry.made.capacity() * sizeof(convert::Range) +
			entry.wanted.size() * node;
	return sum;
}

void Maker::load(Entry &entry)
{
	if (entry.code || !entry.has_file || entry.newer || entry.given_up)
		return;
	struct stat status {};
	if (stat(entry.file.c_str(), &status) != 0) {
		entry.has_file = false;
		return;
	}
	const auto size = static_cast<std::size_t>(status.st_size);
	const auto has_room = [&] {
		return taken() + size <= options_.memory && size <= spare() &&
			std::count_if(entries_.begin(), entries_.end(),
				[](const auto &one) { return one.second.code.has_value(); }) +
				static_cast<std::ptrdiff_t>(retired_.size()) <
				static_cast<std::ptrdiff_t>(most_loaded);
	};
	if (!has_room()) {
		/* It is free after a while, and then there is another try. */
		for (auto &[key, other] : entries_)
			if (other.code && other.use != OUNCE_CODE_USED)
				unload(other);
		if (!std::exchange(entry.told_no_room, true))
			tell("app code: no room now for %s, %.1f MiB", entry.name.c_str(),
				megabytes(size));
		return;
	}
	const auto start = Clock::now();
	static const std::atomic<bool> stop{false};
	auto memory = read_ahead_code(entry.file.c_str(), stop);
	if (memory.code == nullptr) {
		tell("app code: %s is not used: %s", entry.name.c_str(), memory.failure.c_str());
		entry.given_up = true;
		return;
	}
	auto [functions, is_old] = convert::functions_in({memory.code, memory.bytes});
	if (functions && is_old) {
		/* An earlier version of this program made it. Its functions are known, so the new
		 * one is made at once, and this process still gets it. */
		free_ahead_memory(memory);
		entry.has_file = false;
		for (const auto &one : *functions)
			if (entry.wanted.emplace(one.start, one.end).second)
				entry.wanted_instructions += (one.end - one.start) / 4;
		make(entry);
		if (entry.has_file) {
			entry.newer = false;
			load(entry);
		}
		return;
	}
	const auto number = functions ?
		aot::add_blob(reinterpret_cast<const std::uint8_t *>(memory.code), memory.bytes) :
		aot::no_blob;
	if (number == aot::no_blob) {
		/* It is damaged. The next one takes its place. */
		tell("app code: %s has to be made again", entry.name.c_str());
		free_ahead_memory(memory);
		entry.has_file = false;
		return;
	}
	entry.made = std::move(*functions);
	entry.code = Code{.memory = std::move(memory), .number = number, .left = 0};
	entry.told_no_room = false;
	tell("app code: %s is ready after %.2f s: %zu functions, %zu thousand instructions, "
		"%.1f MiB of %.1f", entry.name.c_str(), seconds_since(start), entry.made.size(),
		instructions_in(entry.made) / 1000, megabytes(entry.code->memory.bytes),
		megabytes(taken()));
}

void Maker::unload(Entry &entry)
{
	if (!entry.code)
		return;
	aot::retire_blob(entry.code->number);
	entry.code->left = before_free;
	retired_.push_back(std::move(*entry.code));
	entry.code.reset();
}

/* What this may take of what the program has left. */
std::size_t Maker::spare() const
{
	if (!options_.left)
		return options_.while_making;
	const auto left = options_.left();
	return left > left_for_others ? left - left_for_others : 0;
}

/* The program runs without this code too, only slower. */
void Maker::help_out()
{
	const auto shortages = memory_shortages.load(std::memory_order_relaxed);
	const bool in_need = std::exchange(shortages_, shortages) != shortages;
	if (!in_need && (!retired_.empty() || !options_.left || options_.left() >= too_little))
		return;
	for (;;) {
		Entry *most = nullptr;
		const auto weight = [](const Entry &entry) {
			return std::pair{entry.use != OUNCE_CODE_USED, entry.code->memory.bytes};
		};
		for (auto &[key, entry] : entries_)
			if (entry.code && (most == nullptr || weight(entry) > weight(*most)))
				most = &entry;
		if (most == nullptr)
			break;
		tell("app code: memory is short, %s gives %.1f MiB back", most->name.c_str(),
			megabytes(most->code->memory.bytes));
		unload(*most);
		/* A guest CPU waits for it: then all of them. */
		if (!in_need)
			break;
	}
	for (auto &code : retired_)
		code.left = std::min(code.left, before_free_in_need);
}

void Maker::free_retired(bool all)
{
	std::erase_if(retired_, [&](Code &code) {
		if (!all && --code.left != 0)
			return false;
		free_ahead_memory(code.memory);
		return true;
	});
}

/* Asks Linux how each file is used, and lets those go that nobody has any more. */
void Maker::look()
{
	for (auto &[key, entry] : entries_)
		entry.use = OUNCE_CODE_UNUSED;
	for (unsigned number = 0; number < files; ++number) {
		auto &file = files_[number];
		if (!file.open)
			continue;
		const auto use = ask({.what = OUNCE_CODE_LOOK, .file = number, .at = 0,
			.into = nullptr, .length = 0});
		if (use > OUNCE_CODE_UNUSED) {
			file.unused = 0;
			if (file.entry != nullptr)
				file.entry->use = std::max(file.entry->use, static_cast<int>(use % 256));
			if (file.entry != nullptr && use >= 256)
				file.entry->process = use / 256;
			continue;
		}
		if (file.unused++ == 0 || (file.entry != nullptr && wants_making(*file.entry)))
			continue;
		if (ask({.what = OUNCE_CODE_FORGET, .file = number, .at = 0, .into = nullptr,
			    .length = 0}) == 1)
			file = {};
	}
	for (auto &[key, entry] : entries_) {
		if (entry.use == OUNCE_CODE_USED) {
			entry.behind = 0;
			if (entry.newer && entry.process != entry.made_for) {
				unload(entry);
				entry.newer = false;
			}
			load(entry);
			continue;
		}
		entry.behind += between_looks;
		/* What was made since then is for the next time the app is opened. */
		if (entry.code && (entry.newer || entry.behind >= kept_behind)) {
			tell("app code: %s is out of use", entry.name.c_str());
			unload(entry);
		}
		entry.newer = false;
	}
	/* What nobody has open and nothing is loaded of is read again when it is needed. */
	std::erase_if(entries_, [&](const auto &one) {
		return !one.second.code && std::none_of(files_.begin(), files_.end(),
			[&](const File &file) { return file.entry == &one.second; });
	});
}

bool Maker::wants_making(const Entry &entry) const
{
	if (entry.given_up || entry.wanted.empty())
		return false;
	const auto made = instructions_in(entry.made);
	if (entry.use != OUNCE_CODE_USED)
		return entry.wanted_instructions >= std::max(least_new_behind, made / 50);
	return entry.wanted_instructions >= std::max(least_new, made / 10) &&
		(entry.since_new >= quiet_before_making ||
			entry.since_first >= longest_before_making);
}

void Maker::make(Entry &entry)
{
	const auto file = std::find_if(files_.begin(), files_.end(),
		[&](const File &one) { return one.open && one.entry == &entry; });
	if (file == files_.end())
		return;
	/* As much as there is room for. If that is little, it waits for the app to end, which
	 * gives the room of its code back. */
	const auto others = taken() + making_takes;
	const auto room = others >= options_.while_making ? 0 : options_.while_making - others;
	const auto unused = spare();
	const auto can_make = unused <= making_takes ? 0 :
		std::min(room, unused - making_takes) / convert::bytes_per_instruction;
	/* The next time it has to fit beside the others, or the app gets none of it. */
	const auto beside = taken() - (entry.code ? entry.code->memory.bytes : 0);
	const auto can_load = beside >= options_.memory ? 0 :
		(options_.memory - beside) / file_bytes_per_instruction;
	const auto most = std::min(can_make, can_load);
	const auto had = instructions_in(entry.made);
	if (had + std::min(entry.wanted_instructions, least_new_behind) > most) {
		entry.since_new = 0;
		entry.since_first = 0;
		if (!std::exchange(entry.told_no_room, true))
			tell("app code: no room now to make code of %s", entry.name.c_str());
		if (entry.use != OUNCE_CODE_USED && !entry.code && retired_.empty())
			entry.given_up = true;
		return;
	}
	std::vector<convert::Range> functions;
	functions.reserve(entry.made.size() + entry.wanted.size());
	auto old = entry.made.begin();
	auto left = most - had;
	const auto add = [&](const convert::Range &one) {
		if (functions.empty() || one.start >= functions.back().end)
			functions.push_back(one);
	};
	for (const auto &[start, end] : entry.wanted) {
		if ((end - start) / 4 > left)
			continue;
		left -= (end - start) / 4;
		for (; old != entry.made.end() && old->start < start; ++old)
			add(*old);
		add({start, end});
	}
	for (; old != entry.made.end(); ++old)
		add(*old);

	const auto start = Clock::now();
	const auto next = entry.file + ".new";
	int out = -1;
	work_behind_guest(true);
	try {
		(void)mkdir(options_.folder.c_str(), 0755);
		out = open(next.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (out < 0)
			throw std::runtime_error{"there is no " + next};
		const auto result = convert::make_file(entry.library, functions,
			reader_of(static_cast<unsigned>(file - files_.begin())),
			[&](std::span<const std::byte> bytes) {
				constexpr std::size_t piece = std::size_t{1} << 20;
				while (!bytes.empty()) {
					const auto length = write(out, bytes.data(),
						std::min(piece, bytes.size()));
					if (length <= 0)
						return false;
					bytes = bytes.subspan(static_cast<std::size_t>(length));
				}
				return true;
			});
		const bool closed = close(std::exchange(out, -1)) == 0;
		/* Horizon does not rename over a file. */
		(void)unlink(entry.file.c_str());
		if (!closed || rename(next.c_str(), entry.file.c_str()) != 0)
			throw std::runtime_error{"the file cannot be written"};
		tell("app code: made %s in %.1f s for the next time: %zu functions, %zu thousand "
			"instructions (%zu before), a file of %.1f MiB, up to %.0f MiB of memory",
			entry.name.c_str(), seconds_since(start), functions.size(),
			result.instructions / 1000, had / 1000, megabytes(result.bytes),
			megabytes(making_takes + result.instructions * convert::bytes_per_instruction));
		entry.made = std::move(functions);
		entry.has_file = true;
		entry.newer = true;
		entry.made_for = entry.process;
		entry.told_no_room = false;
	} catch (const std::exception &wrong) {
		if (out >= 0)
			(void)close(out);
		(void)unlink(next.c_str());
		if (!shared().ending)
			tell("app code: none of %s: %s", entry.name.c_str(), wrong.what());
		entry.given_up = true;
	}
	work_behind_guest(false);
	entry.wanted.clear();
	entry.wanted_instructions = 0;
}

void Maker::step(Entry &entry)
{
	++entry.since_new;
	++entry.since_first;
	if (wants_making(entry))
		make(entry);
}

void Maker::run()
{
	work_behind_guest(false);
	auto &all = shared();
	auto next = Clock::now() + tick;
	for (;;) {
		std::vector<Found> found;
		std::vector<Ran> ran;
		{
			std::unique_lock lock{all.mutex};
			(void)all.news.wait_until(lock, next,
				[&] { return all.ending || !all.found.empty(); });
			if (all.ending)
				break;
			found.swap(all.found);
			ran.swap(all.ran);
		}
		for (const auto &one : found)
			open_library(one);
		for (const auto &one : ran)
			note(one);
		if (Clock::now() < next)
			continue;
		next = Clock::now() + tick;
		free_retired(false);
		help_out();
		if (++ticks_ % between_looks == 0)
			look();
		for (auto &[key, entry] : entries_)
			step(entry);
	}
	/* Linux is gone, and its CPUs with it. */
	for (auto &[key, entry] : entries_)
		unload(entry);
	free_retired(true);
}

pthread_t thread;
bool running;

} // namespace

void start(Options options)
{
	if (running || !ahead_code_ready() || !ahead_code_is_lean() ||
	    shared().interrupt[1] < 0)
		return;
	shared().ending = false;
	auto maker = std::make_unique<Maker>(std::move(options));
	pthread_attr_t attributes;
	pthread_attr_init(&attributes);
	pthread_attr_setstacksize(&attributes, 128 << 10);
	running = pthread_create(&thread, &attributes, [](void *argument) -> void * {
		const std::unique_ptr<Maker> own{static_cast<Maker *>(argument)};
		own->run();
		return nullptr;
	}, maker.get()) == 0;
	pthread_attr_destroy(&attributes);
	if (!running)
		return;
	(void)maker.release();
	noting_code.store(true, std::memory_order_relaxed);
}

void stop()
{
	noting_code.store(false, std::memory_order_relaxed);
	auto &all = shared();
	{
		const std::lock_guard lock{all.mutex};
		all.ending = true;
		all.news.notify_all();
		all.answered.notify_all();
	}
	if (std::exchange(running, false))
		pthread_join(thread, nullptr);
}

} // namespace ouncarium::app_code

extern "C" {

unsigned int ounce_ran_code(unsigned long long *places, unsigned int most)
{
	auto *const own = ouncarium::own_ran_code;
	if (own == nullptr || own->count == 0) [[likely]]
		return 0;
	const auto count = std::min(std::exchange(own->count, 0U), most);
	std::copy_n(own->places, count, places);
	return count;
}

void ounce_app_code_found(unsigned int file, const char *path,
	const unsigned long long *starts, unsigned int count)
{
	auto &all = ouncarium::app_code::shared();
	ouncarium::app_code::Found found{.file = file, .path = path, .starts = {}, .count = 0};
	found.count = std::min<unsigned>(count, found.starts.size());
	std::copy_n(starts, found.count, found.starts.begin());
	const std::lock_guard lock{all.mutex};
	all.found.push_back(std::move(found));
	all.news.notify_one();
}

void ounce_app_code_ran(unsigned int file, unsigned long long place)
{
	auto &all = ouncarium::app_code::shared();
	const std::lock_guard lock{all.mutex};
	if (all.ran.size() < ouncarium::app_code::most_noted)
		all.ran.push_back({file, place});
}

int ounce_app_code_reader(void)
{
	auto &all = ouncarium::app_code::shared();
	const std::lock_guard lock{all.mutex};
	if (const int error = ounce_pipe(all.interrupt); error < 0)
		return error;
	(void)ounce_nonblocking(all.interrupt[0], 1);
	(void)ounce_nonblocking(all.interrupt[1], 1);
	return all.interrupt[0];
}

int ounce_app_code_next(struct ounce_code_request *request)
{
	auto &all = ouncarium::app_code::shared();
	const std::lock_guard lock{all.mutex};
	if (!all.request)
		return 0;
	*request = *all.request;
	all.request.reset();
	return 1;
}

void ounce_app_code_done(long long result)
{
	auto &all = ouncarium::app_code::shared();
	const std::lock_guard lock{all.mutex};
	all.answer = result;
	all.answered.notify_all();
}

} // extern "C"

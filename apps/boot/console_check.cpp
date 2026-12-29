// SPDX-License-Identifier: GPL-2.0-or-later
#include "console_check.hpp"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <thread>
#include <vector>

#include <kaihen.h>
#include <switch.h>

/* ouncarium_try_access(address, write) returns 0 when the access went well, 1 when it made a
 * fault and the program went on behind it, and 2 when registers had changed then.
 *
 * The kernel starts the program at its first instruction for a fault, with X1 = where the
 * registers are (switch_crt0.s of libounce), and libounce goes on here. X0 to X8 and
 * the flags are in that list, the others still in their places. For any fault but the two made
 * here this does the same as libounce does without a handler: kaiHEN writes a crash report. */
asm(R"(
	.section .text.ouncarium_try_access, "ax", %progbits
	.balign 4
	.global ouncarium_try_access
	.type ouncarium_try_access, %function
ouncarium_try_access:
	mov	x9, #0x1234
	mov	x15, #0x5678
	fmov	d16, x15
	cbnz	w1, try_store
try_load:
	ldr	x2, [x0]
	mov	w0, #0
	ret
try_store:
	str	xzr, [x0]
	mov	w0, #0
	ret
try_failed:
	mov	x2, #0x1234
	cmp	x9, x2
	mov	x2, #0x5678
	ccmp	x15, x2, #0, eq
	fmov	x3, d16
	ccmp	x3, x2, #0, eq
	cset	w0, ne
	add	w0, w0, #1
	ret

	.global __libnx_exception_entry
	.type __libnx_exception_entry, %function
__libnx_exception_entry:
	cbz	x1, 1f
	ldr	x2, [x1, #0x58]		/* the instruction's address */
	adr	x3, try_load
	cmp	x2, x3
	adr	x3, try_store
	ccmp	x2, x3, #4, ne
	b.ne	1f
	adr	x3, try_failed
	str	x3, [x1, #0x58]
	mov	w0, #0
	svc	#0x28
1:	mov	w0, #0xf801
	svc	#0x28
	b	.
	.previous
)");
extern "C" int ouncarium_try_access(void *address, int write);

namespace {

using Say = std::function<void(const std::string &)>;

/* Where kaiHEN keeps the signed rights that homebrew runs with. */
constexpr const char *own_rights = "sdmc:/kaihen/bin/game/main.npdm";
constexpr unsigned map_physical_memory = 0x2c, unmap_physical_memory = 0x2d;
constexpr u64 mebibyte = u64{1} << 20;

[[gnu::format(printf, 1, 2)]] std::string text(const char *format, ...)
{
	char written[400];
	va_list arguments;
	va_start(arguments, format);
	std::vsnprintf(written, sizeof(written), format, arguments);
	va_end(arguments);
	return written;
}

u64 own(unsigned type)
{
	u64 value = 0;
	(void)svcGetInfo(&value, type, CUR_PROCESS_HANDLE, 0);
	return value;
}

double microseconds(u64 ticks)
{
	return static_cast<double>(armTicksToNs(ticks)) / 1e3;
}

void describe_itself(const Say &log)
{
	log(text("cores %#" PRIx64 ", priorities %#" PRIx64 "\n", own(InfoType_CoreMask), own(InfoType_PriorityMask)));
	log(text("memory: %" PRIu64 " KiB in all, %" PRIu64 " used; without the kernel's part %" PRIu64 ", %" PRIu64
		" used; the kernel's part %" PRIu64 ", %" PRIu64 " used\n",
		own(InfoType_TotalMemorySize) >> 10, own(InfoType_UsedMemorySize) >> 10,
		own(InfoType_TotalNonSystemMemorySize) >> 10, own(InfoType_UsedNonSystemMemorySize) >> 10,
		own(InfoType_SystemResourceSizeTotal) >> 10, own(InfoType_SystemResourceSizeUsed) >> 10));
	const struct {
		const char *name;
		unsigned address, size;
	} regions[] = {
		{"all", InfoType_AslrRegionAddress, InfoType_AslrRegionSize},
		{"heap", InfoType_HeapRegionAddress, InfoType_HeapRegionSize},
		{"alias", InfoType_AliasRegionAddress, InfoType_AliasRegionSize},
		{"stack", InfoType_StackRegionAddress, InfoType_StackRegionSize},
	};
	for (const auto &region : regions)
		log(text("addresses, %s: %#" PRIx64 ", %" PRIu64 " MiB\n", region.name, own(region.address),
			own(region.size) >> 20));
}

/* A program's main.npdm by way of the session that kaiHEN has with the file system as the
 * system's loader. */
Result read_rights(Service &loader, u64 program, std::vector<char> &rights)
{
	const struct {
		u8 attributes, storage;
		u64 program;
	} request{1, NcmStorageId_BuiltInSystem, program};
	std::array<u8, 0x1a4> code_info{};
	FsFileSystem files{};
	Result rc = serviceDispatchIn(&loader, 0, request,
		.buffer_attrs = {.attr0 = SfBufferAttr_HipcMapAlias | SfBufferAttr_Out},
		.buffers = {{code_info.data(), code_info.size()}},
		.out_num_objects = 1,
		.out_objects = &files.s);
	if (R_FAILED(rc))
		return rc;
	FsFile file{};
	rc = fsFsOpenFile(&files, "/main.npdm", FsOpenMode_Read, &file);
	if (R_SUCCEEDED(rc)) {
		s64 bytes = 0;
		u64 done = 0;
		rc = fsFileGetSize(&file, &bytes);
		rights.resize(static_cast<std::size_t>(std::clamp<s64>(bytes, 0, 0x8000)));
		if (R_SUCCEEDED(rc))
			rc = fsFileRead(&file, 0, rights.data(), rights.size(), FsReadOption_None, &done);
		rights.resize(static_cast<std::size_t>(done));
		fsFileClose(&file);
	}
	fsFsClose(&files);
	return rc;
}

/* The numbers of the system's programs start with 04 on this console. Those without a program
 * only give an error. */
std::string save_rights(const Say &log, const std::function<bool(const std::string &)> &show, const char *path)
{
	constexpr u64 first = 0x0400'0000'0000'0000;
	constexpr struct {
		u64 from, to;
	} ranges[] = {{0x0, 0x400}, {0x1000, 0x1400}, {0x2000, 0x2100}};
	Service ro, hen, loader;
	Handle session = INVALID_HANDLE;
	Result rc = kaihenGetRoSession(&ro);
	if (R_SUCCEEDED(rc))
		rc = kaihenOpenHomebrewSession(&ro, &hen);
	if (R_SUCCEEDED(rc)) {
		rc = henGetLoaderRoot(&hen, &session);
		serviceClose(&hen);
	}
	if (R_FAILED(rc)) {
		log(text("rights: kaiHEN gives no session, %#x\n", rc));
		return "the rights could not be read";
	}
	serviceCreate(&loader, session);
	std::ofstream out{path, std::ios::binary};
	std::vector<std::pair<Result, unsigned>> errors;
	unsigned found = 0;
	bool goes_on = true;
	const u64 start = armGetSystemTick();
	for (const auto &range : ranges)
		for (u64 number = range.from; number < range.to && goes_on; ++number) {
			if (number % 0x40 == 0)
				goes_on = show(text("Reading the rights of the system's programs: %u found", found));
			std::vector<char> rights;
			rc = read_rights(loader, first + number, rights);
			if (R_FAILED(rc)) {
				const auto same = std::ranges::find(errors, rc, &std::pair<Result, unsigned>::first);
				if (same != errors.end())
					++same->second;
				else if (errors.size() < 16)
					errors.emplace_back(rc, 1);
				continue;
			}
			const u64 head[] = {first + number, rights.size()};
			out.write(reinterpret_cast<const char *>(head), sizeof(head));
			out.write(rights.data(), static_cast<std::streamsize>(rights.size()));
			++found;
		}
	serviceClose(&loader);
	out.close();
	log(text("rights: %u programs, %.1f s%s\n", found, microseconds(armGetSystemTick() - start) / 1e6,
		out ? "" : ", the file could not be written"));
	for (const auto &[error, times] : errors)
		log(text("rights: error %#x %u times\n", error, times));
	return text("the rights of %u programs are saved", found);
}

/* What the menus and applets of the system use now, and used at the most since the start. */
void ask_for_menu_memory(const Say &log)
{
	Service info;
	const Result opened = smGetService(&info, "pm:info");
	log(text("memory of the system's menus: the service says %#x\n", opened));
	if (R_FAILED(opened))
		return;
	for (const u32 command : {1U, 2U}) {
		std::array<u64, 5> words{};
		const Result rc = serviceDispatchOut(&info, command, words);
		log(text("memory of the system's menus, %s: %#x, %" PRIu64 " MiB (%#" PRIx64 " %#" PRIx64 " %#" PRIx64
			" %#" PRIx64 ")\n", command == 1 ? "now" : "at the most", rc, words[0] / mebibyte,
			words[1], words[2], words[3], words[4]));
	}
	serviceClose(&info);
}

/* Whether the signed rights that homebrew has here allow a system call. One that they do not
 * allow would end the program. */
bool may_call(unsigned number)
{
	std::ifstream file{own_rights, std::ios::binary};
	const std::vector<char> rights{std::istreambuf_iterator<char>{file}, {}};
	const auto word = [&](std::size_t at) {
		u32 value = 0;
		if (at + sizeof(value) <= rights.size())
			std::memcpy(&value, rights.data() + at, sizeof(value));
		return value;
	};
	if (rights.size() < 0x80 || std::memcmp(rights.data(), "META", 4) != 0)
		return false;
	const std::size_t access = word(0x70), list = access + word(access + 0x30), bytes = word(access + 0x34);
	if (word(access) != 0x30494341) /* ACI0 */
		return false;
	for (std::size_t at = list; at < list + std::min<std::size_t>(bytes, 0x400); at += 4) {
		const u32 value = word(at);
		/* Each has 24 calls. */
		if ((value & 0x1f) == 0xf && value >> 29 == number / 24 && (value >> (5 + number % 24) & 1) != 0)
			return true;
	}
	return false;
}

/* Free addresses among those that the kernel has for such memory. */
u64 find_alias(u64 bytes)
{
	constexpr u64 step = 2 * mebibyte;
	const u64 begin = own(InfoType_AliasRegionAddress), end = begin + own(InfoType_AliasRegionSize);
	u64 at = (begin + (end - begin) / 2 + step - 1) & ~(step - 1);
	for (unsigned tries = 0; tries < 1000 && at + bytes <= end; ++tries) {
		MemoryInfo info{};
		u32 page = 0;
		if (R_FAILED(svcQueryMemory(&info, &page, at)))
			return 0;
		if (info.type == MemType_Unmapped && info.addr + info.size >= at + bytes)
			return at;
		at = (info.addr + info.size + step - 1) & ~(step - 1);
	}
	return 0;
}

std::string try_memory_on_request(const Say &log)
{
	if (!may_call(map_physical_memory) || !may_call(unmap_physical_memory)) {
		log("memory on request: the rights do not allow it\n");
		return "memory on request is not allowed";
	}
	const u64 place = find_alias(64 * mebibyte);
	log(text("memory on request: allowed; addresses at %#" PRIx64 "\n", place));
	if (place == 0)
		return "memory on request found no addresses";
	bool works = false;
	for (const u64 bytes : {u64{0x1000}, u64{0x10000}, 2 * mebibyte, 32 * mebibyte}) {
		const auto memory = reinterpret_cast<volatile u64 *>(place);
		const u64 before = own(InfoType_UsedMemorySize), start = armGetSystemTick();
		const Result mapped = svcMapPhysicalMemory(reinterpret_cast<void *>(place), bytes);
		const u64 took = armGetSystemTick() - start;
		if (R_FAILED(mapped)) {
			log(text("memory on request: %" PRIu64 " KiB give %#x\n", bytes >> 10, mapped));
			continue;
		}
		const u64 used = own(InfoType_UsedMemorySize) - before, was = memory[0];
		memory[0] = 0x0ddc;
		const bool good = memory[0] == 0x0ddc;
		const u64 middle = armGetSystemTick();
		const Result gone = svcUnmapPhysicalMemory(reinterpret_cast<void *>(place), bytes);
		log(text("memory on request: %" PRIu64 " KiB in %.1f us, back in %.1f us (%#x); %" PRIu64
			" KiB more used, %s, first word %#" PRIx64 "\n", bytes >> 10, microseconds(took),
			microseconds(armGetSystemTick() - middle), gone, used >> 10,
			good ? "it can be written" : "NOT WRITTEN", was));
		works |= good && R_SUCCEEDED(gone);
	}
	/* Single pages with holes between them. */
	constexpr unsigned pages = 256;
	unsigned done = 0;
	Result last = 0;
	const u64 start = armGetSystemTick();
	while (done < pages && R_SUCCEEDED(last))
		if (R_SUCCEEDED(last = svcMapPhysicalMemory(reinterpret_cast<void *>(place + done * 0x2000UL), 0x1000)))
			++done;
	const u64 took = armGetSystemTick() - start, part = own(InfoType_SystemResourceSizeUsed);
	for (unsigned page = 0; page < done; ++page)
		(void)svcUnmapPhysicalMemory(reinterpret_cast<void *>(place + page * 0x2000UL), 0x1000);
	log(text("memory on request: %u of %u single pages (%#x), %.2f us each; the kernel's part has %" PRIu64
		" KiB in use with them\n", done, pages, last, microseconds(took) / std::max(done, 1U), part >> 10));
	return works ? "memory on request works" : "memory on request failed";
}

/* `times` accesses that fail. Returns how often the program went on with all registers right. */
unsigned make_faults(void *address, bool write, unsigned times)
{
	unsigned good = 0;
	for (unsigned time = 0; time < times; ++time)
		good += ouncarium_try_access(address, write ? 1 : 0) == 1;
	return good;
}

std::string try_faults(const Say &log)
{
	static const u64 constant = 1;
	virtmemLock();
	void *const nowhere = virtmemFindAslr(0x10000, 0x10000);
	virtmemUnlock();
	MemoryInfo empty{}, fixed{};
	u32 page = 0;
	const u64 read_only = reinterpret_cast<u64>(&constant);
	(void)svcQueryMemory(&empty, &page, reinterpret_cast<u64>(nowhere));
	(void)svcQueryMemory(&fixed, &page, read_only);
	u64 good_place = 1;
	log(text("faults: a read without a fault gives %d\n", ouncarium_try_access(&good_place, 0)));
	if (nowhere == nullptr || empty.type != MemType_Unmapped || (fixed.perm & Perm_W) != 0) {
		log("faults: no place for them\n");
		return "faults were not tried";
	}
	log("faults: now a read where no memory is. If this is the last line, the program is not told of faults.\n");
	const int first = ouncarium_try_access(nowhere, 0);
	log(text("faults: the program went on, %s\n", first == 1 ? "with all registers right" :
		first == 2 ? "but REGISTERS CHANGED" : "but WITHOUT A FAULT"));
	const int second = ouncarium_try_access(reinterpret_cast<void *>(read_only), 1);
	log(text("faults: a write to memory that is only for reading gives %d\n", second));
	if (first != 1)
		return "a fault was caught, but registers changed";
	constexpr unsigned times = 2000;
	const u64 start = armGetSystemTick();
	const unsigned alone = make_faults(nowhere, false, times);
	const double one = microseconds(armGetSystemTick() - start) / times;
	log(text("faults: %u of %u right, %.2f us each\n", alone, times, one));
	/* The kernel tells of one at a time. */
	constexpr unsigned cores = 4;
	std::array<unsigned, cores> good{};
	std::vector<std::thread> threads;
	const u64 begin = armGetSystemTick();
	for (unsigned core = 0; core < cores; ++core)
		threads.emplace_back([&good, nowhere, core] {
			(void)svcSetThreadCoreMask(CUR_THREAD_HANDLE, static_cast<s32>(core), u32{1} << core);
			good[core] = make_faults(nowhere, core % 2 != 0, times);
		});
	for (auto &thread : threads)
		thread.join();
	log(text("faults: on four cores at once %u, %u, %u and %u of %u right, %.2f us each\n", good[0], good[1],
		good[2], good[3], times, microseconds(armGetSystemTick() - begin) / times));
	const bool all = alone == times && std::ranges::all_of(good, [](unsigned count) { return count == times; });
	return text("a fault can be caught in %.1f us%s", one, all ? "" : ", but not each time");
}

} // namespace

std::string check_console(const Say &log, const std::function<bool(const std::string &)> &show, const char *rights_file)
{
	describe_itself(log);
	std::string result = "Done: " + save_rights(log, show, rights_file);
	ask_for_menu_memory(log);
	(void)show("Asking for memory");
	result += ", " + try_memory_on_request(log);
	(void)show("Making faults on purpose. If the program closes now, that is a result too.");
	result += ", and " + try_faults(log) + ".";
	log(result + "\n");
	return result;
}

// SPDX-License-Identifier: GPL-2.0-or-later
/* Which Arm features the engine may use natively.
 *
 * Upstream asks sysctl("hw.optional.arm.FEAT_x"). An EL0 read of an ID
 * register ends a Horizon process, so the console's answer is a fixed table.
 * A feature missing here costs speed only: the engine has a software body for
 * every optional instruction. A feature listed by mistake is an undefined
 * instruction, so the table holds only what NX2PC runs with on hardware
 * (host/horizon/horizon.c, nx2h_init) and what our probe has executed there:
 * LRCPC2, LSE2 and FlagM. The probe found these missing: FHM, I8MM, SHA3,
 * SHA512, FCMA, JSCVT, FlagM2, FRINTTS, BF16, SB, DIT, SSBS and ECV. */
#include <sys/sysctl.h>

#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string_view>

#if defined(__linux__)
#include <sys/auxv.h>
#endif

namespace {

constexpr std::string_view cortex_a78c[] = {
	"AdvSIMD", "FP", "AES", "PMULL", "SHA1", "SHA256", "CRC32", "LSE",
	"FP16", "RDM", "LRCPC", "DPB", "DotProd", "LRCPC2", "LSE2", "FlagM",
};

bool listed(std::string_view feature)
{
	for (const auto entry : cortex_a78c)
		if (entry == feature)
			return true;
	return false;
}

#if defined(__linux__)
struct Capability final {
	std::string_view feature;
	unsigned long type;
	unsigned long bit;
};

/* Bit numbers of arch/arm64/include/uapi/asm/hwcap.h. */
constexpr Capability capabilities[] = {
	{"FP", AT_HWCAP, 0}, {"AdvSIMD", AT_HWCAP, 1}, {"AES", AT_HWCAP, 3},
	{"PMULL", AT_HWCAP, 4}, {"SHA1", AT_HWCAP, 5}, {"SHA256", AT_HWCAP, 6},
	{"CRC32", AT_HWCAP, 7}, {"LSE", AT_HWCAP, 8}, {"FP16", AT_HWCAP, 9},
	{"RDM", AT_HWCAP, 12}, {"JSCVT", AT_HWCAP, 13}, {"FCMA", AT_HWCAP, 14},
	{"LRCPC", AT_HWCAP, 15}, {"DPB", AT_HWCAP, 16}, {"SHA3", AT_HWCAP, 17},
	{"DotProd", AT_HWCAP, 20}, {"SHA512", AT_HWCAP, 21},
	{"FHM", AT_HWCAP, 23}, {"DIT", AT_HWCAP, 24}, {"LSE2", AT_HWCAP, 25},
	{"LRCPC2", AT_HWCAP, 26}, {"FlagM", AT_HWCAP, 27},
	{"SB", AT_HWCAP, 29}, {"DPB2", AT_HWCAP2, 0}, {"FlagM2", AT_HWCAP2, 7},
	{"FRINTTS", AT_HWCAP2, 8}, {"I8MM", AT_HWCAP2, 13},
	{"BF16", AT_HWCAP2, 14}, {"ECV", AT_HWCAP2, 19},
	{"AFP", AT_HWCAP2, 20},
};

bool host_has(std::string_view feature)
{
	for (const auto &entry : capabilities)
		if (entry.feature == feature)
			return (getauxval(entry.type) >> entry.bit & 1U) != 0;
	return false;
}
#endif

/* On Linux OUNCARIUM_HOST_CPU=native uses everything that the CPU there has. Otherwise it is
 * the console's profile, so that the code that runs is the code that the console runs. */
bool supported(std::string_view feature)
{
#if defined(__linux__)
	const char *const profile = std::getenv("OUNCARIUM_HOST_CPU");
	if (profile != nullptr && std::strcmp(profile, "native") == 0)
		return host_has(feature);
	return listed(feature) && host_has(feature);
#else
	return listed(feature);
#endif
}

} // namespace

extern "C" int sysctlbyname(const char *name, void *value, size_t *size,
	const void *, size_t)
{
	constexpr std::string_view arm = "hw.optional.arm.FEAT_";
	std::string_view text{name};
	std::string_view feature;
	if (text == "hw.optional.floatingpoint")
		feature = "FP";
	else if (text == "hw.optional.neon")
		feature = "AdvSIMD";
	else if (text.starts_with(arm))
		feature = text.substr(arm.size());
	else
		return -1;
	if (value == nullptr || size == nullptr || *size < sizeof(int))
		return -1;
	const int answer = supported(feature) ? 1 : 0;
	std::memcpy(value, &answer, sizeof(answer));
	*size = sizeof(answer);
	return 0;
}

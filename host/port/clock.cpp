// SPDX-License-Identifier: GPL-2.0-or-later
#include <mach/mach_time.h>

#if defined(__SWITCH__)
#include <switch.h>
#endif

extern "C" uint64_t mach_absolute_time(void)
{
#if defined(__SWITCH__)
	return armGetSystemTick();
#else
	uint64_t ticks;
	asm volatile("isb\n\tmrs %0, " OUNCE_HOST_COUNTER : "=r"(ticks));
	return ticks;
#endif
}

extern "C" uint64_t mach_continuous_time(void)
{
	return mach_absolute_time();
}

extern "C" int mach_timebase_info(mach_timebase_info_t info)
{
#if defined(__SWITCH__)
	const uint64_t frequency = armGetSystemTickFreq();
#else
	uint64_t frequency;
	asm volatile("mrs %0, cntfrq_el0" : "=r"(frequency));
#endif
	uint64_t numerator = 1'000'000'000;
	uint64_t denominator = frequency;
	for (uint64_t a = numerator, b = denominator; b != 0;) {
		const uint64_t rest = a % b;
		a = b;
		b = rest;
		if (b == 0) {
			numerator /= a;
			denominator /= a;
		}
	}
	info->numer = static_cast<uint32_t>(numerator);
	info->denom = static_cast<uint32_t>(denominator);
	return 0;
}

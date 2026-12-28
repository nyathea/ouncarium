/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The counter that EL0 code reads. Horizon enables only the physical one for
 * programs: libounce reads CNTPCT_EL0, and NX2PC found that a guest's
 * CNTVCT_EL0 reads have to be rewritten. tools/check_svc.py refuses a console
 * program that names the virtual counter. The guest still sees its CNTVCT_EL0;
 * this is what answers it. */
#pragma once
#if defined(__SWITCH__)
#define OUNCE_HOST_COUNTER "cntpct_el0"
#define OUNCE_MRS_HOST_COUNTER 0xd53be020U
#else
#define OUNCE_HOST_COUNTER "cntvct_el0"
#define OUNCE_MRS_HOST_COUNTER 0xd53be040U
#endif

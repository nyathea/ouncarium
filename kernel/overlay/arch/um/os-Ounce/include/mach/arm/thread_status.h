/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
/* The kernel's signal frames take these offsets from the host's register
 * record; any fixed layout does. */
typedef struct {
	unsigned long __x[29];
	unsigned long __fp;
	unsigned long __lr;
	unsigned long __sp;
	unsigned long __pc;
	unsigned int __cpsr;
	unsigned int __pad;
} arm_thread_state64_t;

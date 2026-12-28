/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Kernarium asks sysctl which Arm features the host CPU has. The port answers
 * from host/port/host_cpu.cpp and knows no other name. */
#pragma once
#include <stddef.h>
/* libounce has a real one, which asks the network's service. */
#define sysctlbyname ouncarium_sysctlbyname
#ifdef __cplusplus
extern "C" {
#endif
int sysctlbyname(const char *name, void *value, size_t *size, const void *next,
	size_t next_size);
#ifdef __cplusplus
}
#endif

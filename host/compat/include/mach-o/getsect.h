/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <mach-o/loader.h>
#include <stddef.h>
static inline uint8_t *getsectiondata(const struct mach_header_64 *header,
	const char *segment, const char *section, unsigned long *size)
{
	(void)header;
	(void)segment;
	(void)section;
	*size = 0;
	return NULL;
}

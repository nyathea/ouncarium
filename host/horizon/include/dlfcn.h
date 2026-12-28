/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
/* Programs are static: no symbol can be looked up. */
typedef struct {
	const char *dli_fname;
	void *dli_fbase;
	const char *dli_sname;
	void *dli_saddr;
} Dl_info;
#define RTLD_DEFAULT ((void *)0)
#define RTLD_NOW 2
static inline int dladdr(const void *address, Dl_info *info)
{
	(void)address;
	(void)info;
	return 0;
}
static inline void *dlsym(void *handle, const char *name)
{
	(void)handle;
	(void)name;
	return (void *)0;
}

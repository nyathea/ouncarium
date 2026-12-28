// SPDX-License-Identifier: GPL-2.0
/*
 * Memory. The program gave the kernel one block that begins with its image,
 * and the kernel's own mappings are that block: page p of guest RAM is at
 * uml_physmem + p and nowhere else, so mapping one is a check, not an action.
 */
#include <errno.h>
#include <as-layout.h>
#include "internal.h"

int create_mem_file(unsigned long long length)
{
	int error = ounce_physmem(uml_physmem, length);

	return error < 0 ? error : OUNCE_RAM_FD;
}

int os_physmem_release(unsigned long long offset, unsigned long long length)
{
	(void)offset;
	(void)length;
	return -EOPNOTSUPP;
}

int os_physmem_commit(unsigned long long offset, unsigned long long length)
{
	(void)offset;
	(void)length;
	return 0;
}

int os_map_memory(void *address, int fd, unsigned long long offset,
		  unsigned long length, int read, int write, int execute)
{
	(void)length;
	(void)read;
	(void)write;
	(void)execute;
	if (fd == OUNCE_RAM_FD &&
	    (unsigned long)address == uml_physmem + offset)
		return 0;
	os_warn("ounce: page %#llx of memory cannot also be at %p\n",
		offset, address);
	return -EINVAL;
}

int os_protect_memory(void *address, unsigned long length,
		      int read, int write, int execute)
{
	(void)address;
	(void)length;
	(void)read;
	(void)write;
	(void)execute;
	return 0;
}

int os_unmap_memory(void *address, int length)
{
	(void)address;
	(void)length;
	return 0;
}

int os_drop_memory(void *address, int length)
{
	(void)address;
	(void)length;
	return 0;
}

int can_drop_memory(void)
{
	return 0;
}

void stack_protections(unsigned long address)
{
	(void)address;
}

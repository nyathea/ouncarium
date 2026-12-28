// SPDX-License-Identifier: GPL-2.0

#include <os.h>
#include <errno.h>
#include <sys/mman.h>

int map(struct mm_id *mm_id, unsigned long address, unsigned long length,
	int protection, int fd, unsigned long long offset)
{
	int execute = !!(protection & UM_PROT_EXEC);
	int guest_code = 0;
	int host_protection;
	int result;

	/* Bit 0 of guest_code is guest code; bit 1 adds that the page is
	 * immutable.  Neither reaches host_protection.
	 */
	if (protection & UM_PROT_GUEST_CODE)
		guest_code = (protection & UM_PROT_GUEST_IMMUTABLE) ? 3 : 1;
	if (protection & UM_PROT_GUEST_WRITABLE)
		execute |= 4;
	host_protection = (protection & UM_PROT_READ ? PROT_READ : 0) |
		(protection & UM_PROT_WRITE ? PROT_WRITE : 0) |
		(execute & 1 ? PROT_EXEC : 0);
	result = darwin_uml_vm_map_generation(
		mm_id->darwin_generation, (void *)address, fd, offset, length,
		host_protection, guest_code, !!(execute & 4));
	if (result < 0) {
		static int reports;

		/* The fault that asked for the page comes back until it is
		 * mapped, so a refusal that lasts looks like a hang. */
		if (__atomic_fetch_add(&reports, 1, __ATOMIC_RELAXED) < 8)
			os_warn("ounce: cannot map %#lx bytes at %#lx to page %#llx of memory\n",
				length, address, offset);
		return -EFAULT;
	}
	return result;
}

int unmap(struct mm_id *mm_id, unsigned long address, unsigned long length)
{
	int result = darwin_uml_vm_unmap_generation(
		mm_id->darwin_generation, (void *)address, length);

	return result < 0 ? -EFAULT : result;
}

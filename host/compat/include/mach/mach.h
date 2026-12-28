/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The few Mach names the portable engine sources still mention. Everything
 * that needs a Mach call for its behaviour is replaced in host/port. */
#pragma once
#include <stddef.h>
#include <stdint.h>
typedef int kern_return_t;
typedef unsigned int mach_port_t;
typedef uintptr_t vm_address_t;
typedef uintptr_t vm_size_t;
#define KERN_SUCCESS 0
#define KERN_INVALID_ADDRESS 1
#define KERN_NO_SPACE 3
#define KERN_RESOURCE_SHORTAGE 6
/* Both hosts of this port map memory in 4 KiB pages. */
#define PAGE_SIZE_4K 4096u
static const vm_size_t vm_page_size = PAGE_SIZE_4K;

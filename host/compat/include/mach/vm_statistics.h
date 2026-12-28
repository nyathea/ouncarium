/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
/* Darwin passes an allocation tag in mmap()'s descriptor argument. */
#define VM_MAKE_TAG(tag) (-1)
#define VM_MEMORY_APPLICATION_SPECIFIC_1 240

/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#ifndef NULL
#define NULL ((void *)0)
#endif
#ifndef __OUNCE_SIZE_T
#define __OUNCE_SIZE_T
typedef __SIZE_TYPE__ size_t;
typedef __PTRDIFF_TYPE__ ptrdiff_t;
#endif
#ifndef offsetof
#define offsetof(type, member) __builtin_offsetof(type, member)
#endif

/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <sys/types.h>
#include <asm-generic/fcntl.h>
int open(const char *path, int flags, ...);

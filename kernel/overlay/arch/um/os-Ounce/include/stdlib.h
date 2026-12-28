/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <stddef.h>
void exit(int status) __attribute__((noreturn));
unsigned long simple_strtoul(const char *text, char **end, unsigned int base);
#define strtoul simple_strtoul

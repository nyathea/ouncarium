/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <stdint.h>
#define htobe32(value) __builtin_bswap32(value)
#define be32toh(value) __builtin_bswap32(value)
#define htobe64(value) __builtin_bswap64(value)
#define be64toh(value) __builtin_bswap64(value)

/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __OUNCE_ARPA_INET_H
#define __OUNCE_ARPA_INET_H
#include <stdint.h>
#define htonl(value) __builtin_bswap32(value)
#define ntohl(value) __builtin_bswap32(value)
#endif

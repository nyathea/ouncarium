/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <asm-generic/errno.h>
/* No host service sets this. The shared drivers read it after the calls of
 * unistd.h, which do. */
int *ounce_errno(void);
#define errno (*ounce_errno())

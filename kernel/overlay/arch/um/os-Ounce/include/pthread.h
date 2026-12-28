/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <signal.h>
static inline int pthread_sigmask(int how, const sigset_t *set, sigset_t *old)
{
	(void)how;
	(void)set;
	(void)old;
	return 0;
}

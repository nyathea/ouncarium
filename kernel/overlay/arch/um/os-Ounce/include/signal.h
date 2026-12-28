/* SPDX-License-Identifier: GPL-2.0 */
#pragma once
#include <stddef.h>
/* Guest signal numbers and codes, which relay_signal() consumes. The host
 * itself has no signals. */
#define SIGILL 4
#define SIGTRAP 5
#define SIGFPE 8
#define SIGSEGV 11
#define SIGALRM 14
#define SIGWINCH 28
#define SIGIO 29
#define ILL_ILLOPC 1
#define TRAP_BRKPT 1
#define TRAP_TRACE 2
#define BUS_ADRALN 1
typedef struct {
	int si_signo;
	int si_errno;
	int si_code;
	int si_padding;
	void *si_addr;
	unsigned char si_rest[104];
} siginfo_t;
typedef int sig_atomic_t;
#define SIGINT 2
#define SIGQUIT 3
#define SIGTERM 15
#define SIGTSTP 20
#define SIG_BLOCK 0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2
typedef unsigned long sigset_t;
static inline int sigemptyset(sigset_t *set) { *set = 0; return 0; }
static inline int sigfillset(sigset_t *set) { *set = ~0UL; return 0; }
static inline int sigaddset(sigset_t *set, int signal)
{
	*set |= 1UL << (signal - 1);
	return 0;
}
static inline int sigdelset(sigset_t *set, int signal)
{
	*set &= ~(1UL << (signal - 1));
	return 0;
}
static inline int sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
	(void)how;
	(void)set;
	(void)old;
	return 0;
}
static inline int sigsuspend(const sigset_t *set) { (void)set; return -1; }
static inline void (*signal(int number, void (*handler)(int)))(int)
{
	(void)number;
	(void)handler;
	return NULL;
}

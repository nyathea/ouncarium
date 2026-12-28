// SPDX-License-Identifier: GPL-2.0
/*
 * Each CPU's interrupt mask. UML spells it as the host's signal mask, but
 * nothing here interrupts a thread: the mask says whether the boundaries in
 * smp.c and time.c may run handlers. It stays with the CPU across a context
 * switch, as real interrupt state does.
 */
#include <stddef.h>
#include <kern_util.h>
#include <smp.h>
#include "internal.h"

static volatile int enabled[CONFIG_NR_CPUS];

void block_signals(void)
{
	enabled[uml_curr_cpu()] = 0;
	barrier();
}

void unblock_signals(void)
{
	barrier();
	enabled[uml_curr_cpu()] = 1;
}

int um_get_signals(void)
{
	return enabled[uml_curr_cpu()];
}

int um_set_signals(int enable)
{
	int previous = um_get_signals();

	if (enable)
		unblock_signals();
	else
		block_signals();
	return previous;
}

int um_set_signals_trace(int enable)
{
	int previous = um_get_signals();

	if (enable) {
		ounce_trace_irqs_on(!previous);
		unblock_signals();
	} else {
		block_signals();
		ounce_trace_irqs_off(previous);
	}
	return previous;
}

void block_signals_hard(void)
{
	block_signals();
}

void unblock_signals_hard(void)
{
	unblock_signals();
}

void deliver_alarm(void)
{
}

void timer_set_signal_handler(void)
{
}

void set_sigstack(void *stack, int size)
{
	(void)stack;
	(void)size;
}

void set_handler(int signal)
{
	(void)signal;
}

int change_sig(int signal, int on)
{
	(void)signal;
	(void)on;
	return 0;
}

void send_sigio_to_self(void)
{
}

void register_pm_wake_signal(void)
{
}

void mark_sigio_pending(void)
{
}

void init_new_thread_signals(void)
{
}

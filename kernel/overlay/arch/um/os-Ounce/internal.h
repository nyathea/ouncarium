/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __UM_OS_OUNCE_INTERNAL_H
#define __UM_OS_OUNCE_INTERNAL_H

#include <uml_ounce_host.h>
#include <sysdep/archsetjmp.h>
#include <os.h>

#include "uml_darwin_bridge.h"

struct uml_pt_regs;

/* app_code.c: these addresses of the current process run often. */
void ounce_note_code(const unsigned long long *places, unsigned int count);
/* Says in the log which program this is, and what it has at the address. */
void ounce_say_where(unsigned long place);

/* A mutex on ounce_wait(): 0 free, 1 held, 2 held with waiters. */
struct ounce_lock {
	unsigned int word;
};

static inline void ounce_lock(struct ounce_lock *lock)
{
	unsigned int seen = 0;

	if (__atomic_compare_exchange_n(&lock->word, &seen, 1, 0,
					__ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
		return;
	while (__atomic_exchange_n(&lock->word, 2, __ATOMIC_ACQUIRE) != 0)
		ounce_wait(&lock->word, 2, OUNCE_FOREVER);
}

static inline void ounce_unlock(struct ounce_lock *lock)
{
	if (__atomic_exchange_n(&lock->word, 0, __ATOMIC_RELEASE) == 2)
		ounce_wake(&lock->word, 1);
}

static inline void ounce_trace_irqs_off(int was_enabled)
{
	if (IS_ENABLED(CONFIG_TRACE_IRQFLAGS) && was_enabled)
		um_trace_signals_off();
}

static inline void ounce_trace_irqs_on(int enabling)
{
	if (IS_ENABLED(CONFIG_TRACE_IRQFLAGS) && enabling)
		um_trace_signals_on();
}

/* Mask the logical IRQs and report it; returns the state to restore. */
static inline int ounce_mask_irqs(void)
{
	int previous = um_set_signals(0);

	ounce_trace_irqs_off(previous);
	return previous;
}

static inline void ounce_restore_irqs(int previous)
{
	ounce_trace_irqs_on(previous);
	um_set_signals(previous);
}

/* smp.c */
int ounce_shutting_down(void);
int ounce_run_cpus(void *stack, jmp_buf *switch_buffer);
void ounce_join_cpus(void);
void ounce_shutdown(int mode) __attribute__((noreturn));
void ounce_ipi_poll(void);
unsigned int ounce_wake_sequence(int cpu, const unsigned int **word);
void ounce_kick_cpu(int cpu);
int ounce_ipi_pending(void);

/* irq.c */
void ounce_irq_dispatch(struct uml_pt_regs *registers);
void ounce_irq_stop(void);
/* Reads and writes of a descriptor that may be registered for interrupts. */
int ounce_read_watched(int fd, void *buffer, unsigned long length);
int ounce_write_watched(int fd, const void *buffer, unsigned long length);

#endif

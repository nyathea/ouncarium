// SPDX-License-Identifier: GPL-2.0
/*
 * Virtual CPUs. Each is one host thread for as long as the kernel runs, and
 * Linux tasks move between them as saved stacks. The calling thread of main()
 * is CPU0.
 *
 * There are no asynchronous interrupts. An interrupt is a bit in the target's
 * pending mask plus a step of its wake sequence, which ends the engine's
 * current run of guest code, an idle wait, or nothing at all when the target
 * is in kernel code: it looks at the mask at its next boundary.
 */
#include <errno.h>
#include <stddef.h>
#include <as-layout.h>
#include <kern_util.h>
#include <longjmp.h>
#include <skas.h>
#include <smp.h>
#include "internal.h"

struct cpu_carrier {
	unsigned long thread;
	jmp_buf native_context;
};

static struct cpu_carrier carriers[CONFIG_NR_CPUS];
static unsigned int pending_ipis[CONFIG_NR_CPUS];
static unsigned int wake_sequences[CONFIG_NR_CPUS];
static struct ounce_spins spins[CONFIG_NR_CPUS];
static int shutdown_mode = -1;

/* How far a thread's word lies from its TPIDR_EL0, once CPU0 has measured it.
 * The word is the CPU's number plus one. */
static long word_offset;

int uml_curr_cpu(void)
{
	long offset = __atomic_load_n(&word_offset, __ATOMIC_RELAXED);
	unsigned long base;
	unsigned long word;

	if (__builtin_expect(offset == 0, 0))
		return 0;
	asm volatile("mrs %0, tpidr_el0" : "=r" (base));
	word = *(const unsigned long *)(base + (unsigned long)offset);
	return word ? (int)word - 1 : 0;
}

static void become_cpu(int cpu)
{
	unsigned long *word = ounce_thread_word();
	unsigned long base;
	long offset;

	asm volatile("mrs %0, tpidr_el0" : "=r" (base));
	offset = (long)((unsigned long)word - base);
	if (cpu == 0)
		__atomic_store_n(&word_offset, offset, __ATOMIC_RELEASE);
	else if (offset != word_offset)
		panic("ounce: CPU%d's thread word is at %ld, not %ld", cpu,
		      offset, word_offset);
	*word = (unsigned long)cpu + 1;
}

int ounce_shutting_down(void)
{
	return __atomic_load_n(&shutdown_mode, __ATOMIC_ACQUIRE) >= 0;
}

/* Back to the thread's own stack, which is where its function returns. */
static void __attribute__((noreturn)) leave_cpu(void)
{
	UML_LONGJMP(&carriers[uml_curr_cpu()].native_context, 1);
	__builtin_unreachable();
}

void ounce_kick_cpu(int cpu)
{
	__atomic_fetch_add(&wake_sequences[cpu], 1, __ATOMIC_SEQ_CST);
	ounce_wake(&wake_sequences[cpu], 1);
}

unsigned int ounce_wake_sequence(int cpu, const unsigned int **word)
{
	*word = &wake_sequences[cpu];
	return __atomic_load_n(*word, __ATOMIC_SEQ_CST);
}

void ounce_shutdown(int mode)
{
	int cpu;

	__atomic_store_n(&shutdown_mode, mode, __ATOMIC_SEQ_CST);
	for (cpu = 0; cpu < uml_ncpus; cpu++)
		ounce_kick_cpu(cpu);
	leave_cpu();
}

int ounce_run_cpus(void *stack, jmp_buf *switch_buffer)
{
	become_cpu(0);
	if (UML_SETJMP(&carriers[0].native_context) == 0) {
		new_thread(stack, switch_buffer, uml_finishsetup);
		UML_LONGJMP(switch_buffer, 1);
	}
	return __atomic_load_n(&shutdown_mode, __ATOMIC_ACQUIRE);
}

static void secondary_cpu(void *argument)
{
	int cpu = (int)(unsigned long)argument;

	become_cpu(cpu);
	if (UML_SETJMP(&carriers[cpu].native_context) == 0)
		uml_start_secondary(argument);
}

int os_start_cpu_thread(int cpu)
{
	return ounce_thread_create(&carriers[cpu].thread, secondary_cpu,
				   (void *)(unsigned long)cpu, "uml-cpu", cpu);
}

void ounce_join_cpus(void)
{
	int cpu;

	for (cpu = 1; cpu < CONFIG_NR_CPUS; cpu++)
		if (carriers[cpu].thread)
			(void)ounce_thread_join(carriers[cpu].thread);
}

void os_start_secondary(void *argument, jmp_buf *switch_buffer)
{
	(void)argument;
	UML_LONGJMP(switch_buffer, 1);
}

void __attribute__((noreturn)) os_restart_secondary(void *stack,
						    jmp_buf *switch_buffer)
{
	new_thread(stack, switch_buffer, new_thread_handler);
	UML_LONGJMP(switch_buffer, 1);
	__builtin_unreachable();
}

void os_init_smp(void)
{
	ounce_watch_spins(spins, CONFIG_NR_CPUS);
}

void os_idle_prepare(void)
{
	ounce_ipi_poll();
}

void os_raise_local_ipi(int vector)
{
	__atomic_fetch_or(&pending_ipis[uml_curr_cpu()], 1U << vector,
			  __ATOMIC_SEQ_CST);
}

int os_send_ipi(int cpu, int vector)
{
	if (cpu < 0 || cpu >= uml_ncpus || vector < 0 || vector >= 32)
		return -EINVAL;
	/* One wake serves every vector that arrives before the target looks. */
	if (__atomic_fetch_or(&pending_ipis[cpu], 1U << vector,
			      __ATOMIC_SEQ_CST) == 0)
		ounce_kick_cpu(cpu);
	return 0;
}

int ounce_ipi_pending(void)
{
	return __atomic_load_n(&pending_ipis[uml_curr_cpu()],
			       __ATOMIC_SEQ_CST) != 0;
}

void ounce_ipi_poll(void)
{
	int cpu;

	if (ounce_shutting_down())
		leave_cpu();
	/* The reschedule vector may resume this task on another CPU. */
	do {
		cpu = uml_curr_cpu();
		if (ounce_ipi_pending()) {
			int previous = ounce_mask_irqs();

			uml_ipi_handler_mask(__atomic_exchange_n(
				&pending_ipis[cpu], 0, __ATOMIC_SEQ_CST));
			ounce_restore_irqs(previous);
		}
	} while (cpu != uml_curr_cpu());
	if (ounce_shutting_down())
		leave_cpu();
}

void os_local_ipi_enable(void)
{
}

void os_local_ipi_disable(void)
{
}

/*
 * cpu_relax(). A CPU that spins on another's work must serve the calls that
 * the other waits for, and needs the tick that would preempt it. The clock is
 * read on every 256th call.
 */
void darwin_cpu_relax(void)
{
	struct ounce_spins *own = &spins[uml_curr_cpu()];

	asm volatile("yield" : : : "memory");
	own->all++;
	if (!um_get_signals())
		return;
	if (ounce_ipi_pending())
		ounce_ipi_poll();
	if ((++own->with_interrupts & 0xffU) == 0)
		darwin_timer_kernel_checkpoint();
}

int os_futex_wait(void *address, unsigned int value)
{
	const unsigned int *word = address;

	/* A CPU parked here before it is brought up, or after it went offline,
	 * looks for the end by itself. */
	while (!ounce_shutting_down() &&
	       __atomic_load_n(word, __ATOMIC_ACQUIRE) == value)
		ounce_wait(word, value, 100000000ULL);
	if (ounce_shutting_down())
		leave_cpu();
	return 0;
}

int os_futex_wake(void *address)
{
	ounce_wake(address, 1);
	return 0;
}

/* A CPU that the kernel stopped: until the program ends. */
int pause(void);
int pause(void)
{
	static unsigned int never;

	return os_futex_wait(&never, 0);
}

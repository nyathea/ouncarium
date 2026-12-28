// SPDX-License-Identifier: GPL-2.0
/* Clocks, each CPU's timer, and the idle wait. */
#include <stddef.h>
#include <signal.h>
#include <irq_user.h>
#include <kern_util.h>
#include <smp.h>
#include "internal.h"

struct cpu_timer {
	unsigned long long delay_ns;
	unsigned long long deadline_ns;
	int active;
	int periodic;
};

static struct cpu_timer timers[CONFIG_NR_CPUS];

long long os_nsecs(void)
{
	return (long long)ounce_monotonic_ns();
}

/* For the guest's vDSO (arch/arm64/um/vdso/vma.c). */
unsigned long long os_counter_frequency(void);
unsigned long long os_counter_frequency(void)
{
	return ounce_counter_frequency();
}

long long os_persistent_clock_emulation(void)
{
	return (long long)ounce_realtime_ns();
}

int os_timer_create(void)
{
	timers[uml_curr_cpu()] = (struct cpu_timer){ 0 };
	return 0;
}

static int set_timer(int cpu, unsigned long long delay_ns, int periodic)
{
	timers[cpu] = (struct cpu_timer){
		.delay_ns = delay_ns ? delay_ns : 1,
		.deadline_ns = ounce_monotonic_ns() + delay_ns,
		.active = 1,
		.periodic = periodic,
	};
	return 0;
}

int os_timer_set_interval(int cpu, unsigned long long delay_ns)
{
	return set_timer(cpu, delay_ns, 1);
}

int os_timer_one_shot(int cpu, unsigned long long delay_ns)
{
	return set_timer(cpu, delay_ns, 0);
}

void os_timer_disable(int cpu)
{
	timers[cpu].active = 0;
}

static int consume_expired(struct cpu_timer *timer)
{
	unsigned long long now;

	if (!timer->active)
		return 0;
	now = ounce_monotonic_ns();
	if (now < timer->deadline_ns)
		return 0;
	if (!timer->periodic) {
		timer->active = 0;
		return 1;
	}
	do
		timer->deadline_ns += timer->delay_ns;
	while (timer->deadline_ns <= now);
	return 1;
}

/* A boundary at which this CPU may take its interrupts. */
void darwin_timer_poll(struct uml_pt_regs *registers)
{
	int previous;

	ounce_ipi_poll();
	if (os_irq_wake_pending()) {
		previous = ounce_mask_irqs();
		ounce_irq_dispatch(registers);
		ounce_restore_irqs(previous);
	}
	if (consume_expired(&timers[uml_curr_cpu()])) {
		previous = ounce_mask_irqs();
		timer_handler(SIGALRM, NULL, registers);
		ounce_restore_irqs(previous);
	}
}

/* Runs with interrupts masked, as the generic idle loop calls it. */
void os_idle_sleep(void)
{
	int cpu = uml_curr_cpu();
	struct cpu_timer *timer = &timers[cpu];
	struct uml_pt_regs registers = { 0 };
	const unsigned int *word;
	/* Anything that arrives after this read steps the sequence, and the
	 * wait then returns at once. */
	unsigned int sequence = ounce_wake_sequence(cpu, &word);
	unsigned long long timeout = OUNCE_FOREVER;

	if (timer->active) {
		unsigned long long now = ounce_monotonic_ns();

		timeout = timer->deadline_ns > now ?
			timer->deadline_ns - now : 0;
	}
	if (timeout && !ounce_ipi_pending() && !ounce_shutting_down() &&
	    !(cpu == 0 && os_irq_wake_pending()))
		(void)ounce_wait(word, sequence, timeout);
	ounce_ipi_poll();
	ounce_irq_dispatch(&registers);
	if (consume_expired(timer))
		timer_handler(SIGALRM, NULL, &registers);
}

/* Timers are polled from the start; there is nothing to switch over. */
void darwin_enable_cooperative_timers(void)
{
}

void darwin_timer_enable_cooperative(void)
{
}

int darwin_timers_cooperative(void)
{
	return 1;
}

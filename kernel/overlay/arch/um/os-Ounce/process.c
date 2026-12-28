// SPDX-License-Identifier: GPL-2.0
/* What the kernel asks about the machine and the process it runs in. */
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <init.h>
#include <as-layout.h>
#include <kern_util.h>
#include "internal.h"

long elf_aux_hwcap;

int vscnprintf(char *buffer, size_t size, const char *format, va_list args);

int main(int argc, char **argv, char **envp);
int main(int argc, char **argv, char **envp)
{
	int result = linux_main(argc, argv, envp);

	ounce_join_cpus();
	ounce_irq_stop();
	return result ? 2 : uml_exitcode;
}

int start_idle_thread(void *stack, jmp_buf *switch_buffer)
{
	return ounce_run_cpus(stack, switch_buffer);
}

void initial_thread_cb_skas(void (*procedure)(void *), void *argument)
{
	procedure(argument);
}

void halt_skas(void)
{
	ounce_shutdown(0);
}

void reboot_skas(void)
{
	ounce_shutdown(1);
}

int os_num_processors(void)
{
	return ounce_cpu_count();
}

int os_getpid(void)
{
	return 1;
}

pid_t os_reap_child(void)
{
	return 0;
}

void os_alarm_process(int pid)
{
	(void)pid;
}

void os_kill_process(int pid, int reap_child)
{
	(void)pid;
	(void)reap_child;
}

void os_kill_ptraced_process(int pid, int reap_child)
{
	(void)pid;
	(void)reap_child;
}

void os_early_checks(void)
{
}

void os_check_bugs(void)
{
}

void check_host_supports_tls(int *supports_tls, int *tls_min)
{
	*supports_tls = 1;
	*tls_min = 0;
}

void get_host_cpu_features(void (*flags_helper)(char *),
			   void (*cache_helper)(char *))
{
	char cache[] = "cache_alignment\t: 64";

	(void)flags_helper;
	cache_helper(cache);
}

const char *os_guest_cpu_model_name(void)
{
	return darwin_uml_guest_cpu_model_name();
}

/* A Linux task's stack is all the stack there is; the caller knows it. */
int os_host_stack_bounds(unsigned long sp, unsigned long *low,
			 unsigned long *high)
{
	(void)sp;
	(void)low;
	(void)high;
	return -1;
}

void setup_machinename(char *machine)
{
	memcpy(machine, "aarch64", sizeof("aarch64"));
}

void setup_hostinfo(char *buffer, int length)
{
	if (length >= (int)sizeof("ouncarium"))
		memcpy(buffer, "ouncarium", sizeof("ouncarium"));
}

ssize_t os_getrandom(void *buffer, size_t length, unsigned int flags)
{
	(void)flags;
	return ounce_random(buffer, length) < 0 ? -1 : (ssize_t)length;
}

void os_dump_core(void)
{
	ounce_abort();
}

void um_early_printk(const char *text, unsigned int length)
{
	ounce_console(text, length);
}

static void message(const char *format, va_list args)
{
	char buffer[512];
	int length = vscnprintf(buffer, sizeof(buffer), format, args);

	if (length > 0)
		ounce_console(buffer, (unsigned long)length);
}

void os_info(const char *format, ...)
{
	va_list args;

	va_start(args, format);
	message(format, args);
	va_end(args);
}

void os_warn(const char *format, ...)
{
	va_list args;

	va_start(args, format);
	message(format, args);
	va_end(args);
}

/* No helper process or thread exists. */
int run_helper_thread(int (*procedure)(void *), void *argument,
		      unsigned int flags, unsigned long *stack_out)
{
	(void)procedure;
	(void)argument;
	(void)flags;
	(void)stack_out;
	return -EOPNOTSUPP;
}

int helper_wait(int pid)
{
	(void)pid;
	return 0;
}

char *get_umid(void)
{
	return "ouncarium";
}

int umid_file_name(char *name, char *buffer, int length)
{
	(void)name;
	(void)buffer;
	(void)length;
	return -ENOENT;
}

int set_umid(char *name)
{
	(void)name;
	return 0;
}

int __init parse_iomem(char *text, int *add)
{
	(void)text;
	*add = 0;
	os_warn("iomem= is not supported\n");
	return 0;
}

/* No fault of the kernel's own can be resumed; see asm/uaccess.h. */
void darwin_mc_set_rip(void *context, void *target);
void darwin_mc_set_rip(void *context, void *target)
{
	(void)context;
	(void)target;
	ounce_abort();
}

void um_suspend_notify_entered(void)
{
}

int um_suspend_wake_requested(void)
{
	return 0;
}

int um_suspend_host_requested(void)
{
	return 0;
}

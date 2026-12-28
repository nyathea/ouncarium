// SPDX-License-Identifier: GPL-2.0
/* Tells the program where to read which task each CPU runs, for its profile. */
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/stddef.h>
#include <asm/current.h>
#include "host/uml_ounce_host.h"

static int __init show_tasks(void)
{
	ounce_watch_tasks((const void *const *)cpu_tasks,
			  offsetof(struct task_struct, pid),
			  offsetof(struct task_struct, tgid),
			  offsetof(struct task_struct, comm));
	return 0;
}
late_initcall(show_tasks);

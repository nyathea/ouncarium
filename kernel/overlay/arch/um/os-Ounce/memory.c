// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Tells the program outside once a second how much RAM Linux has left, for the overlay that
 * shows it over the picture. A CPU that sleeps is not woken up for that.
 */
#include <linux/init.h>
#include <linux/mm.h>
#include <linux/swap.h>
#include <linux/workqueue.h>
#include "host/uml_ounce_host.h"

static void tell(struct work_struct *work);
static DECLARE_DEFERRABLE_WORK(telling, tell);

static void tell(struct work_struct *work)
{
	struct sysinfo swap = {};
	struct ounce_memory now = {
		.all = (unsigned long long)totalram_pages() << PAGE_SHIFT,
		.available = (unsigned long long)max(si_mem_available(), 0L) << PAGE_SHIFT,
	};

	si_swapinfo(&swap);
	now.swap = (unsigned long long)swap.totalswap << PAGE_SHIFT;
	now.swap_free = (unsigned long long)swap.freeswap << PAGE_SHIFT;
	ounce_memory_is(&now);
	schedule_delayed_work(&telling, HZ);
}

static int __init telling_init(void)
{
	schedule_delayed_work(&telling, HZ);
	return 0;
}
late_initcall(telling_init);

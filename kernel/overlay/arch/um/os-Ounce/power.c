// SPDX-License-Identifier: GPL-2.0
/*
 * The machine's power button. Like Ctrl-Alt-Del on a PC it sends process 1 a
 * SIGINT, when that has asked for it with reboot(RB_DISABLE_CAD), and restarts
 * at once otherwise, which is what Android gets: its disks are closed first, or
 * its next start would check all of /data. A restart ends the program too.
 */
#include <linux/completion.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/notifier.h>
#include <linux/printk.h>
#include <linux/reboot.h>
#include <linux/syscalls.h>
#include <linux/workqueue.h>
#include <irq_kern.h>
#include <os.h>

int ounce_power_button(void);

static bool was_pressed;

static irqreturn_t pressed(int irq, void *data)
{
	int fd = (int)(long)data;
	char bytes[16];
	int count = 0;

	while (os_read_file(fd, bytes, sizeof(bytes)) > 0)
		count++;
	if (count) {
		was_pressed = true;
		ctrl_alt_del();
	}
	return IRQ_HANDLED;
}

static DECLARE_COMPLETION(closed);

/* Programs still run and have files open, so nothing can be unmounted. This
 * writes everything, marks the disks as clean and makes later writes wait. */
static void close_disks(struct work_struct *work)
{
	filesystems_freeze(true);
	complete(&closed);
}
static DECLARE_WORK(closing, close_disks);

static int before_restart(struct notifier_block *block, unsigned long action,
			  void *data)
{
	unsigned long start = jiffies;

	if (!was_pressed)
		return NOTIFY_DONE;
	ksys_sync();
	queue_work(system_unbound_wq, &closing);
	/* All is written already; the end does not depend on the rest. */
	if (wait_for_completion_timeout(&closed, 3 * HZ))
		pr_info("power button: disks closed after %u ms\n",
			jiffies_to_msecs(jiffies - start));
	else
		pr_warn("power button: a disk could not be closed\n");
	return NOTIFY_DONE;
}

static struct notifier_block restart_notifier = {
	.notifier_call = before_restart,
};

static int __init power_button_init(void)
{
	int fd = ounce_power_button();
	int irq;

	if (fd < 0)
		return 0;
	irq = um_request_irq(UM_IRQ_ALLOC, fd, IRQ_READ, pressed, 0,
			     "power button", (void *)(long)fd);
	if (irq < 0)
		pr_err("power button: no interrupt, error %d\n", -irq);
	register_reboot_notifier(&restart_notifier);
	return 0;
}
late_initcall(power_button_init);

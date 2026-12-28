// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * RAM that Linux lends to the graphics card. Nothing is kept back for it: the area below is
 * ordinary memory, which Linux only fills with pages that it can move elsewhere. When the
 * program outside wants some, Linux moves what is there, and does not touch the memory until
 * it is given back.
 */
#include <linux/cma.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/mm.h>
#include <linux/pageblock-flags.h>
#include <linux/printk.h>
#include <linux/sizes.h>
#include <linux/workqueue.h>
#include <irq_kern.h>
#include <os.h>
#include "host/uml_ounce_host.h"

/* All loans are whole pieces of this. */
#define PIECE SZ_4M

void __init ounce_lend_reserve(void);

static struct cma *area;

void __init ounce_lend_reserve(void)
{
	unsigned long bytes = ALIGN_DOWN(ounce_lend_area(), PIECE);
	int error;

	if (!bytes)
		return;
	error = cma_declare_contiguous(0, bytes, 0,
				       max_t(unsigned long, PIECE, CMA_MIN_ALIGNMENT_BYTES),
				       0, false, "graphics", &area);
	if (error) {
		area = NULL;
		pr_warn("lending: no area of %lu MiB, error %d\n", bytes >> 20, error);
	}
}

static void lend(struct work_struct *work)
{
	struct ounce_loan loan;

	while (ounce_lend_next(&loan)) {
		struct page *page = NULL;
		unsigned long bytes = loan.bytes;

		if (loan.back) {
			cma_release(area, pfn_to_page(PHYS_PFN(loan.start)),
				    bytes >> PAGE_SHIFT);
			continue;
		}
		/* Less is better than nothing, down to what is of use. */
		for (;;) {
			page = cma_alloc(area, bytes >> PAGE_SHIFT,
					 get_order(PIECE), true);
			if (page || bytes <= loan.least)
				break;
			bytes = max_t(unsigned long, loan.least,
				      ALIGN_DOWN(bytes / 2, PIECE));
		}
		ounce_lend_done(page ? page_to_phys(page) : 0, page ? bytes : 0);
	}
}
static DECLARE_WORK(lending, lend);

static irqreturn_t wanted(int irq, void *data)
{
	int fd = (int)(long)data;
	char bytes[16];

	while (os_read_file(fd, bytes, sizeof(bytes)) > 0)
		;
	queue_work(system_unbound_wq, &lending);
	return IRQ_HANDLED;
}

static int __init lending_init(void)
{
	int fd, irq;

	if (!area)
		return 0;
	fd = ounce_lender();
	if (fd < 0)
		return 0;
	irq = um_request_irq(UM_IRQ_ALLOC, fd, IRQ_READ, wanted, 0, "lending",
			     (void *)(long)fd);
	if (irq < 0)
		pr_err("lending: no interrupt, error %d\n", -irq);
	else
		pr_info("lending: the graphics card may borrow up to %lu MiB\n",
			cma_get_size(area) >> 20);
	/* There may be a request already. */
	queue_work(system_unbound_wq, &lending);
	return 0;
}
late_initcall(lending_init);

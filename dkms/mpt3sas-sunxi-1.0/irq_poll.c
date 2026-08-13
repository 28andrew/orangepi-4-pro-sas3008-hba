// SPDX-License-Identifier: GPL-2.0
/*
 * Tasklet-based reimplementation of lib/irq_poll.c for kernels built
 * without CONFIG_IRQ_POLL (vendor sun60iw2 5.15 kernel).
 *
 * The stock implementation uses IRQ_POLL_SOFTIRQ via open_softirq(),
 * which is not an exported symbol, so it cannot be built as a module.
 * This shim provides the identical API/semantics on top of tasklets
 * (also softirq context), using only exported symbols.
 *
 * The struct irq_poll layout comes from <linux/irq_poll.h> and cannot
 * be extended (drivers embed it), so the per-instance tasklet is
 * allocated in irq_poll_init() and stashed in the otherwise-unused
 * iop->list.next pointer. The API has no destructor, so the tasklet
 * allocation is intentionally left to leak (a few hundred bytes per
 * adapter, allocated once).
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/interrupt.h>
#include <linux/delay.h>
#include <linux/irq_poll.h>

static inline struct tasklet_struct *iop_tasklet(struct irq_poll *iop)
{
	return (struct tasklet_struct *)iop->list.next;
}

static void irq_poll_tasklet_fn(unsigned long data)
{
	struct irq_poll *iop = (struct irq_poll *)data;

	if (!test_bit(IRQ_POLL_F_SCHED, &iop->state))
		return;

	iop->poll(iop, iop->weight);

	/*
	 * If the driver did not call irq_poll_complete(), more work is
	 * pending: re-run. The softirq core punts to ksoftirqd under
	 * load, so this cannot livelock.
	 */
	if (test_bit(IRQ_POLL_F_SCHED, &iop->state) &&
	    !test_bit(IRQ_POLL_F_DISABLE, &iop->state))
		tasklet_schedule(iop_tasklet(iop));
}

/**
 * irq_poll_sched - Schedule a run of the iopoll handler
 * @iop:      The parent iopoll structure
 */
void irq_poll_sched(struct irq_poll *iop)
{
	if (test_bit(IRQ_POLL_F_DISABLE, &iop->state))
		return;
	if (test_and_set_bit(IRQ_POLL_F_SCHED, &iop->state))
		return;

	tasklet_schedule(iop_tasklet(iop));
}
EXPORT_SYMBOL(irq_poll_sched);

/**
 * irq_poll_complete - Mark this @iop as un-polled again
 * @iop:      The parent iopoll structure
 */
void irq_poll_complete(struct irq_poll *iop)
{
	clear_bit_unlock(IRQ_POLL_F_SCHED, &iop->state);
}
EXPORT_SYMBOL(irq_poll_complete);

/**
 * irq_poll_disable - Disable iopoll on this @iop
 * @iop:      The parent iopoll structure
 */
void irq_poll_disable(struct irq_poll *iop)
{
	set_bit(IRQ_POLL_F_DISABLE, &iop->state);
	while (test_and_set_bit(IRQ_POLL_F_SCHED, &iop->state))
		msleep(1);
	clear_bit(IRQ_POLL_F_DISABLE, &iop->state);
}
EXPORT_SYMBOL(irq_poll_disable);

/**
 * irq_poll_enable - Enable iopoll on this @iop
 * @iop:      The parent iopoll structure
 */
void irq_poll_enable(struct irq_poll *iop)
{
	BUG_ON(!test_bit(IRQ_POLL_F_SCHED, &iop->state));
	clear_bit_unlock(IRQ_POLL_F_SCHED, &iop->state);
}
EXPORT_SYMBOL(irq_poll_enable);

/**
 * irq_poll_init - Initialize this @iop
 * @iop:      The parent iopoll structure
 * @weight:   The default weight (or command completion budget)
 * @poll_fn:  The handler to invoke
 */
void irq_poll_init(struct irq_poll *iop, int weight, irq_poll_fn *poll_fn)
{
	struct tasklet_struct *t;

	memset(iop, 0, sizeof(*iop));
	t = kzalloc(sizeof(*t), GFP_KERNEL | __GFP_NOFAIL);
	tasklet_init(t, irq_poll_tasklet_fn, (unsigned long)iop);
	iop->list.next = (struct list_head *)t;
	iop->weight = weight;
	iop->poll = poll_fn;
}
EXPORT_SYMBOL(irq_poll_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("irq_poll API shim (tasklet-based) for kernels without CONFIG_IRQ_POLL");

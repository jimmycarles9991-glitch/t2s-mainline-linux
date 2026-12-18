// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2014-2020, Samsung Electronics.
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 */

#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/platform_device.h>
#include <linux/module.h>
#include <linux/delay.h>
#include <linux/bitops.h>
#include <linux/cpumask.h>

#include "mcu_ipc.h"
#include "mcu_ipc_priv.h"
#include "modem_utils.h"
#include "p3s_board.h"
#include "p3s_platform.h"

/*
 * Port note: the vendor driver unmasks a CP2AP interrupt in the mailbox as
 * soon as a handler is registered for it (i.e. while the CP interface driver
 * probes). Here the mailbox stays fully masked until cp_mbox_arm() is called
 * from the first power-on / reset request: until then registering, enabling
 * and disabling handlers only updates the software state.
 */
static bool mbox_armed;

static inline void mbox_write_mr(struct cp_mbox_irq_data *irq_data, u32 val)
{
	if (mbox_armed)
		mcu_ipc_write(val, irq_data->sfr_rx.mr);
}

/* IRQ handler */
static irqreturn_t cp_mbox_irq_handler(int irq, void *data)
{
	struct cp_mbox_irq_data *irq_data = NULL;
	u32 irq_stat;
	int i;

	irq_data = (struct cp_mbox_irq_data *)data;
	if (!irq_data) {
		mif_err_limited("irq_data is null\n");
		return IRQ_HANDLED;
	}

	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return IRQ_HANDLED;
	}

	/*
	 * Check raised interrupts
	 * Only clear and handle unmasked interrupts
	 */
	spin_lock(&mbox_data.reg_lock);

	irq_stat = mcu_ipc_read(irq_data->sfr_rx.sr) & irq_data->sfr_rx.mask;
	irq_stat &= ~(mcu_ipc_read(irq_data->sfr_rx.mr)) & irq_data->sfr_rx.mask;
	mcu_ipc_write(irq_stat, irq_data->sfr_rx.cr);

	spin_unlock(&mbox_data.reg_lock);

	/* Call handlers */
	for (i = 0; i < MAX_CP_MBOX_HANDLER; i++) {
		if (irq_stat & (1 << (i + irq_data->sfr_rx.shift))) {
			if ((1 << (i + irq_data->sfr_rx.shift)) & irq_data->registered_irq) {
				irq_data->hd[i].handler(i, irq_data->hd[i].data);
			} else {
				mif_err_limited("unregistered:%d %d 0x%08x 0x%08lx 0x%08x\n",
						irq_data->idx, i, irq_stat,
						irq_data->unmasked_irq << irq_data->sfr_rx.shift,
						mcu_ipc_read(irq_data->sfr_rx.mr));
			}

			irq_stat &= ~(1 << (i + irq_data->sfr_rx.shift));
		}

		if (!irq_stat)
			break;
	}

	return IRQ_HANDLED;
}

/* Register / Unregister */
int cp_mbox_register_handler(u32 idx, u32 int_num, irq_handler_t handler, void *data)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];
	unsigned long flags;

	if (!handler) {
		mif_err_limited("handler is null\n");
		return -EINVAL;
	}
	if (int_num >= MAX_CP_MBOX_HANDLER) {
		mif_err_limited("int_num error:%d\n", int_num);
		return -EINVAL;
	}
	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	irq_data->hd[int_num].data = data;
	irq_data->hd[int_num].handler = handler;
	irq_data->registered_irq |= 1 << (int_num + irq_data->sfr_rx.shift);
	set_bit(int_num, &irq_data->unmasked_irq);

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);

	cp_mbox_enable_handler(irq_data->idx, int_num);
	mif_info("idx:%d num:%d intmr0:0x%08x\n",
		irq_data->idx, int_num, mcu_ipc_read(irq_data->sfr_rx.mr));

	return 0;
}

int cp_mbox_unregister_handler(u32 idx, u32 int_num, irq_handler_t handler)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];
	unsigned long flags;

	if (!handler) {
		mif_err_limited("handler is null\n");
		return -EINVAL;
	}
	if (irq_data->hd[int_num].handler != handler) {
		mif_err_limited("int_num error:%d\n", int_num);
		return -EINVAL;
	}
	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	cp_mbox_disable_handler(irq_data->idx, int_num);
	mif_info("idx:%d num:%d intmr0:0x%08x\n",
		irq_data->idx, int_num, mcu_ipc_read(irq_data->sfr_rx.mr));

	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	irq_data->hd[int_num].data = NULL;
	irq_data->hd[int_num].handler = NULL;
	irq_data->registered_irq &= ~(1 << (int_num + irq_data->sfr_rx.shift));
	clear_bit(int_num, &irq_data->unmasked_irq);

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);

	return 0;
}

/* Handler : Enable / Disable */
int cp_mbox_enable_handler(u32 idx, u32 int_num)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];
	unsigned long flags;
	unsigned long tmp;

	/* The irq should have been registered. */
	if (!(irq_data->registered_irq & BIT(int_num + irq_data->sfr_rx.shift))) {
		mif_err_limited("int_num is not registered 0x%x %d\n",
				irq_data->registered_irq, int_num);
		return -EINVAL;
	}
	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	tmp = mcu_ipc_read(irq_data->sfr_rx.mr);

	/* Clear the mask if it was set. */
	if (test_and_clear_bit(int_num + irq_data->sfr_rx.shift, &tmp))
		mbox_write_mr(irq_data, tmp);

	/* Mark the irq as unmasked */
	set_bit(int_num, &irq_data->unmasked_irq);

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);

	return 0;
}

int cp_mbox_disable_handler(u32 idx, u32 int_num)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];
	unsigned long flags;
	unsigned long irq_mask;

	/* The interrupt must have been registered. */
	if (!(irq_data->registered_irq & BIT(int_num + irq_data->sfr_rx.shift))) {
		mif_err_limited("int_num is not registered 0x%x %d\n",
				irq_data->registered_irq, int_num);
		return -EINVAL;
	}
	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	/* Set the mask */
	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	irq_mask = mcu_ipc_read(irq_data->sfr_rx.mr);

	/* Set the mask if it was not already set */
	if (mbox_armed && !test_and_set_bit(int_num + irq_data->sfr_rx.shift, &irq_mask)) {
		mcu_ipc_write(irq_mask, irq_data->sfr_rx.mr);
		udelay(5);

		/* Reset the status bit to signal interrupt needs handling */
		mcu_ipc_write(BIT(int_num + irq_data->sfr_rx.shift), irq_data->sfr_rx.gr);
		udelay(5);
	}

	/* Remove the irq from the umasked irqs */
	clear_bit(int_num, &irq_data->unmasked_irq);

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);

	return 0;
}

/*
 * This function is used to check the state of the mailbox interrupt
 * when the interrupt after the interrupt has been masked. This can be
 * used to check if a new interrupt has been set after being masked. A
 * masked interrupt will have its status set but will not generate a hard
 * interrupt. This function will check and clear the status.
 */
int cp_mbox_check_handler(u32 idx, u32 int_num)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];
	unsigned long flags;
	u32 irq_stat;

	/* Interrupt must have been registered. */
	if (!(irq_data->registered_irq & BIT(int_num + irq_data->sfr_rx.shift))) {
		mif_err_limited("int_num is not registered 0x%x %d\n",
				irq_data->registered_irq, int_num);
		return -EINVAL;
	}
	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	/* Interrupt must have been masked. */
	if (test_bit(int_num, &irq_data->unmasked_irq)) {
		spin_unlock_irqrestore(&mbox_data.reg_lock, flags);
		mif_err_limited("Mailbox interrupt (idx: %d, num: %d) is unmasked!\n",
				irq_data->idx, int_num);
		return -EINVAL;
	}

	/* Check and clear the interrupt status bit. */
	irq_stat = mcu_ipc_read(irq_data->sfr_rx.sr) & BIT(int_num + irq_data->sfr_rx.shift);
	if (irq_stat)
		mcu_ipc_write(irq_stat, irq_data->sfr_rx.cr);

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);

	return irq_stat != 0;
}

/* Set AP2CP interrupt */
void cp_mbox_set_interrupt(u32 idx, u32 int_num)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];

	/* Never raise an interrupt towards a CP nobody asked to power on */
	if (!mbox_armed)
		return;

	mcu_ipc_write((0x1 << int_num) << irq_data->sfr_tx.shift, irq_data->sfr_tx.gr);
}

/* Shared register : Get / Set / Extract / Update / Dump */
static bool is_valid_sr(u32 sr_num)
{
	if (!mbox_data.num_shared_reg) {
		mif_err("num_shared_reg is 0\n");
		return false;
	}

	if (sr_num > mbox_data.num_shared_reg) {
		mif_err("num_shared_reg is %d:%d\n",
			sr_num, mbox_data.num_shared_reg);
		return false;
	}

	return true;
}

u32 cp_mbox_get_sr(u32 sr_num)
{
	if (!is_valid_sr(sr_num))
		return 0;

	return mcu_ipc_read(mbox_data.shared_reg_offset + (4 * sr_num));
}

u32 cp_mbox_extract_sr(u32 sr_num, u32 mask, u32 pos)
{
	if (!is_valid_sr(sr_num))
		return 0;

	return (cp_mbox_get_sr(sr_num) >> pos) & mask;
}

void cp_mbox_set_sr(u32 sr_num, u32 msg)
{
	if (!is_valid_sr(sr_num))
		return;

	mcu_ipc_write(msg, mbox_data.shared_reg_offset + (4 * sr_num));
}

void cp_mbox_update_sr(u32 sr_num, u32 msg, u32 mask, u32 pos)
{
	u32 val;
	unsigned long flags;

	if (!is_valid_sr(sr_num))
		return;

	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	val = cp_mbox_get_sr(sr_num);
	val &= ~(mask << pos);
	val |= (msg & mask) << pos;
	cp_mbox_set_sr(sr_num, val);

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);
}

void cp_mbox_dump_sr(void)
{
	unsigned long flags;
	u32 i, value;

	spin_lock_irqsave(&mbox_data.reg_lock, flags);

	for (i = 0; i < mbox_data.num_shared_reg; i++) {
		value = mcu_ipc_read(mbox_data.shared_reg_offset + (4 * i));
		mif_info("mbox dump: 0x%02x: 0x%04x\n", i, value);
	}

	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);
}

/* Reset */
void cp_mbox_reset(void)
{
	u32 reg_val;
	int i;

	if (!mbox_armed)
		return;

	mif_info("Reset mailbox registers\n");

	if (mbox_data.use_sw_reset_reg) {
		reg_val = mcu_ipc_read(EXYNOS_MCU_IPC_MCUCTLR);
		reg_val |= (0x1 << MCU_IPC_MCUCTLR_MSWRST);

		mcu_ipc_write(reg_val, EXYNOS_MCU_IPC_MCUCTLR);
		udelay(5);
	}

	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		struct cp_mbox_irq_data *irq_data = NULL;

		irq_data = &mbox_data.irq_data[i];
		if (!irq_data->enable)
			continue;

		mcu_ipc_write(~(irq_data->unmasked_irq) << irq_data->sfr_rx.shift,
				irq_data->sfr_rx.mr);
		mif_info("idx:%d intmr0:0x%08x\n", irq_data->idx,
				mcu_ipc_read(irq_data->sfr_rx.mr));

		mcu_ipc_write(irq_data->sfr_rx.mask, irq_data->sfr_rx.cr);
	}
}

/* IRQ affinity */
int cp_mbox_get_affinity(u32 idx)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];

	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	return irq_data->affinity;
}

int cp_mbox_set_affinity(u32 idx, int affinity)
{
	struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[idx];
	int num_cpu;

	if (!irq_data) {
		mif_err("irq_data %d is null\n", idx);
		return -EINVAL;
	}

	if (!irq_data->enable) {
		mif_err_limited("irq_data %d is disabled\n", irq_data->idx);
		return -EACCES;
	}

	num_cpu = num_possible_cpus();
	if (affinity >= num_cpu) {
		mif_err("idx:%d affinity:%d error. cpu max:%d\n",
			idx, affinity, num_cpu);
		return -EINVAL;
	}

	mif_debug("idx:%d affinity:0x%x\n", idx, affinity);
	irq_data->affinity = affinity;

	return irq_set_affinity_and_hint(irq_data->irq, cpumask_of(affinity));
}

/*
 * Arm the mailbox: apply the handler masks collected so far and clear what
 * is pending. Called from the first power-on / reset request (boot ioctls).
 */
void cp_mbox_arm(void)
{
	unsigned long flags;
	int i;

	if (!mbox_data.ioaddr)
		return;

	spin_lock_irqsave(&mbox_data.reg_lock, flags);
	if (mbox_armed) {
		spin_unlock_irqrestore(&mbox_data.reg_lock, flags);
		return;
	}
	mbox_armed = true;

	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[i];

		if (!irq_data->enable)
			continue;

		mcu_ipc_write(irq_data->sfr_rx.mask, irq_data->sfr_rx.cr);
		mcu_ipc_write((~(u32)irq_data->unmasked_irq << irq_data->sfr_rx.shift) &
				irq_data->sfr_rx.mask, irq_data->sfr_rx.mr);
	}
	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);

	mif_info("mailbox armed\n");
}

bool cp_mbox_armed(void)
{
	return mbox_armed;
}

/* Mask every CP2AP interrupt again (module unload, shutdown) */
static void cp_mbox_mask_all(void)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&mbox_data.reg_lock, flags);
	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[i];

		if (!irq_data->enable)
			continue;

		mcu_ipc_write(irq_data->sfr_rx.mask, irq_data->sfr_rx.mr);
	}
	mbox_armed = false;
	spin_unlock_irqrestore(&mbox_data.reg_lock, flags);
}

void cp_mbox_dump(struct seq_file *m)
{
	int i;

	if (!mbox_data.ioaddr)
		return;

	seq_printf(m, "armed %d\n", mbox_armed);
	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[i];

		if (!irq_data->enable)
			continue;

		seq_printf(m, "%s irq %d mr 0x%08x sr 0x%08x registered 0x%08x unmasked 0x%04lx\n",
			   irq_data->name, irq_data->irq,
			   mcu_ipc_read(irq_data->sfr_rx.mr),
			   mcu_ipc_read(irq_data->sfr_rx.sr),
			   irq_data->registered_irq, irq_data->unmasked_irq);
	}
}

/*
 * Set up the mailbox from the board table (vendor: cp_mbox_probe() from the
 * "samsung,exynos-cp-mailbox" node). The only register writes are the ones
 * that mask all CP2AP interrupts of the enabled interrupt groups.
 */
int cp_mbox_init(struct device *dev)
{
	const struct p3s_cp_mbox *board = &p3s_board_mbox;
	int irq;
	int err = 0;
	int i;

	mif_info("+++\n");

	mbox_armed = false;
	memset(&mbox_data, 0, sizeof(mbox_data));

	/* Region */
	mbox_data.ioaddr = ioremap(board->base, board->size);
	if (!mbox_data.ioaddr) {
		mif_err("failed to map the mailbox\n");
		return -ENOMEM;
	}

	mbox_data.dev = dev;
	spin_lock_init(&mbox_data.reg_lock);

	/* Shared register */
	mbox_data.num_shared_reg = board->num_shared_reg;
	mbox_data.shared_reg_offset = board->shared_reg_offset;
	mif_info("num_shared_reg:%d shared_reg_offset:0x%x\n",
		mbox_data.num_shared_reg, mbox_data.shared_reg_offset);

	/* SW reset reg */
	mbox_data.use_sw_reset_reg = board->use_sw_reset_reg;
	mif_info("use_sw_reset_reg:%d\n", mbox_data.use_sw_reset_reg);

	/* Interrupt */
	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		const struct p3s_cp_mbox_irq *birq = &board->irq[i];
		struct cp_mbox_irq_data *irq_data;

		if (birq->idx >= MAX_CP_MBOX_IRQ_IDX) {
			err = -EINVAL;
			goto error;
		}

		irq_data = &mbox_data.irq_data[birq->idx];
		irq_data->idx = birq->idx;
		irq_data->irq = -1;

		/* Enable */
		if (!birq->enable) {
			mif_info("irq_data %d is disabled\n", birq->idx);
			continue;
		}

		/* Name */
		irq_data->name = birq->name;

		/* SFR */
		irq_data->sfr_rx.gr = EXYNOS_MCU_IPC_INTGR0 + birq->sfr[0];
		irq_data->sfr_rx.cr = EXYNOS_MCU_IPC_INTCR0 + birq->sfr[0];
		irq_data->sfr_rx.mr = EXYNOS_MCU_IPC_INTMR0 + birq->sfr[0];
		irq_data->sfr_rx.sr = EXYNOS_MCU_IPC_INTSR0 + birq->sfr[0];
		irq_data->sfr_rx.msr = EXYNOS_MCU_IPC_INTMSR0 + birq->sfr[0];
		irq_data->sfr_rx.shift = birq->sfr[1];
		irq_data->sfr_rx.mask = 0xFFFF << birq->sfr[1];

		irq_data->sfr_tx.gr = EXYNOS_MCU_IPC_INTGR0 + birq->sfr[2];
		irq_data->sfr_tx.cr = EXYNOS_MCU_IPC_INTCR0 + birq->sfr[2];
		irq_data->sfr_tx.mr = EXYNOS_MCU_IPC_INTMR0 + birq->sfr[2];
		irq_data->sfr_tx.sr = EXYNOS_MCU_IPC_INTSR0 + birq->sfr[2];
		irq_data->sfr_tx.msr = EXYNOS_MCU_IPC_INTMSR0 + birq->sfr[2];
		irq_data->sfr_tx.shift = birq->sfr[3];
		irq_data->sfr_tx.mask = 0xFFFF << birq->sfr[3];

		/*
		 * Mask all CP2AP interrupts of this group before the IRQ
		 * exists (the vendor probe writes the same value, and also
		 * clears what is pending; here that is left to cp_mbox_arm()).
		 */
		mif_info("idx:%d mr before:0x%08x sr:0x%08x\n", birq->idx,
			mcu_ipc_read(irq_data->sfr_rx.mr), mcu_ipc_read(irq_data->sfr_rx.sr));
		mcu_ipc_write(irq_data->sfr_rx.mask, irq_data->sfr_rx.mr);

		/* Request IRQ */
		irq = p3s_map_spi(birq->spi);
		if (irq <= 0) {
			mif_err("no mapping for SPI %u\n", birq->spi);
			err = -ENXIO;
			goto error;
		}
		irq_data->enable = true;
		err = request_irq(irq, cp_mbox_irq_handler, 0, irq_data->name, irq_data);
		if (err) {
			mif_err("request_irq() error:%d\n", err);
			irq_data->enable = false;
			goto error;
		}
		irq_data->irq = irq;

		if (enable_irq_wake(irq))
			mif_info("enable_irq_wake() failed for %s\n", irq_data->name);
		else
			irq_data->wake = true;

		/* IRQ affinity */
		err = cp_mbox_set_affinity(irq_data->idx, birq->affinity);
		if (err)
			mif_err("cp_mbox_set_affinity() error:%d\n", err);

		mif_info("idx:%d name:%s irq:%d rx.gr:0x%02x rx.shift:%d tx.gr:0x%02x tx.shift:%d affinity:%d mr:0x%08x\n",
			irq_data->idx, irq_data->name, irq,
			irq_data->sfr_rx.gr, irq_data->sfr_rx.shift,
			irq_data->sfr_tx.gr, irq_data->sfr_tx.shift,
			irq_data->affinity, mcu_ipc_read(irq_data->sfr_rx.mr));
	}

	mif_info("---\n");

	return 0;

error:
	cp_mbox_exit();
	return err;
}

void cp_mbox_exit(void)
{
	int i;

	if (!mbox_data.ioaddr)
		return;

	cp_mbox_mask_all();

	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[i];

		if (!irq_data->enable || irq_data->irq <= 0)
			continue;

		if (irq_data->wake)
			disable_irq_wake(irq_data->irq);
		irq_set_affinity_and_hint(irq_data->irq, NULL);
		free_irq(irq_data->irq, irq_data);
		irq_data->irq = -1;
		irq_data->enable = false;
	}

	iounmap(mbox_data.ioaddr);
	mbox_data.ioaddr = NULL;
}

/* Vendor: cp_mbox_resume() */
void cp_mbox_resume(void)
{
	int i;

	if (!mbox_data.ioaddr)
		return;

	for (i = 0; i < MAX_CP_MBOX_IRQ_IDX; i++) {
		struct cp_mbox_irq_data *irq_data = &mbox_data.irq_data[i];

		if (!irq_data->enable)
			continue;

		cp_mbox_set_affinity(irq_data->idx, irq_data->affinity);
	}
}

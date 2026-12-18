// SPDX-License-Identifier: GPL-2.0
/*
 * PMU / secure monitor shim for the Exynos 2100 (EVT1) integrated modem.
 *
 * The register sequences are the EVT1 sequences of the vendor kernel
 * (drivers/soc/samsung/cal-if/exynos2100/pmucal_cp_exynos2100.h,
 * Copyright (c) Samsung Electronics), executed here through the mainline
 * PMU syscon regmap and plain SMCCC calls instead of the vendor cal-if.
 *
 * Differences from the vendor implementation:
 *  - every wait has a 200 ms timeout (vendor: 200 ms busy loop as well);
 *    when a power-up wait times out CP_CONFIGURATION bit 0 is cleared again
 *    and an error is returned,
 *  - a failed CP_CTRL secure write aborts the sequence instead of going on,
 *  - cal_cp_reset_release() refuses to set CP_CONFIGURATION unless the
 *    SYSTEM_OUT / VGPIO steps succeeded and makes sure CP_OUT bit 22 is set
 *    (see the comment there).
 */

#include <linux/arm-smccc.h>
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/mfd/syscon.h>
#include <linux/mutex.h>
#include <linux/printk.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>

#include "p3s_board.h"
#include "p3s_cal_cp.h"

#define CAL_TAG			"cpif: cal_cp: "

/* PMU (0x15860000) register offsets, from pmucal_cp_exynos2100.h */
#define PMU_VGPIO_TX_MONITOR	0x0a10
#define PMU_CP_CONFIGURATION	0x3900
#define PMU_CP_STATUS		0x3904
#define PMU_CP_CTRL_NS		0x3910	/* secure monitor access only */
#define PMU_CP_CTRL_S		0x3914	/* secure monitor access only */
#define PMU_CP_OUT		0x3920
#define PMU_CP_IN		0x3924
#define PMU_CP_INT_EN		0x3944
#define PMU_SYSTEM_OUT		0x3c20

#define CP_CONFIGURATION_PWR	BIT(0)
#define CP_STATUS_PWR		BIT(0)
#define CP_CTRL_S_BIT3		BIT(3)
#define CP_CTRL_NS_BIT4		BIT(4)
#define CP_CTRL_NS_BIT5		BIT(5)
#define CP_OUT_DUMP_PC_NO_PG	BIT(16)
#define CP_OUT_BIT22		BIT(22)
#define CP_IN_BIT4		BIT(4)
#define CP_INT_EN_BIT3		BIT(3)
#define SYSTEM_OUT_BIT9		BIT(9)
#define VGPIO_TX_MONITOR_BIT29	BIT(29)

/* SMC_ID sub-commands for CP_CTRL_S / CP_CTRL_NS (vendor pmucal_cp.c) */
#define SMC_READ_CTRL		3
#define SMC_WRITE_CTRL		4
#define SMC_REG_CP_CTRL_S	0
#define SMC_REG_CP_CTRL_NS	1

#define CAL_WAIT_TIMEOUT_US	200000
#define CAL_WAIT_POLL_US	10
#define CAL_VGPIO_DELAY_US	280	/* PMUCAL_DELAY 0x118 */

static struct regmap *pmu_regmap;
static DEFINE_MUTEX(cal_lock);
static bool cal_touched;

unsigned long exynos_smc(unsigned long cmd, unsigned long arg1,
			 unsigned long arg2, unsigned long arg3)
{
	struct arm_smccc_res res;

	arm_smccc_smc(cmd, arg1, arg2, arg3, 0, 0, 0, 0, &res);

	return res.a0;
}

bool p3s_cal_cp_touched(void)
{
	return cal_touched;
}

int p3s_cal_cp_setup(void)
{
	struct regmap *map;

	map = syscon_regmap_lookup_by_compatible(p3s_board_pmu_compatible);
	if (IS_ERR(map)) {
		pr_err(CAL_TAG "no PMU regmap (%s): %ld\n",
		       p3s_board_pmu_compatible, PTR_ERR(map));
		return PTR_ERR(map);
	}
	pmu_regmap = map;

	return 0;
}

static int pmu_read(unsigned int offset, u32 *val)
{
	if (!pmu_regmap)
		return -ENODEV;

	return regmap_read(pmu_regmap, offset, val);
}

static int pmu_update(const char *name, unsigned int offset, u32 mask, u32 val)
{
	u32 after = 0;
	int ret;

	if (!pmu_regmap)
		return -ENODEV;

	cal_touched = true;
	ret = regmap_update_bits(pmu_regmap, offset, mask, val);
	if (ret) {
		pr_err(CAL_TAG "%s update failed: %d\n", name, ret);
		return ret;
	}
	regmap_read(pmu_regmap, offset, &after);
	pr_info(CAL_TAG "write %s mask 0x%08x val 0x%08x -> 0x%08x\n",
		name, mask, val, after);

	return 0;
}

static int pmu_wait(const char *name, unsigned int offset, u32 mask, u32 val)
{
	u32 reg = 0;
	int ret;

	if (!pmu_regmap)
		return -ENODEV;

	ret = regmap_read_poll_timeout(pmu_regmap, offset, reg,
				       (reg & mask) == val,
				       CAL_WAIT_POLL_US, CAL_WAIT_TIMEOUT_US);
	if (ret) {
		pr_err(CAL_TAG "wait %s mask 0x%08x val 0x%08x timed out (0x%08x)\n",
		       name, mask, val, reg);
		return ret;
	}
	pr_info(CAL_TAG "wait %s = 0x%08x ok\n", name, reg);

	return 0;
}

/* CP_CTRL_S / CP_CTRL_NS can only be accessed through the secure monitor */
static int cp_ctrl_read(unsigned long reg, u32 *val)
{
	unsigned long low, high;

	low = exynos_smc(SMC_ID, SMC_READ_CTRL, 0, reg);
	if (low & 0xffff) {
		pr_err(CAL_TAG "CP_CTRL_%s read (low) failed: 0x%lx\n",
		       reg == SMC_REG_CP_CTRL_S ? "S" : "NS", low & 0xffff);
		return -EIO;
	}

	high = exynos_smc(SMC_ID, SMC_READ_CTRL, 1, reg);
	if (high & 0xffff) {
		pr_err(CAL_TAG "CP_CTRL_%s read (high) failed: 0x%lx\n",
		       reg == SMC_REG_CP_CTRL_S ? "S" : "NS", high & 0xffff);
		return -EIO;
	}

	*val = (((high >> 16) & 0xffff) << 16) | ((low >> 16) & 0xffff);

	return 0;
}

static int cp_ctrl_update(unsigned long reg, u32 mask, u32 val)
{
	const char *name = reg == SMC_REG_CP_CTRL_S ? "CP_CTRL_S" : "CP_CTRL_NS";
	unsigned long ret;
	u32 old, new;
	int err;

	err = cp_ctrl_read(reg, &old);
	if (err)
		return err;

	new = (old & ~mask) | (val & mask);

	cal_touched = true;
	ret = exynos_smc(SMC_ID, SMC_WRITE_CTRL, new, reg);
	if (ret) {
		pr_err(CAL_TAG "%s write 0x%08x failed: 0x%lx\n", name, new, ret);
		return -EIO;
	}

	err = cp_ctrl_read(reg, &new);
	pr_info(CAL_TAG "smc write %s 0x%08x -> 0x%08x (readback %s)\n",
		name, old, new, err ? "failed" : "ok");

	return 0;
}

/* Undo a failed power-up: never leave CP_CONFIGURATION set on an error */
static void cp_power_up_abort(const char *why)
{
	pr_err(CAL_TAG "power-up aborted at %s: clearing CP_CONFIGURATION\n", why);
	pmu_update("CP_CONFIGURATION", PMU_CP_CONFIGURATION,
		   CP_CONFIGURATION_PWR, 0);
}

/* SYSTEM_OUT bit 9, VGPIO_TX_MONITOR bit 29, 280 us: common to init/release */
static int cp_power_up_prepare(void)
{
	int ret;

	ret = pmu_update("SYSTEM_OUT", PMU_SYSTEM_OUT,
			 SYSTEM_OUT_BIT9, SYSTEM_OUT_BIT9);
	if (ret)
		return ret;

	ret = pmu_wait("VGPIO_TX_MONITOR", PMU_VGPIO_TX_MONITOR,
		       VGPIO_TX_MONITOR_BIT29, VGPIO_TX_MONITOR_BIT29);
	if (ret)
		return ret;

	udelay(CAL_VGPIO_DELAY_US);

	return 0;
}

static int cp_power_up_finish(void)
{
	int ret;

	ret = pmu_update("CP_CONFIGURATION", PMU_CP_CONFIGURATION,
			 CP_CONFIGURATION_PWR, CP_CONFIGURATION_PWR);
	if (ret) {
		cp_power_up_abort("CP_CONFIGURATION");
		return ret;
	}

	ret = pmu_wait("CP_STATUS", PMU_CP_STATUS, CP_STATUS_PWR, CP_STATUS_PWR);
	if (ret) {
		cp_power_up_abort("CP_STATUS");
		return ret;
	}

	ret = pmu_wait("CP_IN", PMU_CP_IN, CP_IN_BIT4, CP_IN_BIT4);
	if (ret) {
		cp_power_up_abort("CP_IN");
		return ret;
	}

	return 0;
}

/*
 * cp_init[] (EVT1):
 *   CP_CTRL_S bit 3 = 1 (SMC), SYSTEM_OUT bit 9 = 1, wait VGPIO_TX_MONITOR
 *   bit 29, 280 us, CP_OUT bit 22 = 1, CP_CONFIGURATION bit 0 = 1,
 *   wait CP_STATUS bit 0, wait CP_IN bit 4.
 *
 * CP_CONFIGURATION bit 0 must never be set without the SYSTEM_OUT, VGPIO and
 * CP_OUT bit 22 steps before it: doing so hangs the power management firmware.
 */
int cal_cp_init(void)
{
	int ret;

	mutex_lock(&cal_lock);

	ret = cp_ctrl_update(SMC_REG_CP_CTRL_S, CP_CTRL_S_BIT3, CP_CTRL_S_BIT3);
	if (ret)
		goto out;

	ret = cp_power_up_prepare();
	if (ret) {
		cp_power_up_abort("SYSTEM_OUT/VGPIO_TX_MONITOR");
		goto out;
	}

	ret = pmu_update("CP_OUT", PMU_CP_OUT, CP_OUT_BIT22, CP_OUT_BIT22);
	if (ret) {
		cp_power_up_abort("CP_OUT");
		goto out;
	}

	ret = cp_power_up_finish();
out:
	mutex_unlock(&cal_lock);
	if (ret)
		pr_err(CAL_TAG "cal_cp_init failed: %d\n", ret);

	return ret;
}

/* cp_status[]: CP_STATUS bit 0 */
int cal_cp_status(void)
{
	u32 val = 0;
	int ret;

	ret = pmu_read(PMU_CP_STATUS, &val);
	if (ret)
		return ret;

	return (val & CP_STATUS_PWR) ? 1 : 0;
}

/* cp_reset_assert[]: CP_CONFIGURATION bit 0 = 0, wait CP_STATUS bit 0 = 0 */
int cal_cp_reset_assert(void)
{
	int ret;

	mutex_lock(&cal_lock);

	ret = pmu_update("CP_CONFIGURATION", PMU_CP_CONFIGURATION,
			 CP_CONFIGURATION_PWR, 0);
	if (!ret)
		ret = pmu_wait("CP_STATUS", PMU_CP_STATUS, CP_STATUS_PWR, 0);

	mutex_unlock(&cal_lock);
	if (ret)
		pr_err(CAL_TAG "cal_cp_reset_assert failed: %d\n", ret);

	return ret;
}

/*
 * cp_reset_release[] (EVT1):
 *   SYSTEM_OUT bit 9 = 1, wait VGPIO_TX_MONITOR bit 29, 280 us,
 *   CP_CTRL_NS bit 5 = 1 (SMC), CP_CTRL_NS bit 4 = 0 (SMC),
 *   CP_CONFIGURATION bit 0 = 1, wait CP_STATUS bit 0, wait CP_IN bit 4,
 *   CP_INT_EN bit 3 = 1.
 *
 * The vendor sequence does not write CP_OUT bit 22 here; it relies on the
 * value cal_cp_init() left behind. Because powering up without that bit is
 * known to hang the power management firmware, the bit is checked and, if it
 * reads 0, set the same way cal_cp_init() does before CP_CONFIGURATION is
 * touched.
 */
int cal_cp_reset_release(void)
{
	u32 cp_out = 0;
	int ret;

	mutex_lock(&cal_lock);

	ret = cp_power_up_prepare();
	if (ret) {
		cp_power_up_abort("SYSTEM_OUT/VGPIO_TX_MONITOR");
		goto out;
	}

	ret = cp_ctrl_update(SMC_REG_CP_CTRL_NS, CP_CTRL_NS_BIT5, CP_CTRL_NS_BIT5);
	if (ret)
		goto out;

	ret = cp_ctrl_update(SMC_REG_CP_CTRL_NS, CP_CTRL_NS_BIT4, 0);
	if (ret)
		goto out;

	ret = pmu_read(PMU_CP_OUT, &cp_out);
	if (ret)
		goto out;
	if (!(cp_out & CP_OUT_BIT22)) {
		pr_warn(CAL_TAG "CP_OUT bit 22 is clear (0x%08x) before reset release, setting it\n",
			cp_out);
		ret = pmu_update("CP_OUT", PMU_CP_OUT, CP_OUT_BIT22, CP_OUT_BIT22);
		if (ret)
			goto out;
	}

	ret = cp_power_up_finish();
	if (ret)
		goto out;

	ret = pmu_update("CP_INT_EN", PMU_CP_INT_EN, CP_INT_EN_BIT3, CP_INT_EN_BIT3);
out:
	mutex_unlock(&cal_lock);
	if (ret)
		pr_err(CAL_TAG "cal_cp_reset_release failed: %d\n", ret);

	return ret;
}

/* cp_enable_dump_pc_no_pg[]: CP_OUT bit 16 = 1 */
int cal_cp_enable_dump_pc_no_pg(void)
{
	return pmu_update("CP_OUT", PMU_CP_OUT, CP_OUT_DUMP_PC_NO_PG,
			  CP_OUT_DUMP_PC_NO_PG);
}

/* cp_disable_dump_pc_no_pg[]: CP_OUT bit 16 = 0 */
int cal_cp_disable_dump_pc_no_pg(void)
{
	return pmu_update("CP_OUT", PMU_CP_OUT, CP_OUT_DUMP_PC_NO_PG, 0);
}

/* Read-only: plain PMU registers only, no secure monitor call */
void p3s_cal_cp_dump(struct seq_file *m)
{
	static const struct {
		const char *name;
		unsigned int offset;
	} regs[] = {
		{ "CP_CONFIGURATION", PMU_CP_CONFIGURATION },
		{ "CP_STATUS", PMU_CP_STATUS },
		{ "CP_OUT", PMU_CP_OUT },
		{ "CP_IN", PMU_CP_IN },
		{ "CP_INT_EN", PMU_CP_INT_EN },
		{ "SYSTEM_OUT", PMU_SYSTEM_OUT },
		{ "VGPIO_TX_MONITOR", PMU_VGPIO_TX_MONITOR },
	};
	u32 val;
	int i;

	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		val = 0;
		if (pmu_read(regs[i].offset, &val))
			seq_printf(m, "%-18s read error\n", regs[i].name);
		else
			seq_printf(m, "%-18s 0x%08x\n", regs[i].name, val);
	}
	seq_printf(m, "touched            %d\n", cal_touched);
}

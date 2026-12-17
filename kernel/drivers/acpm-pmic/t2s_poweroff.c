// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_poweroff.c - Galaxy S21+ (Exynos 2100 / S2MPS23) power-off handler
 * Port of downstream exynos_power_off(): WTSR/SMPL off, PMIC EVT1
 * off-seq, ACPM STOP, NPU power workaround, VGPIO TX drain, PS_HOLD
 * low, then spin forever (never hand off to PSCI SYSTEM_OFF - this
 * firmware resets the SoC instead of powering off, so the phone
 * "reboots" on poweroff; stock does the same infinite loop).
 * Skipped: EVT0 power_off_wa.
 */
#include <linux/types.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/delay.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/regmap.h>

#include "samsung/exynos-acpm.h"

#define S2MPS23_REG_CTRL1	0x15
#define S2MPS23_REG_CTRL3	0x17
#define S2MPS23_REG_CFG_PM3	0xD8
#define S2MPS23_REG_OFF_CTRL1	0xBB
#define S2MPS23_REG_OFF_CTRL2	0xBC
#define S2MPS23_REG_OFF_CTRL3	0xBD
#define S2MPS23_REG_OFF_CTRL4	0xBE
#define T2S_ACPM_PROTOCOL_STOP	22
/* S2MPS23 RTC block (ACPM type 2, same channel as the PMIC) */
#define S2MPS23_TYPE_RTC	2
#define S2MP_RTC_REG_WTSR_SMPL	0x01
#define WTSR_EN_MASK		BIT(6)
#define SMPL_EN_MASK		BIT(7)
/* PMU registers from stock exynos-reboot.c / exynos-reset.h */
#define T2S_PMU_TOP_OUT		0x3b20
#define T2S_PMU_TOP_OUT_PWRRGTON_NPU	BIT(13)
#define T2S_PMU_VGPIO_TX_MONITOR	0x0a10
#define T2S_PMU_VGPIO_TX_MONITOR_TXDONE	BIT(22)

struct t2s_poweroff {
	struct acpm_handle *acpm;
	struct regmap *pmu;
	u32 acpm_chan, pmic_type, pmic_chan;
	u32 sd_off, sd_trig;
};

static struct t2s_poweroff *po;

/* t2s-poweroff-dbg: /sys/kernel/debug/t2s-poweroff/{type,reg,read} - read one PMIC reg via ACPM */
static u32 dbg_type, dbg_reg;

static int dbg_read_show(struct seq_file *m, void *unused)
{
	u8 v = 0;
	int ret = po->acpm->ops->pmic.read_reg(po->acpm, po->acpm_chan, dbg_type,
					       dbg_reg, po->pmic_chan, &v);

	seq_printf(m, "type %u reg 0x%02x = 0x%02x ret=%d\n", dbg_type, dbg_reg, v, ret);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(dbg_read);

static int pmic_rd(u8 reg, u8 *v)
{
	return po->acpm->ops->pmic.read_reg(po->acpm, po->acpm_chan,
					    po->pmic_type, reg, po->pmic_chan, v);
}

static int pmic_wr(u8 reg, u8 val)
{
	return po->acpm->ops->pmic.write_reg(po->acpm, po->acpm_chan,
					     po->pmic_type, reg, po->pmic_chan, val);
}

static int pmic_upd(u8 reg, u8 val, u8 mask)
{
	return po->acpm->ops->pmic.update_reg(po->acpm, po->acpm_chan,
					      po->pmic_type, reg, po->pmic_chan,
					      val, mask);
}

static int t2s_pmic_off_seq(void)
{
	u8 v;
	int ret;

	ret = pmic_rd(S2MPS23_REG_CTRL3, &v);
	if (ret)
		return ret;

	if (!(v & 0x10)) {
		ret = pmic_upd(S2MPS23_REG_CTRL1, 0x10, 0x1F);
		if (!ret)
			ret = pmic_upd(S2MPS23_REG_CTRL3, 0x20, 0x20);
		if (!ret)
			ret = pmic_upd(S2MPS23_REG_CFG_PM3, 0x04, 0x04);
		if (ret)
			return ret;
	}

	ret = pmic_wr(S2MPS23_REG_OFF_CTRL1, 0x81);
	if (!ret)
		ret = pmic_wr(S2MPS23_REG_OFF_CTRL2, 0x00);
	if (!ret)
		ret = pmic_wr(S2MPS23_REG_OFF_CTRL3, 0xA0);
	if (!ret)
		ret = pmic_wr(S2MPS23_REG_OFF_CTRL4, 0x50);

	mdelay(50);
	return ret;
}

static int t2s_acpm_stop(void)
{
	struct acpm_xfer xfer;
	u32 cmd[4] = { 1 << T2S_ACPM_PROTOCOL_STOP, };

	acpm_set_xfer(&xfer, cmd, ARRAY_SIZE(cmd), po->acpm_chan, true);
	return acpm_do_xfer(po->acpm, &xfer);
}

/* t2s-poweroff-diag: PMIC-slave regs 15,17,d8,bb,bc,bd,be (ee = read failed) */
static void t2s_dump(const char *tag)
{
	static const u8 regs[] = { 0x15, 0x17, 0xd8, 0xbb, 0xbc, 0xbd, 0xbe };
	u8 v[ARRAY_SIZE(regs)];
	int i;

	for (i = 0; i < ARRAY_SIZE(regs); i++)
		if (pmic_rd(regs[i], &v[i]))
			v[i] = 0xee;
	pr_emerg("t2s-poweroff: %s regs 15/17/d8/bb/bc/bd/be = %*phC\n", tag, (int)sizeof(v), v);
}

/* t2s-poweroff-acok: downstream s2mps23_pmic_shutdown() (a platform .shutdown
 * callback, so it runs before exynos_power_off) sets CFG1 bit 2 INST_ACOK_EN
 * on EVT1. Runtime switches (writable, no rebuild needed):
 *   /sys/module/t2s_poweroff/parameters/acok_restart 1 = stock charger-mode restart (default 0 = clear INST_ACOK)
 *   /sys/module/t2s_poweroff/parameters/skip_stop  1 = skip the ACPM STOP
 */
#define S2MPS23_REG_CFG1	0x1B
#define S2MPS23_INST_ACOK_EN	BIT(2)

/* acok_restart=0 (default): actively CLEAR INST_ACOK so a charger/USB
 * VBUS does not immediately power the PMIC back up after PS_HOLD goes
 * low (the observed "poweroff just reboots" with the USB cable in).
 * acok_restart=1 restores stock behavior (charger powers back on into
 * charger mode - we have no charger UI, so it boots the OS). */
static bool acok_restart;
module_param(acok_restart, bool, 0644);
static bool skip_stop;
module_param(skip_stop, bool, 0644);

static void t2s_set_inst_acok(void)
{
	u8 b = 0xee, a = 0xee;
	int r1, r2 = 0, r3;

	r1 = pmic_rd(S2MPS23_REG_CFG1, &b);
	/* default: clear the bit so poweroff stays off with VBUS present;
	 * acok_restart=1 restores stock charger-mode restart */
	r2 = pmic_upd(S2MPS23_REG_CFG1, acok_restart ? S2MPS23_INST_ACOK_EN : 0,
		      S2MPS23_INST_ACOK_EN);
	r3 = pmic_rd(S2MPS23_REG_CFG1, &a);
	pr_emerg("t2s-poweroff: CFG1(0x1b) %02x -> %02x (rd %d upd %d rd %d) acok_restart=%d skip_stop=%d\n",
		 b, a, r1, r2, r3, acok_restart, skip_stop);
}

/* Clear WTSR/SMPL in the RTC block: the PMIC watchdog resets the SoC if
 * it is not serviced while we spend seconds in the power-off sequence. */
static void t2s_clear_wtsr(void)
{
	u8 v = 0xee;
	int r1, r2 = 0;

	r1 = po->acpm->ops->pmic.read_reg(po->acpm, po->acpm_chan,
					 S2MPS23_TYPE_RTC, S2MP_RTC_REG_WTSR_SMPL,
					 po->pmic_chan, &v);
	r2 = po->acpm->ops->pmic.update_reg(po->acpm, po->acpm_chan,
					   S2MPS23_TYPE_RTC, S2MP_RTC_REG_WTSR_SMPL,
					   po->pmic_chan, 0,
					   WTSR_EN_MASK | SMPL_EN_MASK);
	pr_emerg("t2s-poweroff: WTSR/SMPL %02x (rd %d, clr %d)\n", v, r1, r2);
}

static int t2s_power_off(struct sys_off_data *data)
{
	int ret;

	t2s_clear_wtsr();
	t2s_dump("before");
	t2s_set_inst_acok();
	ret = t2s_pmic_off_seq();
	t2s_dump("after");
	pr_emerg("t2s-poweroff: pmic off-seq ret=%d\n", ret);

	ret = skip_stop ? 0 : t2s_acpm_stop();
	pr_emerg("t2s-poweroff: acpm stop ret=%d\n", ret);

	/* NPU power-gating workaround (stock exynos-reboot.c): the NPU
	 * power domain must be off or the PMIC never fully powers down. */
	{
		u32 v = 0, w = 0;

		regmap_read(po->pmu, T2S_PMU_TOP_OUT, &v);
		w = v | T2S_PMU_TOP_OUT_PWRRGTON_NPU;
		regmap_write(po->pmu, T2S_PMU_TOP_OUT, w);
		pr_emerg("t2s-poweroff: PMU+0x%x %08x -> %08x\n",
			 T2S_PMU_TOP_OUT, v, w);
	}

	/* wait for the VGPIO TX queue to drain */
	{
		int i;
		u32 v = 0;

		for (i = 0; i < 1000; i++) {
			regmap_read(po->pmu, T2S_PMU_VGPIO_TX_MONITOR, &v);
			if ((v & T2S_PMU_VGPIO_TX_MONITOR_TXDONE) ==
			    T2S_PMU_VGPIO_TX_MONITOR_TXDONE)
				break;
			udelay(50);
		}
		pr_emerg("t2s-poweroff: VGPIO TX done tries=%d (%08x)\n", i, v);
	}

	udelay(200);
	{
		u32 a = 0, b = 0;

		regmap_read(po->pmu, po->sd_off, &a);
		regmap_update_bits(po->pmu, po->sd_off, po->sd_trig, 0);
		regmap_read(po->pmu, po->sd_off, &b);
		pr_emerg("t2s-poweroff: PS_HOLD low, PMU+0x%x %08x -> %08x\n", po->sd_off, a, b);
	}

	/* Never return: if PS_HOLD did not cut power, returning lets the
	 * PSCI SYSTEM_OFF handler reset the SoC (observed reboot). Stock
	 * spins here forever too ("Should not reach here!"). */
	for (;;) {
		mdelay(1000);
		pr_emerg("t2s-poweroff: still alive?!\n");
	}
	return NOTIFY_DONE;
}

static int t2s_poweroff_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct device *dev = &pdev->dev;

	po = devm_kzalloc(dev, sizeof(*po), GFP_KERNEL);
	if (!po)
		return -ENOMEM;

	po->pmu = syscon_regmap_lookup_by_phandle(np, "samsung,syscon-phandle");
	if (IS_ERR(po->pmu))
		return PTR_ERR(po->pmu);

	po->acpm = devm_acpm_get_by_phandle(dev);
	if (IS_ERR(po->acpm))
		return dev_err_probe(dev, PTR_ERR(po->acpm), "acpm handle\n");

	if (of_property_read_u32(np, "acpm-channel", &po->acpm_chan) ||
	    of_property_read_u32(np, "pmic-type", &po->pmic_type) ||
	    of_property_read_u32(np, "pmic-chan", &po->pmic_chan) ||
	    of_property_read_u32(np, "shutdown-offset", &po->sd_off) ||
	    of_property_read_u32(np, "shutdown-trigger", &po->sd_trig))
		return dev_err_probe(dev, -EINVAL, "missing DT property\n");

	{
		struct dentry *d = debugfs_create_dir("t2s-poweroff", NULL);
		u8 b[5] = { 0 };
		int r;

		debugfs_create_u32("type", 0600, d, &dbg_type);
		debugfs_create_x32("reg", 0600, d, &dbg_reg);
		debugfs_create_file("read", 0400, d, NULL, &dbg_read_fops);

		/* TOP slave: STATUS1 0x0e, STATUS2 0x0f, PWRONSRC 0x10, OFFSRC1 0x11, OFFSRC2 0x12 */
		r = po->acpm->ops->pmic.bulk_read(po->acpm, po->acpm_chan, 0, 0x0e,
						  po->pmic_chan, 5, b);
		dev_info(dev, "PMIC STATUS1 STATUS2 PWRONSRC OFFSRC1 OFFSRC2 = %*phC ret=%d\n", 5, b, r);
	}

	dev_info(dev, "registered (acpm ch %u, type %u, pmic chan %u)\n",
		 po->acpm_chan, po->pmic_type, po->pmic_chan);

	return devm_register_sys_off_handler(dev, SYS_OFF_MODE_POWER_OFF,
					     SYS_OFF_PRIO_FIRMWARE + 1,
					     t2s_power_off, NULL);
}

static const struct of_device_id t2s_poweroff_of_match[] = {
	{ .compatible = "samsung,t2s-poweroff" },
	{ }
};

static struct platform_driver t2s_poweroff_driver = {
	.probe = t2s_poweroff_probe,
	.driver = {
		.name = "t2s-poweroff",
		.of_match_table = t2s_poweroff_of_match,
	},
};
builtin_platform_driver(t2s_poweroff_driver);

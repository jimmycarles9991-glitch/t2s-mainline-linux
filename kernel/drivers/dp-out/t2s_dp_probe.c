// SPDX-License-Identifier: GPL-2.0
/*
 * t2s DP-out probe (milestone 1 of DP bring-up, see docs/DP_OUT.md).
 *
 * Read-only: maps the Exynos2100 DisplayPort controller + PHY register
 * windows (stock DT: displayport@0x10AB0000, 2 reg windows) and dumps
 * the SYSTEM_* header registers (offsets from vendor regs-displayport.h)
 * to dmesg / debugfs. NO register writes, no IRQ, no link training.
 *
 * Purpose: find out whether the DP block is clocked at all under our
 * boot (LK leaves gates as-is; we have no Exynos2100 CMU driver, only
 * fixed-clock stand-ins). All-zero reads = aclk gated off (next problem:
 * CMU gate for DP aclk, stock clock id 0x2bd). Non-zero VERSION =
 * block alive and we can start on link training/DDC next.
 *
 * WARNING (learned the hard way, v122 first boot): this probe HUNG the
 * boot. The DP window is samsung,tzmp and its S2MPU windows are not
 * opened by our kernel; a bare readl stalls the interconnect (same
 * class as the AUD 0x702 saga). The DTS node is therefore disabled
 * until the vendor PD/S2MPU-open flow (SMC restore like PCIE_GEN2/G3D)
 * is implemented - do not re-enable status="okay" without it.
 */
#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>

struct t2s_dp {
	struct device *dev;
	void __iomem *ctrl;
	void __iomem *phy;
	struct clk *aclk;
	struct dentry *dbg;
};

/* SYSTEM_* offsets, vendor dpu30 cal_2100/regs-displayport.h */
static const struct {
	unsigned int off;
	const char *name;
} dp_regs[] = {
	{ 0x00, "DEVICE_VERSION" },
	{ 0x04, "SW_RESET_CONTROL" },
	{ 0x08, "CLK_CONTROL" },
	{ 0x0c, "MAIN_LINK_BANDWIDTH" },
	{ 0x10, "MAIN_LINK_LANE_COUNT" },
	{ 0x14, "SW_FUNCTION_ENABLE" },
	{ 0x18, "COMMON_FUNCTION_ENABLE" },
	{ 0x1c, "SST1_FUNCTION_ENABLE" },
	{ 0x20, "SST2_FUNCTION_ENABLE" },
	{ 0x24, "MISC_CONTROL" },
	{ 0x28, "HPD_CONTROL" },
	{ 0x2c, "PLL_LOCK_CONTROL" },
};

static void t2s_dp_dump_regs(struct t2s_dp *dp, struct seq_file *m)
{
	int i;

	if (m)
		seq_printf(m, "t2s-dp register dump (read-only)\n");
	for (i = 0; i < ARRAY_SIZE(dp_regs); i++) {
		u32 v = readl(dp->ctrl + dp_regs[i].off);
		const char *line = dp_regs[i].name;

		if (m)
			seq_printf(m, "ctrl+0x%02x %-24s = 0x%08x\n",
				   dp_regs[i].off, line, v);
		else
			dev_info(dp->dev, "ctrl+0x%02x %-24s = 0x%08x\n",
				 dp_regs[i].off, line, v);
	}
	/* NOTE: the phy window (0x10ae0000) faults on access from
	 * userspace (SIGBUS) and hangs the interconnect from kernel
	 * readl (observed v122-class freeze) until its clock/S2MPU
	 * prerequisites are understood. Do NOT read it here. */
}

static int t2s_dp_regs_show(struct seq_file *m, void *v)
{
	t2s_dp_dump_regs(m->private, m);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_dp_regs);

static int t2s_dp_probe(struct platform_device *pdev)
{
	struct t2s_dp *dp;
	struct resource *res;
	int ret;

	dp = devm_kzalloc(&pdev->dev, sizeof(*dp), GFP_KERNEL);
	if (!dp)
		return -ENOMEM;
	dp->dev = &pdev->dev;
	platform_set_drvdata(pdev, dp);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "ctrl");
	if (!res)
		res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	dp->ctrl = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(dp->ctrl))
		return PTR_ERR(dp->ctrl);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "phy");
	if (!res)
		res = platform_get_resource(pdev, IORESOURCE_MEM, 1);
	if (res) {
		dp->phy = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->phy))
			return PTR_ERR(dp->phy);
	}

	dp->aclk = devm_clk_get(&pdev->dev, "aclk");
	if (IS_ERR(dp->aclk)) {
		dev_warn(dp->dev, "no aclk (%ld), reading anyway\n",
			 PTR_ERR(dp->aclk));
		dp->aclk = NULL;
	} else {
		ret = clk_prepare_enable(dp->aclk);
		if (ret)
			dev_warn(dp->dev, "aclk enable failed: %d\n", ret);
	}

	dev_info(dp->dev, "probe (read-only milestone 1):\n");
	t2s_dp_dump_regs(dp, NULL);

	dp->dbg = debugfs_create_dir("t2s-dp", NULL);
	if (!IS_ERR(dp->dbg)) {
		debugfs_create_file("regs", 0444, dp->dbg, dp,
				    &t2s_dp_regs_fops);
	}

	return 0;
}

static const struct of_device_id t2s_dp_of_match[] = {
	{ .compatible = "t2s,exynos2100-dp" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_dp_of_match);

static struct platform_driver t2s_dp_driver = {
	.probe = t2s_dp_probe,
	.driver = {
		.name = "t2s-dp-probe",
		.of_match_table = t2s_dp_of_match,
	},
};
module_platform_driver(t2s_dp_driver);

MODULE_DESCRIPTION("t2s Exynos2100 DisplayPort probe (read-only)");
MODULE_LICENSE("GPL v2");

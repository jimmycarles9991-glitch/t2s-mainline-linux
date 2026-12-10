// SPDX-License-Identifier: GPL-2.0-only
/*
 * Galaxy S21+ (Exynos 2100): enable OSC_NFC (PMU_ALIVE CLKOUT1)
 * feeding the PN547 NFC chip's external clock input.
 *
 * Vendor path: pn547 clk_prepare_enable("oscclk_nfc") ->
 * cal-if ra_enable_clkout() -> exynos_pmu_update() atomic bit
 * ops on PMU_ALIVE+0xA0C (exynos-pmu-if.c): SEL[13:8]=TCXO(0),
 * ENABLE bit0 = 0 (active-low: 0 = clock on).
 * Direct CMU_ALIVE MMIO (0x15800000) is denied under our boot
 * (SIGBUS/stall) - PMU syscon window works.
 */
#include <linux/module.h>
#include <linux/mfd/syscon.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

#define CLKOUT1_REG		0xa0c
#define CLKOUT1_SEL_MASK	(0x3f << 8)
#define CLKOUT1_ENABLE_BIT	BIT(0)

static int t2s_nfc_clkout_probe(struct platform_device *pdev)
{
	struct regmap *pmu;
	u32 v;
	int ret;

	pmu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
					      "samsung,pmu-syscon");
	if (IS_ERR(pmu))
		return dev_err_probe(&pdev->dev, PTR_ERR(pmu),
				     "no PMU syscon\n");

	ret = regmap_read(pmu, CLKOUT1_REG, &v);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "CLKOUT1 read\n");
	dev_info(&pdev->dev, "CLKOUT1 before = 0x%x\n", v);

	/* SEL=TCXO(0), ENABLE bit0=0 (active-low enable) */
	ret = regmap_update_bits(pmu, CLKOUT1_REG,
				 CLKOUT1_SEL_MASK | CLKOUT1_ENABLE_BIT, 0);
	if (ret)
		return dev_err_probe(&pdev->dev, ret, "CLKOUT1 update\n");

	regmap_read(pmu, CLKOUT1_REG, &v);
	dev_info(&pdev->dev, "CLKOUT1 after = 0x%x (OSC_NFC on)\n", v);
	return 0;
}

static const struct of_device_id t2s_nfc_clkout_of_match[] = {
	{ .compatible = "t2s,nfc-clkout" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_nfc_clkout_of_match);

static struct platform_driver t2s_nfc_clkout_driver = {
	.driver = {
		.name = "t2s_nfc_clkout",
		.of_match_table = t2s_nfc_clkout_of_match,
	},
	.probe = t2s_nfc_clkout_probe,
};
module_platform_driver(t2s_nfc_clkout_driver);

MODULE_DESCRIPTION("Exynos2100 OSC_NFC clkout (PMU_ALIVE CLKOUT1) for Galaxy S21+ NFC");
MODULE_LICENSE("GPL");

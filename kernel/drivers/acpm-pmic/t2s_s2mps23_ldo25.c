// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_s2mps23_ldo25.c - Galaxy S21+ (Exynos 2100) S2MPS23 LDO25 regulator
 *
 * LDO25 supplies the BCM47755 sensorhub MCU (vdd_mcu_1p8, 1.8 V). The
 * stock kernel enables it via the vendor s2mps23 regulator driver; this
 * is a minimal mainline-style driver for LDO25 only, talking to the
 * S2MPS23 PMIC through the exynos-acpm protocol (same channel/type the
 * t2s power-key driver uses for PMIC registers).
 *
 * Register/encoding from the stock s2mps23 regulator tables:
 *   L25CTRL (0x5D): bits 7:6 enable (value 0xC0 = on, as in s2m_enable),
 *                   bits 5:0 voltage select
 *   voltage = 700000 uV + sel * 25000 uV, sel 0..63 (1.8 V = sel 44)
 *
 * The SSP sensorhub driver looks this regulator up by the name
 * "vdd_mcu_1p8" (DT property ssp-vdd-mcu-1p8 on the sensorhub node).
 */

#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regulator/driver.h>

#define S2MPS23_REG_L25CTRL	0x5d
#define LDO25_ENABLE_MASK	0xc0
#define LDO25_VSEL_MASK		0x3f
#define LDO25_MIN_UV		700000
#define LDO25_STEP_UV		25000
#define LDO25_N_VOLTAGES	64

struct t2s_ldo25 {
	struct acpm_handle *acpm;
	unsigned int acpm_chan;
	u32 pmic_type;
	u32 pmic_chan;
	u8 ctrl_reg;
};

static int t2s_ldo25_update_bits(struct t2s_ldo25 *l, u8 mask, u8 val)
{
	const struct acpm_pmic_ops *o = &l->acpm->ops->pmic;
	u8 v;
	int ret;

	ret = o->read_reg(l->acpm, l->acpm_chan, l->pmic_type,
			  l->ctrl_reg, l->pmic_chan, &v);
	if (ret)
		return ret;

	return o->write_reg(l->acpm, l->acpm_chan, l->pmic_type,
			    l->ctrl_reg, l->pmic_chan,
			    (v & ~mask) | (val & mask));
}

static int t2s_ldo25_enable(struct regulator_dev *rdev)
{
	struct t2s_ldo25 *l = rdev_get_drvdata(rdev);
	const struct acpm_pmic_ops *o = &l->acpm->ops->pmic;
	u8 v = 0;
	int ret;

	ret = t2s_ldo25_update_bits(l, LDO25_ENABLE_MASK, LDO25_ENABLE_MASK);
	if (!ret) {
		ret = o->read_reg(l->acpm, l->acpm_chan, l->pmic_type,
				  l->ctrl_reg, l->pmic_chan, &v);
		dev_info(&rdev->dev, "ctrl 0x%02x enable readback 0x%02x\n",
			 l->ctrl_reg, v);
	}
	return ret;
}

static int t2s_ldo25_disable(struct regulator_dev *rdev)
{
	struct t2s_ldo25 *l = rdev_get_drvdata(rdev);

	return t2s_ldo25_update_bits(l, LDO25_ENABLE_MASK, 0);
}

static int t2s_ldo25_is_enabled(struct regulator_dev *rdev)
{
	struct t2s_ldo25 *l = rdev_get_drvdata(rdev);
	const struct acpm_pmic_ops *o = &l->acpm->ops->pmic;
	u8 v;
	int ret;

	ret = o->read_reg(l->acpm, l->acpm_chan, l->pmic_type,
			  l->ctrl_reg, l->pmic_chan, &v);
	if (ret)
		return ret;
	return (v & LDO25_ENABLE_MASK) == LDO25_ENABLE_MASK;
}

static int t2s_ldo25_set_voltage_sel(struct regulator_dev *rdev,
				      unsigned int selector)
{
	struct t2s_ldo25 *l = rdev_get_drvdata(rdev);

	return t2s_ldo25_update_bits(l, LDO25_VSEL_MASK, selector);
}

static int t2s_ldo25_get_voltage_sel(struct regulator_dev *rdev)
{
	struct t2s_ldo25 *l = rdev_get_drvdata(rdev);
	const struct acpm_pmic_ops *o = &l->acpm->ops->pmic;
	u8 v;
	int ret;

	ret = o->read_reg(l->acpm, l->acpm_chan, l->pmic_type,
			  l->ctrl_reg, l->pmic_chan, &v);
	if (ret)
		return ret;
	return v & LDO25_VSEL_MASK;
}

static const struct regulator_ops t2s_ldo25_ops = {
	.list_voltage = regulator_list_voltage_linear,
	.enable = t2s_ldo25_enable,
	.disable = t2s_ldo25_disable,
	.is_enabled = t2s_ldo25_is_enabled,
	.set_voltage_sel = t2s_ldo25_set_voltage_sel,
	.get_voltage_sel = t2s_ldo25_get_voltage_sel,
};

static const struct regulator_desc t2s_ldo24_desc = {
	.name = "VDD_BTP_1P8",
	.of_match = "btp-1p8",
	.ops = &t2s_ldo25_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.min_uV = LDO25_MIN_UV,
	.uV_step = LDO25_STEP_UV,
	.n_voltages = LDO25_N_VOLTAGES,
	.enable_time = 1000,
};

static const struct regulator_desc t2s_ldo26_desc = {
	.name = "nfc_pvdd",
	.of_match = "nfc-pvdd",
	.ops = &t2s_ldo25_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.min_uV = LDO25_MIN_UV,
	.uV_step = LDO25_STEP_UV,
	.n_voltages = LDO25_N_VOLTAGES,
	.enable_time = 1000,
};

static const struct regulator_desc t2s_ldo20_desc = {
	.name = "vdd_ldo20s",
	.of_match = "vdd-ldo20s",
	.ops = &t2s_ldo25_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.min_uV = LDO25_MIN_UV,
	.uV_step = LDO25_STEP_UV,
	.n_voltages = LDO25_N_VOLTAGES,
	.enable_time = 1000,
};

static const struct regulator_desc t2s_ldo25_desc = {
	.name = "vdd_mcu_1p8",
	.of_match = "vdd-mcu-1p8",
	.ops = &t2s_ldo25_ops,
	.type = REGULATOR_VOLTAGE,
	.owner = THIS_MODULE,
	.min_uV = LDO25_MIN_UV,
	.uV_step = LDO25_STEP_UV,
	.n_voltages = LDO25_N_VOLTAGES,
	.enable_time = 1000,
};

static int t2s_ldo25_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct t2s_ldo25 *l;
	struct regulator_config config = { };
	struct regulator_dev *rdev;

	const struct of_device_id *match;

	l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);
	if (!l)
		return -ENOMEM;
	match = of_match_node(dev->driver->of_match_table, np);
	if (match && match->data)
		l->ctrl_reg = (u8)(uintptr_t)match->data;
	else
		l->ctrl_reg = S2MPS23_REG_L25CTRL;

	l->acpm_chan = 2;
	l->pmic_type = 1;
	l->pmic_chan = 0;
	of_property_read_u32(np, "acpm-channel", &l->acpm_chan);
	of_property_read_u32(np, "pmic-type", &l->pmic_type);
	of_property_read_u32(np, "pmic-chan", &l->pmic_chan);

	/* child of acpm_ipc (like t2s,s2mps23-keys) */
	if (dev->parent && dev->parent->of_node)
		l->acpm = devm_acpm_get_by_node(dev, dev->parent->of_node);
	else
		l->acpm = devm_acpm_get_by_phandle(dev);
	if (IS_ERR(l->acpm))
		return dev_err_probe(dev, PTR_ERR(l->acpm), "no acpm handle\n");

	config.dev = dev;
	config.driver_data = l;

	rdev = devm_regulator_register(dev,
			l->ctrl_reg == 0x58 ? &t2s_ldo20_desc :
			l->ctrl_reg == 0x5c ? &t2s_ldo24_desc :
			l->ctrl_reg == 0x5e ? &t2s_ldo26_desc : &t2s_ldo25_desc,
			&config);
	if (IS_ERR(rdev))
		return dev_err_probe(dev, PTR_ERR(rdev),
				     "failed to register LDO25 regulator\n");

	dev_info(dev, "S2MPS23 LDO ctrl=0x%x registered, enabled=%d\n",
		 l->ctrl_reg, t2s_ldo25_is_enabled(rdev));
	return 0;
}

static const struct of_device_id t2s_ldo25_of_match[] = {
	{ .compatible = "t2s,s2mps23-ldo20", .data = (void *)(uintptr_t)0x58 },
	{ .compatible = "t2s,s2mps23-ldo24", .data = (void *)(uintptr_t)0x5c },
	{ .compatible = "t2s,s2mps23-ldo25", .data = (void *)(uintptr_t)0x5d },
	{ .compatible = "t2s,s2mps23-ldo26", .data = (void *)(uintptr_t)0x5e },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_ldo25_of_match);

static struct platform_driver t2s_ldo25_driver = {
	.driver = {
		.name = "t2s_s2mps23_ldo25",
		.of_match_table = t2s_ldo25_of_match,
	},
	.probe = t2s_ldo25_probe,
};
module_platform_driver(t2s_ldo25_driver);

MODULE_DESCRIPTION("S2MPS23 LDO25 (vdd_mcu_1p8) regulator for Galaxy S21+ (t2s)");
MODULE_LICENSE("GPL");

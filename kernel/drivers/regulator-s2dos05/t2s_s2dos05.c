// SPDX-License-Identifier: GPL-2.0
/*
 * Minimal Samsung S2DOS05 PMIC driver for the Galaxy S21 (t2s) bring-up kernel.
 * Only the four LDOs are exposed (LDO2 = tsp_io 1.8 V, LDO3 = tsp_avdd 3.0 V feed the touch controller and its I2C pull-ups).
 * Buck / ELVSS / AVDD display rails are left alone on purpose (bootloader set them up for the panel).
 * Register map from Samsung's s2dos05.c/.h:  EN 0x03 (bit0..3 = LDO1..4, bit4 BUCK1), LDOn_CFG 0x04.. [6:0] sel, 25 mV/step,
 * LDO1/2 base 1.5 V, LDO3/4 base 2.7 V. Plain SMBus byte access, no regmap.
 */
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>

#define S2D_REG_DEV_ID		0x00
#define S2D_REG_STAT		0x02
#define S2D_REG_EN		0x03
#define S2D_REG_LDO1_CFG	0x04
#define S2D_LDO_VSEL_MASK	0x7f
#define S2D_LDO_STEP_UV		25000
#define S2D_LDO_NSEL		128

struct s2d { struct i2c_client *client; struct mutex lock; };

static int s2d_rmw(struct s2d *p, u8 reg, u8 mask, u8 val)
{
	int ret;

	mutex_lock(&p->lock);
	ret = i2c_smbus_read_byte_data(p->client, reg);
	if (ret >= 0)
		ret = i2c_smbus_write_byte_data(p->client, reg, (ret & ~mask) | (val & mask));
	mutex_unlock(&p->lock);
	return ret < 0 ? ret : 0;
}

static int s2d_rd(struct s2d *p, u8 reg)
{
	int ret;

	mutex_lock(&p->lock);
	ret = i2c_smbus_read_byte_data(p->client, reg);
	mutex_unlock(&p->lock);
	return ret;
}

static int s2d_enable(struct regulator_dev *r)
{ return s2d_rmw(rdev_get_drvdata(r), r->desc->enable_reg, r->desc->enable_mask, r->desc->enable_mask); }
static int s2d_disable(struct regulator_dev *r)
{ return s2d_rmw(rdev_get_drvdata(r), r->desc->enable_reg, r->desc->enable_mask, 0); }
static int s2d_is_enabled(struct regulator_dev *r)
{ int v = s2d_rd(rdev_get_drvdata(r), r->desc->enable_reg); return v < 0 ? v : !!(v & r->desc->enable_mask); }
static int s2d_get_sel(struct regulator_dev *r)
{ int v = s2d_rd(rdev_get_drvdata(r), r->desc->vsel_reg); return v < 0 ? v : (v & r->desc->vsel_mask); }
static int s2d_set_sel(struct regulator_dev *r, unsigned int sel)
{ return s2d_rmw(rdev_get_drvdata(r), r->desc->vsel_reg, r->desc->vsel_mask, sel); }

static const struct regulator_ops s2d_ldo_ops = {
	.list_voltage = regulator_list_voltage_linear, .map_voltage = regulator_map_voltage_linear,
	.enable = s2d_enable, .disable = s2d_disable, .is_enabled = s2d_is_enabled,
	.get_voltage_sel = s2d_get_sel, .set_voltage_sel = s2d_set_sel,
};

#define S2D_LDO(_n, _min) {						\
	.name = "s2dos05-ldo" #_n, .of_match = of_match_ptr("s2dos05-ldo" #_n),	\
	.regulators_node = of_match_ptr("regulators"), .id = _n - 1,	\
	.ops = &s2d_ldo_ops, .type = REGULATOR_VOLTAGE, .owner = THIS_MODULE,	\
	.min_uV = _min, .uV_step = S2D_LDO_STEP_UV, .n_voltages = S2D_LDO_NSEL,	\
	.vsel_reg = S2D_REG_LDO1_CFG + _n - 1, .vsel_mask = S2D_LDO_VSEL_MASK,	\
	.enable_reg = S2D_REG_EN, .enable_mask = BIT(_n - 1), .enable_time = 50, }

static const struct regulator_desc s2d_descs[] = {
	S2D_LDO(1, 1500000), S2D_LDO(2, 1500000), S2D_LDO(3, 2700000), S2D_LDO(4, 2700000),
};

static int s2d_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct regulator_config cfg = { };
	struct s2d *p;
	int i, id, n = 0;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_BYTE_DATA))
		return -EOPNOTSUPP;
	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;
	p->client = client;
	mutex_init(&p->lock);

	id = s2d_rd(p, S2D_REG_DEV_ID);
	if (id < 0) {
		dev_err(dev, "no ACK / DEV_ID read failed (%d): PMIC bus problem\n", id);
		return id;
	}
	dev_info(dev, "S2DOS05 DEV_ID=0x%02x EN=0x%02x STAT=0x%02x (before)\n", id,
		 s2d_rd(p, S2D_REG_EN), s2d_rd(p, S2D_REG_STAT));

	cfg.dev = dev;
	cfg.driver_data = p;
	for (i = 0; i < ARRAY_SIZE(s2d_descs); i++) {
		struct regulator_dev *rdev = devm_regulator_register(dev, &s2d_descs[i], &cfg);

		if (IS_ERR(rdev)) {
			dev_err(dev, "%s: register failed: %ld\n", s2d_descs[i].name, PTR_ERR(rdev));
			continue;
		}
		n++;
	}
	msleep(5);
	dev_info(dev, "%d LDO(s) registered, EN=0x%02x LDO2_CFG=0x%02x LDO3_CFG=0x%02x (after)\n", n,
		 s2d_rd(p, S2D_REG_EN), s2d_rd(p, S2D_REG_LDO1_CFG + 1), s2d_rd(p, S2D_REG_LDO1_CFG + 2));
	return n ? 0 : -ENODEV;
}

static const struct of_device_id s2d_of_match[] = { { .compatible = "samsung,s2dos05pmic" }, { } };
MODULE_DEVICE_TABLE(of, s2d_of_match);
static const struct i2c_device_id s2d_id[] = { { "s2dos05" }, { } };
MODULE_DEVICE_TABLE(i2c, s2d_id);

static struct i2c_driver s2d_driver = {
	.driver = { .name = "t2s-s2dos05", .of_match_table = s2d_of_match },
	.probe = s2d_probe, .id_table = s2d_id,
};
module_i2c_driver(s2d_driver);
MODULE_DESCRIPTION("Minimal S2DOS05 LDO driver (t2s bring-up)");
MODULE_LICENSE("GPL");

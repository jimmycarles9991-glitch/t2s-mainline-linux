// SPDX-License-Identifier: GPL-2.0
/*
 * Exynos2100 (Galaxy S21+ "t2s") USB2 PHY, minimal generic-PHY driver.
 *
 * This is the kernel port of phy_full() from init.c v5.0, which itself is a
 * userspace port of Samsung's phy_exynos_usb_v3p1_enable() (phy_version 0x301,
 * main 0x300 / minor 1, high-speed only, common_block_disable = 1,
 * is_not_vbus_pad = 1). Every register value below was proven on hardware by
 * that userspace sequence (g_serial/ECM enumerate and stay configured).
 *
 * PHY control block (0x10c00000):
 *   +0x04 LINK_CTRL   +0x20 CLKRST   +0x24 PWR
 *   +0x50 UTMI        +0x54 HSP      +0x5c HSP_TEST
 * PMU (0x15860000) + 0x72c bit 0 : PHY isolation, set = isolation released.
 *
 * Add to drivers/phy/Makefile:   obj-$(CONFIG_GENERIC_PHY) += t2s_usbphy.o
 * (same trick as t2s_fmp.c in drivers/firmware).
 */
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/mfd/syscon.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/phy/phy.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>

#define PHY_VER			0x00
#define PHY_LINKCTRL		0x04
#define  LINKCTRL_FORCE_QACT	BIT(8)
#define  LINKCTRL_QCH_WA	(BIT(9) | BIT(10) | BIT(11) | BIT(12))
#define  LINKCTRL_BVALID_FILT	GENMASK(7, 4)	/* bus filter bypass / force valid */
#define PHY_CLKRST		0x20
#define  CLKRST_PHY20_SW_RST	BIT(2)
#define  CLKRST_PHY30_SW_RST	BIT(3)
#define  CLKRST_PHY20_RST_SEL	BIT(12)
#define  CLKRST_PHY30_RST_SEL	BIT(13)
#define  CLKRST_PHY_POR_HIGH	(CLKRST_PHY30_RST_SEL | CLKRST_PHY20_RST_SEL | \
				 CLKRST_PHY30_SW_RST | CLKRST_PHY20_SW_RST)
#define  CLKRST_LINK_SW_RST	BIT(1)
#define PHY_UTMI		0x50
#define  UTMI_FORCE_MASK	GENMASK(3, 0)	/* FORCE_SUSPEND/SLEEP, DP/DM pulldown */
#define  UTMI_DM_PULLDOWN	BIT(2)
#define  UTMI_DP_PULLDOWN	BIT(3)
#define  UTMI_FORCE_VBUSVALID	GENMASK(5, 4)	/* FORCE_BVALID | FORCE_VBUSVALID */
#define PHY_HSP			0x54
#define  HSP_COMMONONN		BIT(8)
#define  HSP_EN_UTMISUSPEND	BIT(9)
#define  HSP_VBUSVLDEXT		GENMASK(13, 12)	/* VBUSVLDEXT | VBUSVLDEXTSEL */
#define PHY_HSP_TEST		0x5c
#define  HSP_TEST_SIDDQ		BIT(24)

#define PMU_USB_PHY_ISOL	0x72c
#define  PMU_ISOL_RELEASE	BIT(0)

/* MAX77705 charger registers for OTG VBUS boost (stock max77705_set_otg):
 * CNFG_00 mode bits [3:0]: BOOST=bit3, OTG=bit1 (mode 0xA|buck/chg bits);
 * CNFG_02 OTG current limit bits [7:6] (01 = 900 mA);
 * CNFG_06 protection bits [3:2] must be 3 (unlocked) for writes to stick.
 */
#define CHG_REG_CNFG00		0xb7
#define CHG_REG_CNFG02		0xb9
#define CHG_REG_CNFG06		0xbc
#define CHG_MODE_MASK		0x0f
#define CHG_BOOST_OTG_BITS	0x0a	/* BOOST (bit3) | OTG (bit1) */
#define CHG_OTG_ILIM_MASK	0xc0
#define CHG_OTG_ILIM_900	(1 << 6)
#define CHGPROT_MASK		0x0c
#define CHGPROT_UNLOCKED	0x0c

struct t2s_usbphy {
	struct device *dev;
	void __iomem *base;
	struct regmap *pmu;
	struct mutex lock;
	bool powered;
	struct i2c_client *charger;
	u8 saved_chg_mode;
	bool chg_mode_saved;
};

static inline void rmw(void __iomem *reg, u32 clr, u32 set)
{
	writel((readl(reg) & ~clr) | set, reg);
}

static int t2s_usbphy_init(struct phy *phy)
{
	struct t2s_usbphy *p = phy_get_drvdata(phy);
	int ret;

	/*
	 * Release the PHY isolation. The bootloader (and our userspace stub, if it
	 * ran first) may already have done it; regmap_update_bits() is idempotent.
	 */
	ret = regmap_update_bits(p->pmu, PMU_USB_PHY_ISOL, PMU_ISOL_RELEASE,
				 PMU_ISOL_RELEASE);
	if (ret)
		return ret;
	usleep_range(1000, 2000);
	return 0;
}

static int t2s_usbphy_power_on(struct phy *phy)
{
	struct t2s_usbphy *p = phy_get_drvdata(phy);
	void __iomem *b = p->base;

	mutex_lock(&p->lock);
	if (p->powered)
		goto out;

	/* Q-channel workaround: set WA bits, toggle FORCE_QACT. */
	rmw(b + PHY_LINKCTRL, LINKCTRL_FORCE_QACT, LINKCTRL_QCH_WA);
	rmw(b + PHY_LINKCTRL, 0, LINKCTRL_FORCE_QACT);

	/* PHY power-on-reset asserted (minor >= 1). */
	rmw(b + PHY_CLKRST, 0, CLKRST_PHY_POR_HIGH);

	/* UTMI: clear FORCE_SUSPEND/SLEEP and DP/DM pulldowns. */
	rmw(b + PHY_UTMI, UTMI_FORCE_MASK, 0);
	/* HSP: common_block_disable -> EN_UTMISUSPEND | COMMONONN. */
	rmw(b + PHY_HSP, 0, HSP_EN_UTMISUSPEND | HSP_COMMONONN);
	usleep_range(1000, 2000);

	/* No VBUS pad: bypass the bus filter and force B/VBUS valid. */
	rmw(b + PHY_LINKCTRL, 0, LINKCTRL_BVALID_FILT);
	rmw(b + PHY_UTMI, 0, UTMI_FORCE_VBUSVALID);
	rmw(b + PHY_HSP, 0, HSP_VBUSVLDEXT);

	/* Analog HS PHY out of SIDDQ (main version 0x300). */
	rmw(b + PHY_HSP_TEST, HSP_TEST_SIDDQ, 0);
	usleep_range(1000, 2000);

	/* Release POR: keep the *_RST_SEL bits 12/2 set, drop bits 13/3/1. */
	rmw(b + PHY_CLKRST, 0, CLKRST_PHY20_RST_SEL | CLKRST_PHY20_SW_RST);
	rmw(b + PHY_CLKRST, CLKRST_PHY30_RST_SEL | CLKRST_PHY30_SW_RST |
			    CLKRST_LINK_SW_RST, 0);
	usleep_range(1000, 2000);

	p->powered = true;
out:
	mutex_unlock(&p->lock);
	return 0;
}

static int t2s_usbphy_power_off(struct phy *phy)
{
	struct t2s_usbphy *p = phy_get_drvdata(phy);

	mutex_lock(&p->lock);
	if (p->powered) {
		/* Power the analog PHY down. Isolation is left released on purpose:
		 * re-isolating mid-session has not been tested on this SoC.
		 */
		rmw(p->base + PHY_HSP_TEST, 0, HSP_TEST_SIDDQ);
		p->powered = false;
	}
	mutex_unlock(&p->lock);
	return 0;
}

/*
 * Role-switch register sequences, modelled on Samsung's
 * phy_exynos_usb_v3p1_config_host_mode() / device-mode setup in the
 * stock kernel: host mode enables DP/DM pulldowns and removes the
 * forced BVALID/VBUSVALID + VBUSVLDEXT overrides that peripheral mode
 * (power_on above) asserts. VBUS generation for downstream devices is
 * not PHY-register controlled on this board (is_not_vbus_pad=1); if a
 * bus-powered device does not enumerate in host mode, the external
 * VBUS switch/regulator control is the next layer to find.
 */
static int t2s_chg_update_bits(struct t2s_usbphy *p, u8 reg, u8 mask, u8 val)
{
	int ret;

	ret = i2c_smbus_read_byte_data(p->charger, reg);
	if (ret < 0)
		return ret;

	return i2c_smbus_write_byte_data(p->charger, reg,
					 (ret & ~mask) | (val & mask));
}

/*
 * Drive the MAX77705 charger into OTG boost mode (VBUS generation for
 * downstream devices) following stock max77705_set_otg(): unlock,
 * set the OTG current limit, then set BOOST|OTG in the CNFG_00 mode
 * field on top of whatever buck/charger bits are currently programmed.
 * The previous mode is saved and restored on returning to device mode.
 */
static int t2s_usbphy_charger_vbus(struct t2s_usbphy *p, bool host)
{
	int ret;

	/* The PHY probes long before the I2C charger client is created,
	 * so the probe-time lookup usually misses. Retry lazily here:
	 * by the time userspace flips the role, everything has probed.
	 */
	if (!p->charger) {
		struct device_node *cnp = of_parse_phandle(p->dev->of_node,
							   "charger", 0);

		if (cnp) {
			p->charger = of_find_i2c_device_by_node(cnp);
			of_node_put(cnp);
		}
		if (!p->charger)
			return 0;
		dev_info(p->dev, "MAX77705 charger found (late lookup)\n");
	}

	ret = t2s_chg_update_bits(p, CHG_REG_CNFG06, CHGPROT_MASK,
				  CHGPROT_UNLOCKED);
	if (ret)
		return ret;

	if (host) {
		ret = t2s_chg_update_bits(p, CHG_REG_CNFG02, CHG_OTG_ILIM_MASK,
					  CHG_OTG_ILIM_900);
		if (ret)
			return ret;

		if (!p->chg_mode_saved) {
			ret = i2c_smbus_read_byte_data(p->charger,
						       CHG_REG_CNFG00);
			if (ret < 0)
				return ret;
			p->saved_chg_mode = ret;
			p->chg_mode_saved = true;
		}
		return t2s_chg_update_bits(p, CHG_REG_CNFG00, CHG_MODE_MASK,
					   (p->saved_chg_mode & CHG_MODE_MASK) |
					   CHG_BOOST_OTG_BITS);
	}

	if (p->chg_mode_saved) {
		ret = t2s_chg_update_bits(p, CHG_REG_CNFG00, CHG_MODE_MASK,
					  p->saved_chg_mode & CHG_MODE_MASK);
		p->chg_mode_saved = false;
	}
	return ret;
}

static int t2s_usbphy_set_mode(struct phy *phy, enum phy_mode mode,
			       int submode)
{
	struct t2s_usbphy *p = phy_get_drvdata(phy);
	void __iomem *b = p->base;
	int ret;

	mutex_lock(&p->lock);
	switch (mode) {
	case PHY_MODE_USB_HOST:
		rmw(b + PHY_UTMI, UTMI_FORCE_VBUSVALID,
		    UTMI_DP_PULLDOWN | UTMI_DM_PULLDOWN);
		rmw(b + PHY_HSP, HSP_VBUSVLDEXT, 0);
		ret = t2s_usbphy_charger_vbus(p, true);
		break;
	case PHY_MODE_USB_DEVICE:
		rmw(b + PHY_UTMI, UTMI_DP_PULLDOWN | UTMI_DM_PULLDOWN,
		    UTMI_FORCE_VBUSVALID);
		rmw(b + PHY_HSP, 0, HSP_VBUSVLDEXT);
		ret = t2s_usbphy_charger_vbus(p, false);
		break;
	default:
		mutex_unlock(&p->lock);
		return -EOPNOTSUPP;
	}
	mutex_unlock(&p->lock);
	dev_info(p->dev, "USB2 PHY mode %d (vbus ret=%d)\n", mode, ret);
	return ret;
}

static const struct phy_ops t2s_usbphy_ops = {
	.init		= t2s_usbphy_init,
	.power_on	= t2s_usbphy_power_on,
	.power_off	= t2s_usbphy_power_off,
	.set_mode	= t2s_usbphy_set_mode,
	.owner		= THIS_MODULE,
};

static int t2s_usbphy_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct phy_provider *provider;
	struct t2s_usbphy *p;
	struct phy *phy;

	p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->dev = dev;
	mutex_init(&p->lock);

	p->base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(p->base))
		return PTR_ERR(p->base);

	p->pmu = syscon_regmap_lookup_by_phandle(dev->of_node,
						 "samsung,pmu-syscon");
	if (IS_ERR(p->pmu))
		return dev_err_probe(dev, PTR_ERR(p->pmu),
				     "no samsung,pmu-syscon\n");

	phy = devm_phy_create(dev, NULL, &t2s_usbphy_ops);
	if (IS_ERR(phy))
		return dev_err_probe(dev, PTR_ERR(phy), "phy create failed\n");

	phy_set_drvdata(phy, p);
	platform_set_drvdata(pdev, p);

	/* MAX77705 charger client for OTG VBUS boost (optional). */
	{
		struct device_node *cnp = of_parse_phandle(dev->of_node,
							   "charger", 0);

		if (cnp) {
			p->charger = of_find_i2c_device_by_node(cnp);
			of_node_put(cnp);
		}
		dev_info(dev, "MAX77705 charger %s for OTG VBUS\n",
			 p->charger ? "found" : "not found (no host VBUS)");
	}

	provider = devm_of_phy_provider_register(dev, of_phy_simple_xlate);
	if (IS_ERR(provider))
		return PTR_ERR(provider);

	dev_info(dev, "Exynos2100 USB2 PHY, version reg %08x\n",
		 readl(p->base + PHY_VER));
	return 0;
}

static const struct of_device_id t2s_usbphy_of_match[] = {
	{ .compatible = "samsung,exynos2100-usb2-phy" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_usbphy_of_match);

static void t2s_usbphy_remove(struct platform_device *pdev)
{
	struct t2s_usbphy *p = platform_get_drvdata(pdev);

	if (p && p->charger)
		put_device(&p->charger->dev);
}

static struct platform_driver t2s_usbphy_driver = {
	.probe	= t2s_usbphy_probe,
	.remove	= t2s_usbphy_remove,
	.driver	= {
		.name		= "t2s-usb2-phy",
		.of_match_table	= t2s_usbphy_of_match,
	},
};
builtin_platform_driver(t2s_usbphy_driver);

MODULE_DESCRIPTION("Exynos2100 USB2 PHY (Galaxy S21+ bring-up)");
MODULE_LICENSE("GPL");

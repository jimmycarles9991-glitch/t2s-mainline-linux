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
#include <linux/dma-mapping.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/mm.h>
#include <linux/gfp.h>
#include <linux/page-isolation.h>
#include <linux/mutex.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/platform_device.h>
#include <linux/iommu.h>
#include <linux/of_address.h>
#include <linux/seq_file.h>

struct t2s_dp {
	struct device *dev;
	void __iomem *ctrl;
	void __iomem *phy;
	void __iomem *combo_ctrl;
	void __iomem *decon2;
	void __iomem *decon_sub;
	void __iomem *dpp2;
	void __iomem *winregs;
	void __iomem *wincon2;
	void __iomem *dpp2_reg2;
	void __iomem *cmu_dpub;
	void __iomem *cmu_dpuf1;
	void __iomem *cmu_dpuf0;
	void __iomem *sysmmu_d0, *sysmmu_d1;
	bool fb_full;
	void *test_fb;
	dma_addr_t test_fb_phys;
	phys_addr_t test_fb_dma_phys;	/* phys for DPP2 BASE (no SysMMU) */
	u32 fb_pitch;
	u32 fb_height;
	struct page *test_pg;
	struct clk *aclk;
	struct gpio_desc *aux_oe, *sbu_sel, *usb_dir;
	struct regmap *pmu;
	struct mutex aux_lock;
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

/* ---- DP AUX (M2): vendor displayport_reg_* transplant, ctrl window only ---- */
#define DP_AUX_CONTROL		0x1000
#define DP_AUX_PN_INV		BIT(1)
#define DP_AUX_TOUT_MODE	(0x03 << 12)
#define DP_AUX_TRAN_START	0x1004
#define DP_AUX_BUF_CLEAR	0x1008
#define DP_AUX_REQ_CONTROL	0x1010
#define DP_AUX_REQ_COMM		(0x0f << 28)
#define DP_AUX_REQ_ADDR		(0xfffff << 8)
#define DP_AUX_REQ_LEN		(0x3f << 0)
#define DP_AUX_CMD_CONTROL	0x1014
#define DP_AUX_DEFER_EN		BIT(8)
#define DP_AUX_MONITOR_1	0x1018
#define DP_AUX_CMD_STATUS	(0x0f << 8)
#define DP_AUX_MONITOR_2	0x101c
#define DP_AUX_RX_DATA0		0x1040
#define DP_AUX_TX_DATA0		0x1030
#define DP_AUX_ADDR_ONLY	0x100C
#define DP_AUX_I2C_WRITE	0x4
#define DP_AUX_I2C_READ		0x5
#define DP_AUX_DPCD_WRITE	0x8
#define DP_AUX_DPCD_READ	0x9

static void t2s_dp_rmw(struct t2s_dp *dp, unsigned int off, u32 mask, u32 val)
{
	u32 v = readl(dp->ctrl + off);

	writel((v & ~mask) | (val & mask), dp->ctrl + off);
}

static void t2s_phy_rmw(struct t2s_dp *dp, unsigned int off, u32 mask, u32 val)
{
	u32 v = readl(dp->phy + off);

	writel((v & ~mask) | (val & mask), dp->phy + off);
}

/* DP PHY bring-up (vendor displayport_reg_phy_init_setting +
 * phy_mode_setting for pin D, plus PMU isolation release).
 * MUST set isolation before touching the PHY window: reads on an
 * isolated PHY hang the interconnect (observed repeatedly). */
/* PHY window access hangs the bus until isolation is released. */
static void t2s_dp_release_isolation(struct t2s_dp *dp)
{
	if (dp->pmu)
		regmap_update_bits(dp->pmu, 0x730, BIT(0), BIT(0));
}

static void t2s_dp_phy_setting(struct t2s_dp *dp)
{
	int dir = dp->usb_dir ? gpiod_get_value(dp->usb_dir) : 0;
	u32 mux;

	if (dir < 0)
		dir = 0;
	/* vendor: dp_sw_sel = !usb_dir; pin D + sw_sel -> LN3|LN2 (0xC),
	 * else LN1|LN0 (0x3). */
	mux = dir ? 0x3 : 0xC;

	if (dp->pmu)
		regmap_update_bits(dp->pmu, 0x730, BIT(0), BIT(0));
	if (!dp->phy)
		return;

	t2s_phy_rmw(dp, 0x20, 0x08, 0x00);	/* CMN0008: OVRD_AUX_EN off */
	t2s_phy_rmw(dp, 0x20, 0x04, 0x04);	/* CMN0008: AUX_EN on */
	t2s_phy_rmw(dp, 0x28, 0x78, 0x78);	/* CMN000A: AUX TX level max */
	t2s_phy_rmw(dp, 0x624, 0xF0, 0xF0);	/* CMN0189 */
	t2s_phy_rmw(dp, 0x178, 0x0E, 0x02);	/* CMN005E */
	t2s_phy_rmw(dp, 0x650, 0x10, 0x10);	/* CMN0194 */
	t2s_phy_rmw(dp, 0x2C4, 0xFF, 0x10);	/* CMN00B1 */
	t2s_phy_rmw(dp, 0x2B0, 0x1F, 0x02);	/* CMN00AC/B/C/D clk divs */
	t2s_phy_rmw(dp, 0x2B4, 0x1F, 0x02);
	t2s_phy_rmw(dp, 0x2B8, 0x1F, 0x02);
	t2s_phy_rmw(dp, 0x2BC, 0x1F, 0x02);
	t2s_phy_rmw(dp, 0x414, 0x03, 0x01);	/* CMN0105 */
	t2s_phy_rmw(dp, 0x144, 0x40, 0x40);	/* CMN0051: ROPLL_EN */
	t2s_phy_rmw(dp, 0x2E0, 0x0F, mux);	/* CMN00B8: lane mux sel */
	t2s_phy_rmw(dp, 0x2E4, 0x0F, mux);	/* CMN00B9: lane enables */
	/* PCS lane map for pin D (vendor set_lane_map_config):
	 * sw_sel=1 -> (3,2,0,1)=0x1023; sw_sel=0 -> (0,1,3,2)=0x2310. */
	t2s_dp_rmw(dp, 0x3004, 0x3333, dir ? 0x2310 : 0x1023);
	/* SST video function enables (vendor function_enable) */
	t2s_dp_rmw(dp, 0x1c, BIT(0), BIT(0));
	t2s_dp_rmw(dp, 0x20, BIT(0), BIT(0));
	/* SW function enable (vendor reg_init sw_function_en(1)) */
	t2s_dp_rmw(dp, 0x14, BIT(0), BIT(0));
}

static void t2s_dp_phy_init(struct t2s_dp *dp)
{
	t2s_dp_phy_setting(dp);
	if (dp->phy)
		t2s_phy_rmw(dp, 0x2f4, 0x3, 0x3);	/* CMN00BD: deassert resets */
}

/* Vendor phy_mode_setting SER bits for pin D (TRSV0413/0813). */
static void t2s_dp_phy_mode_setting(struct t2s_dp *dp)
{
	int dir = dp->usb_dir ? gpiod_get_value(dp->usb_dir) : 0;

	if (dir < 0)
		dir = 0;
	if (!dp->phy)
		return;
	if (!dir) {	/* dp_sw_sel=1 */
		t2s_phy_rmw(dp, 0x104c, 0xA1, 0x01);
		t2s_phy_rmw(dp, 0x204c, 0xA1, 0xA1);
	} else {
		t2s_phy_rmw(dp, 0x104c, 0xA1, 0xA1);
		t2s_phy_rmw(dp, 0x204c, 0xA1, 0x01);
	}
}

static int t2s_dp_aux_xfer_once(struct t2s_dp *dp, u32 comm, u32 addr20,
				u32 len, const u8 *tx, u8 *rx, bool addr_only)
{
	u32 cnt = 5000, state, m1, m2, i;

	/* Vendor order: buf_clr, defer, timeout, then comm/addr/len/tx. */
	t2s_dp_rmw(dp, DP_AUX_BUF_CLEAR, BIT(0), BIT(0));
	t2s_dp_rmw(dp, DP_AUX_CMD_CONTROL, DP_AUX_DEFER_EN, DP_AUX_DEFER_EN);
	t2s_dp_rmw(dp, DP_AUX_CONTROL, DP_AUX_TOUT_MODE, DP_AUX_TOUT_MODE);
	t2s_dp_rmw(dp, DP_AUX_REQ_CONTROL, DP_AUX_REQ_COMM, comm << 28);
	t2s_dp_rmw(dp, DP_AUX_REQ_CONTROL, DP_AUX_REQ_ADDR, addr20 << 8);
	if (len)
		t2s_dp_rmw(dp, DP_AUX_REQ_CONTROL, DP_AUX_REQ_LEN, len - 1);
	if (tx) {
		for (i = 0; i < len; i++)
			t2s_dp_rmw(dp, DP_AUX_TX_DATA0 + (i / 4) * 4,
				   0xffu << ((i % 4) * 8),
				   (u32)tx[i] << ((i % 4) * 8));
	}
	if (addr_only)
		t2s_dp_rmw(dp, DP_AUX_ADDR_ONLY, BIT(0), BIT(0));
	t2s_dp_rmw(dp, DP_AUX_TRAN_START, BIT(0), BIT(0));
	do {
		state = readl(dp->ctrl + DP_AUX_TRAN_START) & BIT(0);
		if (state)
			usleep_range(10, 11);
		cnt--;
	} while (state && cnt);
	if (addr_only)
		t2s_dp_rmw(dp, DP_AUX_ADDR_ONLY, BIT(0), 0);
	if (!cnt)
		return -ETIMEDOUT;
	m1 = readl(dp->ctrl + DP_AUX_MONITOR_1);
	m2 = readl(dp->ctrl + DP_AUX_MONITOR_2);
	if ((m1 & DP_AUX_CMD_STATUS) || m2) {
		dev_info(dp->dev, "AUX xfer comm=%#x status m1=%#x m2=%#x\n",
			 comm, m1, m2);
		return -EIO;
	}
	if (rx) {
		for (i = 0; i < len; i++) {
			u32 w = readl(dp->ctrl + DP_AUX_RX_DATA0 + (i / 4) * 4);

			rx[i] = (w >> ((i % 4) * 8)) & 0xff;
		}
	}
	return 0;
}

static int t2s_dp_aux_xfer(struct t2s_dp *dp, u32 comm, u32 addr20, u32 len,
			   const u8 *tx, u8 *rx, bool addr_only)
{
	int attempt, ret = -EIO;

	if (len > 16)
		return -EINVAL;
	mutex_lock(&dp->aux_lock);
	t2s_dp_phy_init(dp);
	/* PCS + AUX function enables (vendor function_enable subset) */
	t2s_dp_rmw(dp, 0x18, BIT(1) | BIT(0), BIT(1) | BIT(0));
	for (attempt = 0; attempt < 3 && ret; attempt++) {
		ret = t2s_dp_aux_xfer_once(dp, comm, addr20, len, tx, rx,
					   addr_only);
		if (ret)
			msleep(10);
	}
	mutex_unlock(&dp->aux_lock);
	return ret;
}

static int t2s_dp_aux_read(struct t2s_dp *dp, u32 addr, u32 len, u8 *buf)
{
	return t2s_dp_aux_xfer(dp, DP_AUX_DPCD_READ, addr, len, NULL, buf,
			       false);
}

/* EDID block via I2C-over-AUX (vendor displayport_reg_edid_read):
 * addr-only probe, offset write, 16-byte read chunks, addr-only stop.
 * Blocks >= 2 need segment pointer (reg 0x30) = 1 first. */
static int t2s_dp_edid_read_block(struct t2s_dp *dp, int block, u8 *buf)
{
	u8 tmp[144];
	u8 offset = (block & 1) * 128;
	u8 segment = 1;
	int ret = -EIO, i, attempt;

	for (attempt = 0; attempt < 3; attempt++) {
		if (block > 1) {
			ret = t2s_dp_aux_xfer(dp, DP_AUX_I2C_WRITE, 0x30, 1,
					      &segment, NULL, false);
			if (ret)
				continue;
		}
		ret = t2s_dp_aux_xfer(dp, DP_AUX_I2C_WRITE, 0x50, 0, NULL,
				      NULL, true);
		if (ret)
			continue;
		ret = t2s_dp_aux_xfer(dp, DP_AUX_I2C_WRITE, 0x50, 1, &offset,
				      NULL, false);
		if (ret)
			continue;
		/* Read 144B: observed sink/HW prepends one junk byte
		 * (0x86) before EDID byte0 on this dock. */
		for (i = 0; i < 144; i += 16) {
			ret = t2s_dp_aux_xfer(dp, DP_AUX_I2C_READ, 0x50, 16,
					      NULL, tmp + i, false);
			if (ret)
				break;
		}
		if (ret)
			continue;
		ret = t2s_dp_aux_xfer(dp, DP_AUX_I2C_WRITE, 0x50, 0, NULL,
				      NULL, true);
		if (ret)
			continue;
		if (block == 0 && tmp[0] == 0x00 && tmp[1] == 0xff) {
			memcpy(buf, tmp, 128);
		} else if (block == 0 && tmp[1] == 0x00 && tmp[2] == 0xff) {
			dev_info(dp->dev, "EDID shifted by 1 (first=0x%02x), compensating\n",
				 tmp[0]);
			memcpy(buf, tmp + 1, 128);
		} else if (block > 0) {
			/* Extension blocks have no 00 ff header; accept
			 * as-is (caller validates checksum). The sink
			 * prepends a junk byte here too, compensated
			 * when the block would start with 0x02/0x70. */
			if (tmp[0] == 0x02 || tmp[0] == 0x70)
				memcpy(buf, tmp, 128);
			else if (tmp[1] == 0x02 || tmp[1] == 0x70)
				memcpy(buf, tmp + 1, 128);
			else
				memcpy(buf, tmp, 128);
		} else {
			dev_info(dp->dev, "EDID header invalid: %02x %02x %02x\n",
				 tmp[0], tmp[1], tmp[2]);
			continue;
		}
		return 0;
	}
	return ret ? ret : -EIO;
}

static int t2s_dp_mux_on(struct t2s_dp *dp, int orient);

static ssize_t t2s_dp_edid_write(struct file *f, const char __user *ubuf,
				 size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	u8 edid[128];
	char kbuf[16];
	unsigned int sum = 0;
	int ret, i, block = 0;

	if (len && copy_from_user(kbuf, ubuf, min(len, sizeof(kbuf) - 1)))
		return -EFAULT;
	kbuf[min(len, sizeof(kbuf) - 1)] = 0;
	block = (int)simple_strtol(kbuf, NULL, 0);

	t2s_dp_mux_on(dp, -1);
	ret = t2s_dp_edid_read_block(dp, block, edid);
	if (ret) {
		dev_info(dp->dev, "EDID block%d read ret %d\n", block, ret);
		return ret;
	}
	for (i = 0; i < 128; i++)
		sum += edid[i];
	dev_info(dp->dev, "EDID block%d ok csum256=%u mfr=%02x%02x prod=%02x%02x serial=%08x ver=%d.%d ext=%d\n",
		 block, sum & 0xff, edid[8], edid[9], edid[10], edid[11],
		 edid[12] | (edid[13] << 8) | (edid[14] << 16) | (edid[15] << 24),
		 edid[18], edid[19], edid[126]);
	print_hex_dump(KERN_INFO, "t2s-dp EDID: ", DUMP_PREFIX_OFFSET, 16, 1,
		       edid, 128, false);
	return len;
}

static const struct file_operations t2s_dp_edid_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_edid_write,
};

/* ---- Link training (vendor displayport_full_link_training subset,
 * 2 lanes, pin D; rates tried HBR2 -> HBR -> RBR). ---- */
static const u8 t2s_phy_tune[4][4][5] = {
	{{0x23,0x10,0x42,0x82,0x00},{0x28,0x15,0x42,0x82,0x00},
	 {0x27,0x17,0x43,0x82,0x00},{0x2B,0x1B,0x43,0x83,0x30}},
	{{0x27,0x10,0x42,0x82,0x00},{0x2B,0x14,0x42,0x83,0x30},
	 {0x2B,0x18,0x43,0x83,0x30},{0x2B,0x18,0x43,0x83,0x30}},
	{{0x27,0x10,0x43,0x83,0x30},{0x2B,0x17,0x43,0x83,0x38},
	 {0x2B,0x17,0x43,0x83,0x38},{0x2B,0x17,0x43,0x83,0x38}},
	{{0x2B,0x10,0x43,0x83,0x30},{0x2B,0x10,0x43,0x83,0x30},
	 {0x2B,0x10,0x43,0x83,0x30},{0x2B,0x10,0x43,0x83,0x30}},
};

static void t2s_dp_phy_tune_lane(struct t2s_dp *dp, int lane, int amp, int pre)
{
	static const unsigned int base[] = { 0x810, 0x1010, 0x1810, 0x2010 };
	int i;

	if (amp > 3)
		amp = 3;
	if (pre > 3)
		pre = 3;
	for (i = 0; i < 5; i++)
		writel(t2s_phy_tune[amp][pre][i], dp->phy + base[lane] + i * 4);
}

/* Pin D voltage/preemphasis apply (vendor mapping). */
static void t2s_dp_apply_levels(struct t2s_dp *dp, u8 *volt, u8 *pre)
{
	int dir = dp->usb_dir ? gpiod_get_value(dp->usb_dir) : 0;

	if (dir < 0)
		dir = 0;
	if (!dir) {	/* dp_sw_sel=1: phy lanes 2,3 */
		t2s_dp_phy_tune_lane(dp, 2, volt[1], pre[1]);
		t2s_dp_phy_tune_lane(dp, 3, volt[0], pre[0]);
	} else {	/* phy lanes 0,1 */
		t2s_dp_phy_tune_lane(dp, 0, volt[0], pre[0]);
		t2s_dp_phy_tune_lane(dp, 1, volt[1], pre[1]);
	}
}

static int t2s_dp_dpcd_write(struct t2s_dp *dp, u32 addr, const u8 *data, u32 len)
{
	return t2s_dp_aux_xfer(dp, DP_AUX_DPCD_WRITE, addr, len, data, NULL,
			       false);
}

static int t2s_dp_dpcd_read(struct t2s_dp *dp, u32 addr, u8 *data, u32 len)
{
	return t2s_dp_aux_xfer(dp, DP_AUX_DPCD_READ, addr, len, NULL, data,
			       false);
}

static void t2s_dp_set_pattern(struct t2s_dp *dp, u32 pcs_val, u32 bypass)
{
	t2s_dp_rmw(dp, 0x3008, 0x07, 0);			/* quality pat off */
	t2s_dp_rmw(dp, 0x3000, 0x07 << 4, pcs_val << 4);	/* PCS pattern */
	t2s_dp_rmw(dp, 0x3000, BIT(0), bypass ? BIT(0) : 0);
}

/* --- combo PHY (gen2-v4) transplanted from vendor phy-exynos-usbdp-gen2-v4.c --- */
#define CLKRST_LINK_PCLK_SEL			(0x1 << 7)
#define EXYNOS_USBCON_CLKRST		(0x20)
#define EXYNOS_USBCON_COMBO_PMA_CTRL	(0x48)
#define EXYNOS_USBDP_CMN_REG0008    (0x0020)
#define EXYNOS_USBDP_CMN_REG00B8    (0x02E0)
#define EXYNOS_USBDP_CMN_REG00B9    (0x02E4)
#define EXYNOS_USBDP_CMN_REG01C0    (0x0700)
#define EXYNOS_USBDP_CMN_REG01CB    (0x072C)
#define EXYNOS_USBDP_CMN_REG01D2    (0x0748)
#define EXYNOS_USBDP_PCS_LEQ_HS_TX_COEF_MAP_0   (0x0410)
#define EXYNOS_USBDP_PCS_LEQ_LOCAL_COEF (0x040C)
#define EXYNOS_USBDP_PCS_PM_NS_VEC_PS1_N1   (0x010C)
#define EXYNOS_USBDP_PCS_PM_NS_VEC_PS2_N0   (0x0110)
#define EXYNOS_USBDP_PCS_PM_NS_VEC_PS3_N0   (0x0118)
#define EXYNOS_USBDP_PCS_PM_OUT_VEC_2   (0x014C)
#define EXYNOS_USBDP_PCS_PM_OUT_VEC_3   (0x0150)
#define EXYNOS_USBDP_PCS_PM_TIMEOUT_0   (0x0170)
#define EXYNOS_USBDP_PCS_PM_TIMEOUT_3   (0x017C)
#define EXYNOS_USBDP_PCS_RX_BACK_END_MODE_VEC   (0x030C)
#define EXYNOS_USBDP_PCS_RX_EBUF_PARAM  (0x0304)
#define EXYNOS_USBDP_PCS_RX_RX_CONTROL  (0x03F0)
#define EXYNOS_USBDP_PCS_RX_RX_CONTROL_DEBUG    (0x03F4)
#define EXYNOS_USBDP_TRSV_REG03C3   (0x0F0C)
#define EXYNOS_USBDP_TRSV_REG03CA   (0x0F28)
#define EXYNOS_USBDP_TRSV_REG03CB   (0x0F2C)
#define EXYNOS_USBDP_TRSV_REG03CC   (0x0F30)
#define EXYNOS_USBDP_TRSV_REG03CD   (0x0F34)
#define EXYNOS_USBDP_TRSV_REG03CE   (0x0F38)
#define EXYNOS_USBDP_TRSV_REG03CF   (0x0F3C)
#define EXYNOS_USBDP_TRSV_REG03D0   (0x0F40)
#define EXYNOS_USBDP_TRSV_REG03D1   (0x0F44)
#define EXYNOS_USBDP_TRSV_REG03D2   (0x0F48)
#define EXYNOS_USBDP_TRSV_REG03D3   (0x0F4C)
#define EXYNOS_USBDP_TRSV_REG03D7   (0x0F5C)
#define EXYNOS_USBDP_TRSV_REG0413   (0x104C)
#define EXYNOS_USBDP_TRSV_REG07C3   (0x1F0C)
#define EXYNOS_USBDP_TRSV_REG07CA   (0x1F28)
#define EXYNOS_USBDP_TRSV_REG07CB   (0x1F2C)
#define EXYNOS_USBDP_TRSV_REG07CC   (0x1F30)
#define EXYNOS_USBDP_TRSV_REG07CD   (0x1F34)
#define EXYNOS_USBDP_TRSV_REG07CE   (0x1F38)
#define EXYNOS_USBDP_TRSV_REG07CF   (0x1F3C)
#define EXYNOS_USBDP_TRSV_REG07D0   (0x1F40)
#define EXYNOS_USBDP_TRSV_REG07D1   (0x1F44)
#define EXYNOS_USBDP_TRSV_REG07D2   (0x1F48)
#define EXYNOS_USBDP_TRSV_REG07D3   (0x1F4C)
#define EXYNOS_USBDP_TRSV_REG07D7   (0x1F5C)
#define EXYNOS_USBDP_TRSV_REG0813   (0x204C)
#define PMA_APB_SW_RST				(0x1 << 0)
#define PMA_CMN_SW_RST				(0x1 << 2)
#define PMA_INIT_SW_RST				(0x1 << 1)
#define PMA_LCPLL_REF_CLK_SEL_MASK      (0x3 << 10)
#define PMA_LOW_PWR					(0x1 << 4)
#define PMA_REF_FREQ_SEL_SET(_x)			((_x & 0x3) << 8)
#define PMA_ROPLL_REF_CLK_SEL_MASK      (0x3 << 12)
#define PMA_TRSV_SW_RST				(0x1 << 3)
#define USBDP_BIT_MASK_1        0x00000001
#define USBDP_BIT_MASK_10       0x000003FF
#define USBDP_BIT_MASK_11       0x000007FF
#define USBDP_BIT_MASK_12       0x00000FFF
#define USBDP_BIT_MASK_13       0x00001FFF
#define USBDP_BIT_MASK_14       0x00003FFF
#define USBDP_BIT_MASK_15       0x00007FFF
#define USBDP_BIT_MASK_16       0x0000FFFF
#define USBDP_BIT_MASK_17       0x0001FFFF
#define USBDP_BIT_MASK_18       0x0003FFFF
#define USBDP_BIT_MASK_19       0x0007FFFF
#define USBDP_BIT_MASK_2        0x00000003
#define USBDP_BIT_MASK_20       0x000FFFFF
#define USBDP_BIT_MASK_21       0x001FFFFF
#define USBDP_BIT_MASK_22       0x003FFFFF
#define USBDP_BIT_MASK_23       0x007FFFFF
#define USBDP_BIT_MASK_24       0x00FFFFFF
#define USBDP_BIT_MASK_25       0x01FFFFFF
#define USBDP_BIT_MASK_26       0x03FFFFFF
#define USBDP_BIT_MASK_27       0x07FFFFFF
#define USBDP_BIT_MASK_28       0x0FFFFFFF
#define USBDP_BIT_MASK_29       0x1FFFFFFF
#define USBDP_BIT_MASK_3        0x00000007
#define USBDP_BIT_MASK_30       0x3FFFFFFF
#define USBDP_BIT_MASK_31       0x7FFFFFFF
#define USBDP_BIT_MASK_4        0x0000000F
#define USBDP_BIT_MASK_5        0x0000001F
#define USBDP_BIT_MASK_6        0x0000003F
#define USBDP_BIT_MASK_7        0x0000007F
#define USBDP_BIT_MASK_8        0x000000FF
#define USBDP_BIT_MASK_9        0x000001FF
#define USBDP_PCS_BIT_MASK_1        0x00000001
#define USBDP_PCS_BIT_MASK_10       0x000003FF
#define USBDP_PCS_BIT_MASK_11       0x000007FF
#define USBDP_PCS_BIT_MASK_12       0x00000FFF
#define USBDP_PCS_BIT_MASK_13       0x00001FFF
#define USBDP_PCS_BIT_MASK_14       0x00003FFF
#define USBDP_PCS_BIT_MASK_15       0x00007FFF
#define USBDP_PCS_BIT_MASK_16       0x0000FFFF
#define USBDP_PCS_BIT_MASK_17       0x0001FFFF
#define USBDP_PCS_BIT_MASK_18       0x0003FFFF
#define USBDP_PCS_BIT_MASK_19       0x0007FFFF
#define USBDP_PCS_BIT_MASK_2        0x00000003
#define USBDP_PCS_BIT_MASK_20       0x000FFFFF
#define USBDP_PCS_BIT_MASK_21       0x001FFFFF
#define USBDP_PCS_BIT_MASK_22       0x003FFFFF
#define USBDP_PCS_BIT_MASK_23       0x007FFFFF
#define USBDP_PCS_BIT_MASK_24       0x00FFFFFF
#define USBDP_PCS_BIT_MASK_25       0x01FFFFFF
#define USBDP_PCS_BIT_MASK_26       0x03FFFFFF
#define USBDP_PCS_BIT_MASK_27       0x07FFFFFF
#define USBDP_PCS_BIT_MASK_28       0x0FFFFFFF
#define USBDP_PCS_BIT_MASK_29       0x1FFFFFFF
#define USBDP_PCS_BIT_MASK_3        0x00000007
#define USBDP_PCS_BIT_MASK_30       0x3FFFFFFF
#define USBDP_PCS_BIT_MASK_31       0x7FFFFFFF
#define USBDP_PCS_BIT_MASK_4        0x0000000F
#define USBDP_PCS_BIT_MASK_5        0x0000001F
#define USBDP_PCS_BIT_MASK_6        0x0000003F
#define USBDP_PCS_BIT_MASK_7        0x0000007F
#define USBDP_PCS_BIT_MASK_8        0x000000FF
#define USBDP_PCS_BIT_MASK_9        0x000001FF
#define USBDP_BIT_MASK(_bw) USBDP_BIT_MASK_##_bw
#define USBDP_CMN_REG0008_AUX_EN_CLR        USBDP_REG_CLR(2, 1)
#define USBDP_CMN_REG0008_OVRD_AUX_EN_CLR       USBDP_REG_CLR(3, 1)
#define USBDP_CMN_REG0008_OVRD_AUX_EN_SET(_x)   USBDP_REG_SET(_x, 3, 1)
#define USBDP_CMN_REG00B8_LANE_MUX_SEL_DP_CLR       USBDP_REG_CLR(0, 4)
#define USBDP_CMN_REG00B8_LANE_MUX_SEL_DP_SET(_x)   USBDP_REG_SET(_x, 0, 4)
#define USBDP_CMN_REG00B9_DP_LANE_EN_CLR        USBDP_REG_CLR(0, 4)
#define USBDP_CMN_REG01C0_ANA_LCPLL_AFC_DONE_MSK        USBDP_REG_MSK(6, 1)
#define USBDP_CMN_REG01C0_ANA_LCPLL_LOCK_DONE_MSK       USBDP_REG_MSK(7, 1)
#define USBDP_CMN_REG01CB_LN0_MON_RX_OC_INIT_VGA_CODE_GET(_R)   USBDP_REG_GET(_R, 0, 8)
#define USBDP_CMN_REG01D2_LN2_MON_RX_OC_INIT_VGA_CODE_GET(_R)   USBDP_REG_GET(_R, 0, 8)
#define USBDP_PCS_BIT_MASK(_bw) USBDP_PCS_BIT_MASK_##_bw
#define USBDP_PCS_LEQ_HS_TX_COEF_MAP_0_LEVEL_CLR        USBDP_PCS_REG_CLR(0, 18)
#define USBDP_PCS_LEQ_HS_TX_COEF_MAP_0_LEVEL_SET(_x)    USBDP_PCS_REG_SET(_x, 0, 18)
#define USBDP_PCS_LEQ_LOCAL_COEF_PMA_CENTER_COEF_CLR        USBDP_PCS_REG_CLR(16, 6)
#define USBDP_PCS_LEQ_LOCAL_COEF_PMA_CENTER_COEF_SET(_x)    USBDP_PCS_REG_SET(_x, 16, 6)
#define USBDP_PCS_PM_OUT_VEC_2_B4_DYNAMIC_CLR       USBDP_PCS_REG_CLR(9, 1)
#define USBDP_PCS_PM_OUT_VEC_2_B4_SEL_OUT_SET(_x)   USBDP_PCS_REG_SET(_x, 8, 1)
#define USBDP_PCS_PM_OUT_VEC_3_B2_SEL_OUT_CLR       USBDP_PCS_REG_CLR(4, 1)
#define USBDP_PCS_PM_OUT_VEC_3_B2_SEL_OUT_SET(_x)   USBDP_PCS_REG_SET(_x, 4, 1)
#define USBDP_PCS_PM_OUT_VEC_3_B7_DYNAMIC_CLR       USBDP_PCS_REG_CLR(15, 1)
#define USBDP_PCS_PM_OUT_VEC_3_B7_SEL_OUT_SET(_x)   USBDP_PCS_REG_SET(_x, 14, 1)
#define USBDP_PCS_REG_CLR(_pos, _B)     ~(USBDP_PCS_REG_MSK(_pos, _B))
#define USBDP_PCS_REG_MSK(_pos, _B)     (USBDP_PCS_BIT_MASK(_B) << _pos)
#define USBDP_PCS_REG_SET(_val, _pos, _B)   ((_val & USBDP_PCS_BIT_MASK(_B)) << _pos)
#define USBDP_PCS_RX_BACK_END_MODE_VEC_DISABLE_DATA_MASK_CLR        USBDP_PCS_REG_CLR(0, 1)
#define USBDP_PCS_RX_EBUF_PARAM_SKP_REMOVE_TH_EMPTY_MODE_CLR        USBDP_PCS_REG_CLR(24, 6)
#define USBDP_PCS_RX_EBUF_PARAM_SKP_REMOVE_TH_EMPTY_MODE_SET(_x)    USBDP_PCS_REG_SET(_x, 24, 6)
#define USBDP_PCS_RX_RX_CONTROL_DEBUG_EN_TS_CHECK_CLR       USBDP_PCS_REG_CLR(5, 1)
#define USBDP_PCS_RX_RX_CONTROL_DEBUG_EN_TS_CHECK_SET(_x)   USBDP_PCS_REG_SET(_x, 5, 1)
#define USBDP_PCS_RX_RX_CONTROL_DEBUG_NUM_COM_FOUND_CLR     USBDP_PCS_REG_CLR(0, 4)
#define USBDP_PCS_RX_RX_CONTROL_DEBUG_NUM_COM_FOUND_SET(_x) USBDP_PCS_REG_SET(_x, 0, 4)
#define USBDP_PCS_RX_RX_CONTROL_EN_BLOCK_ALIGNER_TYPE_B_CLR     USBDP_PCS_REG_CLR(22, 1)
#define USBDP_PCS_RX_RX_CONTROL_EN_BLOCK_ALIGNER_TYPE_B_SET(_x) USBDP_PCS_REG_SET(_x, 22, 1)
#define USBDP_REG_CLR(_pos, _B)     ~(USBDP_REG_MSK(_pos, _B))
#define USBDP_REG_GET(_reg, _pos, _B)   ((_reg & (USBDP_REG_MSK(_pos, _B))) >> _pos)
#define USBDP_REG_MSK(_pos, _B)     (USBDP_BIT_MASK(_B) << _pos)
#define USBDP_REG_SET(_val, _pos, _B)   ((_val & USBDP_BIT_MASK(_B)) << _pos)
#define USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_AFC_DONE_MSK      USBDP_REG_MSK(3, 1)
#define USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_CAL_DONE_MSK      USBDP_REG_MSK(2, 1)
#define USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_FLD_PLL_MODE_DONE_MSK     USBDP_REG_MSK(1, 1)
#define USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_LOCK_DONE_MSK     USBDP_REG_MSK(0, 1)
#define USBDP_TRSV_REG03CA_LN0_MON_RX_OC_DFE_ADDER_EVEN_GET(_R) USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03CB_LN0_MON_RX_OC_DFE_ADDER_ODD_GET(_R)  USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03CC_LN0_MON_RX_OC_DFE_DAC_ADDER_EVEN_GET(_R) USBDP_REG_GET(_R, 3, 3)
#define USBDP_TRSV_REG03CC_LN0_MON_RX_OC_DFE_DAC_ADDER_ODD_GET(_R)  USBDP_REG_GET(_R, 0, 3)
#define USBDP_TRSV_REG03CD_LN0_MON_RX_OC_DFE_SA_EDGE_EVEN_GET(_R)   USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03CE_LN0_MON_RX_OC_DFE_SA_EDGE_ODD_GET(_R)    USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03CF_LN0_MON_RX_OC_DFE_DAC_EDGE_EVEN_GET(_R)  USBDP_REG_GET(_R, 0, 3)
#define USBDP_TRSV_REG03CF_LN0_MON_RX_OC_DFE_DAC_EDGE_ODD_GET(_R)   USBDP_REG_GET(_R, 3, 3)
#define USBDP_TRSV_REG03D0_LN0_MON_RX_OC_DFE_SA_ERR_EVEN_GET(_R)    USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03D1_LN0_MON_RX_OC_DFE_SA_ERR_ODD_GET(_R) USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03D2_LN0_MON_RX_OC_DFE_DAC_ERR_EVEN_GET(_R)   USBDP_REG_GET(_R, 3, 3)
#define USBDP_TRSV_REG03D2_LN0_MON_RX_OC_DFE_DAC_ERR_ODD_GET(_R)    USBDP_REG_GET(_R, 0, 3)
#define USBDP_TRSV_REG03D3_LN0_MON_RX_OC_CTLE_GET(_R)   USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG03D7_LN0_MON_RX_OC_FAIL__7_0_GET(_R)  USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_COMP_EN_CLR      USBDP_REG_CLR(7, 1)
#define USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_COMP_EN_SET(_x)  USBDP_REG_SET(_x, 7, 1)
#define USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_EN_CLR       USBDP_REG_CLR(5, 1)
#define USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_EN_SET(_x)   USBDP_REG_SET(_x, 5, 1)
#define USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_AFC_DONE_MSK      USBDP_REG_MSK(3, 1)
#define USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_CAL_DONE_MSK      USBDP_REG_MSK(2, 1)
#define USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_FLD_PLL_MODE_DONE_MSK     USBDP_REG_MSK(1, 1)
#define USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_LOCK_DONE_MSK     USBDP_REG_MSK(0, 1)
#define USBDP_TRSV_REG07CA_LN2_MON_RX_OC_DFE_ADDER_EVEN_GET(_R) USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07CB_LN2_MON_RX_OC_DFE_ADDER_ODD_GET(_R)  USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07CC_LN2_MON_RX_OC_DFE_DAC_ADDER_EVEN_GET(_R) USBDP_REG_GET(_R, 3, 3)
#define USBDP_TRSV_REG07CC_LN2_MON_RX_OC_DFE_DAC_ADDER_ODD_GET(_R)  USBDP_REG_GET(_R, 0, 3)
#define USBDP_TRSV_REG07CD_LN2_MON_RX_OC_DFE_SA_EDGE_EVEN_GET(_R)   USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07CE_LN2_MON_RX_OC_DFE_SA_EDGE_ODD_GET(_R)    USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07CF_LN2_MON_RX_OC_DFE_DAC_EDGE_EVEN_GET(_R)  USBDP_REG_GET(_R, 0, 3)
#define USBDP_TRSV_REG07CF_LN2_MON_RX_OC_DFE_DAC_EDGE_ODD_GET(_R)   USBDP_REG_GET(_R, 3, 3)
#define USBDP_TRSV_REG07D0_LN2_MON_RX_OC_DFE_SA_ERR_EVEN_GET(_R)    USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07D1_LN2_MON_RX_OC_DFE_SA_ERR_ODD_GET(_R) USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07D2_LN2_MON_RX_OC_DFE_DAC_ERR_EVEN_GET(_R)   USBDP_REG_GET(_R, 3, 3)
#define USBDP_TRSV_REG07D2_LN2_MON_RX_OC_DFE_DAC_ERR_ODD_GET(_R)    USBDP_REG_GET(_R, 0, 3)
#define USBDP_TRSV_REG07D3_LN2_MON_RX_OC_CTLE_GET(_R)   USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG07D7_LN2_MON_RX_OC_FAIL__7_0_GET(_R)  USBDP_REG_GET(_R, 0, 8)
#define USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_COMP_EN_CLR      USBDP_REG_CLR(7, 1)
#define USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_COMP_EN_SET(_x)  USBDP_REG_SET(_x, 7, 1)
#define USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_EN_CLR       USBDP_REG_CLR(5, 1)
#define USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_EN_SET(_x)   USBDP_REG_SET(_x, 5, 1)

static void t2s_dp_ctrl_pma_ready(struct t2s_dp *dp)
{
	if (!dp->combo_ctrl)
		return;
	void __iomem *regs_base = dp->combo_ctrl;
	u32 reg;

	/* link pipe_clock selection to pclk of PMA */
	reg = readl(regs_base + EXYNOS_USBCON_CLKRST);
	reg |= CLKRST_LINK_PCLK_SEL;
	writel(reg, regs_base + EXYNOS_USBCON_CLKRST);

	reg = readl(regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
	reg |= PMA_REF_FREQ_SEL_SET(1);
	/* SFR reset */
	reg |= PMA_LOW_PWR;
	reg |= PMA_APB_SW_RST;
	/* reference clock 26MHz path from XTAL */
	reg &= ~PMA_ROPLL_REF_CLK_SEL_MASK;
	reg &= ~PMA_LCPLL_REF_CLK_SEL_MASK;
	/* PMA_POWER_OFF */
	reg |= PMA_TRSV_SW_RST;
	reg |= PMA_CMN_SW_RST;
	reg |= PMA_INIT_SW_RST;
	writel(reg, regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
	dev_info(dp->dev, "pma_ready: assert written\n");

	/* Vendor uses udelay(1); on our clock tree the APB reset needs
	 * longer to release or the following readl stalls. */
	msleep(2);

	reg = readl(regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
	dev_info(dp->dev, "pma_ready: readback 0x%x\n", reg);
	reg &= ~PMA_LOW_PWR;
	writel(reg, regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
	dev_info(dp->dev, "pma_ready: low_pwr cleared\n");

	/* APB enable */
	reg = readl(regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
	reg &= ~PMA_APB_SW_RST;
	writel(reg, regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
}

static void t2s_dp_ctrl_pma_rst_release(struct t2s_dp *dp)
{
	if (!dp->combo_ctrl)
		return;
	void __iomem *regs_base = dp->combo_ctrl;
	u32 reg;

	/* Reset release from port */
	reg = readl(regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
	reg &= ~PMA_TRSV_SW_RST;
	reg &= ~PMA_CMN_SW_RST;
	reg &= ~PMA_INIT_SW_RST;
	writel(reg, regs_base + EXYNOS_USBCON_COMBO_PMA_CTRL);
}

static void t2s_dp_aux_force_off(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;
	u32 reg;

	reg = readl(regs_base + EXYNOS_USBDP_CMN_REG0008);
	reg &= USBDP_CMN_REG0008_OVRD_AUX_EN_CLR;
	reg |= USBDP_CMN_REG0008_OVRD_AUX_EN_SET(1);
	reg &= USBDP_CMN_REG0008_AUX_EN_CLR;
	writel(reg, regs_base + EXYNOS_USBDP_CMN_REG0008);
}

static inline void t2s_dp_pma_default_sfr_update(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;

	/* 190627: CDR data mode exit GEN1 ON / GEN2 OFF */
	writel(0xff, regs_base + 0x0c8c);
	writel(0xff, regs_base + 0x1c8c);
	writel(0x7d, regs_base + 0x0c9c);
	writel(0x7d, regs_base + 0x1c9c);

	/* 190708: Setting for improvement of EDS distribution */
	writel(0x06, regs_base + 0x0e7c);
	writel(0x00, regs_base + 0x09e0);
	writel(0x36, regs_base + 0x09e4);
	writel(0x06, regs_base + 0x1e7c);
	writel(0x00, regs_base + 0x19e0);
	writel(0x36, regs_base + 0x19e4);

	/* 190707: Improve LVCC */
	writel(0x30, regs_base + 0x08f0);
	writel(0x30, regs_base + 0x18f0);

	/* 190820: LFPS RX VIH shmoo hole */
	writel(0x0c, regs_base + 0x0a08);
	writel(0x0c, regs_base + 0x1a08);

	/* 190820: Remove unrelated option for v4 phy */
	writel(0x05, regs_base + 0x0a0c);
	writel(0x05, regs_base + 0x1a0c);

	/* 191128: Change Vth of RCV_DET because of TD 7.40 Polling Retry Test */
	writel(0x05, regs_base + 0x104c);
	writel(0x05, regs_base + 0x204c);

	/* reduce Ux Exit time, Recovery.Active(TS1) n x REFCLK_PERIOD(38.4ns)
	    0x0CA8  0x00    ln0_rx_valid_rstn_delay_rise_sp__15_8=0
	    0x0CAC  0x04    ln0_rx_valid_rstn_delay_rise_sp__7_0=4
	    0x1CA8  0x00    ln2_rx_valid_rstn_delay_rise_sp__15_8=0
	    0x1CAC  0x04    ln2_rx_valid_rstn_delay_rise_sp__7_0=4
	    0x0CB8  0x00    ln0_rx_valid_rstn_delay_rise_ssp__15_8=0
	    0x0CBC  0x04    ln0_rx_valid_rstn_delay_rise_ssp__7_0=4
	    0x1CB8  0x00    ln2_rx_valid_rstn_delay_rise_ssp__15_8=0
	    0x1CBC  0x04    ln2_rx_valid_rstn_delay_rise_ssp__7_0=4
	*/

	/* Gen1 */
	writel(0x00, regs_base + 0x0ca8);
	writel(0x04, regs_base + 0x0cac);
	writel(0x00, regs_base + 0x1ca8);
	writel(0x04, regs_base + 0x1cac);
	/* Gen2 */
	writel(0x00, regs_base + 0x0cb8);
	writel(0x04, regs_base + 0x0cbc);
	writel(0x00, regs_base + 0x1cb8);
	writel(0x04, regs_base + 0x1cbc);

	/* CDR Lock Delay for JTOL Link Training */
	writel(0x03, regs_base + 0x0320);
	writel(0x23, regs_base + 0x0324);

	/* common reset for 4lane tx */
	writel(0x63, regs_base + 0x0858);
	writel(0x63, regs_base + 0x1058);
	writel(0x63, regs_base + 0x1858);
	writel(0x63, regs_base + 0x2058);
	writel(0x00, regs_base + 0x0894);
	writel(0x00, regs_base + 0x0A1C);
	writel(0x00, regs_base + 0x1094);
	writel(0x00, regs_base + 0x1A1C);
	writel(0x00, regs_base + 0x2094);

	/*
	* Change rx rterm to 90 ohm
	*/
	writel(0xA0, regs_base + 0x0BB4);
	writel(0xA0, regs_base + 0x1BB4);

	/*
	* added setting
	*/
	writel(0x10, regs_base + 0x0A08);
	writel(0x10, regs_base + 0x1A08);
	writel(0x04, regs_base + 0x0E08);
	writel(0x04, regs_base + 0x1E08);

	/*
	* added RX JTOL Performance improved
	*/
	writel(0x07, regs_base + 0x090C);
	writel(0x07, regs_base + 0x190C);
	writel(0x2F, regs_base + 0x08FC);
	writel(0x2F, regs_base + 0x18FC);
	writel(0x20, regs_base + 0x0908);
	writel(0x20, regs_base + 0x1908);
	writel(0x01, regs_base + 0x08D8);
	writel(0x01, regs_base + 0x18D8);
	writel(0x3F, regs_base + 0x08CC);
	writel(0x3F, regs_base + 0x18CC);
	writel(0x01, regs_base + 0x0AE0);
	writel(0x01, regs_base + 0x1AE0);
	writel(0x80, regs_base + 0x0AE4);
	writel(0x80, regs_base + 0x1AE4);
	/* change cdr_fbb_cp_ctrl_ssp[5:3] --> 7 */
	writel(0x3C, regs_base + 0x0E0C);
	writel(0x3C, regs_base + 0x1E0C);
	/* change cdr_fbb_fine_ctrl_ssp[5:0] --> 20 */
	writel(0x14, regs_base + 0x0EBC);
	writel(0x14, regs_base + 0x1EBC);

	writel(0x33, regs_base + 0x0E80);
	writel(0x33, regs_base + 0x1E80);
	/* change peq_zero[3:2] */
	writel(0x2E, regs_base + 0x0968);
	writel(0x2E, regs_base + 0x1968);
	/* chagne vcm_i[2:0] */
	writel(0x22, regs_base + 0x0954);
	writel(0x22, regs_base + 0x1954);
	/* chagne sadd_rl_ctrl[6] */
	writel(0x20, regs_base + 0x09F0);
	writel(0x20, regs_base + 0x19F0);
	/* chagne rx_ctle_hf_rl_ctrl_ssp[2:0] */
	writel(0x1D, regs_base + 0x091C);
	writel(0x1D, regs_base + 0x191C);
	/* chagne rx_ctle_hf_i_ctrl_ssp[2:0] */
	writel(0x0C, regs_base + 0x0928);
	writel(0x0C, regs_base + 0x1928);
	/* chagne rx_sslms_hf_bin_ssp[4:0] */
	writel(0x2B, regs_base + 0x0DEC);
	writel(0x2B, regs_base + 0x1DEC);
	/* chagne rx_sslms_mf_bin_ssp[4:0] */
	writel(0x24, regs_base + 0x0DF0);
	writel(0x24, regs_base + 0x1DF0);
	/* change rx_hf_cs_ctrl[7:6] */
	writel(0x7F, regs_base + 0x0934);
	writel(0x7F, regs_base + 0x1934);
	/* change rx_vga_rl_ctrl[5:3] */
	writel(0x32, regs_base + 0x0948);
	writel(0x32, regs_base + 0x1948);
	/* change rx_vga_i_ctrl[5:3] */
	writel(0x38, regs_base + 0x093C);
	writel(0x38, regs_base + 0x193C);
	/* change vga_bin_ssp[5:1] */
	writel(0x00, regs_base + 0x0DF4);
	writel(0x00, regs_base + 0x1DF4);
	/* change madd_rl_cont_ssp[2:0] */
	writel(0x35, regs_base + 0x09E4);
	writel(0x35, regs_base + 0x19E4);
	/* change madd_pbias_ctrl_ssp[5:4] */
	writel(0xE7, regs_base + 0x0E04);
	writel(0xE7, regs_base + 0x1E04);
	/* rx_cdr_afc_vci_sel[3:1] 583mV -> 544mV */
	writel(0x0A, regs_base + 0x08E8);
	writel(0x0A, regs_base + 0x18E8);
}




static inline void t2s_dp_pma_lane_mux_sel(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;
	u32 reg;

	/* Lane configuration */
	reg = readl(regs_base + EXYNOS_USBDP_CMN_REG00B8);
	reg &= USBDP_CMN_REG00B8_LANE_MUX_SEL_DP_CLR;

	if (0 == 0) {
		reg |= USBDP_CMN_REG00B8_LANE_MUX_SEL_DP_SET(0xc);
	} else {
		reg |= USBDP_CMN_REG00B8_LANE_MUX_SEL_DP_SET(0x3);
	}
	writel(reg, regs_base + EXYNOS_USBDP_CMN_REG00B8);

	/*
	ln1_tx_rxd_en = 0
	ln3_tx_rxd_en = 0
	*/
	if (0 == 0) {
		/* ln3_tx_rxd_en = 0 */
		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG0413);
		reg &= USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_COMP_EN_CLR;
		reg &= USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_EN_CLR;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_REG0413);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG0813);
		reg &= USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_COMP_EN_CLR;
		reg |= USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_COMP_EN_SET(1);
		reg &= USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_EN_CLR;
		reg |= USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_EN_SET(1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_REG0813);
	} else {
		/* ln1_tx_rxd_en = 0 */
		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG0413);
		reg &= USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_COMP_EN_CLR;
		reg |= USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_COMP_EN_SET(1);
		reg &= USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_EN_CLR;
		reg |= USBDP_TRSV_REG0413_OVRD_LN1_TX_RXD_EN_SET(1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_REG0413);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG0813);
		reg &= USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_COMP_EN_CLR;
		reg &= USBDP_TRSV_REG0813_OVRD_LN3_TX_RXD_EN_CLR;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_REG0813);

	}
	/* dp_lane_en = 0  */
	reg = readl(regs_base + EXYNOS_USBDP_CMN_REG00B9);
	reg &= USBDP_CMN_REG00B9_DP_LANE_EN_CLR;
	writel(reg, regs_base + EXYNOS_USBDP_CMN_REG00B9);
}

static int t2s_dp_pma_check_offset(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;
	u32 reg;
	u32 code = 0;

	if (0 == 0) {
		/*
		0x0F28  ln0_mon_rx_oc_dfe_adder_even
		0x0F2C  ln0_mon_rx_oc_dfe_adder_odd
		0x0F30  ln0_mon_rx_oc_dfe_dac_adder_even
		        ln0_mon_rx_oc_dfe_dac_adder_odd
		0x0F34  ln0_mon_rx_oc_dfe_sa_edge_even
		0x0F38  ln0_mon_rx_oc_dfe_sa_edge_odd
		0x0F3C  ln0_mon_rx_oc_dfe_dac_edge_odd
		        ln0_mon_rx_oc_dfe_dac_edge_even
		0x0F40  ln0_mon_rx_oc_dfe_sa_err_even
		0x0F44  ln0_mon_rx_oc_dfe_sa_err_odd
		0x0F48  ln0_mon_rx_oc_dfe_dac_err_even
		        ln0_mon_rx_oc_dfe_dac_err_odd
		0x0F4C  ln0_mon_rx_oc_ctle
		0x072C  ln0_mon_rx_oc_init_vga_code
		0x0730  ln0_mon_rx_oc_init_dac_vga_code
		 */
		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03CA);
		code = USBDP_TRSV_REG03CA_LN0_MON_RX_OC_DFE_ADDER_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03CB);
		code = USBDP_TRSV_REG03CB_LN0_MON_RX_OC_DFE_ADDER_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03CC);
		code = USBDP_TRSV_REG03CC_LN0_MON_RX_OC_DFE_DAC_ADDER_EVEN_GET(reg);
		code = USBDP_TRSV_REG03CC_LN0_MON_RX_OC_DFE_DAC_ADDER_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03CD);
		code = USBDP_TRSV_REG03CD_LN0_MON_RX_OC_DFE_SA_EDGE_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03CE);
		code = USBDP_TRSV_REG03CE_LN0_MON_RX_OC_DFE_SA_EDGE_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03CF);
		code = USBDP_TRSV_REG03CF_LN0_MON_RX_OC_DFE_DAC_EDGE_ODD_GET(reg);
		code = USBDP_TRSV_REG03CF_LN0_MON_RX_OC_DFE_DAC_EDGE_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03D0);
		code = USBDP_TRSV_REG03D0_LN0_MON_RX_OC_DFE_SA_ERR_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03D1);
		code = USBDP_TRSV_REG03D1_LN0_MON_RX_OC_DFE_SA_ERR_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03D2);
		code = USBDP_TRSV_REG03D2_LN0_MON_RX_OC_DFE_DAC_ERR_EVEN_GET(reg);
		code = USBDP_TRSV_REG03D2_LN0_MON_RX_OC_DFE_DAC_ERR_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03D3);
		code = USBDP_TRSV_REG03D3_LN0_MON_RX_OC_CTLE_GET(reg);

		/*
		0x0F5C  ln0_mon_rx_oc_fail__7_0
		 */
		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03D7);
		code = USBDP_TRSV_REG03D7_LN0_MON_RX_OC_FAIL__7_0_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_CMN_REG01CB);
		code = USBDP_CMN_REG01CB_LN0_MON_RX_OC_INIT_VGA_CODE_GET(reg);

	} else {
		/*
		0x0748  ln2_mon_rx_oc_init_vga_code
		0x074C  ln2_mon_rx_oc_init_dac_vga_code
		0x1F28  ln2_mon_rx_oc_dfe_adder_even
		0x1F2C  ln2_mon_rx_oc_dfe_adder_odd
		0x1F30  ln2_mon_rx_oc_dfe_dac_adder_even
		        ln2_mon_rx_oc_dfe_dac_adder_odd
		0x1F34  ln2_mon_rx_oc_dfe_sa_edge_even
		0x1F38  ln2_mon_rx_oc_dfe_sa_edge_odd
		0x1F3C  ln2_mon_rx_oc_dfe_dac_edge_odd
		        ln2_mon_rx_oc_dfe_dac_edge_even
		0x1F40  ln2_mon_rx_oc_dfe_sa_err_even
		0x1F44  ln2_mon_rx_oc_dfe_sa_err_odd
		0x1F48  ln2_mon_rx_oc_dfe_dac_err_even
		        ln2_mon_rx_oc_dfe_dac_err_odd
		0x1F4C  ln2_mon_rx_oc_ctle
		 */
		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07CA);
		code = USBDP_TRSV_REG07CA_LN2_MON_RX_OC_DFE_ADDER_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07CB);
		code = USBDP_TRSV_REG07CB_LN2_MON_RX_OC_DFE_ADDER_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07CC);
		code = USBDP_TRSV_REG07CC_LN2_MON_RX_OC_DFE_DAC_ADDER_EVEN_GET(reg);
		code = USBDP_TRSV_REG07CC_LN2_MON_RX_OC_DFE_DAC_ADDER_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07CD);
		code = USBDP_TRSV_REG07CD_LN2_MON_RX_OC_DFE_SA_EDGE_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07CE);
		code = USBDP_TRSV_REG07CE_LN2_MON_RX_OC_DFE_SA_EDGE_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07CF);
		code = USBDP_TRSV_REG07CF_LN2_MON_RX_OC_DFE_DAC_EDGE_ODD_GET(reg);
		code = USBDP_TRSV_REG07CF_LN2_MON_RX_OC_DFE_DAC_EDGE_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07D0);
		code = USBDP_TRSV_REG07D0_LN2_MON_RX_OC_DFE_SA_ERR_EVEN_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07D1);
		code = USBDP_TRSV_REG07D1_LN2_MON_RX_OC_DFE_SA_ERR_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07D2);
		code = USBDP_TRSV_REG07D2_LN2_MON_RX_OC_DFE_DAC_ERR_EVEN_GET(reg);
		code = USBDP_TRSV_REG07D2_LN2_MON_RX_OC_DFE_DAC_ERR_ODD_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07D3);
		code = USBDP_TRSV_REG07D3_LN2_MON_RX_OC_CTLE_GET(reg);

		/*
		0x1F5C  ln2_mon_rx_oc_fail__7_0
		 */
		reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07D7);
		code = USBDP_TRSV_REG07D7_LN2_MON_RX_OC_FAIL__7_0_GET(reg);

		reg = readl(regs_base + EXYNOS_USBDP_CMN_REG01D2);
		code = USBDP_CMN_REG01D2_LN2_MON_RX_OC_INIT_VGA_CODE_GET(reg);

	}

	if (code)
		return -1;
	else
		return 0;
}
static int t2s_dp_check_pll_lock(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;
	u32 reg;
	u32 cnt;

	for (cnt = 1000; cnt != 0; cnt--) {
		reg = readl(regs_base + EXYNOS_USBDP_CMN_REG01C0);
		if ((reg & (USBDP_CMN_REG01C0_ANA_LCPLL_LOCK_DONE_MSK
		            | USBDP_CMN_REG01C0_ANA_LCPLL_AFC_DONE_MSK))) {
			break;
		}
		udelay(1);
	}

	if (!cnt) {
		return -1;
	}

	return 0;
}

static int t2s_dp_check_cdr_lock(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;
	u32 reg;
	u32 cnt;

	if (0 == 0) {
		for (cnt = 1000; cnt != 0; cnt--) {
			reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG03C3);
			if ((reg & (USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_LOCK_DONE_MSK
			            | USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_FLD_PLL_MODE_DONE_MSK
			            | USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_CAL_DONE_MSK
			            | USBDP_TRSV_REG03C3_LN0_MON_RX_CDR_AFC_DONE_MSK))) {
				break;
			}
			udelay(1);
		}
	} else {
		for (cnt = 1000; cnt != 0; cnt--) {
			reg = readl(regs_base + EXYNOS_USBDP_TRSV_REG07C3);
			if ((reg & (USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_LOCK_DONE_MSK
			            | USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_FLD_PLL_MODE_DONE_MSK
			            | USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_CAL_DONE_MSK
			            | USBDP_TRSV_REG07C3_LN2_MON_RX_CDR_AFC_DONE_MSK))) {
				break;
			}
			udelay(1);
		}
	}

	if (!cnt) {
		return -2;
	}

	return 0;
}


static void t2s_dp_combo_enable(struct t2s_dp *dp)
{
	int ret;

	t2s_dp_ctrl_pma_ready(dp);
	t2s_dp_aux_force_off(dp);
	t2s_dp_pma_default_sfr_update(dp);
	t2s_dp_pma_lane_mux_sel(dp);
	t2s_dp_ctrl_pma_rst_release(dp);
	ret = t2s_dp_check_pll_lock(dp);
	dev_info(dp->dev, "v4 combo: LCPLL lock ret %d\n", ret);
	/* check_cdr_lock/check_offset skipped: their polling reads on
	 * RX monitor regs stall the bus in our boot state (hangs). */
}

static int t2s_dp_train(struct t2s_dp *dp)
{
	u8 caps[6], st[3], adj[2], laneset[2];
	u8 volt[2] = {0, 0}, pre[2] = {0, 0};
	u8 rate_code, dpcd_rate;
	int lanes, enh, tps4, interval, ret, i, total;

	t2s_dp_release_isolation(dp);
	ret = t2s_dp_dpcd_read(dp, 0x00000, caps, sizeof(caps));
	if (ret)
		return ret;
	dev_info(dp->dev, "train: caps rate=0x%02x lanes_b2=0x%02x b3=0x%02x\n",
		 caps[1], caps[2], caps[3]);
	lanes = caps[2] & 0x1f;
	if (lanes > 2)
		lanes = 2;	/* pin D max 2 (vendor) */
	enh = !!(caps[2] & 0x80);
	tps4 = !!(caps[3] & 0x80);
	ret = t2s_dp_dpcd_read(dp, 0x0000e, &caps[0], 1);
	interval = ret ? 0 : (caps[0] & 0x7f);
	dev_info(dp->dev, "train: lanes=%d enh=%d tps4=%d aux_interval=%d\n",
		 lanes, enh, tps4, interval);
	if (!lanes)
		return -ENODEV;

	/* rate code: 2=HBR2(0x14) 1=HBR(0x0a) 0=RBR(0x06) */
	rate_code = 2;
	if (caps[1] < 0x14)
		rate_code = (caps[1] >= 0x0a) ? 1 : 0;
	if (caps[1] == 0x06)
		rate_code = 0;

	/* combo PHY bring-up is manual via combo_step (bisecting hang) */
	ret = t2s_dp_check_pll_lock(dp);
	dev_info(dp->dev, "pre-train LCPLL lock ret %d\n", ret);

	for (;;) {
		dpcd_rate = rate_code == 2 ? 0x14 : rate_code == 1 ? 0x0a : 0x06;
		total = 0;

		/* Vendor sequence: phy_reset(1) -> init_setting ->
		 * set_link_bw -> mode_setting -> lane_count ->
		 * sleep 60us -> phy_reset(0). */
		if (dp->phy) {
			t2s_phy_rmw(dp, 0x2f4, 0x3, 0x0);	/* assert resets */
			udelay(2);
		}
		t2s_dp_phy_setting(dp);
		t2s_phy_rmw(dp, 0x2E4, 0x30, rate_code << 4);	/* CMN00B9 bw */
		t2s_dp_phy_mode_setting(dp);
		writel(lanes, dp->ctrl + 0x10);			/* lane count */
		if (enh)
			t2s_dp_rmw(dp, 0x5000, BIT(5), BIT(5));	/* SST1 enh mode */
		usleep_range(60, 70);
		if (dp->phy)
			t2s_phy_rmw(dp, 0x2f4, 0x3, 0x3);	/* deassert resets */
		laneset[0] = dpcd_rate;
		laneset[1] = lanes | (enh ? 0x80 : 0);
		ret = t2s_dp_dpcd_write(dp, 0x00100, laneset, 2);
		if (ret)
			return ret;
		/* wait PLL lock (ctrl 0x2c bit4), max ~100ms */
		for (i = 0; i < 1000 && !(readl(dp->ctrl + 0x2c) & (1 << 4)); i++)
			usleep_range(100, 110);
		t2s_dp_rmw(dp, 0x08, BIT(5), BIT(5));	/* TXCLK_SEL */
		dev_info(dp->dev, "train: rate_code=%d dpcd=0x%02x pll_lock=%d\n",
			 rate_code, dpcd_rate,
			 !!(readl(dp->ctrl + 0x2c) & (1 << 4)));

		/* TPS1 + clock recovery loop */
		t2s_dp_set_pattern(dp, 1, 1);
		laneset[0] = 0x21;
		ret = t2s_dp_dpcd_write(dp, 0x00102, laneset, 1);
		if (ret)
			return ret;
		memset(volt, 0, sizeof(volt));
		memset(pre, 0, sizeof(pre));
		for (;;) {
			u8 mr[2];

			t2s_dp_apply_levels(dp, volt, pre);
			for (i = 0; i < 2; i++) {
				mr[i] = 0;
				if (volt[i] >= 3)
					mr[i] |= BIT(2);
				if (pre[i] >= 3)
					mr[i] |= BIT(5);
				laneset[i] = (pre[i] << 3) | volt[i] | mr[i];
			}
			ret = t2s_dp_dpcd_write(dp, 0x00103, laneset, 2);
			if (ret)
				return ret;
			if (interval)
				msleep(interval * 4);
			else
				usleep_range(400, 500);
			ret = t2s_dp_dpcd_read(dp, 0x00202, st, 2);
			if (ret)
				return ret;
			if ((st[0] & 0x11) == 0x11)	/* CR done both lanes */
				break;
			if (volt[0] >= 3 && volt[1] >= 3 && ++total >= 1)
				break;	/* give up at this rate */
			ret = t2s_dp_dpcd_read(dp, 0x00206, adj, 2);
			if (ret)
				return ret;
			volt[0] = adj[0] & 3;
			pre[0] = (adj[0] >> 2) & 3;
			volt[1] = (adj[0] >> 4) & 3;
			pre[1] = (adj[0] >> 6) & 3;
			if (++total > 16)
				break;
		}
		if ((st[0] & 0x11) != 0x11) {
			dev_info(dp->dev, "train: CR fail rate_code=%d status=%02x %02x\n",
				 rate_code, st[0], st[1]);
			goto reduce_rate;
		}
		dev_info(dp->dev, "train: CR done, EQ phase\n");

		/* EQ phase: TPS4 if supported else TPS2 */
		t2s_dp_set_pattern(dp, tps4 ? 5 : 2, tps4 ? 0 : 1);
		laneset[0] = tps4 ? 0x07 : 0x22;
		ret = t2s_dp_dpcd_write(dp, 0x00102, laneset, 1);
		if (ret)
			return ret;
		total = 0;
		for (;;) {
			u8 mr[2];
			bool eq_done;

			t2s_dp_apply_levels(dp, volt, pre);
			for (i = 0; i < 2; i++) {
				mr[i] = 0;
				if (volt[i] >= 3)
					mr[i] |= BIT(2);
				if (pre[i] >= 3)
					mr[i] |= BIT(5);
				laneset[i] = (pre[i] << 3) | volt[i] | mr[i];
			}
			ret = t2s_dp_dpcd_write(dp, 0x00103, laneset, 2);
			if (ret)
				return ret;
			if (interval)
				msleep(interval * 4);
			else
				usleep_range(400, 500);
			ret = t2s_dp_dpcd_read(dp, 0x00202, st, 3);
			if (ret)
				return ret;
			eq_done = ((st[0] & 0x33) == 0x33) &&
				  ((st[0] & 0x44) == 0x44) && (st[2] & 1);
			dev_info(dp->dev, "train: EQ st=%02x %02x %02x\n",
				 st[0], st[1], st[2]);
			if (eq_done)
				break;
			if (++total > 5)
				break;
			ret = t2s_dp_dpcd_read(dp, 0x00206, adj, 2);
			if (ret)
				return ret;
			volt[0] = adj[0] & 3;
			pre[0] = (adj[0] >> 2) & 3;
			volt[1] = (adj[0] >> 4) & 3;
			pre[1] = (adj[0] >> 6) & 3;
		}
		if ((st[0] & 0x33) == 0x33 && (st[0] & 0x44) == 0x44 && (st[2] & 1)) {
			t2s_dp_set_pattern(dp, 0, 0);
			laneset[0] = 0x00;
			t2s_dp_dpcd_write(dp, 0x00102, laneset, 1);
			dev_info(dp->dev, "train: LINK TRAINED rate_code=%d lanes=%d\n",
				 rate_code, lanes);
			return 0;
		}
		dev_info(dp->dev, "train: EQ fail rate_code=%d\n", rate_code);

reduce_rate:
		if (!rate_code) {
			laneset[0] = 0x00;
			t2s_dp_dpcd_write(dp, 0x00102, laneset, 1);
			return -EIO;
		}
		rate_code--;
	}
}

/* ---- M3: DP video configuration (vendor cal_2100 sequences) ---- */
static u32 t2s_dp_ls_clk(struct t2s_dp *dp)
{
	u32 bw_code = (readl(dp->phy + 0x2e4) >> 4) & 3;

	return bw_code == 2 ? 540000 : bw_code == 1 ? 270000 : 162000;
}

static const struct { u16 off; u32 val; } t2s_decon0_template[] = {
	{ 0x000, 0x06000100 },
	{ 0x004, 0x00001a5e },
	{ 0x020, 0x00000133 },
	{ 0x030, 0x00003061 },
	{ 0x038, 0x1d121d12 },
	{ 0x03c, 0x00000070 },
	{ 0x060, 0x00003011 },
	{ 0x064, 0x00000011 },
	{ 0x068, 0xffffffff },
	{ 0x100, 0x77777707 },
	{ 0x104, 0x77777777 },
	{ 0x108, 0x77777077 },
	{ 0x10c, 0x77777777 },
	{ 0x110, 0x77777777 },
	{ 0x114, 0x00777777 },
	{ 0x118, 0x00000077 },
	{ 0x11c, 0x77777700 },
	{ 0x120, 0x00000077 },
	{ 0x200, 0x000000b1 },
	{ 0x210, 0x00000011 },
	{ 0x220, 0x09600438 },
	{ 0x290, 0x096000b4 },
	{ 0x294, 0x000000b4 },
	{ 0x298, 0x007800b4 },
	{ 0x29c, 0x00000005 },
	{ 0x340, 0x00000004 },
	{ 0x400, 0x00000111 },
	{ 0x404, 0x00000055 },
	{ 0x410, 0x10000000 },
	{ 0x414, 0x10000000 },
	{ 0x418, 0x10000000 },
	{ 0x41c, 0x10000000 },
	{ 0x420, 0x10000000 },
	{ 0x424, 0x10000000 },
	{ 0x428, 0x10000000 },
	{ 0x42c, 0x10000000 },
	{ 0x430, 0x10000000 },
	{ 0x434, 0x10000000 },
	{ 0x438, 0x10000000 },
	{ 0x43c, 0x10000000 },
	{ 0x440, 0x10000000 },
	{ 0x444, 0x10000000 },
	{ 0x448, 0x10000000 },
	{ 0x44c, 0x10000000 },
	{ 0x4b0, 0x10100000 },
	{ 0x4d0, 0x10101010 },
	{ 0x4d4, 0x00001010 },
	{ 0x4f0, 0x10000000 },
	{ 0x4f4, 0x00000101 },
	{ 0x4f8, 0x10000000 },
	{ 0x4fc, 0x00000100 },
	{ 0x500, 0x10000000 },
	{ 0x504, 0x00000100 },
	{ 0x510, 0x10000000 },
};

static const struct { u16 off; u32 val; } t2s_dpp1_template[] = {
	{ 0x000, 0x20000000 },
	{ 0x004, 0x00001ff6 },
	{ 0x008, 0xff200000 },
	{ 0x010, 0x09600440 },
	{ 0x018, 0x09600438 },
	{ 0x040, 0xfd000000 },
	{ 0x070, 0xfffffffe },
	{ 0x100, 0xffffffff },
	{ 0x110, 0x00003333 },
	{ 0x130, 0x44444444 },
	{ 0x134, 0x44444444 },
	{ 0x184, 0x00000020 },
	{ 0x200, 0x00000001 },
	{ 0x204, 0x00000001 },
	{ 0x400, 0x20000000 },
	{ 0x408, 0xff200000 },
	{ 0x410, 0x09600440 },
	{ 0x418, 0x09600438 },
	{ 0x440, 0xfd000000 },
	{ 0x470, 0xfffffffe },
	{ 0x500, 0xffffffff },
	{ 0x510, 0x00003333 },
	{ 0x530, 0x44444444 },
	{ 0x534, 0x44444444 },
	{ 0x584, 0x00000020 },
	{ 0x600, 0x00000001 },
};
static const struct { u16 off; u32 val; } t2s_android_decon2[] = {
	{ 0x000, 0x06000100 },
	{ 0x020, 0x00000013 },
	{ 0x030, 0x00003070 },
	{ 0x03c, 0x00000070 },
	{ 0x060, 0x00003011 },
	{ 0x064, 0x00000011 },
	{ 0x068, 0xffffffff },
	{ 0x100, 0x27777270 },
	{ 0x104, 0x77777070 },
	{ 0x108, 0x77000722 },
	{ 0x10c, 0x77777777 },
	{ 0x110, 0x77777700 },
	{ 0x114, 0x00777077 },
	{ 0x118, 0x00000077 },
	{ 0x11c, 0x72227700 },
	{ 0x120, 0x00000077 },
	{ 0x200, 0x00000008 },
	{ 0x210, 0x00000111 },
	{ 0x220, 0x04380780 },
	{ 0x290, 0x04380780 },
	{ 0x29c, 0x00000005 },
	{ 0x2b0, 0x00000c04 },
	{ 0x300, 0x00000001 },
	{ 0x340, 0x00000004 },
	{ 0x400, 0x00000111 },
	{ 0x404, 0x00000044 },
	{ 0x410, 0x10000000 },
	{ 0x414, 0x10000000 },
	{ 0x418, 0x13000001 },
	{ 0x41c, 0x10000000 },
	{ 0x420, 0x10000000 },
	{ 0x424, 0x10000000 },
	{ 0x428, 0x10000000 },
	{ 0x42c, 0x13000001 },
	{ 0x430, 0x10000000 },
	{ 0x434, 0x10000000 },
	{ 0x438, 0x10000000 },
	{ 0x43c, 0x10000000 },
	{ 0x440, 0x10000000 },
	{ 0x444, 0x10000000 },
	{ 0x448, 0x10000000 },
	{ 0x44c, 0x10000000 },
	{ 0x450, 0x00130010 },
	{ 0x470, 0x00130000 },
	{ 0x4b0, 0x10100000 },
	{ 0x4b4, 0x00000013 },
	{ 0x4d0, 0x101f1010 },
	{ 0x4d4, 0x00001010 },
	{ 0x4f0, 0x10000000 },
	{ 0x4f4, 0x00000110 },
	{ 0x4f8, 0x10000000 },
	{ 0x4fc, 0x00000100 },
	{ 0x500, 0x10000000 },
	{ 0x504, 0x00000100 },
	{ 0x510, 0x10000000 },
	{ 0x520, 0x00010001 },
	{ 0x524, 0x00000010 },
	{ 0x570, 0x0368000c },
	{ 0x640, 0x00000033 },
	{ 0x650, 0x001993f0 },
};

static const struct { u16 off; u32 val; } t2s_android_dpp2_ch0[] = {
	{ 0x000, 0x40000004 },
	{ 0x004, 0x00001001 },
	{ 0x008, 0xff400400 },	/* XRGB8888 fmt=4; AFBC_EN=0 raw fb */
	{ 0x010, 0x04400780 },
	{ 0x018, 0x04380780 },
	{ 0x070, 0x00143bb1 },
	{ 0x100, 0x0407e411 },
	{ 0x110, 0x00003333 },
	{ 0x130, 0x44444444 },
	{ 0x134, 0x44444444 },
	{ 0x184, 0x00000020 },
	{ 0x200, 0x00000001 },
	{ 0x204, 0x00000001 },
	{ 0x400, 0x40000000 },
	{ 0x408, 0xff400400 },
	{ 0x410, 0x04400780 },
	{ 0x418, 0x04380780 },
	{ 0x470, 0x00143bb1 },
	{ 0x500, 0x0407e411 },
	{ 0x510, 0x00003333 },
	{ 0x530, 0x44444444 },
	{ 0x534, 0x44444444 },
	{ 0x584, 0x00000020 },
	{ 0x600, 0x00000001 },
};

static const struct { u16 off; u32 val; } t2s_android_win_slot0[] = {
	{ 0x000, 0x00000001 },
	{ 0x004, 0x00ff0d02 },
	{ 0x008, 0x060b060b },
	{ 0x010, 0x0437077f },
	{ 0x040, 0x039104c4 },
	{ 0x044, 0x0391056c },
	{ 0x804, 0x00ff0d02 },
	{ 0x808, 0x060b060b },
	{ 0x810, 0x0437077f },
	{ 0xd10, 0x00010000 },
	{ 0xd14, 0x00010000 },
	{ 0xd18, 0x00010000 },
	{ 0xd1c, 0x00010000 },
};

static const struct { u16 off; u32 val; } t2s_android_win_slot4[] = {
	{ 0x000, 0x00000001 },
	{ 0x004, 0x00ff0d02 },
	{ 0x008, 0x060b060b },
	{ 0x010, 0x005b0437 },
	{ 0x804, 0x00ff0d02 },
	{ 0x808, 0x060b060b },
	{ 0x810, 0x005b0437 },
	{ 0xd10, 0x00010000 },
	{ 0xd14, 0x00010000 },
	{ 0xd18, 0x00010000 },
	{ 0xd1c, 0x00010000 },
};
static const struct { u16 off; u32 val; } t2s_dpp1_reg2_template[] = {
	{ 0x000, 0x06010000 },
	{ 0x014, 0x00000003 },
	{ 0x020, 0x00000001 },
	{ 0x034, 0x00000001 },
	{ 0x038, 0x00000080 },
	{ 0x03c, 0x09600438 },
	{ 0x138, 0x00000080 },
	{ 0x13c, 0x09600438 },
	{ 0x204, 0x00100000 },
	{ 0x208, 0x00100000 },
	{ 0x214, 0x000007f1 },
	{ 0x218, 0x000007e7 },
	{ 0x21c, 0x000007e1 },
	{ 0x220, 0x000007df },
	{ 0x224, 0x000007df },
	{ 0x228, 0x000007e1 },
	{ 0x22c, 0x000007e5 },
	{ 0x230, 0x000007e9 },
	{ 0x234, 0x00000200 },
	{ 0x238, 0x000001fc },
	{ 0x23c, 0x000001ef },
	{ 0x240, 0x000001d9 },
	{ 0x244, 0x000001bb },
	{ 0x248, 0x00000197 },
	{ 0x24c, 0x0000016f },
	{ 0x250, 0x00000143 },
	{ 0x254, 0x00000117 },
	{ 0x25c, 0x00000014 },
	{ 0x260, 0x0000002d },
	{ 0x264, 0x0000004b },
	{ 0x268, 0x0000006d },
	{ 0x26c, 0x00000094 },
	{ 0x270, 0x000000be },
	{ 0x274, 0x000000ea },
	{ 0x278, 0x00000117 },
	{ 0x280, 0x000007ff },
	{ 0x284, 0x000007fd },
	{ 0x288, 0x000007fb },
	{ 0x28c, 0x000007f9 },
	{ 0x290, 0x000007f6 },
	{ 0x294, 0x000007f2 },
	{ 0x298, 0x000007ee },
	{ 0x29c, 0x000007e9 },
	{ 0x2a4, 0x000007fe },
	{ 0x2a8, 0x000007fc },
	{ 0x2ac, 0x000007fb },
	{ 0x2b0, 0x000007fb },
	{ 0x2b4, 0x000007fa },
	{ 0x2b8, 0x000007fa },
	{ 0x2bc, 0x000007fa },
	{ 0x2c0, 0x000007fb },
	{ 0x2c8, 0x00000008 },
	{ 0x2cc, 0x0000000e },
	{ 0x2d0, 0x00000014 },
	{ 0x2d4, 0x00000017 },
	{ 0x2d8, 0x00000019 },
	{ 0x2dc, 0x0000001a },
	{ 0x2e0, 0x00000019 },
	{ 0x2e4, 0x00000018 },
	{ 0x2ec, 0x000007e7 },
	{ 0x2f0, 0x000007d2 },
	{ 0x2f4, 0x000007c2 },
	{ 0x2f8, 0x000007b7 },
	{ 0x2fc, 0x000007b0 },
	{ 0x300, 0x000007ad },
	{ 0x304, 0x000007ae },
	{ 0x308, 0x000007b2 },
	{ 0x30c, 0x00000200 },
	{ 0x310, 0x000001fd },
	{ 0x314, 0x000001f3 },
	{ 0x318, 0x000001e1 },
	{ 0x31c, 0x000001c9 },
	{ 0x320, 0x000001ac },
	{ 0x324, 0x0000018b },
	{ 0x328, 0x00000165 },
	{ 0x32c, 0x0000013c },
	{ 0x334, 0x0000001e },
	{ 0x338, 0x00000040 },
	{ 0x33c, 0x00000066 },
	{ 0x340, 0x0000008e },
	{ 0x344, 0x000000b9 },
	{ 0x348, 0x000000e4 },
	{ 0x34c, 0x00000111 },
	{ 0x350, 0x0000013b },
	{ 0x358, 0x000007f7 },
	{ 0x35c, 0x000007ed },
	{ 0x360, 0x000007e2 },
	{ 0x364, 0x000007d7 },
	{ 0x368, 0x000007cc },
	{ 0x36c, 0x000007c2 },
	{ 0x370, 0x000007b9 },
	{ 0x374, 0x000007b2 },
	{ 0x37c, 0x00000002 },
	{ 0x380, 0x00000005 },
	{ 0x384, 0x00000008 },
	{ 0x388, 0x0000000c },
	{ 0x38c, 0x0000000f },
	{ 0x390, 0x00000012 },
	{ 0x394, 0x00000015 },
	{ 0x398, 0x00000017 },
	{ 0x3a0, 0x000007ff },
	{ 0x3a4, 0x000007ff },
	{ 0x3a8, 0x000007fe },
	{ 0x3ac, 0x000007fd },
	{ 0x3b0, 0x000007fd },
	{ 0x3b4, 0x000007fc },
	{ 0x3b8, 0x000007fb },
	{ 0x3bc, 0x000007fb },
	{ 0x3c4, 0x000007f1 },
	{ 0x3c8, 0x000007e7 },
	{ 0x3cc, 0x000007e1 },
	{ 0x3d0, 0x000007df },
	{ 0x3d4, 0x000007df },
	{ 0x3d8, 0x000007e1 },
	{ 0x3dc, 0x000007e5 },
	{ 0x3e0, 0x000007e9 },
	{ 0x3e4, 0x00000200 },
	{ 0x3e8, 0x000001fc },
	{ 0x3ec, 0x000001ef },
	{ 0x3f0, 0x000001d9 },
	{ 0x3f4, 0x000001bb },
	{ 0x3f8, 0x00000197 },
	{ 0x3fc, 0x0000016f },
	{ 0x400, 0x00000143 },
	{ 0x404, 0x00000117 },
	{ 0x40c, 0x00000014 },
	{ 0x410, 0x0000002d },
	{ 0x414, 0x0000004b },
	{ 0x418, 0x0000006d },
	{ 0x41c, 0x00000094 },
	{ 0x420, 0x000000be },
	{ 0x424, 0x000000ea },
	{ 0x428, 0x00000117 },
	{ 0x430, 0x000007ff },
	{ 0x434, 0x000007fd },
	{ 0x438, 0x000007fb },
	{ 0x43c, 0x000007f9 },
	{ 0x440, 0x000007f6 },
	{ 0x444, 0x000007f2 },
	{ 0x448, 0x000007ee },
	{ 0x44c, 0x000007e9 },
	{ 0x454, 0x000007fe },
	{ 0x458, 0x000007fc },
	{ 0x45c, 0x000007fb },
	{ 0x460, 0x000007fb },
	{ 0x464, 0x000007fa },
	{ 0x468, 0x000007fa },
	{ 0x46c, 0x000007fa },
	{ 0x470, 0x000007fb },
	{ 0x478, 0x00000008 },
	{ 0x47c, 0x0000000e },
	{ 0x480, 0x00000014 },
	{ 0x484, 0x00000017 },
	{ 0x488, 0x00000019 },
	{ 0x48c, 0x0000001a },
	{ 0x490, 0x00000019 },
	{ 0x494, 0x00000018 },
	{ 0x49c, 0x000007e7 },
	{ 0x4a0, 0x000007d2 },
	{ 0x4a4, 0x000007c2 },
	{ 0x4a8, 0x000007b7 },
	{ 0x4ac, 0x000007b0 },
	{ 0x4b0, 0x000007ad },
	{ 0x4b4, 0x000007ae },
	{ 0x4b8, 0x000007b2 },
	{ 0x4bc, 0x00000200 },
	{ 0x4c0, 0x000001fd },
	{ 0x4c4, 0x000001f3 },
	{ 0x4c8, 0x000001e1 },
	{ 0x4cc, 0x000001c9 },
	{ 0x4d0, 0x000001ac },
	{ 0x4d4, 0x0000018b },
	{ 0x4d8, 0x00000165 },
	{ 0x4dc, 0x0000013c },
	{ 0x4e4, 0x0000001e },
	{ 0x4e8, 0x00000040 },
	{ 0x4ec, 0x00000066 },
	{ 0x4f0, 0x0000008e },
	{ 0x4f4, 0x000000b9 },
	{ 0x4f8, 0x000000e4 },
	{ 0x4fc, 0x00000111 },
	{ 0x500, 0x0000013b },
	{ 0x508, 0x000007f7 },
	{ 0x50c, 0x000007ed },
	{ 0x510, 0x000007e2 },
	{ 0x514, 0x000007d7 },
	{ 0x518, 0x000007cc },
	{ 0x51c, 0x000007c2 },
	{ 0x520, 0x000007b9 },
	{ 0x524, 0x000007b2 },
	{ 0x52c, 0x00000002 },
	{ 0x530, 0x00000005 },
	{ 0x534, 0x00000008 },
	{ 0x538, 0x0000000c },
	{ 0x53c, 0x0000000f },
	{ 0x540, 0x00000012 },
	{ 0x544, 0x00000015 },
	{ 0x548, 0x00000017 },
	{ 0x550, 0x000007ff },
	{ 0x554, 0x000007ff },
	{ 0x558, 0x000007fe },
	{ 0x55c, 0x000007fd },
	{ 0x560, 0x000007fd },
	{ 0x564, 0x000007fc },
	{ 0x568, 0x000007fb },
	{ 0x56c, 0x000007fb },
	{ 0x584, 0x00200020 },
	{ 0x588, 0x00200020 },
	{ 0x58c, 0x0000407f },
	{ 0x590, 0x00008008 },
	{ 0x594, 0x01e03c04 },
	{ 0x598, 0x00007804 },
	{ 0x604, 0x00100000 },
	{ 0x608, 0x00100000 },
	{ 0x614, 0x000007f1 },
	{ 0x618, 0x000007e7 },
	{ 0x61c, 0x000007e1 },
	{ 0x620, 0x000007df },
	{ 0x624, 0x000007df },
	{ 0x628, 0x000007e1 },
	{ 0x62c, 0x000007e5 },
	{ 0x630, 0x000007e9 },
	{ 0x634, 0x00000200 },
	{ 0x638, 0x000001fc },
	{ 0x63c, 0x000001ef },
	{ 0x640, 0x000001d9 },
	{ 0x644, 0x000001bb },
	{ 0x648, 0x00000197 },
	{ 0x64c, 0x0000016f },
	{ 0x650, 0x00000143 },
	{ 0x654, 0x00000117 },
	{ 0x65c, 0x00000014 },
	{ 0x660, 0x0000002d },
	{ 0x664, 0x0000004b },
	{ 0x668, 0x0000006d },
	{ 0x66c, 0x00000094 },
	{ 0x670, 0x000000be },
	{ 0x674, 0x000000ea },
	{ 0x678, 0x00000117 },
	{ 0x680, 0x000007ff },
	{ 0x684, 0x000007fd },
	{ 0x688, 0x000007fb },
	{ 0x68c, 0x000007f9 },
	{ 0x690, 0x000007f6 },
	{ 0x694, 0x000007f2 },
	{ 0x698, 0x000007ee },
	{ 0x69c, 0x000007e9 },
	{ 0x6a4, 0x000007fe },
	{ 0x6a8, 0x000007fc },
	{ 0x6ac, 0x000007fb },
	{ 0x6b0, 0x000007fb },
	{ 0x6b4, 0x000007fa },
	{ 0x6b8, 0x000007fa },
	{ 0x6bc, 0x000007fa },
	{ 0x6c0, 0x000007fb },
	{ 0x6c8, 0x00000008 },
	{ 0x6cc, 0x0000000e },
	{ 0x6d0, 0x00000014 },
	{ 0x6d4, 0x00000017 },
	{ 0x6d8, 0x00000019 },
	{ 0x6dc, 0x0000001a },
	{ 0x6e0, 0x00000019 },
	{ 0x6e4, 0x00000018 },
	{ 0x6ec, 0x000007e7 },
	{ 0x6f0, 0x000007d2 },
	{ 0x6f4, 0x000007c2 },
	{ 0x6f8, 0x000007b7 },
	{ 0x6fc, 0x000007b0 },
	{ 0x700, 0x000007ad },
	{ 0x704, 0x000007ae },
	{ 0x708, 0x000007b2 },
	{ 0x70c, 0x00000200 },
	{ 0x710, 0x000001fd },
	{ 0x714, 0x000001f3 },
	{ 0x718, 0x000001e1 },
	{ 0x71c, 0x000001c9 },
	{ 0x720, 0x000001ac },
	{ 0x724, 0x0000018b },
	{ 0x728, 0x00000165 },
	{ 0x72c, 0x0000013c },
	{ 0x734, 0x0000001e },
	{ 0x738, 0x00000040 },
	{ 0x73c, 0x00000066 },
	{ 0x740, 0x0000008e },
	{ 0x744, 0x000000b9 },
	{ 0x748, 0x000000e4 },
	{ 0x74c, 0x00000111 },
	{ 0x750, 0x0000013b },
	{ 0x758, 0x000007f7 },
	{ 0x75c, 0x000007ed },
	{ 0x760, 0x000007e2 },
	{ 0x764, 0x000007d7 },
	{ 0x768, 0x000007cc },
	{ 0x76c, 0x000007c2 },
	{ 0x770, 0x000007b9 },
	{ 0x774, 0x000007b2 },
	{ 0x77c, 0x00000002 },
	{ 0x780, 0x00000005 },
	{ 0x784, 0x00000008 },
	{ 0x788, 0x0000000c },
	{ 0x78c, 0x0000000f },
	{ 0x790, 0x00000012 },
	{ 0x794, 0x00000015 },
	{ 0x798, 0x00000017 },
	{ 0x7a0, 0x000007ff },
	{ 0x7a4, 0x000007ff },
	{ 0x7a8, 0x000007fe },
	{ 0x7ac, 0x000007fd },
	{ 0x7b0, 0x000007fd },
	{ 0x7b4, 0x000007fc },
	{ 0x7b8, 0x000007fb },
	{ 0x7bc, 0x000007fb },
	{ 0x7c4, 0x000007f1 },
	{ 0x7c8, 0x000007e7 },
	{ 0x7cc, 0x000007e1 },
	{ 0x7d0, 0x000007df },
	{ 0x7d4, 0x000007df },
	{ 0x7d8, 0x000007e1 },
	{ 0x7dc, 0x000007e5 },
	{ 0x7e0, 0x000007e9 },
	{ 0x7e4, 0x00000200 },
	{ 0x7e8, 0x000001fc },
	{ 0x7ec, 0x000001ef },
	{ 0x7f0, 0x000001d9 },
	{ 0x7f4, 0x000001bb },
	{ 0x7f8, 0x00000197 },
	{ 0x7fc, 0x0000016f },
	{ 0x800, 0x00000143 },
	{ 0x804, 0x00000117 },
	{ 0x80c, 0x00000014 },
	{ 0x810, 0x0000002d },
	{ 0x814, 0x0000004b },
	{ 0x818, 0x0000006d },
	{ 0x81c, 0x00000094 },
	{ 0x820, 0x000000be },
	{ 0x824, 0x000000ea },
	{ 0x828, 0x00000117 },
	{ 0x830, 0x000007ff },
	{ 0x834, 0x000007fd },
	{ 0x838, 0x000007fb },
	{ 0x83c, 0x000007f9 },
	{ 0x840, 0x000007f6 },
	{ 0x844, 0x000007f2 },
	{ 0x848, 0x000007ee },
	{ 0x84c, 0x000007e9 },
	{ 0x854, 0x000007fe },
	{ 0x858, 0x000007fc },
	{ 0x85c, 0x000007fb },
	{ 0x860, 0x000007fb },
	{ 0x864, 0x000007fa },
	{ 0x868, 0x000007fa },
	{ 0x86c, 0x000007fa },
	{ 0x870, 0x000007fb },
	{ 0x878, 0x00000008 },
	{ 0x87c, 0x0000000e },
	{ 0x880, 0x00000014 },
	{ 0x884, 0x00000017 },
	{ 0x888, 0x00000019 },
	{ 0x88c, 0x0000001a },
	{ 0x890, 0x00000019 },
	{ 0x894, 0x00000018 },
	{ 0x89c, 0x000007e7 },
	{ 0x8a0, 0x000007d2 },
	{ 0x8a4, 0x000007c2 },
	{ 0x8a8, 0x000007b7 },
	{ 0x8ac, 0x000007b0 },
	{ 0x8b0, 0x000007ad },
	{ 0x8b4, 0x000007ae },
	{ 0x8b8, 0x000007b2 },
	{ 0x8bc, 0x00000200 },
	{ 0x8c0, 0x000001fd },
	{ 0x8c4, 0x000001f3 },
	{ 0x8c8, 0x000001e1 },
	{ 0x8cc, 0x000001c9 },
	{ 0x8d0, 0x000001ac },
	{ 0x8d4, 0x0000018b },
	{ 0x8d8, 0x00000165 },
	{ 0x8dc, 0x0000013c },
	{ 0x8e4, 0x0000001e },
	{ 0x8e8, 0x00000040 },
	{ 0x8ec, 0x00000066 },
	{ 0x8f0, 0x0000008e },
	{ 0x8f4, 0x000000b9 },
	{ 0x8f8, 0x000000e4 },
	{ 0x8fc, 0x00000111 },
	{ 0x900, 0x0000013b },
	{ 0x908, 0x000007f7 },
	{ 0x90c, 0x000007ed },
	{ 0x910, 0x000007e2 },
	{ 0x914, 0x000007d7 },
	{ 0x918, 0x000007cc },
	{ 0x91c, 0x000007c2 },
	{ 0x920, 0x000007b9 },
	{ 0x924, 0x000007b2 },
	{ 0x92c, 0x00000002 },
	{ 0x930, 0x00000005 },
	{ 0x934, 0x00000008 },
	{ 0x938, 0x0000000c },
	{ 0x93c, 0x0000000f },
	{ 0x940, 0x00000012 },
	{ 0x944, 0x00000015 },
	{ 0x948, 0x00000017 },
	{ 0x950, 0x000007ff },
	{ 0x954, 0x000007ff },
	{ 0x958, 0x000007fe },
	{ 0x95c, 0x000007fd },
	{ 0x960, 0x000007fd },
	{ 0x964, 0x000007fc },
	{ 0x968, 0x000007fb },
	{ 0x96c, 0x000007fb },
	{ 0x984, 0x00200020 },
	{ 0x988, 0x00200020 },
	{ 0x98c, 0x0000407f },
	{ 0x990, 0x00008008 },
	{ 0x994, 0x01e03c04 },
	{ 0x998, 0x00007804 },
};
/* DP mode: 1080p60 (720p experiment 2026-12-09 gave pure black; BIST
 * at 720p timing worked, isolating fault to DECON2/DPP2 delivery). */
#define T2S_DP_W	1920
#define T2S_DP_H	1080
#define T2S_DP_SIZE_VAL	((T2S_DP_H << 16) | T2S_DP_W)
#define T2S_DP_ENDPOS_VAL	(((T2S_DP_H - 1) << 16) | (T2S_DP_W - 1))

static void t2s_dp_vidcfg_p0(struct t2s_dp *dp)
{
	/* SST1_VIDEO_CONTROL: VESA range(0), 8bpc(1), RGB.
	 * Vendor SYNC_POSITIVE == 0 (fields are active-low encoded). */
	t2s_dp_rmw(dp, 0x5400, (1 << 7) | (0x07 << 4) | (0x03 << 2) | 0x3,
		   (1 << 4));
	writel(2200, dp->ctrl + 0x5414);	/* H total */
	writel(1125, dp->ctrl + 0x5418);	/* V total */
	writel(88, dp->ctrl + 0x541c);		/* H front porch */
	writel(148, dp->ctrl + 0x5420);		/* H back porch */
	writel(T2S_DP_W, dp->ctrl + 0x5424);	/* H active */
	writel(4, dp->ctrl + 0x5428);		/* V front porch */
	writel(36, dp->ctrl + 0x542c);		/* V back porch */
	writel(T2S_DP_H, dp->ctrl + 0x5430);	/* V active */
}

static void t2s_dp_vidcfg_p1(struct t2s_dp *dp)
{
	u32 ls_clk = t2s_dp_ls_clk(dp);
	u32 stream_clk = 148142;	/* matched to DECON2 VCLK (measured
				 * 59.8552fps@2200x1125, 60s window):
				 * bootloader CMU rate is -0.24% off 148.5MHz,
				 * causing DPIF FIFO underflow/thin line. */

	writel(stream_clk >> 2, dp->ctrl + 0x5044);
	writel(ls_clk, dp->ctrl + 0x5048);
	t2s_dp_rmw(dp, 0x5000, BIT(11), BIT(11));	/* MVID_MODE */
	writel(stream_clk, dp->ctrl + 0x504c);
	writel(ls_clk, dp->ctrl + 0x5050);
}

static void t2s_dp_vidcfg_p2(struct t2s_dp *dp)
{
	u32 ls_clk = t2s_dp_ls_clk(dp);
	u32 stream_clk = 148142;
	u64 tu_off, tu_on;
	u32 int_off, frac_off, int_on, frac_on, thr;

	tu_off = ((u64)stream_clk * 24 * 32 * 10000000000ULL) /
		 (2ULL * ls_clk * 8);
	tu_on = tu_off * 1000 / 976;
	int_off = tu_off / 10000000000ULL;
	frac_off = (tu_off - (u64)int_off * 10000000000ULL) / 10;
	int_on = tu_on / 10000000000ULL;
	frac_on = (tu_on - (u64)int_on * 10000000000ULL) / 10;
	t2s_dp_rmw(dp, 0x5104, BIT(0), BIT(0));	/* ACTIVE_SYMBOL_MODE_CTRL */
	t2s_dp_rmw(dp, 0x508c, BIT(0), BIT(0));
	t2s_dp_rmw(dp, 0x509c, BIT(0), BIT(0));
	t2s_dp_rmw(dp, 0x5080, 0x3f, int_off);
	writel(frac_off, dp->ctrl + 0x5084);
	thr = int_off <= 2 ? 7 : int_off <= 5 ? 8 : 9;
	t2s_dp_rmw(dp, 0x5088, 0x3fffffff, thr);
	t2s_dp_rmw(dp, 0x5090, 0x3f, int_on);
	writel(frac_on, dp->ctrl + 0x5094);
	thr = int_on <= 2 ? 7 : int_on <= 5 ? 8 : 9;
	t2s_dp_rmw(dp, 0x5098, 0x0f, thr);
}

static void t2s_dp_vidcfg_p3(struct t2s_dp *dp)
{
	/* master timing gen on, VIDEO_MODE clear (vendor order) */
	t2s_dp_rmw(dp, 0x5408, BIT(0), BIT(0));
	t2s_dp_rmw(dp, 0x5000, BIT(6), 0);
	/* vendor reg_start: stream enable + VIDEO_EN */
	t2s_dp_rmw(dp, 0x2010, BIT(0), BIT(0));	/* MST_STREAM_1_ENABLE */
	t2s_dp_rmw(dp, 0x5404, BIT(0), BIT(0));	/* SST1_VIDEO_ENABLE */
}


/* DECON2 registers (vendor cal_2100/regs-decon.h offsets). */
#define D2_GLOBAL_CON		0x20
#define D2_EN_F			BIT(0)
#define D2_EN			BIT(1)
#define D2_RUN			BIT(4)
#define D2_OPMODE_MASK		BIT(8)	/* 0=video, 1=command */
#define D2_SRESET		BIT(28)
#define D2_TRIG_CON		0x30
#define D2_SHD_REQ		0x50
#define D2_SHD_GLOBAL		BIT(31)
#define D2_SHD_ALL_WIN		0xffff
#define D2_INT_PEND		0x70

static void t2s_dp_decon2_rmw(struct t2s_dp *dp, unsigned int off,
			      u32 mask, u32 val)
{
	void __iomem *r = dp->decon2 + off;
	u32 v = readl(r);

	writel((v & ~mask) | (val & mask), r);
}


/* SysMMU v7/v8 regs (mainline exynos-iommu.c): CTRL 0x0 (ENABLE=0x5),
 * VM_CTRL 0x8000 bit0, PTBASE 0x800c, VERSION 0x34, FAULT_AR_VA 0x70. */
static void t2s_dp_sysmmu_bypass_one(struct t2s_dp *dp, void __iomem *mmu,
				     const char *name)
{
	if (!mmu)
		return;
	dev_info(dp->dev, "sysmmu %s VER=0x%x\n", name, readl(mmu + 0x34));
	dev_info(dp->dev, "sysmmu %s CTRL=0x%x\n", name, readl(mmu + 0x0));
	dev_info(dp->dev, "sysmmu %s VM(8000)=0x%x\n", name,
		 readl(mmu + 0x8000));
	dev_info(dp->dev, "sysmmu %s PTBASE(800c)=0x%x\n", name,
		 readl(mmu + 0x800c));
	dev_info(dp->dev, "sysmmu %s FADDR(70)=0x%x STATUS(8)=0x%x\n",
		 name, readl(mmu + 0x70), readl(mmu + 0x8));
	writel(0x0, mmu + 0x0);			/* CTRL_DISABLE */
	writel(readl(mmu + 0x8000) & ~1, mmu + 0x8000); /* VM disable */
	dev_info(dp->dev, "sysmmu %s after CTRL=0x%x VM(8000)=0x%x\n",
		 name, readl(mmu + 0x0), readl(mmu + 0x8000));
}

static void t2s_dp_sysmmu_bypass(struct t2s_dp *dp)
{
	t2s_dp_sysmmu_bypass_one(dp, dp->sysmmu_d0, "d0");
	t2s_dp_sysmmu_bypass_one(dp, dp->sysmmu_d1, "d1");
}

/* Poll until DECON2 RUN_STATUS (GLOBAL_CON bit4) matches, bounded. */
static int t2s_dp_decon2_wait_run(struct t2s_dp *dp, bool on, int ms)
{
	int i;

	for (i = 0; i < ms * 10; i++) {
		if (!!(readl(dp->decon2 + D2_GLOBAL_CON) & D2_RUN) == on)
			return 0;
		usleep_range(100, 110);
	}
	return -ETIMEDOUT;
}

/* Poll until SHD_REG_UP_REQ reads 0 (vendor wait_update_done). */
static int t2s_dp_decon2_wait_shd0(struct t2s_dp *dp, int ms)
{
	int i;

	for (i = 0; i < ms * 10; i++) {
		if (!readl(dp->decon2 + D2_SHD_REQ))
			return 0;
		usleep_range(100, 110);
	}
	return -ETIMEDOUT;
}

static void t2s_dp_qch_enable(void __iomem *cmu, const u16 *offs, int n,
			      struct device *dev, const char *name)
{
	int i;

	if (!cmu)
		return;
	for (i = 0; i < n; i++) {
		u32 v = readl(cmu + offs[i]);

		/* ENABLE(bit0)|CLOCK_REQ(bit1): vendor HWACG gate on. */
		writel((v & ~0x3) | 0x3, cmu + offs[i]);
		dev_info(dev, "qch %s+0x%04x: 0x%x -> 0x%x\n", name, offs[i],
			 v, readl(cmu + offs[i]));
	}
}

/* DECON2 test pattern: quadrants (BGRA8888 u32s) so geometry/channel
 * problems are visible in a monitor photo. */
static void t2s_dp_fill_pattern(struct t2s_dp *dp)
{
	u32 *fb = dp->test_fb;
	u32 w = T2S_DP_W;
	u32 h = T2S_DP_H;
	u32 x, y;

	/* Diagnostic halves: top half red, bottom half blue
	 * (raw ABGR8888). Line color on monitor identifies which
	 * fb region (if any) is delivered. */
	for (y = 0; y < h; y++) {
		u32 v = (y < h / 2) ? 0xff0000ff : 0xffff0000;

		for (x = 0; x < w; x++)
			fb[y * w + x] = v;
	}
}

/* DECON2 bring-up, vendor order (__decon_update_regs + decon_reg_init):
 * stop -> wait shadow done -> DPP config -> window control ->
 * all-win shadow req -> decon_reg_start (LH on, direct on, global
 * shadow; video mode: no trigger). Android-verbatim register templates
 * supply the values vendor computes from DT/panel params. */
static int t2s_dp_decon2_setup(struct t2s_dp *dp, phys_addr_t fb_override)
{
	unsigned int i;
	u32 size_val = T2S_DP_SIZE_VAL;

	if (dp->fb_pitch >= 4 && dp->fb_height)
		size_val = (dp->fb_height << 16) | (dp->fb_pitch / 4);
	u32 g, shd;
	int ret;
	/* QCH_CON offsets, vendor cmucal-sfr.c:
	 * CMU_DPUF0 @0x19c00000: DPP 0x3044, DMA 0x3040, C2SERV 0x30a0,
	 * CMU_DPUF0 qch 0x3038. DPP2 scaler regs ignore writes until
	 * DPUF0_QCH_DPP is enabled (measured live 2026-12-08). */
	static const u16 qch_dpuf0[] = { 0x3038, 0x3040, 0x3044, 0x30a0,
				  0x306c, 0x3070, 0x3074, 0x3078 }; /* + SYSMMU D0/D1 S1/S2 */
	static const u16 qch_dpub[] = { 0x3014, 0x3018, 0x301c, 0x3020, 0x3024 };
	static const u16 qch_dpuf1[] = { 0x302c, 0x3030, 0x3034, 0x3038 };

	if (!dp->decon2 || !dp->dpp2)
		return -ENODEV;
	if (fb_override) {
		/* DRM-driven modeset: fb supplied by scanout driver. */
		dp->test_fb_dma_phys = fb_override;
		dp->test_fb_phys = fb_override;
		dp->fb_full = true;
	} else if (!dp->test_fb) {
		/* DPP2 DMA has no iommus in vendor DT: BASEADDR is a
		 * physical address in the display carveout (Android fb
		 * at 0xfc200000). dma_alloc_coherent here returns a
		 * SysMMU IOVA + system-RAM pages (pool bypassed under
		 * IOMMU ops; iommu_iova_to_phys also unreliable on
		 * exynos-iommu) - both wrong for DPP2. Map the
		 * fb_scanout carveout from DT directly. */
		struct device_node *rmem_np;
		struct resource res;

		rmem_np = of_parse_phandle(dp->dev->of_node,
					   "memory-region", 0);
		if (rmem_np && !of_address_to_resource(rmem_np, 0, &res) &&
		    resource_size(&res) >= 0x2000000 + 2048 * PAGE_SIZE) {
			/* +32MB offset: carveout base is the live panel
			 * scanout fb (GNOME repaints over it) - keep the
			 * DPP test fb clear of it. */
			dp->test_fb = ioremap(res.start + 0x2000000,
					      2048 * PAGE_SIZE);
			if (dp->test_fb) {
				dp->test_fb_dma_phys = res.start + 0x2000000;
				dp->test_fb_phys = res.start + 0x2000000;
				dp->fb_full = true;
				t2s_dp_fill_pattern(dp);
				goto fb_ready;
			}
		}
		of_node_put(rmem_np);
		/* Fallback: coherent DMA memory. */
		dp->test_fb = dma_alloc_coherent(dp->dev, 2048 * PAGE_SIZE,
						 &dp->test_fb_phys,
						 GFP_KERNEL);
		if (dp->test_fb) {
			dp->fb_full = true;
			t2s_dp_fill_pattern(dp);
			goto fb_ready;
		}
		dp->test_pg = alloc_contig_pages(2048, GFP_KERNEL,
						 MIGRATE_MOVABLE, NULL);
		if (!dp->test_pg)
			dp->test_pg = alloc_pages(GFP_KERNEL | __GFP_ZERO |
						  __GFP_RETRY_MAYFAIL |
						  __GFP_COMP, 11);
		if (dp->test_pg) {
			dp->fb_full = true;
		} else {
			dp->test_pg = alloc_pages(GFP_KERNEL | __GFP_ZERO |
						  __GFP_RETRY_MAYFAIL |
						  __GFP_COMP, 10);
			dp->fb_full = false;
		}
		if (!dp->test_pg)
			return -ENOMEM;
		dp->test_fb = page_address(dp->test_pg);
		dp->test_fb_phys = page_to_phys(dp->test_pg);
		t2s_dp_fill_pattern(dp);
	}
fb_ready:
	/* DPP2 DMA has no iommus in vendor DT (dpp@0x19CB2000): its
	 * BASEADDR is a physical address in the display carveout
	 * (Android 0xfc200000), NOT the SysMMU IOVA (0xff800000).
	 * Programming the IOVA made DPP2 read garbage RAM -> thin
	 * mumble line. Use the pool's physical address. */
	if (!dp->test_fb_dma_phys)
		dp->test_fb_dma_phys = dp->test_fb_phys;
	dev_info(dp->dev, "decon2 setup fb iova=%pad phys=%pad full=%d\n",
		 &dp->test_fb_phys, &dp->test_fb_dma_phys, dp->fb_full);
	dev_info(dp->dev, "decon2 entry GLOBAL=0x%x SHD=0x%x FRAME=%u\n",
		 readl(dp->decon2 + D2_GLOBAL_CON),
		 readl(dp->decon2 + D2_SHD_REQ),
		 readl(dp->decon2 + 0x04));

	/* No QCH flips here: #224 framed without any effective DPUF0
	 * QCH enables, and flipping ENABLE bits correlates with WiFi
	 * firmware death ~8s after vidtest (#225+). SysMMU QCHs are
	 * forced at boot in exynos-s2mpu initcall instead. */

	/* Stop (vendor stop_perframe, then stop_inst as fallback). */
	t2s_dp_decon2_rmw(dp, D2_GLOBAL_CON, D2_EN_F, 0);
	t2s_dp_decon2_rmw(dp, D2_SHD_REQ, D2_SHD_GLOBAL, D2_SHD_GLOBAL);
	ret = t2s_dp_decon2_wait_run(dp, false, 30);
	dev_info(dp->dev, "decon2 perframe-off wait_run_off ret %d\n", ret);
	if (ret) {
		t2s_dp_decon2_rmw(dp, D2_GLOBAL_CON, D2_EN_F | D2_EN, 0);
		t2s_dp_decon2_rmw(dp, D2_SHD_REQ, D2_SHD_GLOBAL, D2_SHD_GLOBAL);
		ret = t2s_dp_decon2_wait_run(dp, false, 30);
		dev_info(dp->dev, "decon2 inst-off wait_run_off ret %d\n", ret);
	}
	/* Shadow must be idle before reprogramming (vendor waits, then
	 * masks; on timeout __decon_update_regs aborts). */
	ret = t2s_dp_decon2_wait_shd0(dp, 50);
	dev_info(dp->dev, "decon2 wait_shd0 ret %d (SHD=0x%x)\n", ret,
		 readl(dp->decon2 + D2_SHD_REQ));
	/* Deterministic reset (vendor decon_reg_reset + dpp resets):
	 * template writes only set Android's nonzero regs; LK-leftover
	 * nonzero values in regs Android held at zero must be cleared
	 * by reset first, then templates restore config. */
	dev_info(dp->dev, "decon2 sreset (shd_wait ret %d)\n", ret);
	t2s_dp_decon2_rmw(dp, D2_GLOBAL_CON, D2_SRESET, D2_SRESET);
	for (i = 0; i < 200; i++) {
		if (!(readl(dp->decon2 + D2_GLOBAL_CON) & D2_SRESET))
			break;
		usleep_range(10, 11);
	}
	dev_info(dp->dev, "decon2 post-sreset GLOBAL=0x%x SHD=0x%x\n",
		 readl(dp->decon2 + D2_GLOBAL_CON),
		 readl(dp->decon2 + D2_SHD_REQ));
	/* DPP2 IDMA sw reset (RDMA_ENABLE bit8) + DPP com swrst. */
	writel(readl(dp->dpp2 + 0x00) | BIT(8), dp->dpp2 + 0x00);
	for (i = 0; i < 200; i++) {
		if (!(readl(dp->dpp2 + 0x00) & BIT(8)))
			break;
		usleep_range(10, 11);
	}
	dev_info(dp->dev, "dpp2 post-idma-reset EN=0x%x\n",
		 readl(dp->dpp2 + 0x00));
	if (dp->dpp2_reg2) {
		writel(readl(dp->dpp2_reg2 + 0x04) | 1, dp->dpp2_reg2 + 0x04);
		for (i = 0; i < 200; i++) {
			if (!(readl(dp->dpp2_reg2 + 0x04) & 1))
				break;
			usleep_range(10, 11);
		}
		dev_info(dp->dev, "dpp2 post-dpp-reset SWRST=0x%x\n",
			 readl(dp->dpp2_reg2 + 0x04));
	}

	/* NOTE: DPUF0 SysMMU regs SEA-panic under our boot (window
	 * closed, SET_S2MPU=0x702) - do not touch them. DMA visibility
	 * is achieved via dma_alloc_coherent test fb below instead. */

	/* Init core (vendor decon_reg_init): Android-verbatim DECON2
	 * main regs, skipping GLOBAL_CON (handled masked below/above).
	 * Includes EWR_CON=1 (0x300), SRAM_EN=0x111 (0x210), DATA_PATH
	 * (0x200), blender (0x220), OF_SIZE (0x290), OF_TH (0x29c). */
	for (i = 0; i < ARRAY_SIZE(t2s_android_decon2); i++) {
		u32 v = t2s_android_decon2[i].val;

		if (t2s_android_decon2[i].off == D2_GLOBAL_CON ||
		    t2s_android_decon2[i].off == D2_SHD_REQ ||
		    t2s_android_decon2[i].off == 0x004) /* FRAME_COUNT ro */
			continue;
		if (v == 0x04380780)
			v = size_val;
		writel(v, dp->decon2 + t2s_android_decon2[i].off);
	}
	/* Video mode (bit8=0), 8bpc (bit20=0), DECON held off. */
	t2s_dp_decon2_rmw(dp, D2_GLOBAL_CON,
			  D2_OPMODE_MASK | BIT(20) | D2_EN_F | D2_EN, 0);
	/* Trigger: HW_TRIG_EN off (vendor never touches TRIG_CON in
	 * video mode; Android state keeps masks/sel bits). */
	t2s_dp_decon2_rmw(dp, D2_TRIG_CON, BIT(0), 0);
	/* Clear int pend (frame done/start + extra). */
	t2s_dp_decon2_rmw(dp, D2_INT_PEND, BIT(13) | BIT(12) | BIT(4),
			  BIT(13) | BIT(12) | BIT(4));
	writel(readl(dp->decon2 + 0x74) | BIT(24) | 0x30, dp->decon2 + 0x74);

	/* DPP config (vendor dpp_reg_configure_params for IDMA/DPP):
	 * Android-verbatim DPP2 ch0 regs; baseaddrs substituted. */
	for (i = 0; i < ARRAY_SIZE(t2s_android_dpp2_ch0); i++) {
		u32 v = t2s_android_dpp2_ch0[i].val;

		/* SRC height is 1088 in Android (0x04400780), DST 1080
		 * (0x04380780); patch DST entries to fb size and SRC
		 * width field to fb pitch/4. */
		if (v == 0x04380780)
			v = size_val;
		else if (v == 0x04400780 && dp->fb_pitch >= 4)
			v = (v & 0xffff0000U) | (dp->fb_pitch / 4);
		writel(v, dp->dpp2 + t2s_android_dpp2_ch0[i].off);
	}
	if (!dp->fb_full) {
		writel(size_val, dp->dpp2 + 0x10);
		writel(size_val, dp->dpp2 + 0x410);
	}
	writel((u32)dp->test_fb_dma_phys, dp->dpp2 + 0x40);
	writel((u32)dp->test_fb_dma_phys, dp->dpp2 + 0x44);
	writel((u32)dp->test_fb_dma_phys, dp->dpp2 + 0x440);
	writel((u32)dp->test_fb_dma_phys, dp->dpp2 + 0x444);
	/* DPP2 COM window: Android DeX live state has only 10 nonzero
	 * regs (scaler bypassed - DPP2 attr 0x50005 has no SCALE bit).
	 * Write exactly those (archived dump 2026-12-08). */
	if (dp->dpp2_reg2) {
		static const struct { u16 off; u32 val; } com_regs[] = {
			{ 0x010, 0x00000001 },	/* DPP_COM_IRQ_CON */
			{ 0x020, 0x00000001 },	/* LC_CON */
			{ 0x024, 0x00000034 },	/* LC_STATUS (ro) */
			{ 0x030, 0x00000001 },	/* OP_STATUS (ro) */
			{ 0x034, 0x00000001 },	/* TZPC */
			{ 0x038, 0x00000080 },	/* IOCON */
			{ 0x03c, 0 /*size_val*/ },
			{ 0x138, 0x00000080 },
			{ 0x13c, 0 /*size_val*/ },
		};
		unsigned int j;

		for (j = 0; j < ARRAY_SIZE(com_regs); j++) {
			u32 v = com_regs[j].val;

			if (v == 0)
				v = size_val;
			writel(v, dp->dpp2_reg2 + com_regs[j].off);
		}
		dev_info(dp->dev, "dpp2 com readback IMG(0x3c)=0x%x\n",
			 readl(dp->dpp2_reg2 + 0x3c));
	}
	/* Window control: slot0 verbatim from Android (active DP
	 * window, full-frame endpos). Other slots left as-is. */
	if (dp->winregs) {
		for (i = 0; i < ARRAY_SIZE(t2s_android_win_slot0); i++) {
			u32 v = t2s_android_win_slot0[i].val;

			if (v == 0x0437077f)
				v = T2S_DP_ENDPOS_VAL;
			writel(v, dp->winregs + t2s_android_win_slot0[i].off);
		}
	}
	/* Wincon: struct0 on (0x21), struct1 off (0x70).
	 * Android DeX has struct1=0x71, but enabling it here stalls
	 * DECON2 framing (FRAME=1, DPP2 IDMA_DEADLOCK) because ch7 has
	 * no DPP DMA data configured - bisected 2026-12-09. */
	if (dp->wincon2) {
		writel(0x21, dp->wincon2 + 0x0);
		writel(0x21, dp->wincon2 + 0x800);
		writel(0x70, dp->wincon2 + 0x1000);
		writel(0x70, dp->wincon2 + 0x1800);
	}
	/* Clear DPP IRQs, re-enable IRQ bit0. */
	writel(0x07fb0000, dp->dpp2 + 0x04);
	writel(readl(dp->dpp2 + 0x04) | 1, dp->dpp2 + 0x04);

	/* Shadow latch, then start (vendor __decon_update_regs tail +
	 * decon_reg_start in video mode: no trigger). */
	t2s_dp_decon2_rmw(dp, D2_SHD_REQ, D2_SHD_ALL_WIN, D2_SHD_ALL_WIN);
	{
		int cnt;

		t2s_dp_rmw(dp, 0x1c, BIT(4), BIT(4)); /* LH_PWR_ON */
		for (cnt = 20000; cnt && !(readl(dp->ctrl + 0x1c) & BIT(5));
		     cnt--)
			udelay(1);
		dev_info(dp->dev, "decon2 start: LH_PWR_ON status=%d\n",
			 !!(readl(dp->ctrl + 0x1c) & BIT(5)));
	}
	t2s_dp_decon2_rmw(dp, D2_GLOBAL_CON, D2_EN_F | D2_EN, D2_EN_F | D2_EN);
	t2s_dp_decon2_rmw(dp, D2_SHD_REQ, D2_SHD_GLOBAL, D2_SHD_GLOBAL);
	ret = t2s_dp_decon2_wait_run(dp, true, 5);
	g = readl(dp->decon2 + D2_GLOBAL_CON);
	shd = readl(dp->decon2 + D2_SHD_REQ);
	dev_info(dp->dev, "decon2 start: wait_run_on ret %d GLOBAL=0x%x SHD=0x%x\n",
		 ret, g, shd);
	msleep(50);
	dev_info(dp->dev, "decon2 setup done FRAME=%u TE=0x%x GLOBAL=0x%x SHD=0x%x DPP_EN=0x%x DPP_IRQ=0x%x\n",
		 readl(dp->decon2 + 0x04), readl(dp->decon2 + 0x38),
		 readl(dp->decon2 + D2_GLOBAL_CON),
		 readl(dp->decon2 + D2_SHD_REQ),
		 readl(dp->dpp2 + 0x00), readl(dp->dpp2 + 0x04));
	return 0;
}

static void t2s_dp_video_config_1080p60(struct t2s_dp *dp)
{
	t2s_dp_vidcfg_p0(dp);
	t2s_dp_vidcfg_p1(dp);
	t2s_dp_vidcfg_p2(dp);
	t2s_dp_vidcfg_p3(dp);
	dev_info(dp->dev, "vidconfig 1080p60 done\n");
}

static void t2s_dp_route_decon2_dp(struct t2s_dp *dp)
{
	if (dp->decon2)
		writel(0x8, dp->decon2 + 0x200);	/* DATA_PATH_CON=NOCOMP_DPIF */
	if (dp->decon_sub) {
		u32 v = readl(dp->decon_sub + 0xc000);	/* DPIF_SEL(2) */

		writel((v & ~0x7) | 2, dp->decon_sub + 0xc000);	/* SEL_DP(2) */
	}
	dev_info(dp->dev, "route DECON2->DPIF2->DP done\n");
}

/* Routing bisection triggers: route1=DATA_PATH_CON, route2=DPIF_SEL,
 * route3=video config only (each prints DONE on success). */
static ssize_t t2s_dp_route_write(struct file *f, const char __user *ubuf,
				  size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	char kbuf[16];
	long step;

	if (len == 0 || len >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, len))
		return -EFAULT;
	kbuf[len] = 0;
	step = simple_strtol(kbuf, NULL, 0);
	dev_info(dp->dev, "route step %ld START\n", step);
	t2s_dp_release_isolation(dp);
	switch (step) {
	case 1:
		if (!dp->decon2)
			return -ENODEV;
		writel(0x8, dp->decon2 + 0x200);
		break;
	case 2:
		if (!dp->decon_sub)
			return -ENODEV;
		{
			u32 v = readl(dp->decon_sub + 0xc000);

			writel((v & ~0x7) | 2, dp->decon_sub + 0xc000);
		}
		break;
	case 3:
		t2s_dp_video_config_1080p60(dp);
		break;
	case 31:
		t2s_dp_vidcfg_p0(dp);
		break;
	case 32:
		t2s_dp_vidcfg_p1(dp);
		break;
	case 33:
		t2s_dp_vidcfg_p2(dp);
		break;
	case 34:
		t2s_dp_vidcfg_p3(dp);
		break;
	default:
		return -EINVAL;
	}
	dev_info(dp->dev, "route step %ld DONE\n", step);
	return len;
}

static const struct file_operations t2s_dp_route_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_route_write,
};


/* One-shot DP video-path state dump (debugfs "vidstate" + vidtest tail).
 * All reads are ctrl-window SYSTEM/SST1 and DECON2/DPP2 regs already
 * proven safe; purpose: distinguish FIFO underflow (SST1 int 0x5024),
 * dead MVID generator (0x5054), STRM_VALID (0x5400 bit10), DPP DMA
 * config errors (0x740) and DECON2 outfifo starvation (0x2b0). */
static void t2s_dp_vidstate_dump(struct t2s_dp *dp)
{
	dev_info(dp->dev,
		 "vidstate MAIN(5000)=0x%x INTMON(5020)=0x%x INT0(5024)=0x%x INT1(5028)=0x%x\n",
		 readl(dp->ctrl + 0x5000), readl(dp->ctrl + 0x5020),
		 readl(dp->ctrl + 0x5024), readl(dp->ctrl + 0x5028));
	dev_info(dp->dev,
		 "vidstate MVID_MAS(5044)=0x%x NVID_MAS(5048)=0x%x MVID_SFR(504c)=0x%x NVID_SFR(5050)=0x%x MVID_MON(5054)=0x%x\n",
		 readl(dp->ctrl + 0x5044), readl(dp->ctrl + 0x5048),
		 readl(dp->ctrl + 0x504c), readl(dp->ctrl + 0x5050),
		 readl(dp->ctrl + 0x5054));
	dev_info(dp->dev,
		 "vidstate TUINT(5080)=0x%x TUFRAC(5084)=0x%x VCTRL(5400)=0x%x VEN(5404)=0x%x VMTG(5408)=0x%x FIFOTH(5410)=0x%x\n",
		 readl(dp->ctrl + 0x5080), readl(dp->ctrl + 0x5084),
		 readl(dp->ctrl + 0x5400), readl(dp->ctrl + 0x5404),
		 readl(dp->ctrl + 0x5408), readl(dp->ctrl + 0x5410));
	dev_info(dp->dev,
		 "vidstate HTOT(5414)=%u VTOT(5418)=%u HFP(541c)=%u HBP(5420)=%u HACT(5424)=%u VFP(5428)=%u VBP(542c)=%u VACT(5430)=%u STRMEN(2010)=0x%x SST1EN(1c)=0x%x\n",
		 readl(dp->ctrl + 0x5414), readl(dp->ctrl + 0x5418),
		 readl(dp->ctrl + 0x541c), readl(dp->ctrl + 0x5420),
		 readl(dp->ctrl + 0x5424), readl(dp->ctrl + 0x5428),
		 readl(dp->ctrl + 0x542c), readl(dp->ctrl + 0x5430),
		 readl(dp->ctrl + 0x2010), readl(dp->ctrl + 0x1c));
	if (dp->decon2)
		dev_info(dp->dev,
			 "vidstate DECON2 FRAME=%u GLOBAL=0x%x TE=0x%x SHD=0x%x PEND(70)=0x%x OFLEV(2b0)=0x%x DBGCNT0(570)=0x%x DBGCNT1(574)=0x%x\n",
			 readl(dp->decon2 + 0x04), readl(dp->decon2 + 0x20),
			 readl(dp->decon2 + 0x38), readl(dp->decon2 + 0x50),
			 readl(dp->decon2 + 0x70), readl(dp->decon2 + 0x2b0),
			 readl(dp->decon2 + 0x570), readl(dp->decon2 + 0x574));
	if (dp->dpp2)
		dev_info(dp->dev,
			 "vidstate DPP2 EN=0x%x IRQ=0x%x CFGERR(740)=0x%x SRC(10)=0x%x SHDSRC(410)=0x%x SHDBASE(440)=0x%x\n",
			 readl(dp->dpp2 + 0x00), readl(dp->dpp2 + 0x04),
			 readl(dp->dpp2 + 0x740), readl(dp->dpp2 + 0x10),
			 readl(dp->dpp2 + 0x410), readl(dp->dpp2 + 0x440));
}

static int t2s_dp_vidstate_show(struct seq_file *m, void *v)
{
	struct t2s_dp *dp = m->private;

	/* Reuse dev_info dump via dmesg is not possible here; print
	 * the same fields to seq_file. */
	seq_printf(m, "MAIN(5000)=0x%x INTMON(5020)=0x%x INT0(5024)=0x%x INT1(5028)=0x%x\n",
		   readl(dp->ctrl + 0x5000), readl(dp->ctrl + 0x5020),
		   readl(dp->ctrl + 0x5024), readl(dp->ctrl + 0x5028));
	seq_printf(m, "MVID_MAS(5044)=0x%x NVID_MAS(5048)=0x%x MVID_SFR(504c)=0x%x NVID_SFR(5050)=0x%x MVID_MON(5054)=0x%x\n",
		   readl(dp->ctrl + 0x5044), readl(dp->ctrl + 0x5048),
		   readl(dp->ctrl + 0x504c), readl(dp->ctrl + 0x5050),
		   readl(dp->ctrl + 0x5054));
	seq_printf(m, "VCTRL(5400)=0x%x VEN(5404)=0x%x VMTG(5408)=0x%x FIFOTH(5410)=0x%x\n",
		   readl(dp->ctrl + 0x5400), readl(dp->ctrl + 0x5404),
		   readl(dp->ctrl + 0x5408), readl(dp->ctrl + 0x5410));
	seq_printf(m, "HTOT=%u VTOT=%u HFP=%u HBP=%u HACT=%u VFP=%u VBP=%u VACT=%u STRMEN(2010)=0x%x SST1EN(1c)=0x%x\n",
		   readl(dp->ctrl + 0x5414), readl(dp->ctrl + 0x5418),
		   readl(dp->ctrl + 0x541c), readl(dp->ctrl + 0x5420),
		   readl(dp->ctrl + 0x5424), readl(dp->ctrl + 0x5428),
		   readl(dp->ctrl + 0x542c), readl(dp->ctrl + 0x5430),
		   readl(dp->ctrl + 0x2010), readl(dp->ctrl + 0x1c));
	if (dp->decon2)
		seq_printf(m, "DECON2 FRAME=%u GLOBAL=0x%x TE=0x%x SHD=0x%x PEND70=0x%x OFLEV2b0=0x%x CNT570=0x%x CNT574=0x%x\n",
			   readl(dp->decon2 + 0x04), readl(dp->decon2 + 0x20),
			   readl(dp->decon2 + 0x38), readl(dp->decon2 + 0x50),
			   readl(dp->decon2 + 0x70), readl(dp->decon2 + 0x2b0),
			   readl(dp->decon2 + 0x570), readl(dp->decon2 + 0x574));
	if (dp->dpp2)
		seq_printf(m, "DPP2 EN=0x%x IRQ=0x%x CFGERR740=0x%x SRC10=0x%x SHDSRC410=0x%x SHDBASE440=0x%x\n",
			   readl(dp->dpp2 + 0x00), readl(dp->dpp2 + 0x04),
			   readl(dp->dpp2 + 0x740), readl(dp->dpp2 + 0x10),
			   readl(dp->dpp2 + 0x410), readl(dp->dpp2 + 0x440));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_dp_vidstate);

/* Register dump for diff vs Android DeX capture. Only ranges the
 * driver already accesses in vidtest (proven safe); DPIF2 narrowed
 * to 0x40 B around the proven DPIF_SEL offset 0xc000. */
static void t2s_dp_dump_range(struct seq_file *m, const char *name,
			      void __iomem *base, unsigned int len)
{
	unsigned int off;

	if (!base)
		return;
	seq_printf(m, "== %s len=0x%x ==\n", name, len);
	for (off = 0; off + 4 <= len; off += 4) {
		u32 v = readl(base + off);

		if (v)
			seq_printf(m, "+0x%04x = 0x%08x\n", off, v);
	}
}

static int t2s_dp_regdump_show(struct seq_file *m, void *v)
{
	struct t2s_dp *dp = m->private;

	t2s_dp_dump_range(m, "DECON2", dp->decon2, 0x1000);
	t2s_dp_dump_range(m, "DPP2_DMA", dp->dpp2, 0x1000);
	t2s_dp_dump_range(m, "DPP2_REGS", dp->dpp2_reg2, 0x1000);
	t2s_dp_dump_range(m, "WINCON2", dp->wincon2, 0x2000);
	t2s_dp_dump_range(m, "WINREGS", dp->winregs, 0x2000);
	if (dp->decon_sub)
		t2s_dp_dump_range(m, "DPIF2", dp->decon_sub + 0xc000, 0x40);
	if (dp->ctrl)
		t2s_dp_dump_range(m, "DP_SST1", dp->ctrl + 0x5000, 0x600);
	/* Working internal-panel path (DECON0/DPP1) for diff vs DECON2. */
	{
		static const struct { const char *name; phys_addr_t base; unsigned int len; } extra[] = {
			{ "DECON0", 0x19f00000, 0x1000 },
			{ "DPP1_DMA", 0x19cb1000, 0x1000 },
			{ "DPP1_REGS", 0x19cd1000, 0x1000 },
			{ "WINCON0", 0x19f30000, 0x2000 },
		};
		unsigned int i;

		for (i = 0; i < ARRAY_SIZE(extra); i++) {
			void __iomem *b = ioremap(extra[i].base, extra[i].len);

			t2s_dp_dump_range(m, extra[i].name, b, extra[i].len);
			if (b)
				iounmap(b);
		}
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_dp_regdump);

/* CMU PLL/mux/divider readback for DECON2 VCLK rate analysis.
 * Single known offsets only (cmucal-sfr.c), read after vidtest
 * when DPUF0/DPUB are powered. No sweeps. */
static void t2s_dp_cmu_show_range(struct seq_file *m, const char *name,
				  phys_addr_t base, unsigned int len,
				  const unsigned int *offs, int n)
{
	void __iomem *b = ioremap(base, len);
	int i;

	if (!b) {
		seq_printf(m, "%s ioremap failed\n", name);
		return;
	}
	for (i = 0; i < n; i++)
		seq_printf(m, "%s+0x%x = 0x%08x\n", name, offs[i],
			   readl(b + offs[i]));
	iounmap(b);
}

static int t2s_dp_cmu_show(struct seq_file *m, void *v)
{
	static const unsigned int dpuf0_offs[] = { 0x600, 0x604, 0x1800 };
	static const unsigned int dpub_offs[] = { 0x600, 0x604 };
	static const unsigned int top_offs[] = { 0x1060, 0x18e8, 0x18ec,
						 0x10b4, 0x1938, 0x193c };

	t2s_dp_cmu_show_range(m, "CMU_DPUF0", 0x19c00000, 0x2000,
			      dpuf0_offs, ARRAY_SIZE(dpuf0_offs));
	t2s_dp_cmu_show_range(m, "CMU_DPUB", 0x19e00000, 0x1000,
			      dpub_offs, ARRAY_SIZE(dpub_offs));
	t2s_dp_cmu_show_range(m, "CMU_TOP", 0x1a330000, 0x2000,
			      top_offs, ARRAY_SIZE(top_offs));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_dp_cmu);

/* Full bring-up: combo PHY -> train -> route -> video config. */
void t2s_dp_ext_hotplug(void);

static u8 t2s_dp_edid_cache[128];
static bool t2s_dp_edid_cached;

static int t2s_dp_video_start(struct t2s_dp *dp, phys_addr_t fb_override)
{
	int ret;

	/* mux_on required for AUX/lane-mux (train fails -EIO without
	 * it). Safe here: called from vidtest write or delayed
	 * modeset work at idle; get_modes context is the unsafe one. */
	t2s_dp_mux_on(dp, -1);
	dev_info(dp->dev, "video_start: enter override=%pad\n", &fb_override);
	t2s_dp_release_isolation(dp);
	dev_info(dp->dev, "video_start: isolation released\n");
	t2s_dp_combo_enable(dp);
	dev_info(dp->dev, "video_start: combo enabled\n");
	ret = t2s_dp_check_pll_lock(dp);
	dev_info(dp->dev, "vidtest: LCPLL lock ret %d\n", ret);
	ret = t2s_dp_train(dp);
	dev_info(dp->dev, "vidtest: train ret %d\n", ret);
	if (ret)
		return ret;
	dev_info(dp->dev, "video_start: trained\n");
	t2s_dp_route_decon2_dp(dp);
	t2s_dp_video_config_1080p60(dp);
	/* LH channel power (vendor decon_reg_start: lh_p_ch_power(1)
	 * before direct_on) — SST1_LH_PWR_ON bit4, poll STATUS bit5. */
	{
		int cnt;

		t2s_dp_rmw(dp, 0x1c, BIT(4), BIT(4));
		for (cnt = 20000; cnt && !(readl(dp->ctrl + 0x1c) & BIT(5));
		     cnt--)
			udelay(1);
		dev_info(dp->dev, "vidtest: LH_PWR_ON status=%d (cnt=%d)\n",
			 !!(readl(dp->ctrl + 0x1c) & BIT(5)), cnt);
	}
	ret = t2s_dp_decon2_setup(dp, fb_override);
	dev_info(dp->dev, "vidtest: DONE (decon2 setup ret %d)\n", ret);
	if (!fb_override) {
		msleep(120);
		t2s_dp_vidstate_dump(dp);
	}
	/* setup ret logged above; only train failure propagates */
	return 0;
}

static ssize_t t2s_dp_vidtest_write(struct file *f, const char __user *ubuf,
				    size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	int ret;

	ret = t2s_dp_video_start(dp, 0);
	/* Preserve historic vidtest semantics: train failure
	 * propagates; setup failure still returns len (logged). */
	return ret ? ret : len;
}


/* Standalone DECON2 setup trigger (stepwise hang bisection). */
static ssize_t t2s_dp_decon2_write(struct file *f, const char __user *ubuf,
				   size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	int ret;

	t2s_dp_release_isolation(dp);
	ret = t2s_dp_decon2_setup(dp, 0);
	dev_info(dp->dev, "decon2 trigger ret %d\n", ret);
	return ret ? ret : len;
}

static const struct file_operations t2s_dp_decon2_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_decon2_write,
};

static const struct file_operations t2s_dp_vidtest_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_vidtest_write,
};

static ssize_t t2s_dp_train_write(struct file *f, const char __user *ubuf,
				  size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	int ret;

	t2s_dp_mux_on(dp, -1);
	ret = t2s_dp_train(dp);
	dev_info(dp->dev, "train trigger ret %d\n", ret);
	return ret ? ret : len;
}

/* Per-step combo PHY triggers for hang bisection:
 * echo N > combo_step  (1=ready 2=aux_off 3=default_sfr 4=lane_mux
 *                       5=rst_release 6=check_pll + lock reg dump) */
static ssize_t t2s_dp_combo_step_write(struct file *f, const char __user *ubuf,
				       size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	char kbuf[16];
	long step;

	if (len == 0 || len >= sizeof(kbuf))
		return -EINVAL;
	if (copy_from_user(kbuf, ubuf, len))
		return -EFAULT;
	kbuf[len] = 0;
	step = simple_strtol(kbuf, NULL, 0);
	if (!dp->combo_ctrl) {
		dev_info(dp->dev, "combo step %ld: no combo_ctrl mapping\n",
			 step);
		return -ENODEV;
	}
	/* PHY window reads hang until isolation is released. */
	if (dp->pmu)
		regmap_update_bits(dp->pmu, 0x730, BIT(0), BIT(0));
	dev_info(dp->dev, "combo step %ld START\n", step);
	switch (step) {
	case 1:
		t2s_dp_ctrl_pma_ready(dp);
		break;
	case 11: {	/* CLKRST RMW only */
		u32 reg = readl(dp->combo_ctrl + EXYNOS_USBCON_CLKRST);

		dev_info(dp->dev, "step11 CLKRST before=0x%x\n", reg);
		reg |= CLKRST_LINK_PCLK_SEL;
		writel(reg, dp->combo_ctrl + EXYNOS_USBCON_CLKRST);
		break;
	}
	case 12: {	/* COMBO_PMA_CTRL read only */
		u32 reg = readl(dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);

		dev_info(dp->dev, "step12 PMA_CTRL=0x%x\n", reg);
		break;
	}
	case 13: {	/* COMBO_PMA_CTRL assert write (no release) */
		u32 reg = readl(dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);

		reg |= PMA_REF_FREQ_SEL_SET(1);
		reg |= PMA_LOW_PWR;
		reg |= PMA_APB_SW_RST;
		reg &= ~PMA_ROPLL_REF_CLK_SEL_MASK;
		reg &= ~PMA_LCPLL_REF_CLK_SEL_MASK;
		reg |= PMA_TRSV_SW_RST | PMA_CMN_SW_RST | PMA_INIT_SW_RST;
		writel(reg, dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);
		break;
	}
	case 14: {	/* release LOW_PWR + APB rst */
		u32 reg = readl(dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);

		reg &= ~PMA_LOW_PWR;
		writel(reg, dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);
		reg = readl(dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);
		reg &= ~PMA_APB_SW_RST;
		writel(reg, dp->combo_ctrl + EXYNOS_USBCON_COMBO_PMA_CTRL);
		break;
	}
	case 2:
		t2s_dp_aux_force_off(dp);
		break;
	case 3:
		t2s_dp_pma_default_sfr_update(dp);
		break;
	case 4:
		t2s_dp_pma_lane_mux_sel(dp);
		break;
	case 5:
		t2s_dp_ctrl_pma_rst_release(dp);
		break;
	case 6: {
		int ret = t2s_dp_check_pll_lock(dp);

		dev_info(dp->dev, "combo step6 pll_lock ret %d\n", ret);
		break;
	}
	default:
		dev_info(dp->dev, "combo step %ld unknown\n", step);
		return -EINVAL;
	}
	dev_info(dp->dev, "combo step %ld DONE\n", step);
	return len;
}

static const struct file_operations t2s_dp_combo_step_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_combo_step_write,
};

static const struct file_operations t2s_dp_train_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_train_write,
};

static int t2s_dp_mux_on(struct t2s_dp *dp, int orient)
{
	int dir, sbu, pn;

	if (dp->aux_oe)
		gpiod_set_value(dp->aux_oe, 0);	/* vendor: OE low = aux switch on */
	msleep(100);
	/* orient: -1 auto (usb_dir pin for both), 0:(sbu0,pn0) 1:(sbu1,pn1)
	 * 2:(sbu0,pn1) 3:(sbu1,pn0). Vendor: sbu_sel = usb_dir level. */
	if (orient >= 0 && orient <= 3) {
		sbu = (orient == 1 || orient == 3) ? 1 : 0;
		pn = (orient == 1 || orient == 2) ? 1 : 0;
		dir = orient;
	} else {
		dir = dp->usb_dir ? gpiod_get_value(dp->usb_dir) : 0;
		if (dir < 0)
			dir = 0;
		sbu = dir;
		/* Empirically AUX works iff pn_inv == sbu_sel ^ dir
		 * (vendor never sets PN_INV; with sbu=dir this is 0). */
		pn = sbu ^ dir;
	}
	if (dp->sbu_sel)
		gpiod_set_value(dp->sbu_sel, sbu);
	t2s_dp_rmw(dp, DP_AUX_CONTROL, DP_AUX_PN_INV, pn ? DP_AUX_PN_INV : 0);
	dev_info(dp->dev, "mux on: sbu_sel=%d pn_inv=%d (oe=0)\n", sbu, pn);
	return dir;
}

static ssize_t t2s_dp_aux_read_write(struct file *f, const char __user *ubuf,
				     size_t len, loff_t *pos)
{
	struct t2s_dp *dp = f->private_data;
	char buf[64];
	u32 addr, length;
	int orient = -1, dir, ret;
	u8 data[16] = { 0 };

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	if (sscanf(buf, "%x %u %d", &addr, &length, &orient) < 2)
		return -EINVAL;
	dir = t2s_dp_mux_on(dp, orient);
	ret = t2s_dp_aux_read(dp, addr, length, data);
	if (ret)
		dev_info(dp->dev, "AUX read addr=%#x len=%u orient=%d(dir=%d) ret=%d\n",
			 addr, length, orient, dir, ret);
	else
		dev_info(dp->dev, "AUX read addr=%#x len=%u orient=%d(dir=%d) ret=0 data=%16ph\n",
			 addr, length, orient, dir, data);
	return ret ? ret : len;
}

static const struct file_operations t2s_dp_aux_read_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.write = t2s_dp_aux_read_write,
};

static int t2s_dp_mux_show(struct seq_file *m, void *v)
{
	struct t2s_dp *dp = m->private;
	u32 hpd = readl(dp->ctrl + 0x28);

	seq_printf(m, "usb_dir=%d aux_oe=%d sbu_sel=%d HPD_CTRL=0x%08x HPD_STATUS=%d\n",
		   dp->usb_dir ? gpiod_get_value(dp->usb_dir) : -1,
		   dp->aux_oe ? gpiod_get_value(dp->aux_oe) : -1,
		   dp->sbu_sel ? gpiod_get_value(dp->sbu_sel) : -1,
		   hpd, !!(hpd & BIT(8)));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_dp_mux);

/* PHY window access test (CMN_REG0000/0008/000A). WARNING: if the
 * PHY block is still gated this readl stalls the interconnect and
 * hangs the phone (observed). Only cat after stage-E s2mpu wakeup. */
static int t2s_dp_phytest_show(struct seq_file *m, void *v)
{
	struct t2s_dp *dp = m->private;

	if (!dp->phy) {
		seq_puts(m, "no phy mapping\n");
		return 0;
	}
	seq_printf(m, "CMN_REG0000(+0x00)=0x%08x\n", readl(dp->phy + 0x00));
	seq_printf(m, "CMN_REG0008(+0x20)=0x%08x\n", readl(dp->phy + 0x20));
	seq_printf(m, "CMN_REG000A(+0x28)=0x%08x\n", readl(dp->phy + 0x28));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_dp_phytest);

static struct t2s_dp *t2s_dp_inst;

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
	t2s_dp_inst = dp;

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

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "combo-ctrl");
	if (!res)
		res = platform_get_resource(pdev, IORESOURCE_MEM, 2);
	if (res) {
		/* devm_ioremap (not _resource): t2s_usbphy already owns
		 * this window; resource-exclusive mapping fails -EBUSY. */
		dp->combo_ctrl = devm_ioremap(&pdev->dev, res->start,
					      resource_size(res));
		if (IS_ERR(dp->combo_ctrl))
			dp->combo_ctrl = NULL;
	}
	dev_info(dp->dev, "combo_ctrl mapping: %p (res=%p)\n",
		 dp->combo_ctrl, res);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "decon2");
	if (res) {
		dp->decon2 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->decon2))
			dp->decon2 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "decon-sub");
	if (res) {
		dp->decon_sub = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->decon_sub))
			dp->decon_sub = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dpp2");
	if (res) {
		dp->dpp2 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->dpp2))
			dp->dpp2 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "winregs");
	if (res) {
		dp->winregs = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->winregs))
			dp->winregs = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "wincon2");
	if (res) {
		dp->wincon2 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->wincon2))
			dp->wincon2 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "dpp2-reg2");
	if (res) {
		dp->dpp2_reg2 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->dpp2_reg2))
			dp->dpp2_reg2 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "cmu-dpub");
	if (res) {
		dp->cmu_dpub = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->cmu_dpub))
			dp->cmu_dpub = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "cmu-dpuf1");
	if (res) {
		dp->cmu_dpuf1 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->cmu_dpuf1))
			dp->cmu_dpuf1 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "cmu-dpuf0");
	if (res) {
		dp->cmu_dpuf0 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->cmu_dpuf0))
			dp->cmu_dpuf0 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "sysmmu-d0");
	if (res) {
		dp->sysmmu_d0 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->sysmmu_d0))
			dp->sysmmu_d0 = NULL;
	}
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "sysmmu-d1");
	if (res) {
		dp->sysmmu_d1 = devm_ioremap_resource(&pdev->dev, res);
		if (IS_ERR(dp->sysmmu_d1))
			dp->sysmmu_d1 = NULL;
	}
	dev_info(dp->dev, "decon2=%p decon_sub=%p dpp2=%p winregs=%p wincon2=%p\n",
		 dp->decon2, dp->decon_sub, dp->dpp2, dp->winregs,
		 dp->wincon2);

	dp->pmu = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
						 "samsung,pmu-syscon");
	if (IS_ERR(dp->pmu)) {
		dev_warn(dp->dev, "no PMU syscon (%ld), PHY isolation skipped\n",
			 PTR_ERR(dp->pmu));
		dp->pmu = NULL;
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

	mutex_init(&dp->aux_lock);
	dp->aux_oe = devm_gpiod_get_optional(&pdev->dev, "aux-sw-oe",
					     GPIOD_OUT_HIGH);
	if (IS_ERR(dp->aux_oe)) {
		dev_warn(dp->dev, "aux-sw-oe gpio: %ld\n", PTR_ERR(dp->aux_oe));
		dp->aux_oe = NULL;
	}
	dp->sbu_sel = devm_gpiod_get_optional(&pdev->dev, "sbu-sw-sel",
					      GPIOD_OUT_LOW);
	if (IS_ERR(dp->sbu_sel)) {
		dev_warn(dp->dev, "sbu-sw-sel gpio: %ld\n", PTR_ERR(dp->sbu_sel));
		dp->sbu_sel = NULL;
	}
	dp->usb_dir = devm_gpiod_get_optional(&pdev->dev, "usb-dir", GPIOD_IN);
	if (IS_ERR(dp->usb_dir)) {
		dev_warn(dp->dev, "usb-dir gpio: %ld\n", PTR_ERR(dp->usb_dir));
		dp->usb_dir = NULL;
	}
	dev_info(dp->dev, "mux gpios: oe=%d sbu_sel=%d usb_dir=%d\n",
		 dp->aux_oe ? gpiod_get_value(dp->aux_oe) : -1,
		 dp->sbu_sel ? gpiod_get_value(dp->sbu_sel) : -1,
		 dp->usb_dir ? gpiod_get_value(dp->usb_dir) : -1);

	dev_info(dp->dev, "probe (read-only milestone 1):\n");
	t2s_dp_dump_regs(dp, NULL);

	dp->dbg = debugfs_create_dir("t2s-dp", NULL);
	if (!IS_ERR(dp->dbg)) {
		debugfs_create_file("regs", 0444, dp->dbg, dp,
				    &t2s_dp_regs_fops);
		debugfs_create_file("mux", 0444, dp->dbg, dp,
				    &t2s_dp_mux_fops);
		debugfs_create_file("aux_read", 0200, dp->dbg, dp,
				    &t2s_dp_aux_read_fops);
		debugfs_create_file("phytest", 0444, dp->dbg, dp,
				    &t2s_dp_phytest_fops);
		debugfs_create_file("edid", 0200, dp->dbg, dp,
				    &t2s_dp_edid_fops);
		debugfs_create_file("train", 0200, dp->dbg, dp,
				    &t2s_dp_train_fops);
		debugfs_create_file("combo_step", 0200, dp->dbg, dp,
				    &t2s_dp_combo_step_fops);
		debugfs_create_file("vidtest", 0200, dp->dbg, dp,
				    &t2s_dp_vidtest_fops);
		debugfs_create_file("cmu", 0444, dp->dbg, dp,
				    &t2s_dp_cmu_fops);
		debugfs_create_file("regdump", 0444, dp->dbg, dp,
				    &t2s_dp_regdump_fops);
		debugfs_create_file("vidstate", 0444, dp->dbg, dp,
				    &t2s_dp_vidstate_fops);
		debugfs_create_file("decon2", 0200, dp->dbg, dp,
				    &t2s_dp_decon2_fops);
		debugfs_create_file("route", 0200, dp->dbg, dp,
				    &t2s_dp_route_fops);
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

/* --- exports for exynos2100-scanout external DP connector --- */
extern bool t2s_muic_dp_connected(void);
extern void x2100_dp_hotplug(void) __attribute__((weak));

bool t2s_dp_ext_connected(void)
{
	return t2s_dp_inst && t2s_muic_dp_connected();
}
EXPORT_SYMBOL_GPL(t2s_dp_ext_connected);

int t2s_dp_ext_edid(u8 *buf)
{
	int ret, i;

	if (!t2s_dp_inst || !buf)
		return -ENODEV;
	if (t2s_dp_edid_cached) {
		memcpy(buf, t2s_dp_edid_cache, 128);
		return 0;
	}
	/* No mux_on: it contends with MUIC pd_work on the opcode
	 * mailbox and hangs the kernel from get_modes context
	 * (bisected twice). AUX via fallback CVT mode instead. */
	t2s_dp_release_isolation(t2s_dp_inst);
	dev_info(t2s_dp_inst->dev, "ext_edid start\n");
	for (i = 0; i < 5; i++) {
		ret = t2s_dp_edid_read_block(t2s_dp_inst, 0, buf);
		if (!ret) {
			/* validate header+checksum before caching */
			unsigned int sum = 0;
			int j;

			for (j = 0; j < 128; j++)
				sum += buf[j];
			if ((sum & 0xff) == 0 &&
			    !memcmp(buf, "\x00\xff\xff\xff\xff\xff\xff\x00", 8)) {
				/* Strip extension claim: we serve only
				 * block 0; DRM rejects short EDIDs that
				 * promise extension blocks. Fix checksum. */
				unsigned int s2 = 0;
				int j2;

				buf[126] = 0;
				for (j2 = 0; j2 < 127; j2++)
					s2 += buf[j2];
				buf[127] = (u8)(-s2 & 0xff);
				memcpy(t2s_dp_edid_cache, buf, 128);
				t2s_dp_edid_cached = true;
				break;
			}
			ret = -EINVAL;
		}
		msleep(50);
	}
	dev_info(t2s_dp_inst->dev, "ext_edid ret %d cached %d\n",
		 ret, t2s_dp_edid_cached);
	return ret;
}
EXPORT_SYMBOL_GPL(t2s_dp_ext_edid);

int t2s_dp_ext_modeset(phys_addr_t fb_phys, u32 pitch, u32 height)
{
	if (!t2s_dp_inst)
		return -ENODEV;
	t2s_dp_inst->fb_pitch = pitch;
	t2s_dp_inst->fb_height = height;
	return t2s_dp_video_start(t2s_dp_inst, fb_phys);
}
EXPORT_SYMBOL_GPL(t2s_dp_ext_modeset);

void t2s_dp_ext_set_fb(phys_addr_t fb_phys, u32 pitch, u32 height)
{
	struct t2s_dp *dp = t2s_dp_inst;

	if (!dp || !dp->dpp2)
		return;
	/* Vendor per-flip: shadow BASE only + per-window SHD latch
	 * (cur writes + ALL_WIN latch stall DPP2 refetch after
	 * ~256-540 lines - bisected 2026-12-09). */
	writel((u32)fb_phys, dp->dpp2 + 0x440);
	writel((u32)fb_phys, dp->dpp2 + 0x444);
	/* SRC width = pitch/4 (DPP2 has no pitch register; SRC_SIZE
	 * width serves as pitch). Replugs where mutter allocates a
	 * differently-pitched fb must not reuse the 1920 template. */
	if (pitch >= 4 && (pitch & 3) == 0) {
		u32 src = readl(dp->dpp2 + 0x10);

		src = (src & 0xffff0000U) | (pitch / 4);
		writel(src, dp->dpp2 + 0x410);
	}
	t2s_dp_decon2_rmw(dp, D2_SHD_REQ, BIT(0), BIT(0));
}
EXPORT_SYMBOL_GPL(t2s_dp_ext_set_fb);

void t2s_dp_ext_blank(void)
{
	struct t2s_dp *dp = t2s_dp_inst;

	if (!dp || !dp->decon2)
		return;
	t2s_dp_decon2_rmw(dp, D2_GLOBAL_CON, D2_EN_F | D2_EN, 0);
}
EXPORT_SYMBOL_GPL(t2s_dp_ext_blank);

void t2s_dp_ext_hotplug(void)
{
	if (x2100_dp_hotplug)
		x2100_dp_hotplug();
}
EXPORT_SYMBOL_GPL(t2s_dp_ext_hotplug);

module_platform_driver(t2s_dp_driver);

MODULE_DESCRIPTION("t2s Exynos2100 DisplayPort probe (read-only)");
MODULE_LICENSE("GPL v2");

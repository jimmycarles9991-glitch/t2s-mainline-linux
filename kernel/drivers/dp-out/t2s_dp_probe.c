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
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/regmap.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>

struct t2s_dp {
	struct device *dev;
	void __iomem *ctrl;
	void __iomem *phy;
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
static void t2s_dp_phy_init(struct t2s_dp *dp)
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

	t2s_phy_rmw(dp, 0x2f4, 0x3, 0x3);	/* CMN00BD: deassert resets */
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
	/* SST video function enables (vendor function_enable) */
	t2s_dp_rmw(dp, 0x1c, BIT(0), BIT(0));
	t2s_dp_rmw(dp, 0x20, BIT(0), BIT(0));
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

/* --- combo PHY enable transplanted from vendor phy-exynos-usbdp-gen2.c --- */
#define EXYNOS_USBDP_CMN_0060					0x0060
#define EXYNOS_USBDP_CMN_0064					0x0064
#define EXYNOS_USBDP_CMN_0070					0x0070
#define EXYNOS_USBDP_CMN_008_0020	(0x0020)
#define EXYNOS_USBDP_CMN_014_0050	(0x0050)
#define EXYNOS_USBDP_CMN_015_0054	(0x0054)
#define EXYNOS_USBDP_CMN_016_0058	(0x0058)
#define EXYNOS_USBDP_CMN_017_005C	(0x005C)
#define EXYNOS_USBDP_CMN_R00B4_02D0	(0x02D0)
#define EXYNOS_USBDP_CMN_R01D_0074	(0x0074)
#define EXYNOS_USBDP_CMN_R024_0090	(0x0090)
#define EXYNOS_USBDP_CMN_R025_0094	(0x0094)
#define EXYNOS_USBDP_CMN_R031_00C4	(0x00C4)
#define EXYNOS_USBDP_CMN_R038_00E0	(0x00E0)
#define EXYNOS_USBDP_CMN_R041_0104	(0x0104)
#define EXYNOS_USBDP_CMN_R093_248	(0x0248)
#define EXYNOS_USBDP_CMN_R0EA_03A8	(0x03A8)
#define EXYNOS_USBDP_CMN_R0EB_03AC	(0x03AC)
#define EXYNOS_USBDP_CMN_R207_081C	(0x081C)
#define EXYNOS_USBDP_COM_CMN_A012C	(0x012C)
#define EXYNOS_USBDP_COM_CMN_A0134	(0x0134)
#define EXYNOS_USBDP_COM_CMN_A015C	(0x015C)
#define EXYNOS_USBDP_COM_CMN_A0174	(0x0174)
#define EXYNOS_USBDP_COM_CMN_A018C	(0x018C)
#define EXYNOS_USBDP_COM_CMN_A01AC	(0x01AC)
#define EXYNOS_USBDP_COM_CMN_A01BC	(0x01BC)
#define EXYNOS_USBDP_COM_CMN_A01C8	(0x01C8)
#define EXYNOS_USBDP_COM_CMN_A01F0	(0x01F0)
#define EXYNOS_USBDP_COM_CMN_A0208	(0x0208)
#define EXYNOS_USBDP_COM_CMN_A021C	(0x021C)
#define EXYNOS_USBDP_COM_CMN_A0220	(0x0220)
#define EXYNOS_USBDP_COM_CMN_A0228	(0x0228)
#define EXYNOS_USBDP_COM_CMN_A0258	(0x0258)
#define EXYNOS_USBDP_COM_CMN_A0288	(0x0288)
#define EXYNOS_USBDP_COM_CMN_A028C	(0x028C)
#define EXYNOS_USBDP_COM_CMN_A0308	(0x0308)
#define EXYNOS_USBDP_COM_CMN_A0310	(0x0310)
#define EXYNOS_USBDP_COM_CMN_A0350	(0x0350)
#define EXYNOS_USBDP_COM_CMN_A038C	(0x038C)
#define EXYNOS_USBDP_COM_CMN_A0830	(0x0830)
#define EXYNOS_USBDP_COM_CMN_A1830	(0x1830)
#define EXYNOS_USBDP_COM_CMN_A2030	(0x2030)
#define EXYNOS_USBDP_COM_TRSV_028C	(0x0A30)
#define EXYNOS_USBDP_COM_TRSV_02BC	(0x0AF0)
#define EXYNOS_USBDP_COM_TRSV_02BD	(0x0AF4)
#define EXYNOS_USBDP_COM_TRSV_0400	(0x1000)
#define EXYNOS_USBDP_COM_TRSV_0404	(0x1010)
#define EXYNOS_USBDP_COM_TRSV_0405	(0x1014)
#define EXYNOS_USBDP_COM_TRSV_0406	(0x1018)
#define EXYNOS_USBDP_COM_TRSV_041F	(0x107C)
#define EXYNOS_USBDP_COM_TRSV_068C	(0x1A30)
#define EXYNOS_USBDP_COM_TRSV_06BC	(0x1AF0)
#define EXYNOS_USBDP_COM_TRSV_06BD	(0x1AF4)
#define EXYNOS_USBDP_COM_TRSV_0800	(0x2000)
#define EXYNOS_USBDP_COM_TRSV_0804	(0x2010)
#define EXYNOS_USBDP_COM_TRSV_0805	(0x2014)
#define EXYNOS_USBDP_COM_TRSV_0806	(0x2018)
#define EXYNOS_USBDP_COM_TRSV_081F	(0x207C)
#define EXYNOS_USBDP_COM_TRSV_A085C	(0x085C)
#define EXYNOS_USBDP_COM_TRSV_A09A4	(0x09A4)
#define EXYNOS_USBDP_COM_TRSV_A105C	(0x105C)
#define EXYNOS_USBDP_COM_TRSV_A185C	(0x185C)
#define EXYNOS_USBDP_COM_TRSV_A19A4	(0x19A4)
#define EXYNOS_USBDP_COM_TRSV_A205C	(0x205C)
#define EXYNOS_USBDP_TRSV_0878					0x0878
#define EXYNOS_USBDP_TRSV_0898					0x0898
#define EXYNOS_USBDP_TRSV_08DC	(0x08DC)
#define EXYNOS_USBDP_TRSV_0994					0x0994
#define EXYNOS_USBDP_TRSV_09AC	(0x09AC)
#define EXYNOS_USBDP_TRSV_0B04					0x0B04
#define EXYNOS_USBDP_TRSV_1878					0x1878
#define EXYNOS_USBDP_TRSV_1898					0x1898
#define EXYNOS_USBDP_TRSV_18DC	(0x18DC)
#define EXYNOS_USBDP_TRSV_1994					0x1994
#define EXYNOS_USBDP_TRSV_19AC	(0x19AC)
#define EXYNOS_USBDP_TRSV_R0235_08CC	(0x08CC)
#define EXYNOS_USBDP_TRSV_R0244_0910	(0x0910)
#define EXYNOS_USBDP_TRSV_R0266_0998	(0x0998)
#define EXYNOS_USBDP_TRSV_R0267_099C	(0x099C)
#define EXYNOS_USBDP_TRSV_R026A_09A8	(0x09A8)
#define EXYNOS_USBDP_TRSV_R027E_09F8	(0x09F8)
#define EXYNOS_USBDP_TRSV_R028B_0A2C	(0x0A2C)
#define EXYNOS_USBDP_TRSV_R02BE_0AF8	(0x0AF8)
#define EXYNOS_USBDP_TRSV_R02BF_0AFC	(0x0AFC)
#define EXYNOS_USBDP_TRSV_R02C0_0B00	(0x0B00)
#define EXYNOS_USBDP_TRSV_R040C_1030	(0x1030)
#define EXYNOS_USBDP_TRSV_R0644_1910	(0x1910)
#define EXYNOS_USBDP_TRSV_R27F_09FC	(0x09FC)
#define EXYNOS_USBDP_TRSV_R2A6_0A98	(0x0A98)
#define EXYNOS_USBDP_TRSV_R41E_1078	(0x1078)
#define EXYNOS_USBDP_TRSV_R607_181C	(0x181C)
#define EXYNOS_USBDP_TRSV_R633_18CC	(0x18CC)
#define EXYNOS_USBDP_TRSV_R666_1998	(0x1998)
#define EXYNOS_USBDP_TRSV_R667_199C	(0x199C)
#define EXYNOS_USBDP_TRSV_R66A_19A8	(0x19A8)
#define EXYNOS_USBDP_TRSV_R67E_19F8	(0x19F8)
#define EXYNOS_USBDP_TRSV_R67F_19FC	(0x19FC)
#define EXYNOS_USBDP_TRSV_R68B_1A2C	(0x1A2C)
#define EXYNOS_USBDP_TRSV_R6A6_1A98	(0x1A98)
#define EXYNOS_USBDP_TRSV_R6BE_1AF8	(0x1AF8)
#define EXYNOS_USBDP_TRSV_R6BF_1AFC	(0x1AFC)
#define EXYNOS_USBDP_TRSV_R6C0_1B00	(0x1B00)
#define EXYNOS_USBDP_TRSV_R81E_2078	(0x2078)
#define SIGVAL_FILTER_VAL	0x0
#define USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_COARSE_MSK		USBDP_COMBO_G2_REG_MSK(3, 3)
#define USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_COARSE_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 3, 3)
#define USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_FINE_MSK		USBDP_COMBO_G2_REG_MSK(0, 3)
#define USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_FINE_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 3)
#define USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_COARSE_MSK		USBDP_COMBO_G2_REG_MSK(4, 4)
#define USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_COARSE_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 4, 4)
#define USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_FINE_MSK		USBDP_COMBO_G2_REG_MSK(0, 4)
#define USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_FINE_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 4)
#define USBDP_CMN_001C_LCPLL_ANA_LPF_C_SEL_FINE_MSK		USBDP_COMBO_G2_REG_MSK(4, 3)
#define USBDP_CMN_001C_LCPLL_ANA_LPF_C_SEL_FINE_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 4, 3)
#define USBDP_CMN_001C_LCPLL_ANA_LPF_R_SEL_COARSE_MSK		USBDP_COMBO_G2_REG_MSK(0, 4)
#define USBDP_CMN_001C_LCPLL_ANA_LPF_R_SEL_COARSE_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 4)
#define USBDP_CMN_008_ANA_AUX_RX_TERM_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_008_ANA_AUX_TX_TERM_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_CMN_014_ANA_LCPLL_AVC_CNT_RUN_NUM_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 6)
#define USBDP_CMN_015_ANA_LCPLL_AVC_EN					USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_CMN_015_ANA_LCPLL_AVC_FORCE_EN				USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_CMN_016_ANA_LCPLL_AVC_MAN_CAP_BIAS_CODE_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 3, 3)
#define USBDP_CMN_016_ANA_LCPLL_AVC_VCI_MAX_SEL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_CMN_017_ANA_LCPLL_AVC_VCI_MID_SEL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 3, 3)
#define USBDP_CMN_017_ANA_LCPLL_AVC_VCI_MIN_SEL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_CMN_01D_LCPLL_ANA_LPF_R_SEL_FINE_MASK			USBDP_COMBO_G2_REG_MSK(4, 4)
#define USBDP_CMN_01D_LCPLL_ANA_LPF_R_SEL_FINE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_CMN_024_ANA_LCPLL_PMS_MDIV_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_025_ANA_LCPLL_PMS_MDIV_AFC_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_031_ANA_LCPLL_SDM_PH_NUM_SEL				USBDP_COMBO_G2_REG_MSK(6, 1)
#define USBDP_CMN_038_ANA_LCPLL_CD_HSCLK_EAST_EN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_CMN_038_ANA_LCPLL_CD_HSCLK_WEST_EN			USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_CMN_038_OVRD_LCPLL_CD_VREG_EN				USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_CMN_A012C_ROPLL_ANA_CPP_CTRL_FINE_MASK			USBDP_COMBO_G2_REG_MSK(0, 4)
#define USBDP_CMN_A012C_ROPLL_ANA_CPP_CTRL_FINE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_A0134_ROPLL_ANA_LPF_R_SEL_FINE_MASK			USBDP_COMBO_G2_REG_MSK(0, 4)
#define USBDP_CMN_A0134_ROPLL_ANA_LPF_R_SEL_FINE_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_A015C_ROPLL_PMS_MDIV_RBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_A0174_ROPLL_PMS_MDIV_AFC_RBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_A018C_ROPLL_PMS_SDIV_HBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_A018C_ROPLL_PMS_SDIV_RBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_CMN_A01AC_ROPLL_SDM_DENOM_RBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_A01BC_ROPLL_SDM_NUMERATOR_SIGN_RBR			USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_CMN_A01C8_ROPLL_SDM_NUMERATOR_RBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_A01F0_ROPLL_SDC_NUMERATOR_RBR_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_A0208_ROPLL_SDC_DENOMINATOR_RBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 8)
#define USBDP_CMN_A021C_ANA_ROPLL_SSC_FM_DEVIATION_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 6)
#define USBDP_CMN_A0220_ANA_ROPLL_SSC_FM_FREQ_MASK			USBDP_COMBO_G2_REG_MSK(2, 5)
#define USBDP_CMN_A0220_ANA_ROPLL_SSC_FM_FREQ_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 2, 5)
#define USBDP_CMN_A0228_ANA_ROPLL_CD_HSCLK_EAST_EN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_CMN_A0228_ANA_ROPLL_CD_HSCLK_WEST_EN			USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_CMN_A0228_OVRD_ROPLL_CD_VREG_EN				USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_CMN_A0258_CMN_LCPLL_ALONE_MODE				USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_CMN_A0258_OVRD_CMN_RATE					USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_CMN_A0288_DP_LANE_EN_SET(_x)				USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_A0288_LANE_MUX_SEL_DP_SET(_x)				USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_CMN_A028C_OVRD_RX_CDR_DATA_MODE_EXIT			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_CMN_A028C_RX_CDR_DATA_MODE_EXIT				USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_CMN_A0308_PCS_BGR_EN					USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_CMN_A0308_PCS_BIAS_EN					USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_CMN_A0308_PCS_PM_STATE_MASK				USBDP_COMBO_G2_REG_MSK(4, 3)
#define USBDP_CMN_A0310_OVRD_PCS_PLL_EN					USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_CMN_A0310_PCS_INIT_RSTN					USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_CMN_A0310_PCS_LANE_RSTN					USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_CMN_A0310_PCS_PLL_EN					USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_CMN_A0350_ANA_LCPLL_LOCK_DONE				USBDP_COMBO_G2_REG_MSK(7, 1)
#define USBDP_CMN_A038C_CDR_WATCHDOG_EN					USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_CMN_A038C_DP_CMN_RSTN					USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_CMN_A038C_DP_INIT_RSTN					USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_CMN_A0830_LN0_TX_JEQ_EVEN_CTRL_SP_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_A1830_LN2_TX_JEQ_EVEN_CTRL_SP_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_CMN_R00B4_CDR_LOCK_DELAY_CODE_MASK			USBDP_COMBO_G2_REG_MSK(5, 3)
#define USBDP_CMN_R00B4_CDR_LOCK_DELAY_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 5, 3)
#define USBDP_CMN_R00B4_RX_OC_DONE_DELAY_CODE_MASK			USBDP_COMBO_G2_REG_MSK(2, 3)
#define USBDP_CMN_R00B4_RX_OC_DONE_DELAY_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 2, 3)
#define USBDP_CMN_R00B4_SSC_EN						USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_CMN_R041_PLL_CD_HSCLK_EAST_CTRL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_CMN_R041_PLL_CD_HSCLK_WEST_CTRL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 2)
#define USBDP_CMN_R041_PLL_CD_RSTN_SEL_EAST				USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_CMN_R041_PLL_CD_RSTN_SEL_WAST				USBDP_COMBO_G2_REG_MSK(6, 1)
#define USBDP_CMN_R093_PLL_CD_HSCLK_EAST_CTRL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_CMN_R093_PLL_CD_HSCLK_WEST_CTRL_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 2)
#define USBDP_CMN_R093_PLL_CD_RSTN_SEL_EAST				USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_CMN_R093_PLL_CD_RSTN_SEL_WAST				USBDP_COMBO_G2_REG_MSK(6, 1)
#define USBDP_CMN_R0EA_TX_DRV_LFPS_MODE_IDRV_IUP_CTRL_MSK		USBDP_COMBO_G2_REG_MSK(0, 3)
#define USBDP_CMN_R0EA_TX_DRV_LFPS_MODE_IDRV_IUP_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_CMN_R0EV_TX_DRV_LFPS_MODE_IDRV_IDN_CTRL_MSK		USBDP_COMBO_G2_REG_MSK(1, 3)
#define USBDP_CMN_R0EV_TX_DRV_LFPS_MODE_IDRV_IDN_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 1, 3)
#define USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IDN_CTRL_MSK			USBDP_COMBO_G2_REG_MSK(5, 3)
#define USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IDN_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 5, 3)
#define USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IUP_CTRL_MSK			USBDP_COMBO_G2_REG_MSK(2, 3)
#define USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IUP_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 3)
#define USBDP_COMBO_G2_BIT_MASK(_bw)		USBDP_COMBO_G2_BIT_MASK_##_bw
#define USBDP_COMBO_G2_REG_CLR(_pos, _B)	~(USBDP_COMBO_G2_REG_MSK(_pos, _B))
#define USBDP_COMBO_G2_BIT_MASK_1		0x1
#define USBDP_COMBO_G2_BIT_MASK_2		0x3
#define USBDP_COMBO_G2_BIT_MASK_3		0x7
#define USBDP_COMBO_G2_BIT_MASK_4		0xF
#define USBDP_COMBO_G2_BIT_MASK_5		0x1F
#define USBDP_COMBO_G2_BIT_MASK_6		0x3F
#define USBDP_COMBO_G2_BIT_MASK_7		0x7F
#define USBDP_COMBO_G2_BIT_MASK_8		0xFF
#define USBDP_COMBO_G2_BIT_MASK_9		0x1FF
#define USBDP_COMBO_G2_BIT_MASK_10		0x3FF
#define USBDP_COMBO_G2_BIT_MASK_11		0x7FF
#define USBDP_COMBO_G2_BIT_MASK_12		0xFFF
#define USBDP_COMBO_G2_BIT_MASK_13		0x1FFF
#define USBDP_COMBO_G2_BIT_MASK_14		0x3FFF
#define USBDP_COMBO_G2_BIT_MASK_15		0x7FFF
#define USBDP_COMBO_G2_BIT_MASK_16		0xFFFF
#define USBDP_COMBO_G2_BIT_MASK_17		0x1FFFF
#define USBDP_COMBO_G2_BIT_MASK_18		0x3FFFF
#define USBDP_COMBO_G2_BIT_MASK_19		0x7FFFF
#define USBDP_COMBO_G2_BIT_MASK_20		0xFFFFF
#define USBDP_COMBO_G2_BIT_MASK_21		0x1FFFFF
#define USBDP_COMBO_G2_BIT_MASK_22		0x3FFFFF
#define USBDP_COMBO_G2_BIT_MASK_23		0x7FFFFF
#define USBDP_COMBO_G2_BIT_MASK_24		0xFFFFFF
#define USBDP_COMBO_G2_BIT_MASK_25		0x1FFFFFF
#define USBDP_COMBO_G2_BIT_MASK_26		0x3FFFFFF
#define USBDP_COMBO_G2_BIT_MASK_27		0x7FFFFFF
#define USBDP_COMBO_G2_BIT_MASK_28		0xFFFFFFF
#define USBDP_COMBO_G2_BIT_MASK_29		0x1FFFFFFF
#define USBDP_COMBO_G2_BIT_MASK_30		0x3FFFFFFF
#define USBDP_COMBO_G2_BIT_MASK_31		0x7FFFFFFF
#define USBDP_COMBO_G2_BIT_MASK_32		0xFFFFFFFF
#define USBDP_COMBO_G2_BIT_MASK(_bw)		USBDP_COMBO_G2_BIT_MASK_##_bw
#define USBDP_COMBO_G2_REG_GET(_reg, _pos, _B)	((_reg & (USBDP_COMBO_G2_BIT_MASK(_B) << _pos)) >> _pos)
#define USBDP_COMBO_G2_REG_MSK(_pos, _B)	(USBDP_COMBO_G2_BIT_MASK(_B) << _pos)
#define USBDP_COMBO_G2_REG_SET(_val, _pos, _B)	((_val & USBDP_COMBO_G2_BIT_MASK(_B)) << _pos)
#define USBDP_TRSV_0226_LN0_RX_CDR_MDIV_SEL_PLL_SP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 4, 4)
#define USBDP_TRSV_0226_LN0_RX_CDR_MDIV_SEL_PLL_SSP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 4)
#define USBDP_TRSV_0237_LN0_ANA_RX_CTLE_HF_EN			USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_0237_LN0_RX_CTLE_EN				USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_TRSV_0237_LN0_RX_CTLE_MF_FWD_EN			USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_0237_LN0_RX_CTLE_OC_EN			USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_0237_OVRD_LN0_RX_CTLE_EN			USBDP_COMBO_G2_REG_MSK(6, 1)
#define USBDP_TRSV_0237_OVRD_LN0_RX_CTLE_MF_FWD_EN		USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_0237_OVRD_LN0_RX_CTLE_OC_EN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_TRSV_0265_LN0_RX_DFE_VGA_RL_CTRL_SP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 3, 3)
#define USBDP_TRSV_0265_LN0_RX_DFE_VGA_RL_CTRL_SSP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 3)
#define USBDP_TRSV_028C_LN0_RX_SSLMS_ADAP_COEF_SEL_CLR		USBDP_COMBO_G2_REG_CLR(0, 8)
#define USBDP_TRSV_02BC_LN0_TG_RX_SIGVAL_LPF_DELAY_TIME_CLR		USBDP_COMBO_G2_REG_CLR(2, 3)
#define USBDP_TRSV_02BC_LN0_TG_RX_SIGVAL_LPF_DELAY_TIME_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 2, 3)
#define USBDP_TRSV_02BD_LN0_RX_RCAL_OPT_CODE(_x)	USBDP_COMBO_G2_REG_SET(_x, 4, 2)
#define USBDP_TRSV_02C1_LN0_MISC_TX_CLK_SRC			USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_0400_LN1_ANA_TX_DRV_BEACON_LFPS_SYNC_EN	USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_0400_OVRD_LN1_TX_DRV_BEACON_LFPS_OUT_EN	USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_TRSV_041F_LN1_TX_RCAL_DN_OPT_CODE(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_TRSV_041F_LN1_TX_RCAL_DN_OPT_CODE_CLR		USBDP_COMBO_G2_REG_CLR(0, 2)
#define USBDP_TRSV_041F_LN1_TX_RCAL_UP_OPT_CODE(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 2)
#define USBDP_TRSV_041F_LN1_TX_RCAL_UP_OPT_CODE_CLR		USBDP_COMBO_G2_REG_CLR(2, 2)
#define USBDP_TRSV_0626_LN2_RX_CDR_MDIV_SEL_PLL_SP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 4, 4)
#define USBDP_TRSV_0626_LN2_RX_CDR_MDIV_SEL_PLL_SSP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 4)
#define USBDP_TRSV_0637_LN2_ANA_RX_CTLE_HF_EN			USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_0637_LN2_RX_CTLE_EN				USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_TRSV_0637_LN2_RX_CTLE_MF_FWD_EN			USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_0637_LN2_RX_CTLE_OC_EN			USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_0637_OVRD_LN2_RX_CTLE_EN			USBDP_COMBO_G2_REG_MSK(6, 1)
#define USBDP_TRSV_0637_OVRD_LN2_RX_CTLE_MF_FWD_EN		USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_0637_OVRD_LN2_RX_CTLE_OC_EN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_TRSV_0665_LN2_RX_DFE_VGA_RL_CTRL_SP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 3, 3)
#define USBDP_TRSV_0665_LN2_RX_DFE_VGA_RL_CTRL_SSP_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 0, 3)
#define USBDP_TRSV_066B_LN2_ANA_RX_SQHS_DIFN_OC_CODE_SIGN	USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_066B_LN2_ANA_RX_SQ_VREF_820M_SEL_CLR		USBDP_COMBO_G2_REG_CLR(5, 2)
#define USBDP_TRSV_066B_LN2_RX_SQHS_DIFN_OC_EN			USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_066B_LN2_RX_SQHS_EN				USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_066B_OVRD_LN2_RX_SQHS_DIFN_OC_EN		USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_066B_OVRD_LN2_RX_SQHS_EN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_TRSV_068C_LN2_RX_SSLMS_ADAP_COEF_SEL_CLR		USBDP_COMBO_G2_REG_CLR(0, 8)
#define USBDP_TRSV_06BC_LN2_TG_RX_SIGVAL_LPF_DELAY_TIME_CLR		USBDP_COMBO_G2_REG_CLR(2, 3)
#define USBDP_TRSV_06BC_LN2_TG_RX_SIGVAL_LPF_DELAY_TIME_SET(_val)	USBDP_COMBO_G2_REG_SET(_val, 2, 3)
#define USBDP_TRSV_06BD_LN2_RX_RCAL_OPT_CODE(_x)	USBDP_COMBO_G2_REG_SET(_x, 4, 2)
#define USBDP_TRSV_0800_LN3_ANA_TX_DRV_BEACON_LFPS_SYNC_EN	USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_0800_OVRD_LN3_TX_DRV_BEACON_LFPS_OUT_EN	USBDP_COMBO_G2_REG_MSK(5, 1)
#define USBDP_TRSV_081F_LN3_TX_RCAL_DN_OPT_CODE(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_TRSV_081F_LN3_TX_RCAL_DN_OPT_CODE_CLR		USBDP_COMBO_G2_REG_CLR(0, 2)
#define USBDP_TRSV_081F_LN3_TX_RCAL_UP_OPT_CODE(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 2)
#define USBDP_TRSV_081F_LN3_TX_RCAL_UP_OPT_CODE_CLR		USBDP_COMBO_G2_REG_CLR(2, 2)
#define USBDP_TRSV_09AC_LN0_ANA_RX_SQHS_DIFN_OC_CODE_SIGN	USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_09AC_LN0_ANA_RX_SQ_VREF_820M_SEL_CLR		USBDP_COMBO_G2_REG_CLR(5, 2)
#define USBDP_TRSV_09AC_LN0_RX_SQHS_DIFN_OC_EN			USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_09AC_LN0_RX_SQHS_EN				USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_09AC_OVRD_LN0_RX_SQHS_DIFN_OC_EN		USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_09AC_OVRD_LN0_RX_SQHS_EN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_TRSV_A085C_LN0_TX_LANE_LC_RO_CLK_SEL_SP			USBDP_COMBO_G2_REG_MSK(7, 1)
#define USBDP_TRSV_A09A4_LN0_ANA_RX_RTERM_INCM_SW_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 2)
#define USBDP_TRSV_A09A4_LN0_ANA_RX_RTERM_INCM_VCM_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_TRSV_A105C_OVRD_LN1_TX_SER_VREG_EN			USBDP_COMBO_G2_REG_MSK(7, 1)
#define USBDP_TRSV_A185C_OVRD_LN2_TX_SER_VREG_EN			USBDP_COMBO_G2_REG_MSK(7, 1)
#define USBDP_TRSV_A19A4_LN2_ANA_RX_RTERM_INCM_SW_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 2)
#define USBDP_TRSV_A19A4_LN2_ANA_RX_RTERM_INCM_VCM_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_TRSV_A205C_OVRD_LN3_TX_SER_VREG_EN			USBDP_COMBO_G2_REG_MSK(7, 1)
#define USBDP_TRSV_R0235_LN0_RX_CDR_VCO_FREQ_BOOST_HBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_TRSV_R0235_LN0_RX_CDR_VCO_FREQ_BOOST_RBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_TRSV_R0244_LN0_RX_CTLE_I_HF_CTRL_SP_MSK			USBDP_COMBO_G2_REG_MSK(0, 3)
#define USBDP_TRSV_R0244_LN0_RX_CTLE_I_HF_CTRL_SP_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_TRSV_R0244_LN0_RX_CTLE_I_MF_FWD_CTRL_HBR3_MSK		USBDP_COMBO_G2_REG_MSK(3, 3)
#define USBDP_TRSV_R0244_LN0_RX_CTLE_I_MF_FWD_CTRL_HBR3_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 3, 3)
#define USBDP_TRSV_R0266_LN0_RX_DFE_VGA_RL_CTRL_HBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_TRSV_R0266_LN0_RX_DFE_VGA_RL_CTRL_RBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 3, 3)
#define USBDP_TRSV_R0267_LN0_ANA_RX_DFE_VGA_PBIAS_CTRL_MSK		USBDP_COMBO_G2_REG_MSK(0, 2)
#define USBDP_TRSV_R0267_LN0_RX_DFE_VGA_RL_CTRL_HBR2_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 5, 3)
#define USBDP_TRSV_R0267_LN0_RX_DFE_VGA_RL_CTRL_HBR3_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 3)
#define USBDP_TRSV_R026A_LN0_ANA_RX_RTERM_INCM_VCM_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 5, 2)
#define USBDP_TRSV_R026A_LN0_RX_RTERM_CM_PULLDN				USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_R026A_LN0_RX_RTERM_VCM_EN				USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_R026A_OVRD_LN0_RX_RTERM_CM_PULLDN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_TRSV_R026A_OVRD_LN0_RX_RTERM_VCM_EN			USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_R027E_LN0_RX_SSLMS_HF_INIT_MSK			USBDP_COMBO_G2_REG_MSK(0, 5)
#define USBDP_TRSV_R027E_LN0_RX_SSLMS_HF_INIT_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 5)
#define USBDP_TRSV_R028B_LN0_RX_SSLMS_ADPA_COEF_SEL8			USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_R02C0_LN0_TX_RCAL_DN_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_TRSV_R040C_LN1_TX_JEQ_EVEN_CTRL_SP_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_TRSV_R0644_LN2_RX_CTLE_I_HF_CTRL_SP_MSK			USBDP_COMBO_G2_REG_MSK(0, 3)
#define USBDP_TRSV_R0644_LN2_RX_CTLE_I_HF_CTRL_SP_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_TRSV_R0644_LN2_RX_CTLE_I_MF_FWD_CTRL_HBR3_MSK		USBDP_COMBO_G2_REG_MSK(3, 3)
#define USBDP_TRSV_R0644_LN2_RX_CTLE_I_MF_FWD_CTRL_HBR3_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 3, 3)
#define USBDP_TRSV_R20BE_LN0_TX_RCAL_UP_OPT_CODE_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_TRSV_R20BF_LN0_TX_RCAL_DN_OPT_CODE_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 4, 2)
#define USBDP_TRSV_R20BF_LN0_TX_RCAL_UP_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_TRSV_R27F_LN0_RX_SSLMS_MF_INIT_MSK			USBDP_COMBO_G2_REG_MSK(0, 5)
#define USBDP_TRSV_R27F_LN0_RX_SSLMS_MF_INIT_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 5)
#define USBDP_TRSV_R2A6_LN0_RX_CDR_FBB_FINE_CTRL_MSK			USBDP_COMBO_G2_REG_MSK(4, 4)
#define USBDP_TRSV_R2A6_LN0_RX_CDR_FBB_FINE_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_TRSV_R41E_LN0_RX_DFE_ADD_DIS				USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_R41E_LN2_RX_DFE_ADD_DIS				USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_R607_LN2_ANA_TX_DRV_ACCDRV_EN			USBDP_COMBO_G2_REG_MSK(0, 1)
#define USBDP_TRSV_R607_LN2_ANA_TX_DRV_IDRV_IDN_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 5, 3)
#define USBDP_TRSV_R607_LN2_ANA_TX_DRV_IDRV_IUP_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 3)
#define USBDP_TRSV_R607_LN2_ANA_TX_DRV_IDRV_VREF_SEL			USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_R633_LN2_RX_CDR_VCO_FREQ_BOOST_HBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_TRSV_R633_LN2_RX_CDR_VCO_FREQ_BOOST_RBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_TRSV_R666_LN2_RX_DFE_VGA_RL_CTRL_HRB_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 0, 3)
#define USBDP_TRSV_R666_LN2_RX_DFE_VGA_RL_CTRL_RBR_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 3, 3)
#define USBDP_TRSV_R667_LN2_RX_DFE_VGA_RL_CTRL_HRB2_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 5, 3)
#define USBDP_TRSV_R667_LN2_RX_DFE_VGA_RL_CTRL_HRB3_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 2, 3)
#define USBDP_TRSV_R66A_LN2_ANA_RX_RTERM_CM_PULLDN			USBDP_COMBO_G2_REG_MSK(3, 1)
#define USBDP_TRSV_R66A_LN2_ANA_RX_RTERM_INCM_VCM_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 5, 2)
#define USBDP_TRSV_R66A_LN2_RX_RTERM_VCM_EN				USBDP_COMBO_G2_REG_MSK(1, 1)
#define USBDP_TRSV_R66A_OVRD_LN2_ANA_RX_RTERM_CM_PULLDN			USBDP_COMBO_G2_REG_MSK(4, 1)
#define USBDP_TRSV_R66A_OVRD_LN2_RX_RTERM_VCM_EN			USBDP_COMBO_G2_REG_MSK(2, 1)
#define USBDP_TRSV_R67E_LN2_RX_SSLMS_HF_INIT_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 5)
#define USBDP_TRSV_R67F_LN2_RX_SSLMS_MF_INIT_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 5)
#define USBDP_TRSV_R6A6_LN2_RX_CDR_FBB_FINE_CTRL_MSK			USBDP_COMBO_G2_REG_MSK(4, 4)
#define USBDP_TRSV_R6A6_LN2_RX_CDR_FBB_FINE_CTRL_SET(_x)		USBDP_COMBO_G2_REG_SET(_x, 4, 4)
#define USBDP_TRSV_R6BE_LN2_TX_RCAL_UP_OPT_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 2)
#define USBDP_TRSV_R6BF_LN2_TX_RCAL_DN_OPT_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 2)
#define USBDP_TRSV_R6BF_LN2_TX_RCAL_UP_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 0, 4)
#define USBDP_TRSV_R6C0_LN2_TX_RCAL_DN_CODE_SET(_x)			USBDP_COMBO_G2_REG_SET(_x, 4, 4)

int t2s_dp_check_pll_lock(struct t2s_dp *dp)
{

	void __iomem *regs_base = dp->phy;
	u8 reg0350;
	//u8 reg0354;
	int cnt;

	for (cnt = 1000; cnt != 0; cnt--) {
		reg0350 = readl(regs_base + EXYNOS_USBDP_COM_CMN_A0350);
		if ((reg0350 & USBDP_CMN_A0350_ANA_LCPLL_LOCK_DONE))
			break;
		udelay(1);
	}

	if (!cnt)
		return -1;
	dev_info(dp->dev, "LC PLL Lock done\n");

	return 0;
}

#define SIGVAL_FILTER_VAL	0x0
#define CDR_FBB_FINE_VAL	0x2

void t2s_dp_combo_enable(struct t2s_dp *dp)
{
	void __iomem *regs_base = dp->phy;
	u32 reg;


#if !defined(CONFIG_SOC_EXYNOS9820_EVT0)
		/* { 2018.07.05 Power Optimization Code */
		reg = USBDP_CMN_A0830_LN0_TX_JEQ_EVEN_CTRL_SP_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0830);
		reg = USBDP_CMN_A1830_LN2_TX_JEQ_EVEN_CTRL_SP_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A1830);

		reg = USBDP_TRSV_A085C_LN0_TX_LANE_LC_RO_CLK_SEL_SP;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_A085C);
		reg = USBDP_TRSV_A185C_OVRD_LN2_TX_SER_VREG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_A185C);

		reg = USBDP_TRSV_R040C_LN1_TX_JEQ_EVEN_CTRL_SP_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R040C_1030);
		reg = USBDP_CMN_A1830_LN2_TX_JEQ_EVEN_CTRL_SP_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A2030);

		reg = USBDP_TRSV_A105C_OVRD_LN1_TX_SER_VREG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_A105C);
		reg = USBDP_TRSV_A205C_OVRD_LN3_TX_SER_VREG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_A205C);

		reg = 0;
		reg |= USBDP_CMN_A0228_ANA_ROPLL_CD_HSCLK_WEST_EN;
		reg |= USBDP_CMN_A0228_ANA_ROPLL_CD_HSCLK_EAST_EN;
		reg |= USBDP_CMN_A0228_OVRD_ROPLL_CD_VREG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0228);

		reg = 0;
		reg |= USBDP_CMN_R041_PLL_CD_RSTN_SEL_EAST;
		reg |= USBDP_CMN_R041_PLL_CD_RSTN_SEL_WAST;
		reg |= USBDP_CMN_R041_PLL_CD_HSCLK_WEST_CTRL_SET(0x0);
		reg |= USBDP_CMN_R041_PLL_CD_HSCLK_EAST_CTRL_SET(0x0);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R041_0104);

		reg = 0;
		reg |= USBDP_CMN_R093_PLL_CD_RSTN_SEL_EAST;
		reg |= USBDP_CMN_R093_PLL_CD_RSTN_SEL_WAST;
		reg |= USBDP_CMN_R093_PLL_CD_HSCLK_WEST_CTRL_SET(0x0);
		reg |= USBDP_CMN_R093_PLL_CD_HSCLK_EAST_CTRL_SET(0x0);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R093_248);
		/* } 2018.07.05 Power Optimization Code */

		/* UE_TASK: Check DP Reset and CDR Watchdog en
		 * writel(0x02, regs_base + 0x038c);
		 */
		reg = readl(regs_base + EXYNOS_USBDP_COM_CMN_A038C);
		reg &= ~USBDP_CMN_A038C_DP_INIT_RSTN;
		reg &= ~USBDP_CMN_A038C_DP_CMN_RSTN;
		reg |= USBDP_CMN_A038C_CDR_WATCHDOG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A038C);

		/* UE_TASK: ln0 / ln2 resered port
		 * writel(0x04, regs_base + 0x0878);
		 * writel(0x04, regs_base + 0x1878);
		 */
		reg = 0;
		writel(0x04, regs_base + EXYNOS_USBDP_TRSV_0878);
		writel(0x04, regs_base + EXYNOS_USBDP_TRSV_1878);

		/* UE_TASK: ln0 / ln2 rx rtem incm ctrl
		 * writel(0x07, regs_base + 0x09a4);
		 * writel(0x07, regs_base + 0x19a4);
		 */
		reg = 0;
		reg |= USBDP_TRSV_A09A4_LN0_ANA_RX_RTERM_INCM_SW_CTRL_SET(0x1);
		reg |= USBDP_TRSV_A09A4_LN0_ANA_RX_RTERM_INCM_VCM_CTRL_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_A09A4);
		reg = 0;
		reg |= USBDP_TRSV_A19A4_LN2_ANA_RX_RTERM_INCM_SW_CTRL_SET(0x1);
		reg |= USBDP_TRSV_A19A4_LN2_ANA_RX_RTERM_INCM_VCM_CTRL_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_A19A4);

		/* UE_TASK: ln0 / ln2 rx rterm vcm
		 * writel(0x22, regs_base + 0x09a8);
		 * writel(0x22, regs_base + 0x19a8);
		 */
		reg = 0;
		reg |= USBDP_TRSV_R026A_LN0_ANA_RX_RTERM_INCM_VCM_CTRL_SET(0x1);
		reg |= USBDP_TRSV_R026A_LN0_RX_RTERM_VCM_EN;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R026A_09A8);
		reg = 0;
		reg |= USBDP_TRSV_R66A_LN2_ANA_RX_RTERM_INCM_VCM_CTRL_SET(0x1);
		reg |= USBDP_TRSV_R66A_LN2_RX_RTERM_VCM_EN;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R66A_19A8);


		/* UE_TASK: ln0 / ln2 rx dfe vga rl sp /ssp ctrl
		 * writel(0x12, regs_base + 0x0994);
		 * writel(0x12, regs_base + 0x1994);
		 */
		reg = 0;
		reg |= USBDP_TRSV_0265_LN0_RX_DFE_VGA_RL_CTRL_SP_SET(0x2);
		reg |= USBDP_TRSV_0265_LN0_RX_DFE_VGA_RL_CTRL_SSP_SET(0x2);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_0994);
		reg = 0;
		reg |= USBDP_TRSV_0665_LN2_RX_DFE_VGA_RL_CTRL_SP_SET(0x2);
		reg |= USBDP_TRSV_0665_LN2_RX_DFE_VGA_RL_CTRL_SSP_SET(0x2);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_1994);

		/* UE_TASK: ln0 / ln2 rx dfe vga rl ctrl rbr,hbr
		 * writel(0x12, regs_base + 0x0998);
		 * writel(0x12, regs_base + 0x1998);
		 */
		reg = 0;
		reg |= USBDP_TRSV_R0266_LN0_RX_DFE_VGA_RL_CTRL_RBR_SET(0x2);
		reg |= USBDP_TRSV_R0266_LN0_RX_DFE_VGA_RL_CTRL_HBR_SET(0x2);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0266_0998);
		reg = 0;
		reg |= USBDP_TRSV_R666_LN2_RX_DFE_VGA_RL_CTRL_RBR_SET(0x2);
		reg |= USBDP_TRSV_R666_LN2_RX_DFE_VGA_RL_CTRL_HRB_SET(0x2);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R666_1998);

		/* UE_TASK: ln0 / ln2 rx dfe vga rl ctrl hbr2, hbr3
		 * writel(0x48, regs_base + 0x099c);
		 * writel(0x48, regs_base + 0x199c);
		 */
		reg = 0;
		reg |= USBDP_TRSV_R0267_LN0_RX_DFE_VGA_RL_CTRL_HBR2_SET(0x2);
		reg |= USBDP_TRSV_R0267_LN0_RX_DFE_VGA_RL_CTRL_HBR3_SET(0x2);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0267_099C);
		reg = 0;
		reg |= USBDP_TRSV_R667_LN2_RX_DFE_VGA_RL_CTRL_HRB2_SET(0x2);
		reg |= USBDP_TRSV_R667_LN2_RX_DFE_VGA_RL_CTRL_HRB3_SET(0x2);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R667_199C);

		/* UE_TASK: ln0 / ln2 rx cdr_mdiv_sel_pll sp, ssp
		 * writel(0x77, regs_base + 0x0898);
		 * writel(0x77, regs_base + 0x1898);
		 */
		reg = 0;
		reg |= USBDP_TRSV_0226_LN0_RX_CDR_MDIV_SEL_PLL_SP_SET(0x7);
		reg |= USBDP_TRSV_0226_LN0_RX_CDR_MDIV_SEL_PLL_SSP_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_0898);

		reg = 0;
		reg |= USBDP_TRSV_0626_LN2_RX_CDR_MDIV_SEL_PLL_SP_SET(0x7);
		reg |= USBDP_TRSV_0626_LN2_RX_CDR_MDIV_SEL_PLL_SSP_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_1898);

		/* UE_TASK: lcpll avc force enable
		 * writel(0x01, regs_base + 0x0054);
		 */
		reg = 0;
		reg |= USBDP_CMN_015_ANA_LCPLL_AVC_FORCE_EN;
		writel(reg, regs_base + EXYNOS_USBDP_CMN_015_0054);

		/* UE_TASK: lcpll cd vreg en, hsclk east/west en
		 * writel(0x38, regs_base + 0x00e0);
		 */
		reg = 0;
		reg |= USBDP_CMN_038_ANA_LCPLL_CD_HSCLK_WEST_EN;
		reg |= USBDP_CMN_038_ANA_LCPLL_CD_HSCLK_EAST_EN;
		reg |= USBDP_CMN_038_OVRD_LCPLL_CD_VREG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R038_00E0);

		/* 2018.06.28 enhanced pll stability */
		reg = 0;
		reg &= ~USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_COARSE_MSK;
		reg |= USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_COARSE_SET(0x4);
		reg &= ~USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_FINE_MSK;
		reg |= USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_FINE_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_0060);

		reg = 0;
		reg &= ~USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_COARSE_MSK;
		reg |= USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_COARSE_SET(0x7);
		reg &= ~USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_FINE_MSK;
		reg |= USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_FINE_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_0064);

		reg = 0;
		reg &= ~USBDP_CMN_001C_LCPLL_ANA_LPF_C_SEL_FINE_MSK;
		reg |= USBDP_CMN_001C_LCPLL_ANA_LPF_C_SEL_FINE_SET(0x7);
		reg &= ~USBDP_CMN_001C_LCPLL_ANA_LPF_R_SEL_COARSE_MSK;
		reg |= USBDP_CMN_001C_LCPLL_ANA_LPF_R_SEL_COARSE_SET(0x6);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_0070);
		/* ***************************************************** */

#else
		/* Change Term */
		reg = USBDP_CMN_008_ANA_AUX_TX_TERM_SET(0x4);
		reg |= USBDP_CMN_008_ANA_AUX_RX_TERM_SET(0x8);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_008_0020);

		/* UE_TASK: Wrtie Value same as Reset Value */
		reg = USBDP_CMN_014_ANA_LCPLL_AVC_CNT_RUN_NUM_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_014_0050);

		/* for tSSC, not use cal data but forcing 2018.04.06 */
		reg = readl(regs_base + EXYNOS_USBDP_CMN_015_0054);
		reg |= USBDP_CMN_015_ANA_LCPLL_AVC_FORCE_EN;
		reg &= ~USBDP_CMN_015_ANA_LCPLL_AVC_EN;
		writel(reg, regs_base + EXYNOS_USBDP_CMN_015_0054);

		//writel(0x02, regs_base + 0x0054); // 04.06 02 -->01

		/* UE_TASK: Wrtie Value same as Reset Value */
		reg = USBDP_CMN_016_ANA_LCPLL_AVC_VCI_MAX_SEL_SET(0x6);
		reg |= USBDP_CMN_016_ANA_LCPLL_AVC_MAN_CAP_BIAS_CODE_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_016_0058);

		/* UE_TASK: Wrtie Value same as Reset Value */
		reg = USBDP_CMN_017_ANA_LCPLL_AVC_VCI_MIN_SEL_SET(0x2);
		reg |= USBDP_CMN_017_ANA_LCPLL_AVC_VCI_MID_SEL_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_017_005C);

		/* Change LCPLL */
		reg = readl(regs_base + EXYNOS_USBDP_CMN_R01D_0074);
		reg &= ~USBDP_CMN_01D_LCPLL_ANA_LPF_R_SEL_FINE_MASK;
		reg |= USBDP_CMN_01D_LCPLL_ANA_LPF_R_SEL_FINE_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R01D_0074);

		/* UE_TASK: Wrtie Value same as Reset Value */
		reg = USBDP_CMN_024_ANA_LCPLL_PMS_MDIV_SET(0x60);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R024_0090);

		/* UE_TASK: Wrtie Value same as Reset Value */
		reg = USBDP_CMN_025_ANA_LCPLL_PMS_MDIV_AFC_SET(0x60);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R025_0094);

		/* UE_TASK: Wrtie Value same as Reset Value */
		reg = readl(regs_base + EXYNOS_USBDP_CMN_R031_00C4);
		reg &= ~USBDP_CMN_031_ANA_LCPLL_SDM_PH_NUM_SEL;
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R031_00C4);

		reg = readl(regs_base + EXYNOS_USBDP_COM_CMN_A012C);
		reg &= ~USBDP_CMN_A012C_ROPLL_ANA_CPP_CTRL_FINE_MASK;
		reg |= USBDP_CMN_A012C_ROPLL_ANA_CPP_CTRL_FINE_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A012C);

		reg = readl(regs_base + EXYNOS_USBDP_COM_CMN_A0134);
		reg &= ~USBDP_CMN_A0134_ROPLL_ANA_LPF_R_SEL_FINE_MASK;
		reg |= USBDP_CMN_A0134_ROPLL_ANA_LPF_R_SEL_FINE_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0134);

		reg = USBDP_CMN_A015C_ROPLL_PMS_MDIV_RBR_SET(0x4e);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A015C);

		reg = USBDP_CMN_A0174_ROPLL_PMS_MDIV_AFC_RBR_SET(0x4e);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0174);

		reg = USBDP_CMN_A018C_ROPLL_PMS_SDIV_RBR_SET(0x4);
		reg |= USBDP_CMN_A018C_ROPLL_PMS_SDIV_HBR_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A018C);

		reg = USBDP_CMN_A01AC_ROPLL_SDM_DENOM_RBR_SET(0x2c);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A01AC);

		reg = readl(regs_base + EXYNOS_USBDP_COM_CMN_A01BC);
		reg |= USBDP_CMN_A01BC_ROPLL_SDM_NUMERATOR_SIGN_RBR;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A01BC);

		reg = USBDP_CMN_A01C8_ROPLL_SDM_NUMERATOR_RBR_SET(0x8);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A01C8);

		reg = USBDP_CMN_A01F0_ROPLL_SDC_NUMERATOR_RBR_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A01F0);

		reg = USBDP_CMN_A0208_ROPLL_SDC_DENOMINATOR_RBR_SET(0x16);
		writel(0x16, regs_base + EXYNOS_USBDP_COM_CMN_A0208);

		reg = USBDP_CMN_A021C_ANA_ROPLL_SSC_FM_DEVIATION_SET(0x19);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A021C);

		reg = readl(regs_base + EXYNOS_USBDP_COM_CMN_A0220);
		reg &= ~USBDP_CMN_A0220_ANA_ROPLL_SSC_FM_FREQ_MASK;
		reg |= USBDP_CMN_A0220_ANA_ROPLL_SSC_FM_FREQ_SET(0xf);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0220);

		/* SSC enable */
		reg = readl(regs_base + EXYNOS_USBDP_CMN_R00B4_02D0);
		reg &= ~USBDP_CMN_R00B4_CDR_LOCK_DELAY_CODE_MASK;
		reg &= ~USBDP_CMN_R00B4_RX_OC_DONE_DELAY_CODE_MASK;
		reg |= USBDP_CMN_R00B4_CDR_LOCK_DELAY_CODE_SET(0x2);
		reg |= USBDP_CMN_R00B4_RX_OC_DONE_DELAY_CODE_SET(0x2);

		reg &= ~USBDP_CMN_R00B4_SSC_EN; //20180630 ows
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R00B4_02D0);

		reg = USBDP_TRSV_R0235_LN0_RX_CDR_VCO_FREQ_BOOST_RBR_SET(0x1);
		reg |= USBDP_TRSV_R0235_LN0_RX_CDR_VCO_FREQ_BOOST_HBR_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0235_08CC);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R0244_0910);
		reg &= ~USBDP_TRSV_R0244_LN0_RX_CTLE_I_MF_FWD_CTRL_HBR3_MSK;
		reg &= ~USBDP_TRSV_R0244_LN0_RX_CTLE_I_HF_CTRL_SP_MSK;
		reg |= USBDP_TRSV_R0244_LN0_RX_CTLE_I_HF_CTRL_SP_SET(0x1);
		reg |= USBDP_TRSV_R0244_LN0_RX_CTLE_I_MF_FWD_CTRL_HBR3_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0244_0910);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R0644_1910);
		reg &= ~USBDP_TRSV_R0644_LN2_RX_CTLE_I_MF_FWD_CTRL_HBR3_MSK;
		reg &= ~USBDP_TRSV_R0644_LN2_RX_CTLE_I_HF_CTRL_SP_MSK;
		reg |= USBDP_TRSV_R0644_LN2_RX_CTLE_I_HF_CTRL_SP_SET(0x1);
		reg |= USBDP_TRSV_R0644_LN2_RX_CTLE_I_MF_FWD_CTRL_HBR3_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0644_1910);


		reg = readl(regs_base + EXYNOS_USBDP_TRSV_0994);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_0994);

		reg = USBDP_TRSV_R0266_LN0_RX_DFE_VGA_RL_CTRL_HBR_SET(0x7);
		reg |= USBDP_TRSV_R0266_LN0_RX_DFE_VGA_RL_CTRL_RBR_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0266_0998);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R0267_099C);
		reg &= ~USBDP_TRSV_R0267_LN0_ANA_RX_DFE_VGA_PBIAS_CTRL_MSK;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R0267_099C);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R026A_09A8);
		reg |= USBDP_TRSV_R026A_OVRD_LN0_RX_RTERM_CM_PULLDN;
		reg |= USBDP_TRSV_R026A_LN0_RX_RTERM_CM_PULLDN;
		reg |= USBDP_TRSV_R026A_OVRD_LN0_RX_RTERM_VCM_EN;
		reg &= ~USBDP_TRSV_R026A_LN0_RX_RTERM_VCM_EN;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R026A_09A8);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R027E_09F8);
		reg |= ~USBDP_TRSV_R027E_LN0_RX_SSLMS_HF_INIT_MSK;
		reg |= USBDP_TRSV_R027E_LN0_RX_SSLMS_HF_INIT_SET(0xc);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R027E_09F8);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R27F_09FC);
		reg &= ~USBDP_TRSV_R27F_LN0_RX_SSLMS_MF_INIT_MSK;
		reg |= USBDP_TRSV_R27F_LN0_RX_SSLMS_MF_INIT_SET(0xc);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R27F_09FC);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R028B_0A2C);
		reg &= ~USBDP_TRSV_R028B_LN0_RX_SSLMS_ADPA_COEF_SEL8;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R028B_0A2C);

		reg = USBDP_TRSV_R20BE_LN0_TX_RCAL_UP_OPT_CODE_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R02BE_0AF8);

		reg = USBDP_TRSV_R20BF_LN0_TX_RCAL_UP_CODE_SET(0x3);
		reg |= USBDP_TRSV_R20BF_LN0_TX_RCAL_DN_OPT_CODE_SET(0x1);
		writel(0x13, regs_base + EXYNOS_USBDP_TRSV_R02BF_0AFC);

		reg = USBDP_TRSV_R02C0_LN0_TX_RCAL_DN_CODE_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R02C0_0B00);

		reg = USBDP_TRSV_R41E_LN0_RX_DFE_ADD_DIS;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R41E_1078);

		reg = USBDP_TRSV_R607_LN2_ANA_TX_DRV_ACCDRV_EN;
		reg |= USBDP_TRSV_R607_LN2_ANA_TX_DRV_IDRV_VREF_SEL;
		reg |= USBDP_TRSV_R607_LN2_ANA_TX_DRV_IDRV_IUP_CTRL_SET(0x7);
		reg |= USBDP_TRSV_R607_LN2_ANA_TX_DRV_IDRV_IDN_CTRL_SET(0x0);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R607_181C);

		reg = USBDP_TRSV_R633_LN2_RX_CDR_VCO_FREQ_BOOST_RBR_SET(0x1);
		reg |= USBDP_TRSV_R633_LN2_RX_CDR_VCO_FREQ_BOOST_HBR_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R633_18CC);

		reg = readl(regs_base + EXYNOS_USBDP_TRSV_R66A_19A8);
		reg |= USBDP_TRSV_R66A_OVRD_LN2_ANA_RX_RTERM_CM_PULLDN;
		reg |= USBDP_TRSV_R66A_LN2_ANA_RX_RTERM_CM_PULLDN;
		reg |= USBDP_TRSV_R66A_OVRD_LN2_RX_RTERM_VCM_EN;
		reg &= ~USBDP_TRSV_R66A_LN2_RX_RTERM_VCM_EN;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R66A_19A8);

		reg = USBDP_TRSV_R67E_LN2_RX_SSLMS_HF_INIT_SET(0xc);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R67E_19F8);

		reg = USBDP_TRSV_R67F_LN2_RX_SSLMS_MF_INIT_SET(0xc);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R67F_19FC);

		writel(0x00, regs_base + EXYNOS_USBDP_TRSV_R68B_1A2C);

		reg = USBDP_TRSV_R6BE_LN2_TX_RCAL_UP_OPT_CODE_SET(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R6BE_1AF8);

		reg = USBDP_TRSV_R6BF_LN2_TX_RCAL_DN_OPT_CODE_SET(0x1);
		reg |= USBDP_TRSV_R6BF_LN2_TX_RCAL_UP_CODE_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R6BF_1AFC);

		reg = USBDP_TRSV_R6C0_LN2_TX_RCAL_DN_CODE_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R6C0_1B00);

		reg = USBDP_TRSV_R41E_LN2_RX_DFE_ADD_DIS;
		writel(reg, regs_base + EXYNOS_USBDP_TRSV_R81E_2078);

		/* update ATE vector test fixed : 20180309 */

		/* UE_TASK: Check LCPLL value
		 * 1. writel(0x77, regs_base + 0x0104);
		 * 2. for power saving
		 *    reg = USBDP_CMN_A0104_ANA_LCPLL_RSVD_SET(0x44);
		 *    writel(reg, regs_base + EXYNOS_USBDP_CMN_R041_0104);
		 */
		reg = USBDP_CMN_R041_PLL_CD_RSTN_SEL_EAST;
		reg |= USBDP_CMN_R041_PLL_CD_RSTN_SEL_WAST;

		reg |= USBDP_CMN_R041_PLL_CD_HSCLK_WEST_CTRL_SET(0x0);
		reg |= USBDP_CMN_R041_PLL_CD_HSCLK_EAST_CTRL_SET(0x0);

		writel(reg, regs_base + EXYNOS_USBDP_CMN_R041_0104);

		/* UE_TASK: Check ROPLL value
		 * 1. writel(0x77, regs_base + 0x0248);
		 * 2. for power saving
		 *    reg = USBDP_CMN_A0248_ANA_ROPLL_RSVD_SET(0x44);
		 *    writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0248);
		 */
		reg = USBDP_CMN_R093_PLL_CD_RSTN_SEL_EAST;
		reg |= USBDP_CMN_R093_PLL_CD_RSTN_SEL_WAST;

		reg |= USBDP_CMN_R093_PLL_CD_HSCLK_WEST_CTRL_SET(0x0);
		reg |= USBDP_CMN_R093_PLL_CD_HSCLK_EAST_CTRL_SET(0x0);

		writel(reg, regs_base + EXYNOS_USBDP_CMN_R093_248);

		/* UE_TASK: Check DP Reset and CDR Watchdog en
		 * writel(0x02, regs_base + 0x038c);
		 */
		reg = readl(regs_base + EXYNOS_USBDP_COM_CMN_A038C);
		reg &= ~USBDP_CMN_A038C_DP_INIT_RSTN;
		reg &= ~USBDP_CMN_A038C_DP_CMN_RSTN;
		reg |= USBDP_CMN_A038C_CDR_WATCHDOG_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A038C);

		/* RX LFPS 50MHz support */
		/* UE_TASK: Check Reset Value is 0x60
		 * writel(0x60, regs_base + 0x09d0);
		 * writel(0x60, regs_base + 0x19d0);*/


		/* tx_drv_lfps_mode_idrv_iup_ctrl = 0x7
		 * tx_drv_lfps_mode_idrv_idn_ctrl = 0x0
		 */
		reg = readl(regs_base + EXYNOS_USBDP_CMN_R0EA_03A8);
		reg &= ~USBDP_CMN_R0EA_TX_DRV_LFPS_MODE_IDRV_IUP_CTRL_MSK;
		reg |= USBDP_CMN_R0EA_TX_DRV_LFPS_MODE_IDRV_IUP_CTRL_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R0EA_03A8);

		reg = readl(regs_base + EXYNOS_USBDP_CMN_R0EB_03AC);
		reg &= ~USBDP_CMN_R0EV_TX_DRV_LFPS_MODE_IDRV_IDN_CTRL_MSK;
		reg |= USBDP_CMN_R0EV_TX_DRV_LFPS_MODE_IDRV_IDN_CTRL_SET(0x0);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R0EB_03AC);

		reg = readl(regs_base + EXYNOS_USBDP_CMN_R207_081C);
		reg &= ~USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IDN_CTRL_MSK;
		reg |= USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IDN_CTRL_SET(0x0);
		reg &= ~USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IUP_CTRL_MSK;
		reg |= USBDP_CMN_R207_LN0_ANA_TX_DRV_IDRV_IUP_CTRL_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_R207_081C);

		/* default TUNE: selection tuning parameter basis */
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_028C);
		reg &= USBDP_TRSV_028C_LN0_RX_SSLMS_ADAP_COEF_SEL_CLR;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_028C);
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_068C);
		reg &= USBDP_TRSV_068C_LN2_RX_SSLMS_ADAP_COEF_SEL_CLR;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_068C);

		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_02BD);
		reg |= USBDP_TRSV_02BD_LN0_RX_RCAL_OPT_CODE(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_02BD);
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_06BD);
		reg |= USBDP_TRSV_06BD_LN2_RX_RCAL_OPT_CODE(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_06BD);

		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_0404);

		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0404);
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_0804);

		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0804);

		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_0405);

		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0405);
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_0805);

		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0805);

		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_0406);

		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0406);
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_0806);

		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0806);

		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_041F);
		reg &= USBDP_TRSV_041F_LN1_TX_RCAL_UP_OPT_CODE_CLR;
		reg |= USBDP_TRSV_041F_LN1_TX_RCAL_UP_OPT_CODE(0x1);
		reg &= USBDP_TRSV_041F_LN1_TX_RCAL_DN_OPT_CODE_CLR;
		reg |= USBDP_TRSV_041F_LN1_TX_RCAL_DN_OPT_CODE(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_041F);

		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_081F);
		reg &= USBDP_TRSV_081F_LN3_TX_RCAL_UP_OPT_CODE_CLR;
		reg |= USBDP_TRSV_081F_LN3_TX_RCAL_UP_OPT_CODE(0x1);
		reg &= USBDP_TRSV_081F_LN3_TX_RCAL_DN_OPT_CODE_CLR;
		reg |= USBDP_TRSV_081F_LN3_TX_RCAL_DN_OPT_CODE(0x1);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_081F);

		/* 2018.06.28 enhanced pll stability */
		reg = readl(regs_base + EXYNOS_USBDP_CMN_0060);
		reg &= ~USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_COARSE_MSK;
		reg |= USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_COARSE_SET(0x4);
		reg &= ~USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_FINE_MSK;
		reg |= USBDP_CMN_0018_LCPLL_ANA_CPI_CTRL_FINE_SET(0x4);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_0060);

		reg = readl(regs_base + EXYNOS_USBDP_CMN_0064);
		reg &= ~USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_COARSE_MSK;
		reg |= USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_COARSE_SET(0x7);
		reg &= ~USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_FINE_MSK;
		reg |= USBDP_CMN_0019_LCPLL_ANA_CPP_CTRL_FINE_SET(0x7);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_0064);

		reg = readl(regs_base + EXYNOS_USBDP_CMN_0070);
		reg &= ~USBDP_CMN_001C_LCPLL_ANA_LPF_C_SEL_FINE_MSK;
		reg |= USBDP_CMN_001C_LCPLL_ANA_LPF_C_SEL_FINE_SET(0x7);
		reg &= ~USBDP_CMN_001C_LCPLL_ANA_LPF_R_SEL_COARSE_MSK;
		reg |= USBDP_CMN_001C_LCPLL_ANA_LPF_R_SEL_COARSE_SET(0x6);
		writel(reg, regs_base + EXYNOS_USBDP_CMN_0070);

 /* else EVT0 */
#endif
	/* tune skipped (USB3) */

	reg = 0;
	reg &= ~USBDP_CMN_A0310_PCS_PLL_EN;
	reg &= ~USBDP_CMN_A0310_PCS_LANE_RSTN;
	reg &= ~USBDP_CMN_A0310_PCS_INIT_RSTN;
	writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0310);

	reg = 0;
	reg &= ~USBDP_CMN_A0308_PCS_BIAS_EN;
	reg &= ~USBDP_CMN_A0308_PCS_BGR_EN;
	reg &= ~USBDP_CMN_A0308_PCS_PM_STATE_MASK;
	writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0308);

	/* set_pcs skipped (USB3 PCS) */

	/* hot temp fail test : 0412 */
	/* CDR FBB Control */
	//reg = readl(regs_base + EXYNOS_USBDP_TRSV_R2A2_0A88);
	//reg |= USBDP_TRSV_R2A2_LN0_RX_CDR_FBB_MAN_SEL;
	//writel(reg, regs_base + EXYNOS_USBDP_TRSV_R2A2_0A88);

	reg = readl(regs_base + EXYNOS_USBDP_TRSV_R2A6_0A98);
	reg &= ~USBDP_TRSV_R2A6_LN0_RX_CDR_FBB_FINE_CTRL_MSK;
	reg |= USBDP_TRSV_R2A6_LN0_RX_CDR_FBB_FINE_CTRL_SET(CDR_FBB_FINE_VAL);
	writel(reg, regs_base + EXYNOS_USBDP_TRSV_R2A6_0A98);

	//reg = readl(regs_base + EXYNOS_USBDP_TRSV_R6A2_1A88);
	//reg |= USBDP_TRSV_R6A2_LN2_RX_CDR_FBB_MAN_SEL;
	//writel(0x05, regs_base + EXYNOS_USBDP_TRSV_R6A2_1A88);

	reg = readl(regs_base + EXYNOS_USBDP_TRSV_R6A6_1A98);
	reg &= ~USBDP_TRSV_R6A6_LN2_RX_CDR_FBB_FINE_CTRL_MSK;
	reg |= USBDP_TRSV_R6A6_LN2_RX_CDR_FBB_FINE_CTRL_SET(CDR_FBB_FINE_VAL);
	writel(reg, regs_base + EXYNOS_USBDP_TRSV_R6A6_1A98);


	if (0 == 0) {
		reg = 0;
		reg &= ~USBDP_CMN_A0258_OVRD_CMN_RATE;
		reg &= ~USBDP_CMN_A0258_CMN_LCPLL_ALONE_MODE; // usb rx0, tx1, dp tx2, tx3
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0258);

#if !defined(CONFIG_SOC_EXYNOS9820_EVT0)
		reg = 0;
		reg |= USBDP_CMN_A0288_DP_LANE_EN_SET(0x0);
		reg |= USBDP_CMN_A0288_LANE_MUX_SEL_DP_SET(0xc);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0288);
#else
		reg = 0;
		reg |= USBDP_CMN_A0288_DP_LANE_EN_SET(0xc);
		reg |= USBDP_CMN_A0288_LANE_MUX_SEL_DP_SET(0xc);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0288);
#endif

#if defined(CONFIG_SOC_EXYNOS9820_EVT0)
		reg = 0;
		reg |= USBDP_CMN_A0310_OVRD_PCS_PLL_EN;
		reg |= USBDP_CMN_A0310_PCS_PLL_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0310);
#endif

#if !defined(CONFIG_SOC_EXYNOS9820_EVT0)
		reg = 0;
		reg |= USBDP_CMN_A028C_OVRD_RX_CDR_DATA_MODE_EXIT;
		reg |= USBDP_CMN_A028C_RX_CDR_DATA_MODE_EXIT;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A028C);
#else
		reg = 0;
		reg &= ~USBDP_CMN_A028C_OVRD_RX_CDR_DATA_MODE_EXIT;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A028C);
#endif

		reg = 0;
		reg |= USBDP_TRSV_0400_LN1_ANA_TX_DRV_BEACON_LFPS_SYNC_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0400);

		reg = 0;
		reg |= USBDP_TRSV_0800_LN3_ANA_TX_DRV_BEACON_LFPS_SYNC_EN;
		reg |= USBDP_TRSV_0800_OVRD_LN3_TX_DRV_BEACON_LFPS_OUT_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0800);

		/* SIGVAL Filter for lane 0 */
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_02BC);
		reg &= USBDP_TRSV_02BC_LN0_TG_RX_SIGVAL_LPF_DELAY_TIME_CLR;
		reg |= USBDP_TRSV_02BC_LN0_TG_RX_SIGVAL_LPF_DELAY_TIME_SET(SIGVAL_FILTER_VAL);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_02BC);
	} else {
		reg = 0;
		reg &= ~USBDP_CMN_A0258_OVRD_CMN_RATE;
		reg &= ~USBDP_CMN_A0258_CMN_LCPLL_ALONE_MODE; // dp rx0, tx1, usb tx2, tx3
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0258);

		reg = 0;
#if !defined(CONFIG_SOC_EXYNOS9820_EVT0)
		reg |= USBDP_CMN_A0288_DP_LANE_EN_SET(0x0);
#else
		reg |= USBDP_CMN_A0288_DP_LANE_EN_SET(0x3);
#endif
		reg |= USBDP_CMN_A0288_LANE_MUX_SEL_DP_SET(0x3);
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0288);

#if !defined(CONFIG_SOC_EXYNOS9820_EVT0)
		if (reg == 0x33) { /* usbdp alt mode selectin case */
			if (1 == 0x0) {
				/* Apply WA in only EVT1.0
				 * UE_TASK: usbdp mux signal map error - W/A
				 * writel(0x03, regs_base + 0x0310);
				 * writel(0x04, regs_base + 0x0b04);
				 */
				reg = 0;
				reg |= USBDP_CMN_A0310_OVRD_PCS_PLL_EN;
				reg |= USBDP_CMN_A0310_PCS_PLL_EN;
				writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A0310);
				reg = 0;
				reg |= USBDP_TRSV_02C1_LN0_MISC_TX_CLK_SRC;
				writel(reg, regs_base + EXYNOS_USBDP_TRSV_0B04);
			}
		}
#endif

#if !defined(CONFIG_SOC_EXYNOS9820_EVT0)
		reg = 0;
		reg |= USBDP_CMN_A028C_OVRD_RX_CDR_DATA_MODE_EXIT;
		reg |= USBDP_CMN_A028C_RX_CDR_DATA_MODE_EXIT;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A028C);
#else
		reg = 0;
		reg &= ~USBDP_CMN_A028C_OVRD_RX_CDR_DATA_MODE_EXIT;
		writel(reg, regs_base + EXYNOS_USBDP_COM_CMN_A028C);
#endif
		reg = 0;
		reg |= USBDP_TRSV_0400_LN1_ANA_TX_DRV_BEACON_LFPS_SYNC_EN;
		reg |= USBDP_TRSV_0400_OVRD_LN1_TX_DRV_BEACON_LFPS_OUT_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0400);

		reg = 0;
		reg |= USBDP_TRSV_0800_LN3_ANA_TX_DRV_BEACON_LFPS_SYNC_EN;
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_0800);

		/* SIGVAL Filter for lane 2 */
		reg = readl(regs_base + EXYNOS_USBDP_COM_TRSV_06BC);
		reg &= USBDP_TRSV_06BC_LN2_TG_RX_SIGVAL_LPF_DELAY_TIME_CLR;
		reg |= USBDP_TRSV_06BC_LN2_TG_RX_SIGVAL_LPF_DELAY_TIME_SET(SIGVAL_FILTER_VAL);
		writel(reg, regs_base + EXYNOS_USBDP_COM_TRSV_06BC);
	}

#if defined(CONFIG_SOC_EXYNOS9820_EVT0)
	/* minimize Long chaneel RX data loss : 2018.03.20 */
	reg = readl(regs_base + EXYNOS_USBDP_TRSV_08DC);
	reg |= USBDP_TRSV_0237_OVRD_LN0_RX_CTLE_EN;
	reg |= USBDP_TRSV_0237_LN0_RX_CTLE_EN;
	reg &= ~USBDP_TRSV_0237_OVRD_LN0_RX_CTLE_OC_EN;
	reg &= ~USBDP_TRSV_0237_LN0_RX_CTLE_OC_EN;
	reg |= USBDP_TRSV_0237_OVRD_LN0_RX_CTLE_MF_FWD_EN;
	reg |= USBDP_TRSV_0237_LN0_RX_CTLE_MF_FWD_EN;
	reg |= USBDP_TRSV_0237_LN0_ANA_RX_CTLE_HF_EN;
	writel(reg, regs_base + EXYNOS_USBDP_TRSV_08DC);

	reg = readl(regs_base + EXYNOS_USBDP_TRSV_18DC);
	reg |= USBDP_TRSV_0637_OVRD_LN2_RX_CTLE_EN;
	reg |= USBDP_TRSV_0637_LN2_RX_CTLE_EN;
	reg &= ~USBDP_TRSV_0637_OVRD_LN2_RX_CTLE_OC_EN;
	reg &= ~USBDP_TRSV_0637_LN2_RX_CTLE_OC_EN;
	reg |= USBDP_TRSV_0637_OVRD_LN2_RX_CTLE_MF_FWD_EN;
	reg |= USBDP_TRSV_0637_LN2_RX_CTLE_MF_FWD_EN;
	reg |= USBDP_TRSV_0637_LN2_ANA_RX_CTLE_HF_EN;
	writel(reg, regs_base + EXYNOS_USBDP_TRSV_18DC);

	reg = readl(regs_base + EXYNOS_USBDP_TRSV_09AC);
	reg &= USBDP_TRSV_09AC_LN0_ANA_RX_SQ_VREF_820M_SEL_CLR;
	reg |= USBDP_TRSV_09AC_OVRD_LN0_RX_SQHS_EN;
	reg |= USBDP_TRSV_09AC_LN0_RX_SQHS_EN;
	reg &= ~USBDP_TRSV_09AC_OVRD_LN0_RX_SQHS_DIFN_OC_EN;
	reg &= ~USBDP_TRSV_09AC_LN0_RX_SQHS_DIFN_OC_EN;
	reg &= ~USBDP_TRSV_09AC_LN0_ANA_RX_SQHS_DIFN_OC_CODE_SIGN;
	writel(reg, regs_base + EXYNOS_USBDP_TRSV_09AC);

	reg = readl(regs_base + EXYNOS_USBDP_TRSV_19AC);
	reg &= USBDP_TRSV_066B_LN2_ANA_RX_SQ_VREF_820M_SEL_CLR;
	reg |= USBDP_TRSV_066B_OVRD_LN2_RX_SQHS_EN;
	reg |= USBDP_TRSV_066B_LN2_RX_SQHS_EN;
	reg &= ~USBDP_TRSV_066B_OVRD_LN2_RX_SQHS_DIFN_OC_EN;
	reg &= ~USBDP_TRSV_066B_LN2_RX_SQHS_DIFN_OC_EN;
	reg &= ~USBDP_TRSV_066B_LN2_ANA_RX_SQHS_DIFN_OC_CODE_SIGN;
	writel(reg, regs_base + EXYNOS_USBDP_TRSV_19AC);
#endif

}

static int t2s_dp_train(struct t2s_dp *dp)
{
	u8 caps[6], st[3], adj[2], laneset[2];
	u8 volt[2] = {0, 0}, pre[2] = {0, 0};
	u8 rate_code, dpcd_rate;
	int lanes, enh, tps4, interval, ret, i, total;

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

	/* combo PHY bring-up (LCPLL/ROPLL programming) */
	t2s_dp_combo_enable(dp);
	ret = t2s_dp_check_pll_lock(dp);
	dev_info(dp->dev, "combo enable done, LCPLL lock ret %d\n", ret);

	for (;;) {
		dpcd_rate = rate_code == 2 ? 0x14 : rate_code == 1 ? 0x0a : 0x06;
		total = 0;

		/* PHY + ctrl link config */
		t2s_phy_rmw(dp, 0x2E4, 0x30, rate_code << 4);	/* CMN00B9 bw */
		writel(lanes, dp->ctrl + 0x10);			/* lane count */
		if (enh)
			t2s_dp_rmw(dp, 0x5000, BIT(5), BIT(5));	/* SST1 enh mode */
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
		pn = dir;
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

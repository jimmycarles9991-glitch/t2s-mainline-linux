// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_s6e3fab_bl.c - Galaxy S21+ panel brightness via DSIM DCS 0x51.
 *
 * The S6E3FAB AMOLED has no LED/PWM backlight: brightness is a MIPI DCS
 * command to the panel DDIC: WRDISBV (0x51), a 15-bit value. LK enables
 * brightness control (0x53 = 0x20) and leaves 0x51 at 0xff,0x7f (0x7fff).
 *
 * v90: always write BOTH bytes as a DCS long write [0x51, lo, hi] instead
 * of only the low byte. A 1-byte write leaves the high byte at 0x7f, so the
 * panel sat at 0x7fXX and the UI slider could barely dim it (user report:
 * "not going to lowest like OneUI"). Under either interpretation of the
 * register this is never brighter than before.
 *
 * v91 tried the panel's OneUI luminance LUT, but that table describes nits,
 * not this DDIC's actual DBV response. v93 goes back to the linear mapping
 * the user validated in v90 and only adds a floor:
 *   dbv = 0x0100 + (0x7fff - 0x0100) * br / 255
 * Slider 0 = 0x0100 (dim but readable - never off), 255 = 0x7fff (max).
 * The debugfs raw_dbv knob stays for calibrating a finer curve later.
 *
 * In the current no-DRM build the panel/DECON/DSIM are owned by the
 * bootloader (simplefb scanout): there is no mainline DSIM driver in the
 * picture. This driver therefore touches ONLY the DSIM command registers -
 * PKT_GO_EN (CMD_CONFIG+16), PKTHDR and the FIFO status bits - exactly the
 * registers the vendor dsim_write_data() programs for a short write. It
 * never touches clocks, PLL, DECON or any other DSIM register, and every
 * wait is bounded (50 ms) so a stuck FIFO can only cost a logged error,
 * not a hang. Probe refuses to bind if DSIM is in video mode.
 *
 * Usage (standard backlight class, name "s6e3fab-bl"):
 *   echo 128 > /sys/class/backlight/s6e3fab-bl/brightness   (0..255)
 */
#include <linux/backlight.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

/* DSIM registers (vendor cal_2100/regs-dsim.h, live DT: 0x19ec0000, 0x300) */
#define DSIM_VERSION		0x0000
#define DSIM_LINK_STATUS1	0x000c
#define DSIM_LINK_STATUS3	0x0014	/* bit0: PLL stable */
#define DSIM_MIPI_STATUS	0x0018
#define DSIM_CONFIG		0x004c	/* bit18: video mode, bit29: PLL sleep */
#define DSIM_FIFOCTRL		0x0068
#define DSIM_CMD_CONFIG		0x0080
#define DSIM_PKTHDR		0x0058
#define DSIM_PAYLOAD		0x005c

#define DSIM_CONFIG_VIDEO_MODE	BIT(18)
#define DSIM_CONFIG_PLL_SLEEP	BIT(29)
#define DSIM_LINK_STATUS3_PLL_STABLE	BIT(0)
#define DSIM_FIFOCTRL_EMPTY_PL	BIT(8)
#define DSIM_FIFOCTRL_EMPTY_PH	BIT(10)
#define DSIM_CMD_CONFIG_PKT_GO_EN	BIT(16)

#define DSIM_PKTHDR_ID(x)	((x) << 0)
#define DSIM_PKTHDR_DATA0(x)	((x) << 8)
#define DSIM_PKTHDR_DATA1(x)	((x) << 16)

#define MIPI_DSI_DCS_LONG_WRITE		0x39
#define MIPI_DCS_WRDISBV		0x51	/* write display brightness */
#define T2S_DBV_FLOOR			0x0100	/* (unused since v95, kept for reference) */

/* Vendor DBV table (unbound2_a3_s0_brt_table rows 0..255), 11-bit DBV. */
static const u16 t2s_dbv_lut[256] = {
	0x008, 0x009, 0x00b, 0x00d, 0x010, 0x013, 0x015, 0x018,
	0x01b, 0x01f, 0x022, 0x025, 0x029, 0x02c, 0x030, 0x034,
	0x038, 0x03c, 0x040, 0x044, 0x048, 0x04c, 0x050, 0x054,
	0x059, 0x05d, 0x062, 0x066, 0x06b, 0x06f, 0x074, 0x079,
	0x07d, 0x082, 0x087, 0x08c, 0x091, 0x096, 0x09b, 0x0a0,
	0x0a5, 0x0aa, 0x0af, 0x0b4, 0x0b9, 0x0bf, 0x0c4, 0x0c9,
	0x0cf, 0x0d4, 0x0da, 0x0df, 0x0e5, 0x0ea, 0x0f0, 0x0f5,
	0x0fb, 0x100, 0x106, 0x10c, 0x112, 0x117, 0x11d, 0x123,
	0x129, 0x12f, 0x135, 0x13b, 0x141, 0x147, 0x14d, 0x153,
	0x159, 0x15f, 0x165, 0x16b, 0x171, 0x177, 0x17e, 0x184,
	0x18a, 0x190, 0x197, 0x19d, 0x1a3, 0x1aa, 0x1b0, 0x1b7,
	0x1bd, 0x1c3, 0x1ca, 0x1d0, 0x1d7, 0x1de, 0x1e4, 0x1eb,
	0x1f1, 0x1f8, 0x1ff, 0x205, 0x20c, 0x213, 0x219, 0x220,
	0x227, 0x22e, 0x235, 0x23b, 0x242, 0x249, 0x250, 0x257,
	0x25e, 0x265, 0x26c, 0x273, 0x27a, 0x281, 0x288, 0x28f,
	0x296, 0x29d, 0x2a4, 0x2ab, 0x2b2, 0x2ba, 0x2c1, 0x2c8,
	0x2cf, 0x2d6, 0x2de, 0x2e5, 0x2ec, 0x2f4, 0x2fb, 0x302,
	0x30a, 0x311, 0x318, 0x320, 0x327, 0x32e, 0x336, 0x33d,
	0x345, 0x34c, 0x354, 0x35b, 0x363, 0x36a, 0x372, 0x37a,
	0x381, 0x389, 0x390, 0x398, 0x3a0, 0x3a7, 0x3af, 0x3b7,
	0x3bf, 0x3c6, 0x3ce, 0x3d6, 0x3de, 0x3e5, 0x3ed, 0x3f5,
	0x3fd, 0x405, 0x40c, 0x414, 0x41c, 0x424, 0x42c, 0x434,
	0x43c, 0x444, 0x44c, 0x454, 0x45c, 0x464, 0x46c, 0x474,
	0x47c, 0x484, 0x48c, 0x494, 0x49c, 0x4a4, 0x4ac, 0x4b5,
	0x4bd, 0x4c5, 0x4cd, 0x4d5, 0x4dd, 0x4e6, 0x4ee, 0x4f6,
	0x4fe, 0x507, 0x50f, 0x517, 0x520, 0x528, 0x530, 0x539,
	0x541, 0x549, 0x552, 0x55a, 0x562, 0x56b, 0x573, 0x57c,
	0x584, 0x588, 0x599, 0x5a9, 0x5b9, 0x5cb, 0x5dc, 0x5ec,
	0x5fc, 0x60d, 0x61d, 0x62f, 0x63f, 0x650, 0x660, 0x670,
	0x681, 0x691, 0x6a3, 0x6b3, 0x6c4, 0x6d4, 0x6e4, 0x6f4,
	0x707, 0x717, 0x727, 0x738, 0x748, 0x758, 0x76a, 0x77b,
	0x78b, 0x79b, 0x7ac, 0x7bc, 0x7cc, 0x7de, 0x7ef, 0x7ff,
};


#define T2S_BL_POLL_TRIES	5000	/* 5000 x ~10 us = ~50 ms */

struct t2s_s6e3fab_bl {
	void __iomem *regs;
	struct mutex lock;
	int last_br;			/* last level sent, -1 = none yet */
	u32 last_dbv;			/* last raw 15-bit value sent */
};

static int t2s_dsim_dcs_long_write(struct t2s_s6e3fab_bl *bl, u8 cmd, u8 p0, u8 p1);

/* v92 calibration: echo a raw 15-bit DBV (decimal or 0x..) into
 * /sys/kernel/debug/t2s-bl/raw_dbv to drive WRDISBV directly, bypassing the
 * slider LUT. Read it back for the last value sent. */
static ssize_t t2s_raw_dbv_write(struct file *f, const char __user *ubuf,
				size_t len, loff_t *pos)
{
	struct t2s_s6e3fab_bl *bl = f->private_data;
	char buf[32];
	u32 v;
	int ret;

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	if (kstrtou32(buf, 0, &v) || v > 0x7fff)
		return -EINVAL;
	mutex_lock(&bl->lock);
	ret = t2s_dsim_dcs_long_write(bl, MIPI_DCS_WRDISBV, (v >> 8) & 0xff, v & 0xff);
	if (!ret) {
		bl->last_dbv = v;
		bl->last_br = -2;	/* slider state no longer matches the panel */
	}
	mutex_unlock(&bl->lock);
	pr_info("t2s-bl: raw dbv 0x%04x ret %d\n", v, ret);
	return ret ? ret : len;
}

static ssize_t t2s_raw_dbv_read(struct file *f, char __user *ubuf,
				size_t len, loff_t *pos)
{
	struct t2s_s6e3fab_bl *bl = f->private_data;
	char buf[16];
	int n = scnprintf(buf, sizeof(buf), "0x%04x\n", bl->last_dbv);

	return simple_read_from_buffer(ubuf, len, pos, buf, n);
}

static const struct file_operations t2s_raw_dbv_fops = {
	.owner = THIS_MODULE,
	.open = simple_open,
	.read = t2s_raw_dbv_read,
	.write = t2s_raw_dbv_write,
};

/* Wait until both command FIFOs report empty; -ETIMEDOUT after ~50 ms. */
static int t2s_dsim_wait_empty(void __iomem *regs)
{
	int i;

	for (i = 0; i < T2S_BL_POLL_TRIES; i++) {
		u32 v = readl(regs + DSIM_FIFOCTRL);

		if ((v & DSIM_FIFOCTRL_EMPTY_PH) && (v & DSIM_FIFOCTRL_EMPTY_PL))
			return 0;
		usleep_range(10, 20);
	}
	return -ETIMEDOUT;
}

/* 3-byte DCS long write: [cmd, p0, p1]. Same order as the vendor
 * dsim_write_data(): enable packet-go, payload FIFO, header, disable. */
static int t2s_dsim_dcs_long_write(struct t2s_s6e3fab_bl *bl,
				   u8 cmd, u8 p0, u8 p1)
{
	void __iomem *regs = bl->regs;
	u32 cfg;
	int ret;

	ret = t2s_dsim_wait_empty(regs);
	if (ret)
		return ret;

	cfg = readl(regs + DSIM_CMD_CONFIG);
	writel(cfg | DSIM_CMD_CONFIG_PKT_GO_EN, regs + DSIM_CMD_CONFIG);
	writel(cmd | (p0 << 8) | (p1 << 16), regs + DSIM_PAYLOAD);
	writel(DSIM_PKTHDR_ID(MIPI_DSI_DCS_LONG_WRITE) |
	       DSIM_PKTHDR_DATA0(3) | DSIM_PKTHDR_DATA1(0),
	       regs + DSIM_PKTHDR);
	writel(cfg & ~DSIM_CMD_CONFIG_PKT_GO_EN, regs + DSIM_CMD_CONFIG);

	return t2s_dsim_wait_empty(regs);
}

static int t2s_bl_update_status(struct backlight_device *bd)
{
	struct t2s_s6e3fab_bl *bl = bl_get_data(bd);
	int br = clamp_t(int, bd->props.brightness, 0, bd->props.max_brightness);
	int ret = 0;

	/* No dedupe: scanout's full displayon replay writes WRDISBV=max
	 * on wake, so an unchanged-brightness re-apply from userspace
	 * must still reach the panel to restore the user's level. */
	mutex_lock(&bl->lock);
	{
		u32 dbv = t2s_dbv_lut[br];

		ret = t2s_dsim_dcs_long_write(bl, MIPI_DCS_WRDISBV,
					      (dbv >> 8) & 0xff, dbv & 0xff);
		if (!ret) {
			bl->last_br = br;
			bl->last_dbv = dbv;
		}
		else
			dev_err(&bd->dev, "DCS 0x51=%d (dbv 0x%04x) failed: %d\n",
				br, dbv, ret);
	}
	mutex_unlock(&bl->lock);
	return ret;
}

static int t2s_bl_get_brightness(struct backlight_device *bd)
{
	return bd->props.brightness;
}

static const struct backlight_ops t2s_bl_ops = {
	.options	= BL_CORE_SUSPENDRESUME,
	.update_status	= t2s_bl_update_status,
	.get_brightness	= t2s_bl_get_brightness,
};

static int t2s_s6e3fab_bl_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct backlight_properties props = { 0 };
	struct t2s_s6e3fab_bl *bl;
	struct resource *res;
	u32 ver, cfg, fifo, ls1, ls3, mipi_st;
	int ret;

	bl = devm_kzalloc(dev, sizeof(*bl), GFP_KERNEL);
	if (!bl)
		return -ENOMEM;
	mutex_init(&bl->lock);
	bl->last_br = -1;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	/* Plain ioremap: the scanout DRM driver maps the same DSIM window
	 * for refresh switching; an exclusive devm region request from
	 * either side breaks the other (-EBUSY, seen in v96 dmesg). */
	bl->regs = ioremap(res->start, resource_size(res));
	if (!bl->regs)
		return dev_err_probe(dev, -ENOMEM, "DSIM ioremap failed\n");
	ret = devm_add_action_or_reset(dev, (void (*)(void *))iounmap, bl->regs);
	if (ret)
		return ret;

	ver  = readl(bl->regs + DSIM_VERSION);
	cfg  = readl(bl->regs + DSIM_CONFIG);
	fifo = readl(bl->regs + DSIM_FIFOCTRL);
	ls1  = readl(bl->regs + DSIM_LINK_STATUS1);
	ls3  = readl(bl->regs + DSIM_LINK_STATUS3);
	mipi_st = readl(bl->regs + DSIM_MIPI_STATUS);

	/* Command-mode panels accept DCS short writes between TE frames
	 * (vendor dsim_write_data). In video mode DSIM is streaming pixels
	 * and somebody else owns it: refuse rather than disturb it. */
	if (cfg & DSIM_CONFIG_VIDEO_MODE) {
		dev_err(dev, "DSIM in video mode (CONFIG=0x%08x), refusing\n", cfg);
		return -ENODEV;
	}

	dev_info(dev, "DSIM ver=0x%08x CONFIG=0x%08x FIFO=0x%08x LINK1=0x%08x LINK3=0x%08x MIPI=0x%08x\n",
		 ver, cfg, fifo, ls1, ls3, mipi_st);

	props.type = BACKLIGHT_RAW;
	props.max_brightness = 255;
	props.brightness = 255;	/* LK leaves the panel at full brightness */

	ret = t2s_dsim_wait_empty(bl->regs);
	if (ret)
		dev_warn(dev, "DSIM command FIFO not empty at probe (%d), continuing\n", ret);

	platform_set_drvdata(pdev, bl);
	if (IS_ERR(devm_backlight_device_register(dev, "s6e3fab-bl", dev, bl,
						  &t2s_bl_ops, &props)))
		return dev_err_probe(dev, -ENODEV, "backlight register failed\n");

	{
		struct dentry *d = debugfs_create_dir("t2s-bl", NULL);

		debugfs_create_file("raw_dbv", 0600, d, bl, &t2s_raw_dbv_fops);
	}
	return 0;
}

static const struct of_device_id t2s_s6e3fab_bl_match[] = {
	{ .compatible = "t2s,s6e3fab-backlight" },
	{ }
};

/* At reboot/poweroff nothing else blanks the panel: writing DBV 0x2000
 * (measured fully off on this DDIC) keeps the display dark while the
 * next firmware (LK/Android) re-initializes it, instead of flashing
 * stale GRAM content with the backlight up. */
static void t2s_s6e3fab_bl_shutdown(struct platform_device *pdev)
{
	struct t2s_s6e3fab_bl *bl = platform_get_drvdata(pdev);
	int ret;

	if (!bl)
		return;
	mutex_lock(&bl->lock);
	ret = t2s_dsim_dcs_long_write(bl, MIPI_DCS_WRDISBV, 0x20, 0x00);
	mutex_unlock(&bl->lock);
	dev_info(&pdev->dev, "shutdown brightness off (0x2000) ret %d\n", ret);
}

static struct platform_driver t2s_s6e3fab_bl_driver = {
	.probe = t2s_s6e3fab_bl_probe,
	.shutdown = t2s_s6e3fab_bl_shutdown,
	.driver = {
		.name = "t2s-s6e3fab-backlight",
		.of_match_table = t2s_s6e3fab_bl_match,
	},
};
builtin_platform_driver(t2s_s6e3fab_bl_driver);

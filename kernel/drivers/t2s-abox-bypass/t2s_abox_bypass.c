// SPDX-License-Identifier: GPL-2.0
/*
 * t2s ABOX bypass prototype: RDMA0 -> SIFS0 -> UAIF2 with the Calliope DSP
 * never booted (beyond0lte-style hardware route). All sequences are copied
 * from the in-tree vendor ABOX driver (abox_soc_31.h layouts, version
 * 0x30101) and ztOS's working minimal driver (snd-zrn-abox):
 *  - abox_cleanup_sifs_cnt_val(): AP-direct RDMA programming is valid HW.
 *  - abox_cmpnt mixer enums: FC_SRC IN=RDMA / OUT=SIFS0, ROUTE UAIF_SPK=1.
 *  - abox_if.c UAIF hw_params: FORMAT/SLOT/SBIT/VALID for S32/4ch DSP_A.
 *  - t2s_cmu_dump values: CMU_AUD PLL_AUD0 on+stable, DIV_AUDIF=2 (/3),
 *    MUX_UAIF2=0, DIV_UAIF2 at 0x1834 (ratio-1 bits[8:0], busy bit16).
 *
 * Nothing spins unbounded: every poll has a sched_clock deadline.
 * Trigger via /sys/kernel/debug/t2s-abox-bypass/cmd: dump | run | stop.
 * "run" additionally requires allow_run=1 (insmod) and the vendor abox
 * platform device unbound/absent, so it can never fight the vendor stack.
 */
#include <linux/debugfs.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/jiffies.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/delay.h>
#include <linux/sched/clock.h>
#include <linux/slab.h>
#include <soc/samsung/exynos-pmu-if.h>
#include <linux/fcntl.h>
#include <linux/fs.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/i2c.h>
#include <linux/irqreturn.h>
#include <sound/cs35l41.h>
#include "../../../linux/sound/soc/codecs/cs35l41.h"
#include "../../../linux/sound/soc/codecs/wm_adsp.h"
#include "sram_blob.h"
#include "../../../linux/drivers/firmware/cirrus/cs_dsp.h"
#include <linux/kthread.h>
#include <linux/regmap.h>
#include <linux/completion.h>
#include <linux/remoteproc.h>
#include <linux/remoteproc/exynos2100_abox.h>

#define SFR_BASE	0x18c50000
#define SFR_SIZE	0x8000
#define CMU_AUD_BASE	0x18c00000
#define CMU_AUD_SIZE	0x4000
#define SYSMMU_AUD_BASE	0x18d50000
#define SYSMMU_AUD_SIZE	0x1000

/* SFR offsets (abox_soc_31.h, ABOX version 3.1.1) */
#define R_SYSPOWER_CTRL		0x0010
#define R_ROUTE_CTRL0		0x0060
#define R_QCHANNEL_DISABLE	0x0048
#define R_SPUS_FC0		0x0200	/* FC_SRC(0): IN bits6:5, OUT bits4:1 */
#define R_SPUS_SIFS_CNT0	0x02A0
#define R_UAIF2_CTRL0		0x0C20	/* UAIF base 0xC00 + 2*0x10 */
#define R_UAIF2_CTRL1		0x0C24
#define R_UAIF2_STATUS		0x0C2C
#define R_RDMA0_CTRL0		0x1000
#define R_RDMA0_CTRL1		0x1004
#define R_RDMA0_BUF_STR		0x1008
#define R_RDMA0_BUF_END		0x100C
#define R_RDMA0_BUF_OFFSET	0x1010
#define R_RDMA0_STR_POINT	0x1014
#define R_RDMA0_VOL_FACTOR	0x1018
#define R_RDMA0_BIT_CTRL	0x1024
#define R_RDMA0_STATUS		0x1030
#define R_RDMA0_STATUS_ADD	0x1038

/* CMU_AUD offsets */
#define C_PLL_AUD0_CON0		0x0100
#define C_PLL_AUD0_CON3		0x010C	/* bit31 en, bit29 stable */
#define C_MUX_UAIF2		0x1014
#define C_DIV_AUDIF		0x1800
#define C_DIV_UAIF2		0x1834	/* ratio-1 [8:0], busy bit16 */

#define BUF_BYTES	(64 * 1024)
#define PERIOD_BYTES	4096
#define FMT_32_4CH	(((32 / 8) - 1) << 3 | (4 - 1))	/* abox_get_format() */

static void __iomem *sfr, *cmu, *sysmmu, *timerw;

/* fsync'd marker log (survives wedges that lose the journal tail) */
static void mark(const char *s)
{
	struct file *f = filp_open("/root/bypass-mark.log",
				   O_WRONLY | O_CREAT | O_APPEND, 0644);
	loff_t pos;

	if (IS_ERR(f))
		return;
	pos = f->f_pos;
	kernel_write(f, s, strlen(s), &pos);
	kernel_write(f, "\n", 1, &pos);
	vfs_fsync(f, 0);
	filp_close(f, NULL);
}
static struct platform_device *pdev;
static struct platform_device *pdev_dma;
static struct iommu_domain *iova_domain;
static struct device *sysmmu_dev;
static void *buf;
static dma_addr_t buf_pa;
static void *capbuf;
static dma_addr_t cap_pa;
static struct dentry *dbg_dir;
static DEFINE_MUTEX(lock);
static int running;
static int allow_run;
module_param(allow_run, int, 0644);
MODULE_PARM_DESC(allow_run, "1 to permit the run command (test kernel only)");

/* E2100 PMU (abox.c): ABOX_PAD_NORMAL=PMU+0x18a0 bit11. Releasing pad
 * retention is also what vendor abox_enable() does first. PMU_ALIVE is
 * always-on: these accesses cannot stall on a gated domain. */
#define PMU_ABOX_PAD_NORMAL	0x18a0
#define PMU_ABOX_PAD_NORMAL_MASK 0x00000800U

static int power_up_block(void)
{
	unsigned int v = 0;
	int ret;

	ret = exynos_pmu_update(PMU_ABOX_PAD_NORMAL,
				PMU_ABOX_PAD_NORMAL_MASK,
				PMU_ABOX_PAD_NORMAL_MASK);
	if (ret)
		pr_warn("t2s-bypass: pad release failed %d\n", ret);
	ret = exynos_pmu_read(PMU_ABOX_PAD_NORMAL, &v);
	pr_info("t2s-bypass: PMU pad_normal ret=%d val=%08x\n", ret, v);
	return ret;
}

static void dump_all(const char *tag)
{
	pr_info("t2s-bypass %s: [stage sfr-a]\n", tag);
	pr_info("t2s-bypass %s: SYSPOWER=%08x ROUTE0=%08x QCH_DIS=%08x FC0=%08x SIFSCNT0=%08x\n",
		tag, readl(sfr + R_SYSPOWER_CTRL), readl(sfr + R_ROUTE_CTRL0),
		readl(sfr + R_QCHANNEL_DISABLE), readl(sfr + R_SPUS_FC0),
		readl(sfr + R_SPUS_SIFS_CNT0));
	pr_info("t2s-bypass %s: [stage sfr-b uaif]\n", tag);
	pr_info("t2s-bypass %s: UAIF2 CTRL0=%08x CTRL1=%08x STATUS=%08x\n", tag,
		readl(sfr + R_UAIF2_CTRL0), readl(sfr + R_UAIF2_CTRL1),
		readl(sfr + R_UAIF2_STATUS));
	pr_info("t2s-bypass %s: [stage sfr-c rdma]\n", tag);
	pr_info("t2s-bypass %s: RDMA0 CTRL0=%08x CTRL1=%08x STR=%08x END=%08x OFF=%08x STRP=%08x VOL=%08x BIT=%08x STATUS=%08x ADD=%08x\n",
		tag, readl(sfr + R_RDMA0_CTRL0), readl(sfr + R_RDMA0_CTRL1),
		readl(sfr + R_RDMA0_BUF_STR), readl(sfr + R_RDMA0_BUF_END),
		readl(sfr + R_RDMA0_BUF_OFFSET), readl(sfr + R_RDMA0_STR_POINT),
		readl(sfr + R_RDMA0_VOL_FACTOR), readl(sfr + R_RDMA0_BIT_CTRL),
		readl(sfr + R_RDMA0_STATUS), readl(sfr + R_RDMA0_STATUS_ADD));
	pr_info("t2s-bypass %s: [stage cmu]\n", tag);
	pr_info("t2s-bypass %s: CMU PLL0_CON0=%08x CON3=%08x MUX_UAIF2=%08x DIV_AUDIF=%08x DIV_UAIF2=%08x\n",
		tag, readl(cmu + C_PLL_AUD0_CON0), readl(cmu + C_PLL_AUD0_CON3),
		readl(cmu + C_MUX_UAIF2), readl(cmu + C_DIV_AUDIF),
		readl(cmu + C_DIV_UAIF2));
	/* NOTE: never read sysmmu_aud (0x18d50000) - its clock is gated and
	 * reads stall the bus (proven 2026-12-10, two wedges). */
	pr_info("t2s-bypass %s: [stage done]\n", tag);
}

static const s32 sine48[48] = {
	0, 17518928, 34738104, 51362900, 67108863, 81706575,
	94906265, 106482082, 116235962, 124001011, 129644369, 133069476,
	134217728, 133069476, 129644369, 124001011, 116235962, 106482082,
	94906265, 81706575, 67108863, 51362900, 34738104, 17518928,
	0, -17518928, -34738104, -51362900, -67108863, -81706575,
	-94906265, -106482082, -116235962, -124001011, -129644369, -133069476,
	-134217728, -133069476, -129644369, -124001011, -116235962, -106482082,
	-94906265, -81706575, -67108864, -51362900, -34738104, -17518928,
};

static void fill_tone(void)
{
	/* S32 interleaved 4ch, 1 kHz sine @48k, amp 0x08000000 (-24 dBFS).
	 * Low level: no amp protection on the bypass path. */
	s32 *p = buf;
	size_t frames = BUF_BYTES / (4 * sizeof(s32));
	size_t i;

	for (i = 0; i < frames; i++) {
		s32 v = sine48[i % 48];
		int ch;

		for (ch = 0; ch < 4; ch++)
			p[i * 4 + ch] = v;
	}
}

static void rdma_stop(void)
{
	u64 deadline = sched_clock() + 10 * NSEC_PER_MSEC;
	u32 v;

	/* clear ENABLE bit0, keep format/burst */
	v = readl(sfr + 0x1300) & ~1U;
	writel(v, sfr + 0x1300);
	while (sched_clock() < deadline) {
		if (!(readl(sfr + 0x1330) & BIT(31)))
			break;
		udelay(100);
	}
	/* UAIF2 speaker off */
	v = readl(sfr + R_UAIF2_CTRL0) & ~1U;
	writel(v, sfr + R_UAIF2_CTRL0);
	running = 0;
}

static int wait_div_clear(void)
{
	u64 deadline = sched_clock() + 5 * NSEC_PER_MSEC;

	while (sched_clock() < deadline) {
		if (!(readl(cmu + C_DIV_UAIF2) & BIT(16)))
			return 0;
		udelay(10);
	}
	return -ETIMEDOUT;
}

static int do_run(void)
{
	u32 v;
	u64 deadline;
	u32 last_add = 0, first_add = 0;
	unsigned int samples = 0, distinct = 0, progress_cnt = 0;
	int ret;
	static const u32 sbank_rdma[12] = {
		0x02000000, 0x02000200, 0x02000400, 0x00800600,
		0x02000800, 0x02000a00, 0x02000c00, 0x02000e00,
		0x02001000, 0x02001200, 0x02001400, 0x02001600,
	};
	static const u32 sbank_asrc[8] = {
		0x03401800, 0x02201b40, 0x02201d60, 0x01901f80,
		0x03402200, 0x02202540, 0x02202760, 0x01902980,
	};
	/* RDMA3 window */
	const u32 R3 = 0x1300;

	if (!allow_run) {
		pr_err("t2s-bypass: run refused, allow_run=0\n");
		return -EPERM;
	}
	if (running) {
		pr_info("t2s-bypass: already running\n");
		return 0;
	}
	{
		struct device *abox_dev =
			bus_find_device_by_name(&platform_bus_type, NULL,
						"18c50000.abox");

		if (abox_dev) {
			int bound = !!abox_dev->driver;

			put_device(abox_dev);
			if (bound) {
				pr_err("t2s-bypass: run refused, vendor abox bound\n");
				return -EBUSY;
			}
		}
	}
	power_up_block();
	writel(readl(sfr + R_SYSPOWER_CTRL) | 1U, sfr + R_SYSPOWER_CTRL);

	/* Route UAIF2 pins (gpb2-0..3 func2): borrow the disabled vendor
	 * abox-uaif@18c50c20 DT node's pinctrl state via the pinctrl API. */
	{
		struct device_node *np = of_find_node_by_path(
			"/abox@18c50000/abox-uaif@18c50c20");
		struct pinctrl *p;
		struct pinctrl_state *st;

		if (!np)
			np = of_find_node_by_name(NULL, "abox-uaif@18c50c20");
		if (np) {
			struct device *tmp = &pdev->dev;

			of_node_put(tmp->of_node);
			tmp->of_node = np;	/* keep ref (released at exit) */
			p = pinctrl_get(tmp);
			if (!IS_ERR(p)) {
				st = pinctrl_lookup_state(p, "default");
				if (!IS_ERR(st)) {
					ret = pinctrl_select_state(p, st);
					pr_info("t2s-bypass: pinmux aud_i2s2_bus ret=%d\n", ret);
				} else
					pr_err("t2s-bypass: pinmux state lookup failed %ld\n",
					       PTR_ERR(st));
			} else
				pr_err("t2s-bypass: pinctrl_get failed %ld\n",
				       PTR_ERR(p));
		} else
			pr_err("t2s-bypass: uaif2 DT node not found\n");
	}

	v = readl(cmu + C_PLL_AUD0_CON3);
	if (!(v & BIT(31)) || !(v & BIT(29))) {
		pr_err("t2s-bypass: PLL_AUD0 not enabled/stable (CON3=%08x), abort\n", v);
		return -EIO;
	}

	/* UAIF2 BCLK divider: 393216000/64 = 6.144 MHz (stock DIV_UAIF2) */
	if ((readl(cmu + C_DIV_UAIF2) & 0x1ff) != 63) {
		v = (readl(cmu + C_DIV_UAIF2) & ~0x1ffU) | 63U;
		writel(v, cmu + C_DIV_UAIF2);
		ret = wait_div_clear();
		if (ret) {
			pr_err("t2s-bypass: DIV_UAIF2 busy timeout\n");
			return ret;
		}
	}

	/* ---- Stock Android playback configuration (SFR dump, verbatim) ----
	 * Path: RDMA3 (24b/2ch) -> ASRC7 -> MIXP -> SIFS0 -> UAIF2 (32b/4ch).
	 */
	v = readl(sfr + R_QCHANNEL_DISABLE) | BIT(4);	/* 0x10 stock */
	writel(v, sfr + R_QCHANNEL_DISABLE);

	writel(0x00000006, sfr + 0x0030);	/* DYN_CLOCK_OFF stock */
	writel(0x10000000, sfr + 0x0034);	/* DYN_CLOCK_OFF1 stock */
	/* SBANK_MIXP entries (stock) */
	writel(0x00802c00, sfr + 0x0380);
	writel(0x00802c80, sfr + 0x0390);
	writel(0x00802d00, sfr + 0x0394);
	writel(0x00802e00, sfr + 0x03a0);
	writel(0x00802e80, sfr + 0x03a4);
	writel(0x00802f00, sfr + 0x03b0);
	writel(0x00802f80, sfr + 0x03b4);
	writel(0x00803000, sfr + 0x03c0);
	writel(0x00803080, sfr + 0x03c4);
	writel(0x00803100, sfr + 0x03d0);
	writel(0x00803180, sfr + 0x03d4);

	writel(0x00030000, sfr + 0x0204);	/* FC3: ASRC+MIXP, OUT=SIFS0, IN=RDMA */
	writel(0x0f0f0f0f, sfr + 0x0254);	/* TUNE_SEL */
	writel(0x001b001b, sfr + 0x0260);	/* MIXP/STMIX format 27 (32b/4ch) */
	writel(0x00000003, sfr + 0x0264);	/* SIFS0 CH num=3 (EN=0 stock) */
	writel(0x07020100, sfr + 0x0280);	/* ASRC_ID0 */
	writel(0x03060504, sfr + 0x0284);	/* ASRC_ID1 */
	writel(0x0f0f0f0f, sfr + 0x0288);	/* ASRC_ID2 */
	writel(0, sfr + 0x02a0);		/* SIFS_CNT0 = 0 stock */
	writel(0x00000040, sfr + 0x02d0);	/* LATENCY_CTRL0 */
	writel(0x01010101, sfr + 0x02d4);
	writel(0x01010101, sfr + 0x02d8);
	writel(0x01010101, sfr + 0x02dc);
	for (ret = 0; ret < 12; ret++)
		writel(sbank_rdma[ret], sfr + 0x0300 + ret * 4);
	for (ret = 0; ret < 8; ret++)
		writel(sbank_asrc[ret], sfr + 0x0340 + ret * 4);
	writel(1, sfr + 0x0800);	/* AUDEN MIXP_SYNC_CTRL0 */
	writel(1, sfr + 0x0810);	/* AUDEN MIXP_SYNC_CTRL1 */
	writel(1, sfr + 0x0820);	/* AUDEN MIXP_SYNC_CTRL2 */
	/* SPUS ASRC7 (RDMA3's converter, 1:1) */
	writel(0x0ff000fc, sfr + 0x2700);
	writel(0x00010000, sfr + 0x2710);
	writel(0x00000ccc, sfr + 0x2714);
	writel(0x00010000, sfr + 0x2718);
	writel(0x00000ccc, sfr + 0x271c);

	/* ROUTE_CTRL0: UAIF2 SPK = SIFS0 (1) */
	v = readl(sfr + R_ROUTE_CTRL0);
	v &= ~(0xfU << 16);
	v |= (1U << 16);
	writel(v, sfr + R_ROUTE_CTRL0);

	/* UAIF2: stock CTRL1, CTRL0 with SPK off initially */
	writel(0x1bcdf7df, sfr + R_UAIF2_CTRL1);
	writel(0x01880014, sfr + R_UAIF2_CTRL0);

	/* Tone: S24 in 32-bit slots, 2ch, 1 kHz sine, peak 0x100000 */
	{
		s32 *p = buf;
		size_t frames = BUF_BYTES / (2 * sizeof(s32));
		size_t i;

		for (i = 0; i < frames; i++) {
			s32 val = sine48[i % 48] >> 7;

			p[i * 2] = val;
			p[i * 2 + 1] = val;
		}
	}

	/* RDMA3: stock regs (BUF 23040B, OFFSET 0x780, VOL unity, BIT_CTRL=3) */
	{
		u32 baddr = iova_domain ? 0x80884000U : (u32)buf_pa;

		writel(0, sfr + R3 + 0x00);
		writel(baddr, sfr + R3 + 0x08);
		writel(baddr + 0x5a00, sfr + R3 + 0x0c);
		writel(0x780, sfr + R3 + 0x10);
		writel(baddr, sfr + R3 + 0x14);
	}
	writel(0x00800000, sfr + R3 + 0x18);
	writel(0x00030000, sfr + R3 + 0x24);
	wmb();
	writel(0x00201121, sfr + R3 + 0x00);
	running = 1;

	msleep(10);
	v = readl(sfr + R_UAIF2_CTRL0) | 1U;
	writel(v, sfr + R_UAIF2_CTRL0);

	pr_info("t2s-bypass: RDMA3 CTRL0=%08x STR=%08x END=%08x OFF=%08x UAIF_C0=%08x C1=%08x\n",
		readl(sfr + R3 + 0x00), readl(sfr + R3 + 0x08),
		readl(sfr + R3 + 0x0c), readl(sfr + R3 + 0x10),
		readl(sfr + R_UAIF2_CTRL0), readl(sfr + R_UAIF2_CTRL1));

	deadline = sched_clock() + 2 * NSEC_PER_SEC;
	while (sched_clock() < deadline) {
		u32 add = readl(sfr + R3 + 0x38);
		u32 st = readl(sfr + R3 + 0x30);

		if (!samples)
			first_add = add;
		if (add != last_add)
			distinct++;
		last_add = add;
		if (st & BIT(31))
			progress_cnt++;
		samples++;
		msleep(10);
	}
	pr_info("t2s-bypass: RDMA3 observed %u samples, %u distinct ADD, progress %u/%u, first=%08x last=%08x UAIF_STAT=%08x RDMA3_STAT=%08x\n",
		samples, distinct, progress_cnt, samples, first_add, last_add,
		readl(sfr + R_UAIF2_STATUS), readl(sfr + R3 + 0x30));

	pr_info("t2s-bypass: stream HELD running (echo stop to halt)\n");
	return 0;
}

static void sfr_dump(void)
{
	pr_info("t2s-bypass: [sfr] VERSION=%08x SYSPOWER=%08x\n",
		readl(sfr + 0x0004), readl(sfr + R_SYSPOWER_CTRL));
	pr_info("t2s-bypass: [sfr] ROUTE0=%08x QCH=%08x FC0=%08x SIFSCNT0=%08x\n",
		readl(sfr + R_ROUTE_CTRL0), readl(sfr + R_QCHANNEL_DISABLE),
		readl(sfr + R_SPUS_FC0), readl(sfr + R_SPUS_SIFS_CNT0));
	pr_info("t2s-bypass: [sfr] UAIF2 C0=%08x C1=%08x ST=%08x\n",
		readl(sfr + R_UAIF2_CTRL0), readl(sfr + R_UAIF2_CTRL1),
		readl(sfr + R_UAIF2_STATUS));
	pr_info("t2s-bypass: [sfr] RDMA3 CTRL0=%08x STATUS=%08x ADD=%08x\n",
		readl(sfr + 0x1300), readl(sfr + 0x1330),
		readl(sfr + 0x1338));
	pr_info("t2s-bypass: [sfr done]\n");
}

static void cmu_dump(void)
{
	pr_info("t2s-bypass: [cmu] PLL_CON0=%08x CON3=%08x\n",
		readl(cmu + C_PLL_AUD0_CON0), readl(cmu + C_PLL_AUD0_CON3));
	pr_info("t2s-bypass: [cmu] MUX_UAIF2=%08x DIV_AUDIF=%08x DIV_UAIF2=%08x\n",
		readl(cmu + C_MUX_UAIF2), readl(cmu + C_DIV_AUDIF),
		readl(cmu + C_DIV_UAIF2));
	pr_info("t2s-bypass: [cmu done]\n");
}

static void sysmmu_dump(void)
{
	pr_info("t2s-bypass: sysmmu dump disabled (gated clock stalls bus)\n");
}

static void power_on(void)
{
	u32 v;

	power_up_block();
	v = readl(sfr + R_SYSPOWER_CTRL);
	pr_info("t2s-bypass: [power] SYSPOWER before=%08x\n", v);
	writel(v | 1U, sfr + R_SYSPOWER_CTRL);
	msleep(10);
	pr_info("t2s-bypass: [power] SYSPOWER after=%08x\n",
		readl(sfr + R_SYSPOWER_CTRL));
}

static void tick_cmd(bool start)
{
	/* ABOX_TIMER_CTRL0(x) at timerw+0x600+x*0x20, PRESET_LSB(1) +0x28+0x8 */
	if (start) {
		writel(1, timerw + 0x600);	/* timer0 START */
		writel(1, timerw + 0x640);	/* timer2 START */
		pr_info("t2s-bypass: timers 0/2 started\n");
	}
	pr_info("t2s-bypass: timer0 ctrl=%08x preset1=%08x%08x cur1=%08x%08x tickgen=%08x tickdiv=%08x\n",
		readl(timerw + 0x600),
		readl(timerw + 0x62c), readl(timerw + 0x628),
		readl(timerw + 0x634), readl(timerw + 0x630),
		readl(sfr + 0x54), readl(sfr + 0x50));
}


static int pu_no_control_add(struct wm_adsp *dsp, struct cs_dsp_coeff_ctl *ctl)
{
	(void)dsp;
	(void)ctl;
	return 0;
}

struct pu_ctx {
	struct cs35l41_private *priv;
	struct completion done;
	int ret;
};

static int pu_threadfn(void *arg)
{
	struct pu_ctx *ctx = arg;

	ctx->ret = wm_adsp_power_up(&ctx->priv->dsp, true);
	complete(&ctx->done);
	return 0;
}

static ssize_t cmd_write(struct file *f, const char __user *ubuf, size_t len,
			 loff_t *off)
{
	char cmd[32];
	size_t n = min(len, sizeof(cmd) - 1);
	int ret = 0;

	if (copy_from_user(cmd, ubuf, n))
		return -EFAULT;
	cmd[n] = '\0';
	strim(cmd);

	mutex_lock(&lock);
	if (!strncmp(cmd, "wr ", 3)) {
		unsigned int off, val;

		if (sscanf(cmd + 3, "%x %x", &off, &val) == 2 &&
		    off < SFR_SIZE) {
			writel(val, sfr + off);
			pr_info("t2s-bypass: wr [%04x]=%08x (rb=%08x)\n", off,
				val, readl(sfr + off));
		} else
			pr_err("t2s-bypass: bad wr\n");
	} else if (!strncmp(cmd, "rd ", 3)) {
		unsigned int off;

		if (sscanf(cmd + 3, "%x", &off) == 1 && off < SFR_SIZE)
			pr_info("t2s-bypass: rd [%04x]=%08x\n", off,
				readl(sfr + off));
		else
			pr_err("t2s-bypass: bad rd\n");
	} else if (!strcmp(cmd, "obs")) {
		u64 deadline = sched_clock() + 2 * NSEC_PER_SEC;
		u32 last = 0, first = 0;
		unsigned int n = 0, distinct = 0;

		while (sched_clock() < deadline) {
			u32 add = readl(sfr + 0x1338);

			if (!n)
				first = add;
			if (add != last)
				distinct++;
			last = add;
			n++;
			msleep(10);
		}
		pr_info("t2s-bypass: obs n=%u distinct=%u first=%08x last=%08x STATUS=%08x UAIFST=%08x\n",
			n, distinct, first, last, readl(sfr + 0x1330),
			readl(sfr + R_UAIF2_STATUS));
	} else if (!strcmp(cmd, "fdump")) {
		unsigned int off;

		pr_info("t2s-bypass: [fdump start]\n");
		for (off = 0; off < SFR_SIZE; off += 4) {
			u32 v = readl(sfr + off);

			if (v)
				pr_info("t2s-bypass: +%04x = %08x\n", off, v);
		}
		pr_info("t2s-bypass: [fdump done]\n");
	} else if (!strcmp(cmd, "iommu")) {
		struct device *sd;
		int ret;

		/* Ungate sysmmu_aud QCH clocks (CMU_AUD+0x3068/0x306c):
		 * ENABLE|CLOCK_REQ. Without this __sysmmu_enable stalls. */
		pr_info("t2s-bypass: QCH S1 before=%08x S2 before=%08x\n",
			readl(cmu + 0x3068), readl(cmu + 0x306c));
		writel(readl(cmu + 0x3068) | 3U, cmu + 0x3068);
		writel(readl(cmu + 0x306c) | 3U, cmu + 0x306c);
		msleep(5);
		pr_info("t2s-bypass: QCH S1 after=%08x S2 after=%08x\n",
			readl(cmu + 0x3068), readl(cmu + 0x306c));

		if (iova_domain) {
			pr_info("t2s-bypass: iommu already mapped at 0x80884000\n");
			goto iommu_done;
		}
		sd = &pdev->dev;
		sysmmu_dev = sd;
		iova_domain = iommu_get_domain_for_dev(sd);
		if (!iova_domain) {
			pr_info("t2s-bypass: get_domain_for_dev NULL, alloc+attach\n");
			iova_domain = iommu_paging_domain_alloc(sd);
			if (!iova_domain) {
				pr_err("t2s-bypass: domain alloc failed\n");
				ret = -ENOMEM;
				goto iommu_out;
			}
			ret = iommu_attach_device(iova_domain, sd);
			if (ret) {
				pr_err("t2s-bypass: iommu_attach failed %d\n", ret);
				goto iommu_out;
			}
		} else
			pr_info("t2s-bypass: got domain %p type %u\n",
				iova_domain, iova_domain->type);
		ret = iommu_map(iova_domain, 0x80884000UL, buf_pa, 0x6000,
				IOMMU_READ | IOMMU_WRITE, GFP_KERNEL);
		if (ret) {
			pr_err("t2s-bypass: iommu_map failed %d\n", ret);
			goto iommu_out;
		}
		pr_info("t2s-bypass: mapped phys %pad -> iova 0x80884000 (0x6000)\n",
			&buf_pa);
	iommu_done:
		ret = 0;
	iommu_out:
		if (ret == -ENOMEM && iova_domain) {
			iommu_domain_free(iova_domain);
			iova_domain = NULL;
		}
	} else if (!strncmp(cmd, "fill ", 5)) {
		unsigned int amp24;
		s32 *p = buf;
		size_t frames = 0x5a00 / (2 * sizeof(s32));
		size_t i;

		if (sscanf(cmd + 5, "%x", &amp24) == 1) {
			for (i = 0; i < frames; i++) {
				s32 val = ((i % 109) < 54) ? (s32)amp24 : -(s32)amp24;

				p[i * 2] = val;
				p[i * 2 + 1] = val;
			}
			pr_info("t2s-bypass: filled amp=%#x\n", amp24);
		}
	} else if (!strcmp(cmd, "cap4") || !strcmp(cmd, "cap6")) {
		/* WDMA4 capture of SIFS1 tap (direct RDMA8 path check):
		 * NSRC4 (ASRC-free) <- SIFS1, SIFM4 -> WDMA4, S32/2ch. */
		u32 v;
		const u32 W4 = 0x3400;
		s32 *p = capbuf;
		size_t i, nonzero = 0;
		s32 maxabs = 0;

		memset(capbuf, 0, BUF_BYTES);
		/* ROUTE_CTRL4 NSRC4 = SIFS1 (2) / UAIF6 (14) for cap6 */
		v = readl(sfr + 0x0074);
		writel((v & ~0x1fU) | (!strcmp(cmd, "cap6") ? 14U : 2U),
		       sfr + 0x0074);
		/* SPUM FC2 NSRC4 lane: OUT=WDMA, ASRC=0 */
		v = readl(sfr + 0x0408);
		v &= ~0xffffU;
		writel(v, sfr + 0x0408);
		/* SIFM4: NUM=1 (2ch), EN */
		v = readl(sfr + 0x0468);
		v = (v & ~0xf00U) | (1U << 11) | (1U << 8);
		writel(v, sfr + 0x0468);
		/* SIFM_CH_SEL SIFM4 byte (0x494 bits 7:0) = ch0,1 */
		v = readl(sfr + 0x0494);
		v = (v & ~0xffU) | 0x03U;
		writel(v, sfr + 0x0494);
		/* SBANK_NSRC4 512B */
		writel(0x02000800, sfr + 0x0510);
		pr_info("t2s-bypass: cap4 ROUTE4=%08x FC2=%08x SIFM4C=%08x\n",
			readl(sfr + 0x0074), readl(sfr + 0x0408), readl(sfr + 0x0468));
		/* WDMA goes through SysMMU_AUD (translated domain attached
		 * by the rproc): map capbuf at the stock WDMA4 IOVA. */
		{
			struct device_node *np =
				of_find_node_by_path("/abox@18c50000");
			struct rproc *rp = NULL;
			u32 iova;

			if (np) {
				rp = rproc_get_by_phandle(np->phandle);
				of_node_put(np);
			}
			iova = 0x92400000U;
			if (rp) {
				int mret = abox_map_buffer(rp, iova, cap_pa,
							   BUF_BYTES);

				pr_info("t2s-bypass: cap4 iommu_map %pad->%#x ret=%d\n",
					&cap_pa, iova, mret);
				if (mret)
					iova = (u32)cap_pa;
			} else {
				iova = (u32)cap_pa;
			}
			writel(0, sfr + W4 + 0x00);
			writel(iova, sfr + W4 + 0x08);
			writel(iova + BUF_BYTES, sfr + W4 + 0x0c);
			writel(0x4000, sfr + W4 + 0x10);
			writel(iova, sfr + W4 + 0x14);
		}
		writel(0x00800000, sfr + W4 + 0x18);
		writel(0x00030000, sfr + W4 + 0x24);
		wmb();
		if (!strcmp(cmd, "cap6")) {
			/* S16/2ch: FORMAT=9, BIT_CTRL DST=1 */
			writel((4U << 19) | (9U << 8) | (1U << 5) | 1U, sfr + W4 + 0x00);
			writel(1U << 16, sfr + W4 + 0x24);
			/* UAIF6 MIC_ENABLE on (driver normally does it) */
			v = readl(sfr + 0xc60);
			writel(v | 0x12, sfr + 0xc60);
			/* QCH UAIF6 bit8 */
			v = readl(sfr + 0x48);
			writel(v | (1U << 8), sfr + 0x48);
		} else {
			writel((4U << 19) | (25U << 8) | (1U << 5) | 1U, sfr + W4 + 0x00);
		}
		msleep(1500);
		writel(readl(sfr + W4 + 0x00) & ~1U, sfr + W4 + 0x00);
		msleep(20);
		for (i = 0; i < BUF_BYTES / 4; i++) {
			s32 sv = p[i];

			if (sv) {
				nonzero++;
				if (sv < 0)
					sv = -sv;
				if (sv > maxabs)
					maxabs = sv;
			}
		}
		pr_info("t2s-bypass: cap4 done STATUS=%08x ADD=%08x nonzero=%zu/%zu maxabs=%#x\n",
			readl(sfr + W4 + 0x30), readl(sfr + W4 + 0x38),
			nonzero, BUF_BYTES / 4, maxabs);
		for (i = 0; i < 32; i++)
			pr_info("t2s-bypass: cap4[%zu]=%08x\n", i, (u32)p[i]);
	} else if (!strcmp(cmd, "cap") || !strcmp(cmd, "cap1s")) {
		/* WDMA1 capture of SIFS0 tap, config from stock recording dump */
		u32 v;
		const u32 W1 = 0x3100;
		s32 *p = capbuf;
		size_t i, nonzero = 0;
		s32 maxabs = 0;

		memset(capbuf, 0, BUF_BYTES);
		/* ROUTE_CTRL3 NSRC1 = SIFS0 (1); cap1s: SIFS1 (2) */
		if (!strcmp(cmd, "cap1s")) {
			v = readl(sfr + 0x0070);
			writel((v & ~0xff00U) | (2U << 8), sfr + 0x0070);
			/* map capbuf at WDMA1 IOVA 0x92100000 */
			{
				struct device_node *np =
					of_find_node_by_path("/abox@18c50000");
				struct rproc *rp = NULL;

				if (np) {
					rp = rproc_get_by_phandle(np->phandle);
					of_node_put(np);
				}
				if (rp) {
					int mret = abox_map_buffer(rp, 0x92100000U,
								   cap_pa, BUF_BYTES);

					pr_info("t2s-bypass: cap1s iommu_map ret=%d\n", mret);
				}
			}
		} else {
			writel(0x00000100, sfr + 0x0070);
		}
		/* SPUM FC1 lane: USG on, OUT=WDMA */
		v = readl(sfr + 0x0400);
		v &= ~(0xffffU << 16);
		v |= (0x0000U << 16);
		writel(v, sfr + 0x0400);
		writel(0x00000b00, sfr + 0x0464);	/* SIFM1 NUM=3 EN=1 */
		writel(0x0000000f, sfr + 0x0494);	/* SIFM_CH_SEL1 */
		writel(0x03010200, sfr + 0x0480);	/* NSRC ASRC_ID0 (rec) */
		writel(0x02000200, sfr + 0x0504);	/* SBANK_NSRC1 */
		writel(0x022014e0, sfr + 0x0548);	/* SBANK_ASRC2 */
		/* SPUM ASRC2 regs (recording dump) */
		writel(0x0ff000bc, sfr + 0x4200);
		writel(0x00010000, sfr + 0x4210);
		writel(0x00000ccc, sfr + 0x4214);
		writel(0x00010000, sfr + 0x4218);
		writel(0x00000ccc, sfr + 0x421c);
		pr_info("t2s-bypass: cap ROUTE3=%08x FC=%08x CH=%08x\n",
			readl(sfr + 0x0070), readl(sfr + 0x0400),
			readl(sfr + 0x0464));
		{
			u32 baddr = !strcmp(cmd, "cap1s") ? 0x92100000U : (u32)cap_pa;

			writel(0, sfr + W1 + 0x00);
			writel(baddr, sfr + W1 + 0x08);
			writel(baddr + BUF_BYTES, sfr + W1 + 0x0c);
			writel(0x8000, sfr + W1 + 0x10);
			writel(baddr, sfr + W1 + 0x14);
		}
		writel(0x00800000, sfr + W1 + 0x18);
		writel(0x00010000, sfr + W1 + 0x24);
		wmb();
		writel((4U << 19) | (27U << 8) | (1U << 5) | 1U, sfr + W1 + 0x00);
		msleep(700);
		writel(readl(sfr + W1 + 0x00) & ~1U, sfr + W1 + 0x00);
		msleep(20);
		for (i = 0; i < BUF_BYTES / 4; i++) {
			s32 sv = p[i];

			if (sv) {
				nonzero++;
				if (sv < 0)
					sv = -sv;
				if (sv > maxabs)
					maxabs = sv;
			}
		}
		pr_info("t2s-bypass: cap done STATUS=%08x ADD=%08x nonzero=%zu/%zu maxabs=%#x\n",
			readl(sfr + W1 + 0x30), readl(sfr + W1 + 0x38),
			nonzero, BUF_BYTES / 4, maxabs);
		for (i = 0; i < 32; i++)
			pr_info("t2s-bypass: cap[%zu]=%08x\n", i, (u32)p[i]);
	} else if (!strcmp(cmd, "sramload")) {
		void __iomem *sram = ioremap(0x18e00000, 0x40000);
		unsigned int i;

		if (!sram) {
			pr_err("t2s-bypass: sramload ioremap failed\n");
			goto sramload_out;
		}
		power_up_block();
		writel(readl(sfr + R_SYSPOWER_CTRL) | 1U, sfr + R_SYSPOWER_CTRL);
		{
			u64 dl = sched_clock() + 50 * NSEC_PER_MSEC;

			while (sched_clock() < dl &&
			       !(readl(sfr + 0x0014) & 1U))
				udelay(10);
			pr_info("t2s-bypass: SYSPOWER_STATUS=%08x\n",
				readl(sfr + 0x0014));
		}
		msleep(10);
		for (i = 0; i < ARRAY_SIZE(sram_ranges); i++) {
			memcpy_toio(sram + sram_ranges[i].off,
				    sram_ranges[i].data, sram_ranges[i].len);
		}
		wmb();
		pr_info("t2s-bypass: sramload done (%zu ranges)\n",
			ARRAY_SIZE(sram_ranges));
		iounmap(sram);
	sramload_out:
		;
	} else if (!strncmp(cmd, "dramrd ", 7)) {
		unsigned int off;
		void __iomem *dram;
		int i;

		if (sscanf(cmd + 7, "%x", &off) != 1)
			goto dramrd_out;
		dram = memremap(0x88d800000ULL + off, 64, MEMREMAP_WB);
		if (!dram) {
			pr_err("t2s-bypass: dramrd memremap failed\n");
			goto dramrd_out;
		}
		for (i = 0; i < 16; i++)
			pr_info("t2s-bypass: dram+%#x[%d] = %08x\n", off, i,
				readl(dram + i * 4));
		memunmap(dram);
	dramrd_out:
		;
	} else if (!strcmp(cmd, "dramscan")) {
		void __iomem *dram = memremap(0x88d800000ULL, 0x2800000, MEMREMAP_WB);
		unsigned int off, hits = 0;

		if (!dram) {
			pr_err("t2s-bypass: dram memremap failed\n");
			goto dram_out;
		}
		power_up_block();
		writel(readl(sfr + R_SYSPOWER_CTRL) | 1U, sfr + R_SYSPOWER_CTRL);
		msleep(5);
		for (off = 0; off < 0x2800000; off += 4) {
			u32 v = readl(dram + off);

			if (v == 0x00100000U || v == 0xfff00000U ||
			    v == 0x10000000U) {
				if (hits < 20)
					pr_info("t2s-bypass: dram tone at +%#x = %08x\n",
						off, v);
				hits++;
			}
		}
		pr_info("t2s-bypass: dramscan hits=%u\n", hits);
		memunmap(dram);
	dram_out:
		;
	} else if (!strcmp(cmd, "sramdump")) {
		void __iomem *sram = ioremap(0x18e00000, 0x40000);
		unsigned int off;

		if (!sram) {
			pr_err("t2s-bypass: sram ioremap failed\n");
			goto sram_out;
		}
		power_up_block();
		writel(readl(sfr + R_SYSPOWER_CTRL) | 1U, sfr + R_SYSPOWER_CTRL);
		msleep(10);
		pr_info("t2s-bypass: [sramdump start]\n");
		for (off = 0; off < 0x40000; off += 4) {
			u32 v = readl(sram + off);

			if (v)
				pr_info("t2s-bypass: +%04x = %08x\n", off, v);
		}
		pr_info("t2s-bypass: [sramdump done]\n");
		iounmap(sram);
	sram_out:
		;
	} else if (!strncmp(cmd, "cmuwr ", 6)) {
		unsigned int off, val;

		if (sscanf(cmd + 6, "%x %x", &off, &val) == 2 && off < 0x4000) {
			u32 before = readl(cmu + off);

			writel(before | val, cmu + off);
			pr_info("t2s-bypass: CMU+%04x %08x|%08x = %08x\n",
				off, before, val, readl(cmu + off));
		}
	} else if (!strncmp(cmd, "cmurd ", 6)) {
		unsigned int off;

		if (sscanf(cmd + 6, "%x", &off) == 1 && off < 0x4000) {
			pr_info("t2s-bypass: [cmu] before\n");
			pr_info("t2s-bypass: CMU+%04x = %08x\n", off,
				readl(cmu + off));
			pr_info("t2s-bypass: [cmu] after\n");
		}
	} else if (!strcmp(cmd, "qch")) {
		unsigned int off;

		for (off = 0x3000; off < 0x3100; off += 4) {
			u32 v = readl(cmu + off);

			if (v)
				pr_info("t2s-bypass: CMU+%04x = %08x\n", off, v);
		}
		pr_info("t2s-bypass: CMU+0800=%08x\n", readl(cmu + 0x0800));
	} else if (!strcmp(cmd, "winregs")) {
		void __iomem *wr = ioremap(0x19f10000, 0x2000);
		int i;

		if (!wr) {
			pr_err("t2s-bypass: winregs ioremap failed\n");
			goto win_out;
		}
		for (i = 0; i < 0x48; i += 4)
			pr_info("t2s-bypass: WIN+%04x = %08x | SHD+%04x = %08x\n",
				i, readl(wr + i), i, readl(wr + 0x800 + i));
		iounmap(wr);
	win_out:
		;
	} else if (!strcmp(cmd, "pdma")) {
		void __iomem *pd = ioremap(0x1a510000, 0x1000);
		int i;

		if (!pd) {
			pr_err("t2s-bypass: pdma ioremap failed\n");
			goto pdma_out;
		}
		pr_info("t2s-bypass: PDMA CR0=%08x CRD=%08x DBGSTATUS=%08x DBGINST0=%08x DBGINST1=%08x\n",
			readl(pd + 0xe00), readl(pd + 0xe14), readl(pd + 0xd00),
			readl(pd + 0xd08), readl(pd + 0xd0c));
		for (i = 0; i < 8; i++)
			pr_info("t2s-bypass: PDMA CS%d=%08x\n", i,
				readl(pd + 0x100 + i * 8));
		iounmap(pd);
		{
			void __iomem *wrap = ioremap(0x1a514400, 0x200);

			if (wrap) {
				pr_info("t2s-bypass: WRAP inst=%08x ar0=%08x aw0=%08x ar1=%08x aw1=%08x\n",
					readl(wrap + 0x100), readl(wrap + 0x0),
					readl(wrap + 0x4), readl(wrap + 0x20),
					readl(wrap + 0x24));
				iounmap(wrap);
			}
		}
	pdma_out:
		;
	} else if (!strcmp(cmd, "dspvals")) {
		static const char *names[2] = { "6-0040", "6-0041" };
		int i;

		for (i = 0; i < 2; i++) {
			struct device *cdev = bus_find_device_by_name(
				&i2c_bus_type, NULL, names[i]);
			struct cs35l41_private *priv;
			struct cs_dsp_coeff_ctl *ctl;
			int n = 0;

			if (!cdev)
				continue;
			priv = dev_get_drvdata(cdev);
			if (!priv) {
				put_device(cdev);
				continue;
			}
			list_for_each_entry(ctl, &priv->dsp.cs_dsp.ctl_list, list) {
				u32 v = 0xdeadbeef;
				int len = ctl->len;
				int r = 0;

				if (len > 4)
					len = 4;
				r = cs_dsp_coeff_lock_and_read_ctrl(ctl, 0, &v, len);
				pr_info("t2s-bypass: %s ctl%03d %.*s len=%d flags=%x r=%d v=%08x\n",
					names[i], n,
					(int)ctl->subname_len,
					ctl->subname ? ctl->subname : "(null)",
					ctl->len, ctl->flags, r, v);
				n++;
				if (n > 120)
					break;
			}
			put_device(cdev);
		}
	} else if (!strcmp(cmd, "dsprun")) {
		static const char *names[2] = { "6-0040", "6-0041" };
		int i;

		for (i = 0; i < 2; i++) {
			struct device *cdev = bus_find_device_by_name(
				&i2c_bus_type, NULL, names[i]);
			struct cs35l41_private *priv;
			int r;

			if (!cdev)
				continue;
			priv = dev_get_drvdata(cdev);
			if (!priv) {
				put_device(cdev);
				continue;
			}
			mark("dsprun: before run");
			r = wm_adsp_run(&priv->dsp);
			mark("dsprun: after run");
			pr_info("t2s-bypass: %s wm_adsp_run ret=%d\n", names[i], r);
			put_device(cdev);
		}
	} else if (!strcmp(cmd, "spkout")) {
		static const char *names[2] = { "6-0040", "6-0041" };
		int i;

		for (i = 0; i < 2; i++) {
			struct device *cdev = bus_find_device_by_name(
				&i2c_bus_type, NULL, names[i]);
			struct cs35l41_private *priv;
			int r;

			if (!cdev)
				continue;
			priv = dev_get_drvdata(cdev);
			if (!priv) {
				put_device(cdev);
				continue;
			}
			r = cs35l41_set_cspl_mbox_cmd(priv->dev, priv->regmap,
						     CSPL_MBOX_CMD_SPK_OUT_ENABLE);
			pr_info("t2s-bypass: %s spkout ret=%d\n", names[i], r);
			put_device(cdev);
		}
	} else if (!strcmp(cmd, "dsp1")) {
		static const char *names[2] = { "6-0040", "6-0041" };
		int i;

		for (i = 0; i < 2; i++) {
			struct device *cdev = bus_find_device_by_name(
				&i2c_bus_type, NULL, names[i]);
			struct cs35l41_private *priv;
			struct pu_ctx *ctx;
			struct task_struct *th;
			unsigned long timeout;
			int r;

			if (!cdev) {
				pr_err("t2s-bypass: %s not found\n", names[i]);
				continue;
			}
			priv = dev_get_drvdata(cdev);
			if (!priv) {
				pr_err("t2s-bypass: %s no drvdata\n", names[i]);
				put_device(cdev);
				continue;
			}
			pr_info("t2s-bypass: %s cs_dsp name=%s pwr_locked=%d\n",
				names[i],
				priv->dsp.cs_dsp.name ? priv->dsp.cs_dsp.name : "(null)",
				mutex_is_locked(&priv->dsp.cs_dsp.pwr_lock));
			/* Stock DT: dsp-part-name cs35l40-bot (0x40) / cs35l40-rcv
			 * (0x41); component is NULL without a card (firmware
			 * request derefs component->name_prefix -> panic). */
			priv->dsp.part = (i == 0) ? "cs35l40-bot" : "cs35l40-rcv";
			priv->dsp.control_add = pu_no_control_add;
			if (!priv->dsp.component) {
				static struct snd_soc_component fake_comp[2];

				fake_comp[i].name_prefix = "";
				priv->dsp.component = &fake_comp[i];
				pr_info("t2s-bypass: %s fake component installed\n",
					names[i]);
			}
			regcache_cache_only(priv->regmap, false);
			pr_info("t2s-bypass: %s cache_only cleared\n", names[i]);
			ctx = kzalloc(sizeof(*ctx), GFP_KERNEL);
			if (!ctx) {
				put_device(cdev);
				continue;
			}
			ctx->priv = priv;
			init_completion(&ctx->done);
			mark("dsp1: before power_up");
			th = kthread_create(pu_threadfn, ctx, "t2s-dsp1pu");
			if (IS_ERR(th)) {
				pr_err("t2s-bypass: kthread_create failed %ld\n",
				       PTR_ERR(th));
				kfree(ctx);
				put_device(cdev);
				continue;
			}
			wake_up_process(th);
			timeout = wait_for_completion_timeout(&ctx->done,
							      msecs_to_jiffies(20000));
			if (!timeout) {
				mark("dsp1: power_up TIMEOUT (thread leaked)");
				pr_warn("t2s-bypass: %s power_up timeout, thread leaked\n",
					names[i]);
				try_module_get(THIS_MODULE);
				put_device(cdev);
				continue;
			}
			r = ctx->ret;
			mark("dsp1: after power_up");
			pr_info("t2s-bypass: %s wm_adsp_power_up ret=%d\n",
				names[i], r);
			if (!r) {
				mark("dsp1: before regmap writes");
				regmap_write(priv->regmap, 0x00004c44, 0x08);
				regmap_write(priv->regmap, 0x00004c00, 0x32);
				mark("dsp1: before mbox cmd");
				r = cs35l41_set_cspl_mbox_cmd(priv->dev,
					priv->regmap, CSPL_MBOX_CMD_SPK_OUT_ENABLE);
				mark("dsp1: after mbox cmd");
				pr_info("t2s-bypass: %s spk_out_enable ret=%d\n",
					names[i], r);
			}
			kfree(ctx);
			put_device(cdev);
		}
	} else if (!strcmp(cmd, "tick"))
		tick_cmd(true);
	else if (!strcmp(cmd, "dump"))
		dump_all("dump");
	else if (!strcmp(cmd, "sfr"))
		sfr_dump();
	else if (!strcmp(cmd, "cmu"))
		cmu_dump();
	else if (!strcmp(cmd, "sysmmu"))
		sysmmu_dump();
	else if (!strcmp(cmd, "power"))
		power_on();
	else if (!strcmp(cmd, "run"))
		ret = do_run();
	else if (!strcmp(cmd, "stop")) {
		if (running)
			rdma_stop();
		pr_info("t2s-bypass: stopped\n");
	} else {
		pr_err("t2s-bypass: unknown cmd '%s' (dump|sfr|cmu|sysmmu|power|run|stop)\n", cmd);
		ret = -EINVAL;
	}
	mutex_unlock(&lock);
	return ret ? ret : len;
}

static const struct file_operations cmd_fops = {
	.owner = THIS_MODULE,
	.write = cmd_write,
};

static int __init t2s_bypass_init(void)
{
	int ret;

	/* Ungate sysmmu_aud QCH clocks BEFORE device_add (iommu group
	 * formation triggers exynos attach -> __sysmmu_enable). */
	cmu = ioremap(CMU_AUD_BASE, CMU_AUD_SIZE);
	if (!cmu)
		return -ENOMEM;
	writel(readl(cmu + 0x3068) | 3U, cmu + 0x3068);
	writel(readl(cmu + 0x306c) | 3U, cmu + 0x306c);

	pdev = platform_device_alloc("t2s-abox-bypass", -1);
	if (!pdev)
		return -ENOMEM;
	/* NOTE: no of_node on purpose (2026-12-14): attaching the ABOX OF
	 * node a second time conflicts with the rproc device/iommu group
	 * and rebooted the phone. SFR/CMU are ioremapped by PA below; the
	 * pinmux-borrow in do_run finds the uaif node by path itself. */
	ret = platform_device_add(pdev);
	if (ret) {
		platform_device_put(pdev);
		iounmap(cmu);
		cmu = NULL;
		return ret;
	}

	/* Buffers come from a plain device (no iommu): with pdev's OF node
	 * set, dma_alloc_coherent returns an IOVA, not a phys address. */
	pdev_dma = platform_device_register_simple("t2s-bypass-dma", -1, NULL, 0);
	if (IS_ERR(pdev_dma)) {
		ret = PTR_ERR(pdev_dma);
		goto err_pdev;
	}
	ret = dma_set_mask_and_coherent(&pdev_dma->dev, DMA_BIT_MASK(32));
	if (ret) {
		pr_err("t2s-bypass: dma32 mask failed %d\n", ret);
		goto err_pdev_dma;
	}
	buf = dma_alloc_coherent(&pdev_dma->dev, BUF_BYTES, &buf_pa, GFP_KERNEL);
	if (!buf) {
		ret = -ENOMEM;
		goto err_pdev;
	}
	memset(buf, 0, BUF_BYTES);
	capbuf = dma_alloc_coherent(&pdev_dma->dev, BUF_BYTES, &cap_pa, GFP_KERNEL);
	if (!capbuf) {
		ret = -ENOMEM;
		goto err_pdev;
	}
	memset(capbuf, 0, BUF_BYTES);

	sfr = ioremap(SFR_BASE, SFR_SIZE);
	sysmmu = NULL;	/* never mapped: gated clock, reads wedge the bus */
	timerw = ioremap(0x18ce0000, 0x1000);
	if (!sfr || !cmu || !timerw) {
		ret = -ENOMEM;
		goto err_maps;
	}

	dbg_dir = debugfs_create_dir("t2s-abox-bypass", NULL);
	if (!dbg_dir) {
		ret = -ENOMEM;
		goto err_maps;
	}
	debugfs_create_file("cmd", 0200, dbg_dir, NULL, &cmd_fops);

	pr_info("t2s-bypass: loaded, buf phys=%pad\n", &buf_pa);
	power_up_block();
	pr_info("t2s-bypass: [canary VERSION]\n");
	{
		u32 ver = readl(sfr + 0x0004);

		pr_info("t2s-bypass: ABOX_VERSION=%08x IP_INDEX=%08x\n", ver,
			readl(sfr + 0x0000));
		if (!ver || ver == 0xffffffffU)
			pr_warn("t2s-bypass: canary reads bad; SFR may be gated, not touching more at init\n");
	}
	return 0;

err_maps:
	if (sfr) iounmap(sfr);
	if (cmu) iounmap(cmu);
	if (timerw) iounmap(timerw);
	if (sysmmu) iounmap(sysmmu);
	dma_free_coherent(&pdev_dma->dev, BUF_BYTES, buf, buf_pa);
err_pdev_dma:
	platform_device_unregister(pdev_dma);
err_pdev:
	platform_device_unregister(pdev);
	return ret;
}

static void __exit t2s_bypass_exit(void)
{
	mutex_lock(&lock);
	if (running)
		rdma_stop();
	if (iova_domain && sysmmu_dev) {
		iommu_unmap(iova_domain, 0x80884000UL, 0x6000);
		iommu_detach_device(iova_domain, sysmmu_dev);
		iommu_domain_free(iova_domain);
		iova_domain = NULL;
	}
	mutex_unlock(&lock);
	debugfs_remove_recursive(dbg_dir);
	if (sfr) iounmap(sfr);
	if (cmu) iounmap(cmu);
	if (timerw) iounmap(timerw);
	if (sysmmu) iounmap(sysmmu);
	dma_free_coherent(&pdev_dma->dev, BUF_BYTES, buf, buf_pa);
	if (capbuf)
		dma_free_coherent(&pdev_dma->dev, BUF_BYTES, capbuf, cap_pa);
	platform_device_unregister(pdev_dma);
	platform_device_unregister(pdev);
	pr_info("t2s-bypass: unloaded\n");
}

module_init(t2s_bypass_init);
module_exit(t2s_bypass_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("t2s ABOX bypass prototype (RDMA0->SIFS0->UAIF2, DSP held in reset)");

// SPDX-License-Identifier: GPL-2.0
//
// Exynos2100 VTS serial LIF (adapted from pulpoff linux-r8s E990 driver): the digital microphones' way into ABOX.
//
// The PDM microphones hang off the VTS (voice trigger) block. Its DMIC_AUD
// decimators turn each PDM line into a left/right PCM pair, and the serial
// LIF sends the pairs to ABOX UAIF6 as a DSP_A TDM stream, providing BCLK
// and the frame sync. This drives that path from the AP, without the VTS
// firmware.
//
// Everything runs from the VTS RC oscillator, as on stock: 24.576 MHz, so
// DMIC_AUD gets 12.288 MHz (/256 = 48 kHz), the PDM clock on the pads
// 3.072 MHz, and the serial LIF BCLK 48 kHz x 2 x 16 bit.
//
// Two slots only. With more, the slots come out rotated by a whole number of
// decimator pairs, and by how much depends on the channel counts used
// before: the LIF keeps that phase across stop/start, draining and refilling,
// and only a change of the channel count moves it. Two slots are one pair,
// so they always line up; "Mic Select" puts either mic or both in them.
// S-Boot leaves the VTS power domain on, every CMU_VTS gate open and the
// VTS pad retention released.

#include <linux/bitfield.h>
#include <linux/hrtimer.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include <linux/regulator/consumer.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

/* serial LIF */
#define SLIF_CTRL			0x100
#define SLIF_CTRL_MASTER_IF_EN		BIT(0)
#define SLIF_CTRL_SPU_EN		BIT(8)
#define SLIF_CONFIG_MASTER		0x104
#define SLIF_CONFIG_SLAVE		0x108
#define SLIF_CFG_OP_C			GENMASK(2, 0)	/* channels - 1 */
#define SLIF_CFG_OP_D_16BIT		BIT(3)		/* clear: 24 bit */
#define SLIF_CFG_WS_MODE		BIT(4)
#define SLIF_CFG_WS_POLAR		BIT(8)
#define SLIF_CFG_DIFF_MSIF_STR		GENMASK(15, 12)
#define SLIF_CONFIG_DONE		0x10c
#define SLIF_DONE_ALL			BIT(0)
#define SLIF_DONE_MASTER		BIT(4)
#define SLIF_INPUT_EN			0x114
#define SLIF_INPUT_EN_ALL		GENMASK(2, 0)
/*
 * Inputs stay muted this long after a start: the decimators' first samples
 * are a near full-scale click and their high-pass filter then settles.
 */
#define SLIF_START_MUTE_MS		50
#define SLIF_CHANNEL_MAP		0x138	/* 4 bits per slot: its source */
#define SLIF_CHANNEL_MAP_DEFAULT	0x76543210
#define SLIF_CHANNEL_MAP_PAIR		GENMASK(7, 0)	/* slots 0 and 1 */

/* DMIC_AUD decimators, one per PDM line, each a left/right pair */
#define DMIC_AUD_NUM			3
#define DMIC_AUD_ENABLE			0x0
#define DMIC_AUD_ENABLE_ON		0xa0030000
#define DMIC_AUD_ENABLE_OFF		0x20030000
#define DMIC_AUD_CONTROL		0x4
#define DMIC_AUD_CONTROL_DEFAULT	0x8c6300cc	/* E2100 vendor default (vts_s_lif.h) */
#define DMIC_AUD_GAIN_MODE		0x8
#define DMIC_AUD_GAIN_MODE_DEFAULT	0x1717
#define DMIC_AUD_MAX_SCALE_GAIN		0x10
#define DMIC_AUD_MAX_SCALE_DEFAULT	0x85

/* VTS SFR at 0x15511000 */
#define VTS_DMIC_IF_ENABLE		0x00
#define VTS_DMIC_IF_AUD_ALL		GENMASK(8, 6)
#define VTS_SEL_PAD_AUD			0x10
#define VTS_SEL_DIV2_CLK		0x14
#define VTS_DMIC_CONTROL_IF		0x04	/* SYS_SEL[14:12], DMIC_SEL[18], GAIN[26:24] */

/* CMU_VTS at 0x15500000: muxes (offsets from base) + dividers */
#define CMU_MUX_DMIC_AUD		0x1004
#define CMU_MUX_DMIC_IF		0x1008	/* candidate (E2100 mux page; LK leaves 0) */
#define CMU_MUX_SERIAL_LIF		0x100c
#define CMU_DIV_DMIC_AUD		0x1804
#define CMU_DIV_DMIC_IF		0x1810	/* E2100 cmucal-sfr map (LK leaves 1) */
#define CMU_DIV_DMIC_IF_DIV2	0x1814	/* E2100 cmucal-sfr map (LK leaves 0) */
#define CMU_DIV_DMIC_AUD_DIV2		0x1808
#define CMU_DIV_DMIC_AUD_PAD		0x180c
#define CMU_DIV_SERIAL_LIF		0x181c
#define CMU_DIV_BUSY			BIT(16)
#define CMU_MUX_RCO_SEL			3	/* OSCCLK_RCO_VTS parent */

#define VTS_RCO_RATE			24576000UL
#define DMIC_AUD_RATE			12288000UL
#define DMIC_PAD_RATE			3072000UL

struct vts_slif {
	struct device *dev;
	void __iomem *sfr;
	void __iomem *dmic[DMIC_AUD_NUM];
	void __iomem *vts;
	void __iomem *cmu;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_on;
	struct pinctrl_state *pins_off;
	struct regulator_bulk_data supplies[2];
	unsigned int fmt;
	unsigned int mic;		/* index into slif_mic_map */
	struct hrtimer unmute;
	void __iomem *if0;
	void __iomem *if1;
	/* TEMP mic debug telemetry (remove when mic works) */
	struct delayed_work tele;
	int tele_count;
	void __iomem *dmic0_dbg;
	void __iomem *abox_dbg;
};

/*
 * What the first two slots carry. DMIC_AUD0 (PDM line 0, the main mic at the
 * bottom) fills sources 0/1, DMIC_AUD1 (line 1, the sub mic at the top) 2/3.
 */
static const char * const slif_mic_texts[] = { "Main", "Sub", "Main + Sub" };
static const u8 slif_mic_map[] = { 0x10, 0x32, 0x20 };
static SOC_ENUM_SINGLE_EXT_DECL(slif_mic_enum, slif_mic_texts);

static void slif_write_map(struct vts_slif *slif)
{
	writel((SLIF_CHANNEL_MAP_DEFAULT & ~SLIF_CHANNEL_MAP_PAIR) |
	       slif_mic_map[slif->mic], slif->sfr + SLIF_CHANNEL_MAP);
}

static int slif_mic_get(struct snd_kcontrol *kcontrol,
			struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *cmpnt = snd_kcontrol_chip(kcontrol);
	struct vts_slif *slif = snd_soc_component_get_drvdata(cmpnt);

	ucontrol->value.enumerated.item[0] = slif->mic;
	return 0;
}

/* the map can change while the LIF runs: the next frame takes it */
static int slif_mic_put(struct snd_kcontrol *kcontrol,
			struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *cmpnt = snd_kcontrol_chip(kcontrol);
	struct vts_slif *slif = snd_soc_component_get_drvdata(cmpnt);
	unsigned int mic = ucontrol->value.enumerated.item[0];

	if (mic >= ARRAY_SIZE(slif_mic_map))
		return -EINVAL;
	if (mic == slif->mic)
		return 0;
	slif->mic = mic;
	slif_write_map(slif);
	return 1;
}

static const struct snd_kcontrol_new slif_controls[] = {
	SOC_ENUM_EXT("Mic Select", slif_mic_enum, slif_mic_get, slif_mic_put),
};


static void slif_update(void __iomem *reg, u32 mask, u32 val)
{
	writel((readl(reg) & ~mask) | (val & mask), reg);
}

static int slif_cmu_div(struct vts_slif *slif, u32 reg, unsigned long ratio)
{
	u32 val;

	writel(ratio - 1, slif->cmu + reg);
	return readl_poll_timeout(slif->cmu + reg, val, !(val & CMU_DIV_BUSY),
				  1, 1000);
}

static int slif_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct vts_slif *slif = snd_soc_dai_get_drvdata(dai);

	if ((fmt & SND_SOC_DAIFMT_FORMAT_MASK) != SND_SOC_DAIFMT_DSP_A)
		return -EINVAL;
	/* the serial LIF always drives BCLK and the frame sync */
	if ((fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) != SND_SOC_DAIFMT_CBP_CFP)
		return -EINVAL;

	slif->fmt = fmt;
	return 0;
}

static int slif_startup(struct snd_pcm_substream *substream,
			struct snd_soc_dai *dai)
{
	struct vts_slif *slif = snd_soc_dai_get_drvdata(dai);
	int ret;

	dev_info(slif->dev, "startup enter\n");
	ret = regulator_bulk_enable(ARRAY_SIZE(slif->supplies), slif->supplies);
	if (ret)
		return ret;
	ret = pinctrl_select_state(slif->pinctrl, slif->pins_on);
	if (ret)
		regulator_bulk_disable(ARRAY_SIZE(slif->supplies),
				       slif->supplies);
	return ret;
}

static void slif_shutdown(struct snd_pcm_substream *substream,
			  struct snd_soc_dai *dai)
{
	struct vts_slif *slif = snd_soc_dai_get_drvdata(dai);

	pinctrl_select_state(slif->pinctrl, slif->pins_off);
	regulator_bulk_disable(ARRAY_SIZE(slif->supplies), slif->supplies);
}

static int slif_hw_params(struct snd_pcm_substream *substream,
			  struct snd_pcm_hw_params *params,
			  struct snd_soc_dai *dai)
{
	struct vts_slif *slif = snd_soc_dai_get_drvdata(dai);
	unsigned int ch = params_channels(params);
	unsigned long bclk = params_rate(params) * ch * 16;
	u32 cfg;
	int ret;

	if (params_width(params) != 16 || VTS_RCO_RATE % bclk) {
		dev_err(slif->dev, "%u ch x %d bit: no exact BCLK\n", ch,
			params_width(params));
		return -EINVAL;
	}

	dev_info(slif->dev, "hw_params enter ch=%u width=%u rate=%u\n",
		 ch, params_width(params), params_rate(params));
	/* DMIC/SLIF muxes: keep AUD0 parent (sel=1, 294.912 MHz);
	 * dividers below are computed from AUD0, not RCO. */
	{
		u32 v;

		/* Parent = CLKAUD_VTS_DMIC0 (294.912 MHz from PLL_AUD0 /4,
		 * CMU_AUD DIV_CLKAUD_VTS_DMIC0, LK-set). Vendor startup keeps
		 * sel=1; the RCO parent pulpoff relies on is not running
		 * under LK on E2100 (decimator/LIF dead -> UAIF6 error). */
		/* DMIC0/1_USER muxes (PLL_CON0 bit4): 0=RCO, 1=AUD0 path.
		 * LK leaves 0 (RCO); AUD0 dividers below need 1. */
		writel((readl(slif->cmu + 0x600) & ~BIT(4)) | BIT(4),
		       slif->cmu + 0x600);
		readl_poll_timeout(slif->cmu + 0x600, v,
				   !(v & CMU_DIV_BUSY), 1, 1000);
		writel((readl(slif->cmu + 0x610) & ~BIT(4)) | BIT(4),
		       slif->cmu + 0x610);
		readl_poll_timeout(slif->cmu + 0x610, v,
				   !(v & CMU_DIV_BUSY), 1, 1000);
		writel((readl(slif->cmu + CMU_MUX_DMIC_AUD) & ~3U) |
		       1, slif->cmu + CMU_MUX_DMIC_AUD);
		readl_poll_timeout(slif->cmu + CMU_MUX_DMIC_AUD, v,
				   !(v & CMU_DIV_BUSY), 1, 1000);
		writel((readl(slif->cmu + CMU_MUX_SERIAL_LIF) & ~3U) |
		       1, slif->cmu + CMU_MUX_SERIAL_LIF);
		readl_poll_timeout(slif->cmu + CMU_MUX_SERIAL_LIF, v,
				   !(v & CMU_DIV_BUSY), 1, 1000);
		/* DMIC_IF mux candidate at 0x1008 (between DMIC_AUD and
		 * SERIAL_LIF muxes; LK leaves sel=0). Vendor enables a
		 * DMIC_IF mux (UMUX_CLK_VTS_DMIC_IF) + clk_dmic_sync on
		 * E2100; sel=1 = AUD0-fed parent as with the sibling muxes. */
		writel((readl(slif->cmu + CMU_MUX_DMIC_IF) & ~3U) |
		       1, slif->cmu + CMU_MUX_DMIC_IF);
		readl_poll_timeout(slif->cmu + CMU_MUX_DMIC_IF, v,
				   !(v & CMU_DIV_BUSY), 1, 1000);
		dev_info(slif->dev, "hw_params muxes -> AUD0 (busy-clear)\n");
	}
	ret = slif_cmu_div(slif, CMU_DIV_DMIC_AUD, 294912000UL / DMIC_AUD_RATE);
	dev_info(slif->dev, "hw_params div1 ret=%d\n", ret);
	/* E2100 has no AUD_PAD divider (pad clock = DIV2 output);
	 * 0x180c is DMIC_AHB - restore LK ratio (was clobbered by
	 * earlier PAD writes during bring-up). */
	writel((readl(slif->cmu + 0x180c) & ~7U) | 3U, slif->cmu + 0x180c);
	/* DIV2 parent is DIV_CLK_VTS_DMIC_AUD itself (12.288 MHz);
	 * field is 3 bits: ratio DMIC_AUD/DMIC_PAD = 4. */
	ret = ret ?: slif_cmu_div(slif, CMU_DIV_DMIC_AUD_DIV2,
				  DMIC_AUD_RATE / DMIC_PAD_RATE);
	/* DMIC_IF chain (vts_res.c AUD0 combination): mux_dmic_if =
	 * 294.912 MHz, dmic_if = 6.144 MHz (/48), dmic_sync = 3.072 MHz
	 * (dmic_if /2). Without this the IF runs at LK-leftover ratios
	 * and floods/hangs once the mics are powered. */
	ret = ret ?: slif_cmu_div(slif, CMU_DIV_DMIC_IF, 48);
	ret = ret ?: slif_cmu_div(slif, CMU_DIV_DMIC_IF_DIV2, 2);
	ret = ret ?: slif_cmu_div(slif, CMU_DIV_SERIAL_LIF, 294912000UL / bclk);
	if (ret)
		return ret;

	cfg = readl(slif->sfr + SLIF_CONFIG_MASTER);
	cfg &= ~(SLIF_CFG_OP_C | SLIF_CFG_WS_POLAR);
	cfg |= FIELD_PREP(SLIF_CFG_OP_C, ch - 1) | SLIF_CFG_OP_D_16BIT;
	switch (slif->fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_IF:
	case SND_SOC_DAIFMT_IB_IF:
		cfg |= SLIF_CFG_WS_POLAR;
		break;
	}
	dev_info(slif->dev, "hw_params divs done ret=%d, CONFIG_MASTER=%08x\n", ret, cfg);
	writel(cfg, slif->sfr + SLIF_CONFIG_MASTER);
	dev_info(slif->dev, "hw_params CONFIG_MASTER written\n");
	/* Vendor set_params/set_fmt also program CONFIG_SLAVE (OP_C/OP_D/
	 * WS_POLAR mirror MASTER). LK leaves SLAVE at its own defaults
	 * (possibly 8ch); mismatch starves UAIF6. */
	cfg = readl(slif->sfr + SLIF_CONFIG_SLAVE);
	cfg &= ~(SLIF_CFG_OP_C | SLIF_CFG_OP_D_16BIT | SLIF_CFG_WS_POLAR);
	cfg |= FIELD_PREP(SLIF_CFG_OP_C, ch - 1) | SLIF_CFG_OP_D_16BIT;
	switch (slif->fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_IF:
	case SND_SOC_DAIFMT_IB_IF:
		cfg |= SLIF_CFG_WS_POLAR;
		break;
	}
	writel(cfg, slif->sfr + SLIF_CONFIG_SLAVE);
	dev_info(slif->dev, "hw_params CONFIG_SLAVE=%08x\n", cfg);

	dev_dbg(slif->dev, "%u ch x 16 bit, BCLK %lu Hz, CONFIG_MASTER 0x%08x\n",
		ch, bclk, cfg);
	return 0;
}

static enum hrtimer_restart slif_unmute(struct hrtimer *timer)
{
	struct vts_slif *slif = container_of(timer, struct vts_slif, unmute);

	writel(SLIF_INPUT_EN_ALL, slif->sfr + SLIF_INPUT_EN);
	return HRTIMER_NORESTART;
}

/*
 * The vendor's order: config done, pads, DMIC_IF, decimators, LIF; the
 * inputs follow once the decimators have settled.
 */
/* TEMP: log decimator/LIF/UAIF6 state after trigger to measure rates. */
static void slif_tele_work(struct work_struct *work)
{
	struct vts_slif *slif = container_of(work, struct vts_slif, tele.work);

	dev_info(slif->dev, "TELE%d ctrl=%08x done=%08x inpen=%08x uaif6=%08x/%08x/%08x wdma1=%08x/%08x\n",
		 slif->tele_count,
		 readl(slif->sfr + SLIF_CTRL), readl(slif->sfr + SLIF_CONFIG_DONE),
		 readl(slif->sfr + SLIF_INPUT_EN),
		 slif->abox_dbg ? readl(slif->abox_dbg + 0xc60) : 0xdead,
		 slif->abox_dbg ? readl(slif->abox_dbg + 0xc64) : 0xdead,
		 slif->abox_dbg ? readl(slif->abox_dbg + 0xc6c) : 0xdead,
		 slif->abox_dbg ? readl(slif->abox_dbg + 0x3100) : 0xdead,
		 slif->abox_dbg ? readl(slif->abox_dbg + 0x3130) : 0xdead);
	dev_info(slif->dev, "TELEPC%d sfr110=%08x\n",
		 slif->tele_count, readl(slif->sfr + 0x110));
	if (++slif->tele_count < 20)
		schedule_delayed_work(&slif->tele, msecs_to_jiffies(250));
}

static void slif_enable(struct vts_slif *slif)
{
	int i;

	dev_info(slif->dev, "enable: start\n");
	slif_update(slif->sfr + SLIF_CONFIG_DONE,
		    SLIF_DONE_MASTER | SLIF_DONE_ALL,
		    SLIF_DONE_MASTER | SLIF_DONE_ALL);
	dev_info(slif->dev, "enable: config_done\n");
	writel(0x7, slif->vts + VTS_SEL_PAD_AUD);
	dev_info(slif->dev, "enable: sel_pad\n");
	writel(0x38, slif->vts + VTS_SEL_DIV2_CLK);
	dev_info(slif->dev, "enable: pads done\n");
	{
		/* DMIC_IF master enable (bit31) + SYS_SEL=4 (AUD0 combo)
		 * live in the dmic_if0/if1 blocks (0x15570000/0x155d0000),
		 * NOT the sys block. Vendor vts_set_dmicctrl() does this
		 * at record start; without it decimators never produce. */
		int k;

		for (k = 0; k < 2; k++) {
			void __iomem *ifb = k ? slif->if1 : slif->if0;
			u32 v;

			if (!ifb)
				continue;
			v = readl(ifb + 0x0);
			writel(v | BIT(31), ifb + 0x0);
			v = readl(ifb + VTS_DMIC_CONTROL_IF);
			v &= ~(7U << 12);
			v |= (4U << 12);
			writel(v, ifb + VTS_DMIC_CONTROL_IF);
			dev_info(slif->dev, "dmic_if%d primed en/ctrl=%08x\n",
				 k, v);
		}
	}
	slif_update(slif->vts + VTS_DMIC_IF_ENABLE, VTS_DMIC_IF_AUD_ALL,
		    VTS_DMIC_IF_AUD_ALL);
	dev_info(slif->dev, "enable: dmic_if on\n");
	/* Ungate DMIC_AUD/DMIC_IF QCH clocks (LK leaves them expired;
	 * vendor CAL enables these at stream start). Without them the
	 * decimator blocks never clock (register reads hang). */
	writel(0x3f0003, slif->cmu + 0x3064);	/* DMIC_AHB0_QCH_PCLK */
	writel(0x3f0003, slif->cmu + 0x307c);	/* DMIC_AUD0_QCH_PCLK */
	writel(0x3f0003, slif->cmu + 0x3088);	/* DMIC_IF0_QCH_PCLK */
	writel(0x3, slif->cmu + 0x3000);		/* DMIC_AUD0_QCH_DMIC (dummy) */
	writel(0x3, slif->cmu + 0x300c);		/* DMIC_IF0_QCH_DMIC (dummy) */
	/* SERIAL_LIF path gates (E2100 cmucal-sfr map): RSTNSYNC +
	 * IPCLKPORT HWACG gates forced manual-on, SERIAL_LIF QCHs on.
	 * Without the CORE clock the LIF never emits frames. */
	{
		static const u32 lif_gates[] = { 0x2058, 0x2060, 0x207c,
			0x2000, 0x2080, 0x2104, 0x21bc, 0x21e0 };
		unsigned int gi;

		for (gi = 0; gi < ARRAY_SIZE(lif_gates); gi++) {
			u32 v = readl(slif->cmu + lif_gates[gi]);

			/* LK leaves gates AUTO=0/MANUAL=0 with CG_VAL=1
			 * readback, but HW request logic keeps them off.
			 * Force MANUAL|CG_VAL like CAL ra_set_gate does. */
			v |= BIT(20) | BIT(21);
			writel(v, slif->cmu + lif_gates[gi]);
		}
	}
	writel(0x3f0003, slif->cmu + 0x30d4);	/* SERIAL_LIF_QCH_PCLK */
	writel(0x3, slif->cmu + 0x301c);		/* SERIAL_LIF_QCH_LIF (dummy) */
	writel(0x3, slif->cmu + 0x3058);		/* SERIAL_LIF_QCH_HCLK (dummy) */
	for (i = 0; i < DMIC_AUD_NUM; i++)
		writel(DMIC_AUD_ENABLE_ON, slif->dmic[i] + DMIC_AUD_ENABLE);
	dev_info(slif->dev, "enable: decimators enabled\n");
	writel(0, slif->sfr + SLIF_INPUT_EN);
	dev_info(slif->dev, "enable: decimators on\n");
	writel(SLIF_CTRL_MASTER_IF_EN | SLIF_CTRL_SPU_EN,
	       slif->sfr + SLIF_CTRL);
	dev_info(slif->dev, "enable: ctrl on\n");
	hrtimer_start(&slif->unmute, ms_to_ktime(SLIF_START_MUTE_MS),
		      HRTIMER_MODE_REL);
	slif->tele_count = 0;
	schedule_delayed_work(&slif->tele, msecs_to_jiffies(50));
}

static void slif_disable(struct vts_slif *slif)
{
	int i;

	cancel_delayed_work(&slif->tele);
	hrtimer_cancel(&slif->unmute);
	writel(0, slif->sfr + SLIF_CTRL);
	writel(0, slif->sfr + SLIF_INPUT_EN);
	for (i = 0; i < DMIC_AUD_NUM; i++)
		writel(DMIC_AUD_ENABLE_OFF, slif->dmic[i] + DMIC_AUD_ENABLE);
	slif_update(slif->vts + VTS_DMIC_IF_ENABLE, VTS_DMIC_IF_AUD_ALL, 0);
	writel(0, slif->vts + VTS_SEL_PAD_AUD);
	writel(0, slif->vts + VTS_SEL_DIV2_CLK);
	writel(0, slif->sfr + SLIF_CONFIG_DONE);
}

static int slif_trigger(struct snd_pcm_substream *substream, int cmd,
			struct snd_soc_dai *dai)
{
	struct vts_slif *slif = snd_soc_dai_get_drvdata(dai);

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		slif_enable(slif);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		slif_disable(slif);
		return 0;
	}
	return -EINVAL;
}

static const struct snd_soc_dai_ops slif_dai_ops = {
	.set_fmt	= slif_set_fmt,
	.startup	= slif_startup,
	.shutdown	= slif_shutdown,
	.hw_params	= slif_hw_params,
	.trigger	= slif_trigger,
};

static struct snd_soc_dai_driver slif_dai = {
	.name = "vts-slif",
	.capture = {
		.stream_name = "Serial LIF Capture",
		.channels_min = 2,
		.channels_max = 4,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &slif_dai_ops,
};

static const struct snd_soc_component_driver slif_component = {
	.name = "exynos2100-vts-slif",
	.controls = slif_controls,
	.num_controls = ARRAY_SIZE(slif_controls),
};

static int slif_probe(struct platform_device *pdev)
{
	static const char * const dmic_names[] = { "dmic0", "dmic1", "dmic2" };
	struct device *dev = &pdev->dev;
	struct vts_slif *slif;
	int i, ret;

	slif = devm_kzalloc(dev, sizeof(*slif), GFP_KERNEL);
	if (!slif)
		return -ENOMEM;
	slif->dev = dev;
	platform_set_drvdata(pdev, slif);
	hrtimer_setup(&slif->unmute, slif_unmute, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL);

	slif->sfr = devm_platform_ioremap_resource_byname(pdev, "sfr");
	if (IS_ERR(slif->sfr))
		return PTR_ERR(slif->sfr);
	for (i = 0; i < DMIC_AUD_NUM; i++) {
		slif->dmic[i] = devm_platform_ioremap_resource_byname(pdev,
								      dmic_names[i]);
		if (IS_ERR(slif->dmic[i]))
			return PTR_ERR(slif->dmic[i]);
	}
	slif->vts = devm_platform_ioremap_resource_byname(pdev, "vts");
	if (IS_ERR(slif->vts))
		return PTR_ERR(slif->vts);
	{
		struct resource *res = platform_get_resource_byname(pdev,
								    IORESOURCE_MEM,
								    "cmu");

		if (!res)
			return -ENODEV;
		/* QCH gate regs live at +0x3000.., beyond the DT reg size
		 * (0x3000); map the full CMU_VTS block. */
		slif->cmu = devm_ioremap(dev, res->start, 0x4000);
	}
	if (IS_ERR(slif->cmu))
		return PTR_ERR(slif->cmu);

	/* TEMP telemetry mappings (raw addresses, debug only) */
	INIT_DELAYED_WORK(&slif->tele, slif_tele_work);
	slif->dmic0_dbg = devm_ioremap(dev, 0x15350000, 0x400);
	slif->if0 = devm_ioremap(dev, 0x15570000, 0x1000);
	slif->if1 = devm_ioremap(dev, 0x155d0000, 0x1000);
	slif->abox_dbg = devm_ioremap(dev, 0x18c50000, 0x8000);

	slif->pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR(slif->pinctrl))
		return dev_err_probe(dev, PTR_ERR(slif->pinctrl), "no pinctrl\n");
	slif->pins_on = pinctrl_lookup_state(slif->pinctrl, "default");
	if (IS_ERR(slif->pins_on))
		return dev_err_probe(dev, PTR_ERR(slif->pins_on),
				     "no default pin state\n");
	slif->pins_off = pinctrl_lookup_state(slif->pinctrl, "idle");
	if (IS_ERR(slif->pins_off))
		return dev_err_probe(dev, PTR_ERR(slif->pins_off),
				     "no idle pin state\n");

	/* the microphones' supplies, one per PDM line in use */
	slif->supplies[0].supply = "mic0";
	slif->supplies[1].supply = "mic1";
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(slif->supplies),
				      slif->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "no mic supplies\n");

	/* stock defaults: gains, HPF, 48 kHz decimation; the main mic */
	for (i = 0; i < DMIC_AUD_NUM; i++) {
		writel(DMIC_AUD_ENABLE_OFF, slif->dmic[i] + DMIC_AUD_ENABLE);
		writel(DMIC_AUD_GAIN_MODE_DEFAULT,
		       slif->dmic[i] + DMIC_AUD_GAIN_MODE);
		writel(DMIC_AUD_MAX_SCALE_DEFAULT,
		       slif->dmic[i] + DMIC_AUD_MAX_SCALE_GAIN);
		writel(DMIC_AUD_CONTROL_DEFAULT,
		       slif->dmic[i] + DMIC_AUD_CONTROL);
	}
	slif_write_map(slif);
	writel(0, slif->sfr + SLIF_CTRL);
	pinctrl_select_state(slif->pinctrl, slif->pins_off);

	return devm_snd_soc_register_component(dev, &slif_component, &slif_dai, 1);
}

static const struct of_device_id slif_of_match[] = {
	{ .compatible = "samsung,exynos2100-vts-slif" },
	{ }
};
MODULE_DEVICE_TABLE(of, slif_of_match);

static struct platform_driver slif_driver = {
	.driver = {
		.name = "exynos2100-vts-slif",
		.of_match_table = slif_of_match,
	},
	.probe = slif_probe,
};
module_platform_driver(slif_driver);

MODULE_DESCRIPTION("Exynos2100 VTS serial LIF (adapted from pulpoff linux-r8s E990 driver) (digital microphones to ABOX)");
MODULE_LICENSE("GPL");

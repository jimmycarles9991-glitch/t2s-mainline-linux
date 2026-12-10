// SPDX-License-Identifier: GPL-2.0
//
// Exynos2100 ABOX audio, driven without its Calliope firmware.
// Adapted from beyond0lte's exynos9820-abox.c (tannerbruhn) to the
// E2100 ABOX v3.1.1 register map: RDMA3 -> ASRC7 -> MIXP -> SIFS0 ->
// UAIF2 (the stock playback route, values from a stock SFR dump).
// The CA32 cores are never started; the AP programs the hardware
// path directly. Playback only for now (48 kHz, S32, 2-4 ch).

#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/hrtimer.h>
#include <linux/iopoll.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <sound/dmaengine_pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>
#include <sound/cs35l41.h>

#include <linux/fcntl.h>
#include <linux/fs.h>
static void t2s_mark(const char *s)
{
	struct file *f = filp_open("/root/probe-mark.log", O_WRONLY|O_CREAT|O_APPEND, 0644);
	loff_t pos;
	if (IS_ERR(f))
		return;
	pos = f->f_pos;
	kernel_write(f, s, strlen(s), &pos);
	kernel_write(f, "\n", 1, &pos);
	vfs_fsync(f, 0);
	filp_close(f, NULL);
}

/* CMU_AUD */
#define CMU_MUX_UAIF2		0x1014
#define CMU_DIV_UAIF2		0x1834
#define CMU_DIV_BUSY		BIT(16)
#define CMU_QCH_SMMU_S1		0x3068
#define CMU_QCH_SMMU_S2		0x306c
#define AUDIF_RATE		393216000UL	/* PLL 1179.648M / 3, S-Boot */

/* ABOX SFR (v3.1.1) */
#define ABOX_SYSPOWER_CTRL	0x0010
#define ABOX_SYSPOWER_STATUS	0x0014
#define ABOX_DYN_CLOCK_OFF	0x0030
#define ABOX_DYN_CLOCK_OFF1	0x0034
#define ABOX_QCHANNEL_DISABLE	0x0048
#define ABOX_ROUTE_CTRL0	0x0060
#define ABOX_SPUS_FC0		0x0200
#define ABOX_SPUS_FC3REG	0x0204
#define ABOX_SPUS_TUNE_SEL	0x0254
#define ABOX_SPUS_MIXP_FORMAT	0x0260
#define ABOX_SPUS_SIFS_CH0	0x0264
#define ABOX_SPUS_ASRC_ID0	0x0280
#define ABOX_SPUS_SIFS_CNT0	0x02a0
#define ABOX_SPUS_LATENCY0	0x02d0
#define ABOX_SBANK_RDMA		0x0300
#define ABOX_SBANK_ASRC		0x0340
#define ABOX_AUDEN_SYNC0	0x0800
#define ABOX_UAIF2_CTRL0	0x0c20
#define ABOX_UAIF2_CTRL1	0x0c24
#define ABOX_UAIF2_STATUS	0x0c2c
#define ABOX_RDMA3		0x1300
#define ABOX_SPUS_ASRC7		0x2700

#define DMA_CTRL0		0x00
#define DMA_ENABLE		BIT(0)
#define DMA_BUF_UPDATE		BIT(5)
#define DMA_FORMAT		GENMASK(12, 8)
#define DMA_BURST_LEN		GENMASK(22, 19)
#define DMA_BUF_STR		0x08
#define DMA_BUF_END		0x0c
#define DMA_BUF_OFFSET		0x10
#define DMA_STR_POINT		0x14
#define DMA_VOL_FACTOR		0x18
#define DMA_BIT_CTRL		0x24
#define DMA_STATUS		0x30
#define DMA_PROGRESS		BIT(31)

#define PMU_PAD_RET_AUD		0x18a0
#define PMU_PAD_RET_RELEASE	BIT(11)

#define ABOX_BUFFER_BYTES	(256 * 1024)
#define IOVA_RDMA3_BUF		0x80884000UL

static const u32 sbank_rdma[12] = {
	0x02000000, 0x02000200, 0x02000400, 0x00800600,
	0x02000800, 0x02000a00, 0x02000c00, 0x02000e00,
	0x02001000, 0x02001200, 0x02001400, 0x02001600,
};
static const u32 sbank_asrc[8] = {
	0x03401800, 0x02201b40, 0x02201d60, 0x01901f80,
	0x03402200, 0x02202540, 0x02202760, 0x01902980,
};
static const struct { u32 off; u32 val; } sbank_mixp[] = {
	{ 0x0380, 0x00802c00 }, { 0x0390, 0x00802c80 }, { 0x0394, 0x00802d00 },
	{ 0x03a0, 0x00802e00 }, { 0x03a4, 0x00802e80 }, { 0x03b0, 0x00802f00 },
	{ 0x03b4, 0x00802f80 }, { 0x03c0, 0x00803000 }, { 0x03c4, 0x00803080 },
	{ 0x03d0, 0x00803100 }, { 0x03d4, 0x00803180 },
};

struct abox {
	struct device *dev;
	void __iomem *sfr;
	void __iomem *cmu;
	struct regmap *pmu;
	struct pinctrl *pinctrl;
	struct pinctrl_state *pins_active;
	struct pinctrl_state *pins_idle;
	struct iommu_domain *domain;
	unsigned int fmt;
	/* playback stream state */
	struct snd_pcm_substream *substream;
	struct hrtimer timer;
	ktime_t period;
	unsigned int sw_pos;
	bool hw_pos;
	unsigned int format;
	dma_addr_t iova;
	size_t mapped;
	bool mapped_done;
	bool hw_inited;
};

static inline u32 abox_readl(struct abox *abox, u32 reg)
{
	return readl(abox->sfr + reg);
}

static inline void abox_writel(struct abox *abox, u32 reg, u32 val)
{
	writel(val, abox->sfr + reg);
}

static void abox_update(struct abox *abox, u32 reg, u32 mask, u32 val)
{
	abox_writel(abox, reg, (abox_readl(abox, reg) & ~mask) | (val & mask));
}

static int abox_cmu_div(struct abox *abox, u32 reg, u32 ratio)
{
	u32 val;

	writel(ratio, abox->cmu + reg);
	return readl_poll_timeout_atomic(abox->cmu + reg, val,
					 !(val & CMU_DIV_BUSY), 1, 10000);
}

static int abox_hw_init(struct abox *abox)
{
	u32 val;
	pr_emerg("T2SMARK hw_init enter\n");
	int i, ret;

	/* UAIF2 BCLK parent from AUDIF (mux 0 = DIV_UAIF2 path) */
	writel(0, abox->cmu + CMU_MUX_UAIF2);

	/* pins are selected in uaif hw_params (stream time): selecting at
	 * probe/resume-early can stall if PERIC1 pinctrl clock is gated. */

	/* AUD pads held in retention after domain power-on */
	ret = regmap_update_bits(abox->pmu, PMU_PAD_RET_AUD,
				 PMU_PAD_RET_RELEASE, PMU_PAD_RET_RELEASE);
	pr_emerg("T2SMARK hw_init pad done\n");
	if (ret)
		dev_warn(abox->dev, "pad retention release failed %d\n", ret);

	pr_emerg("T2SMARK hw_init pre-syspower\n");
	abox_writel(abox, ABOX_SYSPOWER_CTRL, 1);
	ret = readl_poll_timeout(abox->sfr + ABOX_SYSPOWER_STATUS, val,
				 val & 1, 10, 100000);
	if (ret) {
		dev_err(abox->dev, "SYSPOWER did not come up\n");
		return ret;
	}

	abox_writel(abox, ABOX_DYN_CLOCK_OFF, 6);
	abox_writel(abox, ABOX_DYN_CLOCK_OFF1, 0x10000000);

	pr_emerg("T2SMARK hw_init syspower up, sbanks\n");
	for (i = 0; i < ARRAY_SIZE(sbank_rdma); i++)
		abox_writel(abox, ABOX_SBANK_RDMA + 4 * i, sbank_rdma[i]);
	for (i = 0; i < ARRAY_SIZE(sbank_asrc); i++)
		abox_writel(abox, ABOX_SBANK_ASRC + 4 * i, sbank_asrc[i]);
	for (i = 0; i < ARRAY_SIZE(sbank_mixp); i++)
		abox_writel(abox, sbank_mixp[i].off, sbank_mixp[i].val);

	/* RDMA3 -> ASRC7 -> MIXP -> SIFS0 -> UAIF2 (stock routing) */
	abox_writel(abox, ABOX_SPUS_FC3REG, 0x00030000);	/* FC3 lane */
	abox_writel(abox, ABOX_SPUS_TUNE_SEL, 0x0f0f0f0f);
	abox_writel(abox, ABOX_SPUS_MIXP_FORMAT, 0x001b001b);
	abox_writel(abox, ABOX_SPUS_SIFS_CH0, 0x00000003);
	abox_writel(abox, ABOX_SPUS_ASRC_ID0, 0x07020100);
	abox_writel(abox, ABOX_SPUS_ASRC_ID0 + 4, 0x03060504);
	abox_writel(abox, ABOX_SPUS_ASRC_ID0 + 8, 0x0f0f0f0f);
	abox_writel(abox, ABOX_SPUS_SIFS_CNT0, 0);
	abox_writel(abox, ABOX_SPUS_LATENCY0, 0x00000040);
	abox_writel(abox, ABOX_SPUS_LATENCY0 + 4, 0x01010101);
	abox_writel(abox, ABOX_SPUS_LATENCY0 + 8, 0x01010101);
	abox_writel(abox, ABOX_SPUS_LATENCY0 + 12, 0x01010101);
	abox_writel(abox, ABOX_AUDEN_SYNC0, 1);
	abox_writel(abox, ABOX_AUDEN_SYNC0 + 0x10, 1);
	abox_writel(abox, ABOX_AUDEN_SYNC0 + 0x20, 1);
	/* SPUS ASRC7 */
	abox_writel(abox, ABOX_SPUS_ASRC7 + 0x00, 0x0ff000fc);
	abox_writel(abox, ABOX_SPUS_ASRC7 + 0x10, 0x00010000);
	abox_writel(abox, ABOX_SPUS_ASRC7 + 0x14, 0x00000ccc);
	abox_writel(abox, ABOX_SPUS_ASRC7 + 0x18, 0x00010000);
	abox_writel(abox, ABOX_SPUS_ASRC7 + 0x1c, 0x00000ccc);
	pr_emerg("T2SMARK hw_init route\n");
	/* UAIF2 SPK <- SIFS0 (1) */
	abox_update(abox, ABOX_ROUTE_CTRL0, 0xfU << 16, 1U << 16);

	return 0;
}

static int abox_runtime_resume(struct device *dev)
{
	struct abox *abox = dev_get_drvdata(dev);

	return abox_hw_init(abox);
}

static int abox_runtime_suspend(struct device *dev)
{
	struct abox *abox = dev_get_drvdata(dev);

	pinctrl_select_state(abox->pinctrl, abox->pins_idle);
	abox_writel(abox, ABOX_SYSPOWER_CTRL, 0);
	return 0;
}

/* UAIF2 DAI: amps bus, ABOX provides clocks (DSP_A, NB_NF on this board) */

static int abox_uaif_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_DSP_A:
	case SND_SOC_DAIFMT_I2S:
		break;
	default:
		return -EINVAL;
	}
	switch (fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) {
	case SND_SOC_DAIFMT_CBC_CFC:
		break;
	default:
		return -EINVAL;
	}
	abox->fmt = fmt;
	return 0;
}

static int abox_uaif_hw_params(struct snd_pcm_substream *substream,
			       struct snd_pcm_hw_params *params,
			       struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);
	unsigned int ch = params_channels(params);
	unsigned int width = params_physical_width(params);
	unsigned long bclk = params_rate(params) * ch * width;
	unsigned int code, ratio;
	u32 ctrl1;
	int ret;

	switch (width) {
	case 16:
		code = 1;
		break;
	case 24:
		code = 2;
		break;
	case 32:
		code = 3;
		break;
	default:
		return -EINVAL;
	}
	if (AUDIF_RATE % bclk)
		return -EINVAL;
	ratio = AUDIF_RATE / bclk - 1;
	ret = abox_cmu_div(abox, CMU_DIV_UAIF2, ratio);
	if (ret)
		return ret;

	ret = pinctrl_select_state(abox->pinctrl, abox->pins_active);
	if (ret)
		return ret;
	ctrl1 = FIELD_PREP(GENMASK(28, 24), (ch - 1) | (code << 3)) |
		FIELD_PREP(GENMASK(20, 18), ch - 1) |
		FIELD_PREP(GENMASK(17, 12), width - 1);
	if ((abox->fmt & SND_SOC_DAIFMT_FORMAT_MASK) == SND_SOC_DAIFMT_DSP_A)
		ctrl1 |= BIT(22) | FIELD_PREP(GENMASK(11, 6), width - 1) |
			 FIELD_PREP(GENMASK(5, 0), width - 1);
	switch (abox->fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_NF:
		ctrl1 |= BIT(23);	/* BCLK polarity (stock E2100) */
		break;
	case SND_SOC_DAIFMT_IB_NF:
		break;
	default:
		return -EINVAL;
	}

	pr_emerg("T2SMARK uaif_hw_params ctrl1=%#x\n", ctrl1);
	abox_writel(abox, ABOX_UAIF2_CTRL1, ctrl1);
	abox_writel(abox, ABOX_UAIF2_CTRL0, 0x01880014);
	abox_writel(abox, ABOX_SPUS_SIFS_CNT0, 0);
	/* QCH: ungate UAIF2 BCLK (bit 4) */
	abox_update(abox, ABOX_QCHANNEL_DISABLE, BIT(4), BIT(4));
	return 0;
}

static int abox_uaif_trigger(struct snd_pcm_substream *substream, int cmd,
			     struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		abox_update(abox, ABOX_UAIF2_CTRL0, BIT(0), BIT(0));
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		abox_update(abox, ABOX_UAIF2_CTRL0, BIT(0), 0);
		return 0;
	}
	return -EINVAL;
}

static void abox_uaif_shutdown(struct snd_pcm_substream *substream,
			       struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	abox_update(abox, ABOX_QCHANNEL_DISABLE, BIT(4), 0);
}

static const struct snd_soc_dai_ops abox_uaif2_ops = {
	.set_fmt	= abox_uaif_set_fmt,
	.hw_params	= abox_uaif_hw_params,
	.trigger	= abox_uaif_trigger,
	.shutdown	= abox_uaif_shutdown,
};

static struct snd_soc_dai_driver abox_dais[] = {
	{
		.name = "exynos2100-abuaif2",
		.id = 2,
		.playback = {
			.stream_name = "UAIF2 Playback",
			.channels_min = 2,
			.channels_max = 4,
			.rates = SNDRV_PCM_RATE_48000,
			.formats = SNDRV_PCM_FMTBIT_S32_LE,
		},
		.ops = &abox_uaif2_ops,
	},
};

/* PCM component (RDMA3 playback) */

static const struct snd_pcm_hardware abox_pcm_hw = {
	.info = SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID |
		SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER,
	.formats = SNDRV_PCM_FMTBIT_S32_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 4,
	.buffer_bytes_max = ABOX_BUFFER_BYTES,
	.period_bytes_min = 1024,
	.period_bytes_max = ABOX_BUFFER_BYTES / 2,
	.periods_min = 2,
	.periods_max = 32,
};

static enum hrtimer_restart abox_period_timer(struct hrtimer *timer)
{
	struct abox *abox = container_of(timer, struct abox, timer);
	struct snd_pcm_substream *substream = READ_ONCE(abox->substream);

	if (!substream)
		return HRTIMER_NORESTART;

	abox->sw_pos += snd_pcm_lib_period_bytes(substream);
	abox->sw_pos %= snd_pcm_lib_buffer_bytes(substream);
	snd_pcm_period_elapsed(substream);
	hrtimer_forward_now(timer, abox->period);
	return HRTIMER_RESTART;
}

static int abox_pcm_open(struct snd_soc_component *component,
			 struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	int ret;

	pr_emerg("T2SMARK pcm_open enter\n");
	if (!abox->hw_inited) {
		ret = abox_hw_init(abox);
		pr_emerg("T2SMARK pcm_open hw_init ret=%d\n", ret);
		if (ret)
			return ret;
		abox->hw_inited = true;
	}

	snd_soc_set_runtime_hwparams(substream, &abox_pcm_hw);
	snd_pcm_hw_constraint_step(substream->runtime, 0,
				   SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 64);
	snd_pcm_hw_constraint_step(substream->runtime, 0,
				   SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 64);
	return 0;
}

static int abox_pcm_close(struct snd_soc_component *component,
			  struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

	return 0;
}

static int abox_pcm_hw_params(struct snd_soc_component *component,
			      struct snd_pcm_substream *substream,
			      struct snd_pcm_hw_params *params)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

	abox->format = (params_channels(params) - 1) |
		       ((params_physical_width(params) / 8 - 1) << 3);
	abox->period = ns_to_ktime(div_u64((u64)NSEC_PER_SEC *
					   params_period_size(params),
					   params_rate(params)));
	return 0;
}

static int abox_pcm_hw_free(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

	if (abox->mapped) {
		iommu_unmap(abox->domain, abox->iova, abox->mapped);
		abox->mapped = 0;
	}
	return 0;
}

static int abox_pcm_prepare(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	struct snd_pcm_runtime *runtime = substream->runtime;
	dma_addr_t addr = runtime->dma_addr;
	size_t bytes = snd_pcm_lib_buffer_bytes(substream);
	int ret;

	pr_emerg("T2SMARK pcm_prepare enter\n");
	abox->sw_pos = 0;
	abox->hw_pos = false;
	if (abox->domain) {
		size_t map = PAGE_ALIGN(bytes);

		if (abox->mapped)
			iommu_unmap(abox->domain, abox->iova, abox->mapped);
		abox->mapped = 0;
		abox->iova = IOVA_RDMA3_BUF;
		ret = iommu_map(abox->domain, abox->iova, addr, map,
				IOMMU_READ | IOMMU_WRITE, GFP_KERNEL);
		if (ret)
			return ret;
		abox->mapped = map;
		addr = abox->iova;
	}

	abox_writel(abox, ABOX_RDMA3 + DMA_CTRL0,
		    FIELD_PREP(DMA_BURST_LEN, 8) |
		    FIELD_PREP(DMA_FORMAT, abox->format) | DMA_BUF_UPDATE);
	abox_writel(abox, ABOX_RDMA3 + DMA_BUF_STR, lower_32_bits(addr));
	abox_writel(abox, ABOX_RDMA3 + DMA_BUF_END, lower_32_bits(addr + bytes));
	abox_writel(abox, ABOX_RDMA3 + DMA_BUF_OFFSET,
		    snd_pcm_lib_period_bytes(substream));
	abox_writel(abox, ABOX_RDMA3 + DMA_STR_POINT, lower_32_bits(addr));
	abox_writel(abox, ABOX_RDMA3 + DMA_VOL_FACTOR, 0x800000);
	abox_writel(abox, ABOX_RDMA3 + DMA_BIT_CTRL, 0x00030000);
	return 0;
}

static int abox_pcm_trigger(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream, int cmd)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	u32 val;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		WRITE_ONCE(abox->substream, substream);
		abox_writel(abox, ABOX_RDMA3 + DMA_CTRL0,
			    abox_readl(abox, ABOX_RDMA3 + DMA_CTRL0) | DMA_ENABLE);
		hrtimer_start(&abox->timer, abox->period, HRTIMER_MODE_REL);
		return 0;
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		hrtimer_try_to_cancel(&abox->timer);
		WRITE_ONCE(abox->substream, NULL);
		abox_writel(abox, ABOX_RDMA3 + DMA_CTRL0,
			    abox_readl(abox, ABOX_RDMA3 + DMA_CTRL0) & ~DMA_ENABLE);
		readl_poll_timeout_atomic(abox->sfr + ABOX_RDMA3 + DMA_STATUS, val,
					  !(val & DMA_PROGRESS), 10, 40000);
		return 0;
	}
	return -EINVAL;
}

static snd_pcm_uframes_t abox_pcm_pointer(struct snd_soc_component *component,
					  struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	struct snd_pcm_runtime *runtime = substream->runtime;
	u32 status = abox_readl(abox, ABOX_RDMA3 + DMA_STATUS);
	unsigned int pos;

	if (abox->hw_pos || (status & DMA_PROGRESS)) {
		ssize_t offset, count, buffer_bytes, period_bytes;

		abox->hw_pos = true;
		buffer_bytes = snd_pcm_lib_buffer_bytes(substream);
		period_bytes = snd_pcm_lib_period_bytes(substream);
		/* v3.1.1: OFFSET bits27:20 in period units, CNT bits19:0 bytes */
		offset = ((status >> 20) & 0xff) * period_bytes;
		count = (period_bytes > 0x100000) ? 0 : (status & 0xfffff);
		while ((offset % period_bytes) && buffer_bytes >= 0) {
			buffer_bytes -= period_bytes;
			if ((buffer_bytes & offset) == offset)
				offset = buffer_bytes;
		}
		pos = (offset + count) % snd_pcm_lib_buffer_bytes(substream);
	} else {
		pos = abox->sw_pos;
	}
	return bytes_to_frames(runtime, pos);
}

static int abox_pcm_copy(struct snd_soc_component *component,
			 struct snd_pcm_substream *substream, int channel,
			 unsigned long pos, struct iov_iter *iter,
			 unsigned long bytes)
{
	void *buf = substream->runtime->dma_area + pos;

	if (substream->stream == SNDRV_PCM_STREAM_CAPTURE)
		return copy_to_iter(buf, bytes, iter) == bytes ? 0 : -EFAULT;
	return copy_from_iter(buf, bytes, iter) == bytes ? 0 : -EFAULT;
}

static int abox_pcm_new(struct snd_soc_component *component,
			struct snd_soc_pcm_runtime *rtd)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

	/* With SysMMU_AUD in use, abox->dev belongs to an unmanaged domain
	 * the DMA API knows nothing about: allocate against the card and
	 * map the buffer at the stock IOVA in prepare. */
	snd_pcm_set_managed_buffer_all(rtd->pcm, SNDRV_DMA_TYPE_DEV,
				       abox->domain ? rtd->card->dev : abox->dev,
				       ABOX_BUFFER_BYTES, ABOX_BUFFER_BYTES);
	return 0;
}

static const struct snd_soc_component_driver abox_component = {
	.name		= "exynos2100-abox",
	.open		= abox_pcm_open,
	.close		= abox_pcm_close,
	.hw_params	= abox_pcm_hw_params,
	.hw_free	= abox_pcm_hw_free,
	.prepare	= abox_pcm_prepare,
	.trigger	= abox_pcm_trigger,
	.pointer	= abox_pcm_pointer,
	.copy		= abox_pcm_copy,
	.pcm_new	= abox_pcm_new,
};

/* Machine driver (in the same probe) */

static int abox_amp_hw_params(struct snd_pcm_substream *substream,
			      struct snd_pcm_hw_params *params)
{
	unsigned int bclk = params_rate(params) * params_channels(params) *
			    params_physical_width(params);
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *dai;
	unsigned int slot;
	int i, ret;

	for_each_rtd_codec_dais(rtd, i, dai) {
		/* codec 0 = amp_bot (slot 1), codec 1 = amp_top (slot 0) */
		slot = i == 0 ? 1 : 0;
		ret = snd_soc_component_set_sysclk(dai->component,
						   CS35L41_CLKID_SCLK, 0, bclk,
						   SND_SOC_CLOCK_IN);
		ret = ret ?: snd_soc_dai_set_sysclk(dai, CS35L41_CLKID_SCLK,
						    bclk, SND_SOC_CLOCK_IN);
		ret = ret ?: snd_soc_dai_set_channel_map(dai, 0, NULL, 1, &slot);
		if (ret) {
			dev_err(rtd->dev, "amp %d clock/slot setup: %d\n", i, ret);
			return ret;
		}
	}
	return 0;
}

static const struct snd_soc_ops abox_amp_ops = {
	.hw_params = abox_amp_hw_params,
};

SND_SOC_DAILINK_DEFS(speaker,
	DAILINK_COMP_ARRAY(COMP_CPU("exynos2100-abuaif2")),
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "cs35l41-pcm"),
			   COMP_CODEC(NULL, "cs35l41-pcm")),
	DAILINK_COMP_ARRAY(COMP_EMPTY()));

static const struct snd_soc_dapm_route abox_routes[] = {
	{ "Speaker", NULL, "AMP_BOT SPK" },
	{ "Speaker", NULL, "AMP_TOP SPK" },
};

static const struct snd_soc_dapm_widget abox_widgets[] = {
	SND_SOC_DAPM_SPK("Speaker", NULL),
};

static struct snd_soc_dai_link abox_card_links[] = {
	{
		.name = "Speaker",
		.stream_name = "Speaker",
		/* board: dsp_a, ABOX provides BCLK/FS (stock polarity) */
		.dai_fmt = SND_SOC_DAIFMT_DSP_A | SND_SOC_DAIFMT_NB_NF |
			   SND_SOC_DAIFMT_CBC_CFC,
		.playback_only = 1,
		.ops = &abox_amp_ops,
		SND_SOC_DAILINK_REG(speaker),
	},
};

static struct snd_soc_card abox_card = {
	.name = "Exynos2100 ABOX",
	.owner = THIS_MODULE,
	.dai_link = abox_card_links,
	.num_links = ARRAY_SIZE(abox_card_links),
	.dapm_widgets = abox_widgets,
	.num_dapm_widgets = ARRAY_SIZE(abox_widgets),
	.dapm_routes = abox_routes,
	.num_dapm_routes = ARRAY_SIZE(abox_routes),
};

static int abox_probe(struct platform_device *pdev)
{
	pr_emerg("T2SMARK probe enter\n");
	struct device *dev = &pdev->dev;
	struct abox *abox;
	int ret;

	abox = devm_kzalloc(dev, sizeof(*abox), GFP_KERNEL);
	if (!abox)
		return -ENOMEM;
	abox->dev = dev;
	platform_set_drvdata(pdev, abox);

	abox->sfr = devm_platform_ioremap_resource_byname(pdev, "sfr");
	if (IS_ERR(abox->sfr))
		return PTR_ERR(abox->sfr);
	abox->cmu = devm_platform_ioremap_resource_byname(pdev, "cmu");
	if (IS_ERR(abox->cmu))
		return PTR_ERR(abox->cmu);

	pr_emerg("T2SMARK probe after ioremap\n");
	abox->pmu = syscon_regmap_lookup_by_phandle(dev->of_node,
						    "samsung,pmu-syscon");
	if (IS_ERR(abox->pmu))
		return dev_err_probe(dev, PTR_ERR(abox->pmu), "no PMU syscon\n");

	abox->pinctrl = devm_pinctrl_get(dev);
	pr_emerg("T2SMARK probe after pmu+pinctrl\n");
	if (IS_ERR(abox->pinctrl))
		return dev_err_probe(dev, PTR_ERR(abox->pinctrl), "no pinctrl\n");
	abox->pins_active = pinctrl_lookup_state(abox->pinctrl, "active");
	if (IS_ERR(abox->pins_active))
		return dev_err_probe(dev, PTR_ERR(abox->pins_active),
				     "no active pin state\n");
	abox->pins_idle = pinctrl_lookup_state(abox->pinctrl, "idle");
	if (IS_ERR(abox->pins_idle))
		return dev_err_probe(dev, PTR_ERR(abox->pins_idle),
				     "no idle pin state\n");

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	hrtimer_setup(&abox->timer, abox_period_timer, CLOCK_MONOTONIC,
		      HRTIMER_MODE_REL);

	/* Ungate sysmmu_aud QCH clocks before attaching the domain:
	 * the block is gated at EL2/PMU level until S2MPU opens AUD,
	 * QCH_ENABLE must be set or __sysmmu_enable stalls. */
	writel(readl(abox->cmu + CMU_QCH_SMMU_S1) | 3U, abox->cmu + CMU_QCH_SMMU_S1);
	writel(readl(abox->cmu + CMU_QCH_SMMU_S2) | 3U, abox->cmu + CMU_QCH_SMMU_S2);

	if (device_iommu_mapped(dev)) {
	pr_emerg("T2SMARK probe pre-iommu\n");
		abox->domain = iommu_paging_domain_alloc(dev);
		if (IS_ERR(abox->domain)) {
			ret = PTR_ERR(abox->domain);
			abox->domain = NULL;
			return dev_err_probe(dev, ret, "no IOMMU domain\n");
		}
		ret = iommu_attach_device(abox->domain, dev);
		if (ret) {
			iommu_domain_free(abox->domain);
			abox->domain = NULL;
			return dev_err_probe(dev, ret, "IOMMU attach failed\n");
		}
		dev_info(dev, "SysMMU_AUD domain attached\n");
	} else {
		dev_warn(dev, "no IOMMU mapped, using physical DMA addresses\n");
	}

	/* No runtime PM: AUD domain stays powered (pd_ignore_unused);
	 * hw_init runs lazily at first stream open. Autosuspend firing
	 * pinctrl idle-select early in boot wedged the box. */
	ret = 0;

	pr_emerg("T2SMARK probe pre-component\n");
	ret = devm_snd_soc_register_component(dev, &abox_component, abox_dais,
					      ARRAY_SIZE(abox_dais));
	pr_emerg("T2SMARK probe post-component ret=%d\n", ret);
	if (ret)
		return ret;

	/* Card: link our DAI to the two CS35L41 amps from DT */
	{
		struct snd_soc_dai_link *spk = &abox_card_links[0];
		int i;

		spk->cpus->of_node = dev->of_node;
		spk->platforms->of_node = dev->of_node;
		for (i = 0; i < spk->num_codecs; i++) {
			spk->codecs[i].of_node = of_parse_phandle(dev->of_node,
								  "samsung,speaker-amps", i);
			if (!spk->codecs[i].of_node) {
				dev_warn(dev, "missing speaker-amps %d\n", i);
				spk->num_codecs = i;
				break;
			}
		}
		abox_card.dev = dev;
		pr_emerg("T2SMARK probe pre-card\n");
		ret = devm_snd_soc_register_card(dev, &abox_card);
		pr_emerg("T2SMARK probe post-card ret=%d\n", ret);
		if (ret)
			dev_warn(dev, "card register failed %d (component only)\n", ret);
	}

	return 0;
}

static const struct dev_pm_ops abox_pm_ops = {
	RUNTIME_PM_OPS(abox_runtime_suspend, abox_runtime_resume, NULL)
};

static const struct of_device_id abox_of_match[] = {
	{ .compatible = "samsung,exynos2100-abox" },
	{ }
};
MODULE_DEVICE_TABLE(of, abox_of_match);

static struct platform_driver abox_driver = {
	.driver = {
		.name = "exynos2100-abox",
		.of_match_table = abox_of_match,
		/* no pm ops: suspend targets are masked on t2s */
	},
	.probe = abox_probe,
};
module_platform_driver(abox_driver);

MODULE_DESCRIPTION("Exynos2100 ABOX audio (firmware-less RDMA3/UAIF2)");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital audio interface (UAIF) of the Samsung Exynos2100 ABOX audio block.
 * Adapted from nyl's Exynos2400 driver.
 */

#include <linux/bitfield.h>
#include <linux/regmap.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "exynos2100-abox2.h"
#include "exynos2100-abox2-reg.h"

/* Format of the samples that the mixers of the SPUS work with */
static unsigned int abox_sample_format(unsigned int width, unsigned int channels)
{
	return ((width / 8 - 1) << 3) | (channels - 1);
}

static int abox_uaif_set_fmt(struct snd_soc_dai *dai, unsigned int fmt)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);
	unsigned int uaif = ABOX2100_UAIF_BASE(dai->id);
	u32 ctrl0 = 0, ctrl1 = 0;

	switch (fmt & SND_SOC_DAIFMT_CLOCK_PROVIDER_MASK) {
	case SND_SOC_DAIFMT_BP_FP:
		ctrl0 |= ABOX2100_UAIF_CTRL0_MODE;
		break;
	case SND_SOC_DAIFMT_BC_FC:
		break;
	default:
		return -EINVAL;
	}

	switch (fmt & SND_SOC_DAIFMT_FORMAT_MASK) {
	case SND_SOC_DAIFMT_I2S:
		break;
	case SND_SOC_DAIFMT_DSP_A:
		ctrl1 |= ABOX2100_UAIF_CTRL1_WS_MODE;
		break;
	default:
		return -EINVAL;
	}

	/* The polarity of the bit clock is inverted in the register */
	switch (fmt & SND_SOC_DAIFMT_INV_MASK) {
	case SND_SOC_DAIFMT_NB_NF:
		ctrl1 |= ABOX2100_UAIF_CTRL1_BCLK_POLARITY;
		break;
	case SND_SOC_DAIFMT_NB_IF:
		ctrl1 |= ABOX2100_UAIF_CTRL1_BCLK_POLARITY | ABOX2100_UAIF_CTRL1_WS_POLAR;
		break;
	case SND_SOC_DAIFMT_IB_NF:
		break;
	case SND_SOC_DAIFMT_IB_IF:
		ctrl1 |= ABOX2100_UAIF_CTRL1_WS_POLAR;
		break;
	default:
		return -EINVAL;
	}

	regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL0,
			   ABOX2100_UAIF_CTRL0_MODE, ctrl0);
	regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL1,
			   ABOX2100_UAIF_CTRL1_WS_MODE | ABOX2100_UAIF_CTRL1_BCLK_POLARITY |
			   ABOX2100_UAIF_CTRL1_WS_POLAR, ctrl1);

	return 0;
}

static int abox_uaif_set_tdm_slot(struct snd_soc_dai *dai, unsigned int tx_mask,
				  unsigned int rx_mask, int slots,
				  int slot_width)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	abox->tdm_slots = slots;
	abox->tdm_slot_width = slot_width;
	return 0;
}

static int abox_uaif_startup(struct snd_pcm_substream *substream,
			     struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	return clk_prepare_enable(abox->bclk);
}

static void abox_uaif_shutdown(struct snd_pcm_substream *substream,
			       struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	clk_disable_unprepare(abox->bclk);
}

static int abox_uaif_hw_params(struct snd_pcm_substream *substream,
			       struct snd_pcm_hw_params *params,
			       struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);
	const struct abox_path *path = abox->path;
	unsigned int uaif_id = dai->id;
	unsigned int uaif = ABOX2100_UAIF_BASE(uaif_id);
	unsigned int width = params_physical_width(params);
	unsigned int channels = params_channels(params);
	unsigned int slots = abox->tdm_slots ? abox->tdm_slots : channels;
	unsigned int slot_width = abox->tdm_slot_width ? abox->tdm_slot_width : width;
	unsigned int format = abox_sample_format(width, channels);
	u32 ctrl1;
	int ret;

	if (uaif_id == 6) {
		dev_info(abox->dev, "uaif6 hw_params enter\n");
		/* Capture slave: BCLK/FS from the VTS serial LIF (pulpoff).
		 * MUX_UAIF6=1 (LIF BCLK), DIV_UAIF6=0 (ratio 1). */
		if (abox->cmu) {
			writel(1, abox->cmu + 0x1024);
			writel(readl(abox->cmu + 0x1844) & ~0x1ffU,
			       abox->cmu + 0x1844);
		}
		ctrl1 = FIELD_PREP(ABOX2100_UAIF_CTRL1_FORMAT, format) |
			FIELD_PREP(ABOX2100_UAIF_CTRL1_SLOT_MAX, slots - 1) |
			FIELD_PREP(ABOX2100_UAIF_CTRL1_SBIT_MAX, slot_width - 1) |
			FIELD_PREP(ABOX2100_UAIF_CTRL1_VALID_STR, width - 1) |
			FIELD_PREP(ABOX2100_UAIF_CTRL1_VALID_END, width - 1);
		regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL1,
				   ABOX2100_UAIF_CTRL1_FORMAT | ABOX2100_UAIF_CTRL1_SLOT_MAX |
				   ABOX2100_UAIF_CTRL1_SBIT_MAX | ABOX2100_UAIF_CTRL1_VALID_STR |
				   ABOX2100_UAIF_CTRL1_VALID_END, ctrl1);
		/* CTRL0 reset value (slave, DATA_MODE=1, FIFO sizes 8/8) */
		regmap_write(abox->regmap, uaif + ABOX2100_UAIF_CTRL0,
			     ABOX2100_UAIF_CTRL0_RESET);
		/* hold UAIF6 BCLK Q-channel on */
		regmap_update_bits(abox->regmap, ABOX2100_QCHANNEL_DISABLE,
				   BIT(2 + uaif_id), BIT(2 + uaif_id));
		return 0;
	}

	/* Playback: AUDIF-sourced BCLK via the clk framework divider. */
	if (abox->cmu)
		writel(0, abox->cmu + 0x1014);

	ret = clk_set_rate(abox->bclk,
			   (unsigned long)params_rate(params) * slots * slot_width);
	if (ret)
		return ret;

	ctrl1 = FIELD_PREP(ABOX2100_UAIF_CTRL1_FORMAT, format) |
		FIELD_PREP(ABOX2100_UAIF_CTRL1_SLOT_MAX, slots - 1) |
		FIELD_PREP(ABOX2100_UAIF_CTRL1_SBIT_MAX, slot_width - 1) |
		FIELD_PREP(ABOX2100_UAIF_CTRL1_VALID_STR, width - 1) |
		FIELD_PREP(ABOX2100_UAIF_CTRL1_VALID_END, width - 1);
	regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL1,
			   ABOX2100_UAIF_CTRL1_FORMAT | ABOX2100_UAIF_CTRL1_SLOT_MAX |
			   ABOX2100_UAIF_CTRL1_SBIT_MAX | ABOX2100_UAIF_CTRL1_VALID_STR |
			   ABOX2100_UAIF_CTRL1_VALID_END, ctrl1);

	/* Both the mixers of the SPUS work with this format */
	regmap_update_bits(abox->regmap, ABOX2100_SPUS_CTRL_MIXP_FORMAT,
			   ABOX2100_MIXP_FORMAT | ABOX2100_STMIX_FORMAT,
			   FIELD_PREP(ABOX2100_MIXP_FORMAT, format) |
			   FIELD_PREP(ABOX2100_STMIX_FORMAT, format));

	regmap_update_bits(abox->regmap,
			   ABOX2100_SPUS_CTRL_SIFS_CH_SEL0 + 4 * (path->sifs / 4),
			   GENMASK(channels - 1, 0) << ABOX2100_SIFS_CH_SEL_SHIFT(path->sifs),
			   GENMASK(channels - 1, 0) << ABOX2100_SIFS_CH_SEL_SHIFT(path->sifs));
	regmap_update_bits(abox->regmap, ABOX2100_SPUS_CTRL_SIFS_CH_CTRL0,
			   ABOX2100_SIFS_CH_NUM_MASK(path->sifs) | ABOX2100_SIFS_CH_EN(path->sifs),
			   ((channels - 1) << (8 * path->sifs)) |
			   ABOX2100_SIFS_CH_EN(path->sifs));
	regmap_write(abox->regmap, ABOX2100_SPUS_CTRL_SIFS_CNT(path->sifs), 0);

	ret = abox2100_send_config(abox, ABOX_CONFIG_SIFS_RATE(path->sifs),
				       params_rate(params), 0);
	if (ret)
		return ret;

	return abox2100_send_config(abox, ABOX_CONFIG_SIFS_FORMAT(path->sifs),
					params_width(params), channels);
}

static int abox_uaif_trigger(struct snd_pcm_substream *substream, int cmd,
			     struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);
	unsigned int uaif = ABOX2100_UAIF_BASE(dai->id);
	u32 en = substream->stream == SNDRV_PCM_STREAM_PLAYBACK ?
		 ABOX2100_UAIF_CTRL0_SPK_ENABLE : ABOX2100_UAIF_CTRL0_MIC_ENABLE;

	dev_info(abox->dev, "uaif trig enter\n");
	/* Capture: MIC_ENABLE is set by the delayed-start work in pcm.c
	 * (after SLIF inputs unmute), not here. */
	if (dai->id == 6 && cmd != SNDRV_PCM_TRIGGER_STOP &&
	    cmd != SNDRV_PCM_TRIGGER_SUSPEND &&
	    cmd != SNDRV_PCM_TRIGGER_PAUSE_PUSH)
		return 0;

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		return regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL0,
					  en, en);
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		return regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL0,
					  en, 0);
	}
	return -EINVAL;
}

static int abox_uaif_hw_free(struct snd_pcm_substream *substream,
			      struct snd_soc_dai *dai)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);

	if (dai->id == 6)
		regmap_update_bits(abox->regmap, ABOX2100_QCHANNEL_DISABLE,
				   BIT(2 + dai->id), 0);
	return 0;
}

static int abox_uaif_mute_stream(struct snd_soc_dai *dai, int mute, int direction)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);
	unsigned int uaif = ABOX2100_UAIF_BASE(dai->id);
	u32 en;

	if (dai->id == 6) {
		en = ABOX2100_UAIF_CTRL0_MIC_ENABLE;
		return regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL0,
					  en, mute ? 0 : en);
	}

	if (!mute)
		regmap_write(abox->regmap, uaif + ABOX2100_UAIF_SPK_VOL_FACTOR,
			     ABOX2100_UAIF_SPK_VOL_UNITY);

	return regmap_update_bits(abox->regmap, uaif + ABOX2100_UAIF_CTRL0,
				  ABOX2100_UAIF_CTRL0_SPK_ENABLE,
				  mute ? 0 : ABOX2100_UAIF_CTRL0_SPK_ENABLE);
}

const struct snd_soc_dai_ops abox2100_uaif_dai_ops = {
	.startup = abox_uaif_startup,
	.shutdown = abox_uaif_shutdown,
	.set_fmt = abox_uaif_set_fmt,
	.set_tdm_slot = abox_uaif_set_tdm_slot,
	.hw_params = abox_uaif_hw_params,
	.trigger = abox_uaif_trigger,
	.hw_free = abox_uaif_hw_free,
	.mute_stream = abox_uaif_mute_stream,
	.no_capture_mute = 1,
};

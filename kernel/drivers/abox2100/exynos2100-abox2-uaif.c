// SPDX-License-Identifier: GPL-2.0-only
/*
 * Digital audio interface (UAIF) of the Samsung Exynos2100 ABOX audio block.
 * Adapted from nyl's Exynos2400 driver.
 */

#include <linux/bitfield.h>
#include <linux/i2c.h>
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
	unsigned int uaif = ABOX2100_UAIF_BASE(abox->path->uaif);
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
	unsigned int uaif = ABOX2100_UAIF_BASE(path->uaif);
	unsigned int width = params_physical_width(params);
	unsigned int channels = params_channels(params);
	unsigned int slots = abox->tdm_slots ? abox->tdm_slots : channels;
	unsigned int slot_width = abox->tdm_slot_width ? abox->tdm_slot_width : width;
	unsigned int format = abox_sample_format(width, channels);
	unsigned long bclk = (unsigned long)params_rate(params) * slots * slot_width;
	u32 ctrl1;
	int ret;

	ret = clk_set_rate(abox->bclk, bclk);
	if (ret)
		return ret;

	/*
	 * simple-audio-card never calls set_sysclk without mclk-fs props, so
	 * the CS35L41 amps keep their reset ASP clock config (6.144 MHz
	 * assumption) and never sync to our BCLK. Set it here like pulpoff's
	 * machine driver does: component clk_id 0 = SCLK (PLL + SP_RATE_CTRL),
	 * DAI clk_id 0 = BCLK (FS monitor windows).
	 */
	{
		struct snd_soc_pcm_runtime *rtd = substream->private_data;
		struct snd_soc_dai *codec_dai;
		int i, cret;

		for_each_rtd_codec_dais(rtd, i, codec_dai) {
			/* TDM slot per amp (pulpoff machine does the same):
			 * bottom/right amp @0x40 listens on slot 1, top/left
			 * receiver @0x41 on slot 0 (stock slot regs). */
			unsigned int slot =
				to_i2c_client(codec_dai->dev)->addr == 0x40 ? 1 : 0;

			snd_soc_dai_set_channel_map(codec_dai, 0, NULL, 1, &slot);
			cret = snd_soc_dai_set_sysclk(codec_dai, 0, bclk,
						      SND_SOC_CLOCK_IN);
			if (cret)
				dev_warn(abox->dev, "codec %s dai set_sysclk(%lu) failed: %d\n",
					 codec_dai->name, bclk, cret);
			cret = snd_soc_component_set_sysclk(codec_dai->component,
							    0, 0, bclk,
							    SND_SOC_CLOCK_IN);
			if (cret)
				dev_warn(abox->dev, "codec %s comp set_sysclk(%lu) failed: %d\n",
					 codec_dai->name, bclk, cret);
		}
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

static int abox_uaif_mute_stream(struct snd_soc_dai *dai, int mute, int direction)
{
	struct abox *abox = snd_soc_dai_get_drvdata(dai);
	unsigned int uaif = ABOX2100_UAIF_BASE(abox->path->uaif);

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
	.mute_stream = abox_uaif_mute_stream,
	.no_capture_mute = 1,
};

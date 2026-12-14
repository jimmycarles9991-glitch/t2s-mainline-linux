// SPDX-License-Identifier: GPL-2.0-only
/*
 * PCM of the Samsung Exynos2100 ABOX audio block.
 *
 * Two modes:
 *  - direct (default when direct_rdma=1 or no remoteproc): the AP programs
 *    RDMA8 registers itself and the Calliope firmware never runs
 *    (pulpoff/linux-r8s route on E990, nyl direct mode on E2400).
 *  - DSP: the firmware owns the RDMA and is driven with IPC messages
 *    (nyl's original mode, kept for when the E2100 DSP boot wedge is fixed).
 *
 * Adapted from nyl's Exynos2400 driver.
 */

#include <linux/bitfield.h>
#include <linux/io.h>
#include <linux/moduleparam.h>
#include <linux/regmap.h>
#include <linux/remoteproc.h>
#include <linux/remoteproc/exynos2100_abox.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "exynos2100-abox2.h"
#include "exynos2100-abox2-reg.h"

static bool direct_rdma = true;
module_param(direct_rdma, bool, 0644);
MODULE_PARM_DESC(direct_rdma, "Drive ABOX RDMA directly without Calliope DSP (default)");

/* 256 KiB coherent ring; period cap 32 KiB (BUF_OFFSET is bits [15:4],
 * and PulseAudio would otherwise ask for 1 s periods - SalaniLeo). */
#define ABOX_PCM_BUFFER_SIZE	SZ_256K
#define ABOX_PCM_PERIOD_MAX	SZ_32K

static const struct snd_pcm_hardware abox_pcm_hardware = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID,
	.formats = SNDRV_PCM_FMTBIT_S32_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = ABOX_PCM_BUFFER_SIZE,
	.period_bytes_min = 128,
	.period_bytes_max = ABOX_PCM_PERIOD_MAX,
	.periods_min = 2,
	.periods_max = 32,
};

static int abox_pcm_send(struct abox *abox, enum abox_pcm_msg type,
			 u32 param1, u32 param2, u32 param3, u32 param4)
{
	struct abox_ipc_msg *msg = &abox->tx_msg;
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&abox->lock, flags);
	memset(msg, 0, sizeof(*msg));
	msg->ipcid = ABOX_IPC_PCMPLAYBACK;
	msg->task_id = abox->path->rdma;
	msg->pcm.msgtype = type;
	msg->pcm.pcm_id = abox->path->rdma;
	msg->pcm.param1 = param1;
	msg->pcm.param2 = param2;
	msg->pcm.param3 = param3;
	msg->pcm.param4 = param4;
	ret = abox_ipc_send(abox->rproc, msg, sizeof(*msg));
	spin_unlock_irqrestore(&abox->lock, flags);

	return ret;
}

static void abox_pcm_ipc_handler(void *data, const struct abox_ipc_msg *msg,
				 size_t size)
{
	struct abox *abox = data;
	u32 ptr;

	if (msg->task_id != abox->path->rdma ||
	    msg->pcm.msgtype != ABOX_PCM_POINTER || !abox->substream)
		return;

	ptr = msg->pcm.param1;
	if (ptr >= abox->buf_iova)
		ptr -= abox->buf_iova;
	abox->hw_ptr = ptr;
	snd_pcm_period_elapsed(abox->substream);
}

int abox2100_pcm_register_ipc(struct abox *abox)
{
	return abox_ipc_register_handler(abox->rproc, ABOX_IPC_PCMPLAYBACK,
					 abox_pcm_ipc_handler, abox);
}

void abox2100_pcm_unregister_ipc(struct abox *abox)
{
	abox_ipc_unregister_handler(abox->rproc, ABOX_IPC_PCMPLAYBACK,
				    abox_pcm_ipc_handler);
}

/* Direct mode: no DMA IRQs reach the AP, fabricate period ticks. */
static enum hrtimer_restart abox_pcm_period_timer(struct hrtimer *timer)
{
	struct abox *abox = container_of(timer, struct abox, period_timer);
	struct snd_pcm_substream *substream = READ_ONCE(abox->substream);

	if (!substream)
		return HRTIMER_NORESTART;

	abox->sw_pos += abox->period_bytes;
	abox->sw_pos %= snd_pcm_lib_buffer_bytes(substream);
	snd_pcm_period_elapsed(substream);
	hrtimer_forward_now(timer, abox->period_ns);

	return HRTIMER_RESTART;
}

static int abox_pcm_new(struct snd_soc_component *component,
			struct snd_soc_pcm_runtime *rtd)
{
	return snd_pcm_set_fixed_buffer_all(rtd->pcm, SNDRV_DMA_TYPE_DEV,
					    component->dev, ABOX_PCM_BUFFER_SIZE);
}

static int abox_pcm_open(struct snd_soc_component *component,
			 struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	struct snd_dma_buffer *dmab = &substream->dma_buffer;
	int ret;

	if (!dmab->area || dmab->bytes < ABOX_PCM_BUFFER_SIZE ||
	    !IS_ALIGNED(dmab->addr, PAGE_SIZE))
		return -ENOMEM;

	abox->use_direct_rdma = direct_rdma || !abox->rproc;

	if (abox->use_direct_rdma) {
		if (dmab->addr > U32_MAX)
			return -ENOMEM;
		abox2100_unlock_stage2(abox);
		abox2100_init_hw(abox);
		if (abox->rproc) {
			/*
			 * The rproc's probe attaches the AUD SysMMU domain
			 * (empty page table): raw physical addresses fault
			 * to zero-fill. Map the ring at the stock RDMA IOVA
			 * like DSP mode does (pulpoff uses the same trick).
			 */
			abox->buf_iova = ABOX_IOVA_RDMA_BUFFER(abox->path->rdma);
			ret = abox_map_buffer(abox->rproc, abox->buf_iova,
					      dmab->addr, ABOX_PCM_BUFFER_SIZE);
			if (ret)
				return ret;
		} else {
			abox->buf_iova = (u32)dmab->addr;
		}
		hrtimer_setup(&abox->period_timer, abox_pcm_period_timer,
			      CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	} else {
		ret = abox2100_start_dsp(abox);
		if (ret)
			return ret;

		abox->buf_iova = ABOX_IOVA_RDMA_BUFFER(abox->path->rdma);
		ret = abox_map_buffer(abox->rproc, abox->buf_iova, dmab->addr,
				      ABOX_PCM_BUFFER_SIZE);
		if (ret)
			return ret;
	}

	snd_soc_set_runtime_hwparams(substream, &abox_pcm_hardware);
	/* RDMA addresses are 16-byte units; keep periods aligned */
	snd_pcm_hw_constraint_step(substream->runtime, 0,
				   SNDRV_PCM_HW_PARAM_PERIOD_BYTES, 64);
	snd_pcm_hw_constraint_step(substream->runtime, 0,
				   SNDRV_PCM_HW_PARAM_BUFFER_BYTES, 64);

	abox->substream = substream;
	abox->hw_ptr = 0;
	abox->sw_pos = 0;

	if (abox->use_direct_rdma)
		return 0;

	ret = abox_pcm_send(abox, ABOX_PCM_OPEN, 0, 0, 0, 0);
	if (ret)
		abox_unmap_buffer(abox->rproc, abox->buf_iova, ABOX_PCM_BUFFER_SIZE);

	return ret;
}

static int abox_pcm_close(struct snd_soc_component *component,
			  struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

	if (abox->use_direct_rdma) {
		abox->substream = NULL;
		hrtimer_cancel(&abox->period_timer);
		if (abox->rproc)
			abox_unmap_buffer(abox->rproc, abox->buf_iova,
					  ABOX_PCM_BUFFER_SIZE);
		return 0;
	}

	abox_pcm_send(abox, ABOX_PCM_CLOSE, 0, 0, 0, 0);
	abox_unmap_buffer(abox->rproc, abox->buf_iova, ABOX_PCM_BUFFER_SIZE);
	abox->substream = NULL;

	return 0;
}

static int abox_pcm_hw_params(struct snd_soc_component *component,
			      struct snd_pcm_substream *substream,
			      struct snd_pcm_hw_params *params)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	unsigned int rdma = ABOX2100_RDMA_BASE(abox->path->rdma);
	unsigned int bytes = params_physical_width(params) / 8;
	unsigned int format;
	int ret;

	snd_pcm_set_runtime_buffer(substream, &substream->dma_buffer);

	regmap_update_bits(abox->regmap, rdma + ABOX2100_RDMA_CTRL,
			   ABOX2100_RDMA_CTRL_BURST_LEN,
			   FIELD_PREP(ABOX2100_RDMA_CTRL_BURST_LEN, bytes == 4 ? 4 : 1));
	regmap_write(abox->regmap, rdma + ABOX2100_RDMA_VOL_FACTOR, ABOX2100_RDMA_VOL_UNITY);
	regmap_update_bits(abox->regmap, rdma + ABOX2100_RDMA_BIT_CTRL,
			   ABOX2100_RDMA_BIT_CTRL_DST_BIT_WIDTH,
			   FIELD_PREP(ABOX2100_RDMA_BIT_CTRL_DST_BIT_WIDTH, bytes - 1));

	format = (params_channels(params) - 1) | ((bytes - 1) << 3);
	abox->dma_format = format;
	abox->period_bytes = params_period_bytes(params);

	if (abox->use_direct_rdma) {
		unsigned int sifs = abox->path->sifs;

		/* mixer format follows the ring format */
		regmap_write(abox->regmap, ABOX2100_SPUS_CTRL_MIXP_FORMAT,
			     format | (format << 16));
		regmap_update_bits(abox->regmap, ABOX2100_SPUS_CTRL_SIFS_CH_CTRL0,
				   ABOX2100_SIFS_CH_NUM_MASK(sifs) |
				   ABOX2100_SIFS_CH_EN(sifs),
				   ((params_channels(params) - 1) << (8 * sifs)) |
				   ABOX2100_SIFS_CH_EN(sifs));
		regmap_update_bits(abox->regmap,
				   ABOX2100_SPUS_CTRL_SIFS_CH_SEL0 + 4 * (sifs / 4),
				   GENMASK(params_channels(params) - 1, 0) <<
				   ABOX2100_SIFS_CH_SEL_SHIFT(sifs),
				   GENMASK(params_channels(params) - 1, 0) <<
				   ABOX2100_SIFS_CH_SEL_SHIFT(sifs));
		regmap_write(abox->regmap, ABOX2100_SPUS_CTRL_SIFS_CNT(sifs), 0);
		abox->period_ns = ns_to_ktime(div_u64((u64)params_period_size(params) *
						      NSEC_PER_SEC,
						      params_rate(params)));
		return 0;
	}

	ret = abox_pcm_send(abox, ABOX_PCM_CONFIG, abox->buf_iova,
			    params_period_bytes(params), params_periods(params), 0);
	if (ret)
		return ret;

	return abox_pcm_send(abox, ABOX_PCM_HW_PARAMS, params_rate(params),
			     params_width(params), params_channels(params),
			     bytes == 4);
}

static int abox_pcm_prepare(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

	abox->hw_ptr = 0;
	abox->sw_pos = 0;
	if (abox->use_direct_rdma) {
		/* Program the ring (pulpoff E990 prepare): END exclusive,
		 * OFFSET is the period size, STR_POINT the start. */
		unsigned int rdma = ABOX2100_RDMA_BASE(abox->path->rdma);
		size_t bytes = snd_pcm_lib_buffer_bytes(substream);
		u32 ctrl0;

		ctrl0 = 0;
		regmap_read(abox->regmap, rdma + ABOX2100_RDMA_CTRL, &ctrl0);
		ctrl0 &= ~ABOX2100_RDMA_CTRL_ENABLE;
		ctrl0 = (ctrl0 & ~ABOX2100_RDMA_CTRL_FORMAT) |
			FIELD_PREP(ABOX2100_RDMA_CTRL_FORMAT, abox->dma_format) |
			ABOX2100_RDMA_CTRL_BUF_UPDATE |
			ABOX2100_RDMA_CTRL_DUMMY_START;
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_CTRL, ctrl0);
		/*
		 * Firmware start kicks (vendor AP code never writes these;
		 * stock DSP firmware pulses them at stream start): ASRC
		 * dummy-start for our chain + SIFS/MIXP flush pulse.
		 * Without them the stream gates on/off (verified live).
		 */
		regmap_update_bits(abox->regmap, ABOX2100_SPUS_LATENCY_CTRL0,
				   ABOX2100_ASRC_DUMMY_START(abox->path->rdma),
				   ABOX2100_ASRC_DUMMY_START(abox->path->rdma));
		regmap_write(abox->regmap, ABOX2100_SPUS_CTRL_FLUSH,
			     ABOX2100_SIFS_FLUSH(abox->path->sifs) |
			     ABOX2100_FLUSH_MIXP);
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_BUF_STR,
			     abox->buf_iova);
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_BUF_END,
			     abox->buf_iova + bytes);
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_BUF_OFFSET,
			     abox->period_bytes);
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_STR_POINT,
			     abox->buf_iova);
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_VOL_FACTOR,
			     ABOX2100_RDMA_VOL_UNITY);
		/* v3.1: sample width between DMA and SPUS (reset 0 = 8 bit) */
		regmap_write(abox->regmap, rdma + ABOX2100_RDMA_BIT_CTRL,
			     (abox->dma_format >> 3) & 0x3);
		return 0;
	}

	return abox_pcm_send(abox, ABOX_PCM_PREPARE, 0, 0, 0, 0);
}

static int abox_pcm_trigger(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream, int cmd)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	unsigned int rdma = ABOX2100_RDMA_BASE(abox->path->rdma);
	u32 val;

	if (abox->use_direct_rdma) {
		switch (cmd) {
		case SNDRV_PCM_TRIGGER_START:
		case SNDRV_PCM_TRIGGER_RESUME:
		case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
			regmap_update_bits(abox->regmap, rdma + ABOX2100_RDMA_CTRL,
					   ABOX2100_RDMA_CTRL_ENABLE,
					   ABOX2100_RDMA_CTRL_ENABLE);
			hrtimer_start(&abox->period_timer, abox->period_ns,
				      HRTIMER_MODE_REL);
			return 0;
		case SNDRV_PCM_TRIGGER_STOP:
		case SNDRV_PCM_TRIGGER_SUSPEND:
		case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
			hrtimer_try_to_cancel(&abox->period_timer);
			regmap_update_bits(abox->regmap, rdma + ABOX2100_RDMA_CTRL,
					   ABOX2100_RDMA_CTRL_ENABLE, 0);
			/* the DMA drains its burst before PROGRESS drops */
			{
				int i;
				for (i = 0; i < 4000; i++) {
					regmap_read(abox->regmap,
						    rdma + ABOX2100_RDMA_STATUS, &val);
					if (!(val & ABOX2100_RDMA_STATUS_PROGRESS))
						break;
					udelay(10);
				}
			}
			return 0;
		default:
			return -EINVAL;
		}
	}

	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
	case SNDRV_PCM_TRIGGER_RESUME:
	case SNDRV_PCM_TRIGGER_PAUSE_RELEASE:
		return abox_pcm_send(abox, ABOX_PCM_TRIGGER, 1, 0, 0, 0);
	case SNDRV_PCM_TRIGGER_STOP:
	case SNDRV_PCM_TRIGGER_SUSPEND:
	case SNDRV_PCM_TRIGGER_PAUSE_PUSH:
		return abox_pcm_send(abox, ABOX_PCM_TRIGGER, 0, 0, 0, 0);
	default:
		return -EINVAL;
	}
}

static snd_pcm_uframes_t abox_pcm_pointer(struct snd_soc_component *component,
					  struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);
	unsigned int rdma = ABOX2100_RDMA_BASE(abox->path->rdma);
	u32 ptr = abox->hw_ptr;
	unsigned int status;

	if (abox->use_direct_rdma) {
		/* v3.1 STATUS: period index + 16-byte units in period */
		regmap_read(abox->regmap, rdma + ABOX2100_RDMA_STATUS, &status);
		if (status & ABOX2100_RDMA_STATUS_PROGRESS) {
			unsigned int pos;

			pos = FIELD_GET(ABOX2100_RDMA_STATUS_RBUF_OFFSET, status) *
			      abox->period_bytes +
			      FIELD_GET(ABOX2100_RDMA_STATUS_RBUF_CNT, status) * 16;
			return bytes_to_frames(substream->runtime,
					       pos % snd_pcm_lib_buffer_bytes(substream));
		}
		return bytes_to_frames(substream->runtime, abox->sw_pos);
	}

	regmap_read(abox->regmap, rdma + ABOX2100_RDMA_STATUS, &status);
	if (status & ABOX2100_RDMA_STATUS_PROGRESS) {
		u32 addr;
		u64 cur;

		regmap_read(abox->regmap, rdma + ABOX2100_RDMA_STATUS_ADD, &addr);
		cur = (u64)FIELD_GET(ABOX2100_RDMA_STATUS_ADD_ADDR, addr) << 4;
		if (cur >= abox->buf_iova && cur - abox->buf_iova < ABOX_PCM_BUFFER_SIZE)
			ptr = cur - abox->buf_iova;
	}

	return bytes_to_frames(substream->runtime, ptr);
}

/* The cell of the DAIs is the number of the UAIF */
static int abox_of_xlate_dai_name(struct snd_soc_component *component,
				  const struct of_phandle_args *args,
				  const char **dai_name)
{
	struct snd_soc_dai *dai;

	for_each_component_dais(component, dai) {
		if (dai->driver->id == args->args[0]) {
			*dai_name = dai->driver->name;
			return 0;
		}
	}

	return -EINVAL;
}

const struct snd_soc_component_driver abox2100_pcm_component = {
	.name = "exynos2100-abox2-pcm",
	.pcm_new = abox_pcm_new,
	.open = abox_pcm_open,
	.close = abox_pcm_close,
	.hw_params = abox_pcm_hw_params,
	.prepare = abox_pcm_prepare,
	.trigger = abox_pcm_trigger,
	.pointer = abox_pcm_pointer,
	.of_xlate_dai_name = abox_of_xlate_dai_name,
};

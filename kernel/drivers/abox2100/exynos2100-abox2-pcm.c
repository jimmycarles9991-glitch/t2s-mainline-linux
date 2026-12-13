// SPDX-License-Identifier: GPL-2.0-only
/*
 * PCM of the Samsung Exynos2100 ABOX audio block.
 *
 * The streams are read from the DRAM of the firmware by a RDMA of the block.
 * The firmware owns the RDMA and is driven with messages, the block only
 * reports where the RDMA is reading from.
 *
 * Adapted from nyl's Exynos2400 driver. E2100 note: unlike the E2400 driver
 * we do not program the SIFSM block from the AP (its register offset is not
 * verified on E2100 and the vendor AP code never writes it; the firmware
 * configures it from the SIFS_RATE/SIFS_FORMAT messages).
 */

#include <linux/bitfield.h>
#include <linux/io.h>
#include <linux/regmap.h>
#include <linux/remoteproc.h>
#include <linux/remoteproc/exynos2100_abox.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "exynos2100-abox2.h"
#include "exynos2100-abox2-reg.h"

/* The DSP maps the buffer in sections of this size and needs it aligned to it */
#define ABOX_PCM_BUFFER_SIZE	SZ_1M

static const struct snd_pcm_hardware abox_pcm_hardware = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000,
	.rate_max = 48000,
	.channels_min = 2,
	.channels_max = 2,
	.buffer_bytes_max = ABOX_PCM_BUFFER_SIZE,
	.period_bytes_min = 128,
	.period_bytes_max = SZ_256K,
	.periods_min = 2,
	.periods_max = 128,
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
	    !IS_ALIGNED(dmab->addr, SZ_1M))
		return -ENOMEM;

	ret = abox2100_start_dsp(abox);
	if (ret)
		return ret;

	abox->buf_iova = ABOX_IOVA_RDMA_BUFFER(abox->path->rdma);
	ret = abox_map_buffer(abox->rproc, abox->buf_iova, dmab->addr,
			      ABOX_PCM_BUFFER_SIZE);
	if (ret)
		return ret;

	snd_soc_set_runtime_hwparams(substream, &abox_pcm_hardware);

	abox->substream = substream;
	abox->hw_ptr = 0;

	ret = abox_pcm_send(abox, ABOX_PCM_OPEN, 0, 0, 0, 0);
	if (ret)
		abox_unmap_buffer(abox->rproc, abox->buf_iova, ABOX_PCM_BUFFER_SIZE);

	return ret;
}

static int abox_pcm_close(struct snd_soc_component *component,
			  struct snd_pcm_substream *substream)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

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
	int ret;

	snd_pcm_set_runtime_buffer(substream, &substream->dma_buffer);

	regmap_update_bits(abox->regmap, rdma + ABOX2100_RDMA_CTRL,
			   ABOX2100_RDMA_CTRL_BURST_LEN,
			   FIELD_PREP(ABOX2100_RDMA_CTRL_BURST_LEN, bytes == 4 ? 4 : 1));
	regmap_write(abox->regmap, rdma + ABOX2100_RDMA_VOL_FACTOR, ABOX2100_RDMA_VOL_UNITY);
	regmap_update_bits(abox->regmap, rdma + ABOX2100_RDMA_BIT_CTRL,
			   ABOX2100_RDMA_BIT_CTRL_DST_BIT_WIDTH,
			   FIELD_PREP(ABOX2100_RDMA_BIT_CTRL_DST_BIT_WIDTH, bytes - 1));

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
	return abox_pcm_send(abox, ABOX_PCM_PREPARE, 0, 0, 0, 0);
}

static int abox_pcm_trigger(struct snd_soc_component *component,
			    struct snd_pcm_substream *substream, int cmd)
{
	struct abox *abox = snd_soc_component_get_drvdata(component);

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
	unsigned int status, addr;

	/*
	 * The firmware reports its position once per period, the RDMA knows
	 * where it reads from at any time while it runs.
	 */
	regmap_read(abox->regmap, rdma + ABOX2100_RDMA_STATUS, &status);
	if (status & ABOX2100_RDMA_STATUS_PROGRESS) {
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

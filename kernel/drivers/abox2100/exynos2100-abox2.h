/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * ASoC driver for the Samsung Exynos2100 ABOX audio block.
 * Adapted from nyl's Exynos2400 driver structure.
 */

#ifndef __SND_SOC_EXYNOS2100_ABOX2_H
#define __SND_SOC_EXYNOS2100_ABOX2_H

#include <linux/clk.h>
#include <linux/hrtimer.h>
#include <linux/workqueue.h>
#include <linux/regmap.h>
#include <linux/remoteproc/exynos2100_abox.h>
#include <linux/spinlock.h>
#include <sound/soc.h>

/**
 * struct abox_path - hardware that a DAI plays through
 * @uaif: digital audio interface, the output of the DAI
 * @rdma: DMA that reads the stream from the DRAM
 * @sifs: input of the mixer of the playback streams that the RDMA feeds
 */
struct abox_path {
	unsigned int uaif;
	unsigned int rdma;
	unsigned int sifs;
};

/**
 * struct abox_sbank - SRAM bank register of a mixer unit (raw stock value)
 * @reg: register of the unit
 * @val: raw value written to the register
 */
struct abox_sbank {
	unsigned int reg;
	u32 val;
};

/**
 * struct abox_variant - what differs between the SoCs with an ABOX
 * @path: hardware that the DAI plays through
 * @dai: DAI of the block
 * @uaif_clk: name of the bit clock of the UAIF of the DAI
 * @sbanks: banks of the SRAM of the units of the mixer
 * @num_sbanks: number of @sbanks
 * @sbank_rdma_val: raw value for the RDMA SRAM bank register
 * @dyn_clock_off: values of the registers of the clock gating
 * @qchannel_disable: value of the register that disables the Q channels
 */
struct abox_variant {
	const struct abox_path *path;
	struct snd_soc_dai_driver *dai;
	const char *uaif_clk;
	unsigned int num_dais;
	const struct abox_sbank *sbanks;
	unsigned int num_sbanks;
	u32 sbank_rdma_val;
	u32 dyn_clock_off[3];
	u32 qchannel_disable;
};

/**
 * struct abox - state of the ABOX audio block
 */
struct abox {
	struct device *dev;
	struct regmap *regmap;
	struct rproc *rproc;
	struct clk *cnt;
	struct clk *bclk;
	const struct abox_variant *variant;
	const struct abox_path *path;

	spinlock_t lock;	/* protects tx_msg */
	struct abox_ipc_msg tx_msg;

	u32 buf_iova;

	struct snd_pcm_substream *substream;
	u32 hw_ptr;
	bool booted;
	void __iomem *cmu;	/* CMU_AUD (MUX/DIV for UAIFs) */

	/* direct (firmware-less) RDMA mode */
	bool use_direct_rdma;
	bool hw_init;
	unsigned int tdm_slots;
	unsigned int tdm_slot_width;
	struct hrtimer period_timer;
	struct delayed_work capture_start_work;
	ktime_t period_ns;
	unsigned int period_bytes;
	u32 dma_format;
	u32 sw_pos;
};

extern const struct snd_soc_component_driver abox2100_pcm_component;
extern const struct snd_soc_dai_ops abox2100_uaif_dai_ops;

int abox2100_pcm_register_ipc(struct abox *abox);
void abox2100_pcm_unregister_ipc(struct abox *abox);
int abox2100_send_config(struct abox *abox, u32 msgtype, u32 param1, u32 param2);
int abox2100_start_dsp(struct abox *abox);
void abox2100_init_hw(struct abox *abox);
void abox2100_unlock_stage2(struct abox *abox);

#endif /* __SND_SOC_EXYNOS2100_ABOX2_H */

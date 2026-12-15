// SPDX-License-Identifier: GPL-2.0-only
/*
 * Core of the ASoC driver of the Samsung Exynos2100 ABOX audio block.
 *
 * The block mixes and routes the audio streams under the control of a
 * firmware that runs on a DSP, which is a remoteproc. The registers of the
 * block set up the units that the firmware does not drive on its own: the
 * clock gating, the banks of the SRAM of the units, the routing and the
 * digital audio interfaces.
 *
 * Adapted from nyl's Exynos2400 driver. Default path is now the
 * firmware-less direct route proven on E990 (pulpoff/linux-r8s):
 * RDMA8 -> SIFS1 -> UAIF2 -> CS35L41 amps (chains 8-11 have no ASRC;
 * RDMA3/SIFS0 is firmware-owned and stalls AP-direct). SBANK values are
 * the raw stock Android idle values.
 */

#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/io.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <soc/samsung/exynos-s2mpu.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/remoteproc.h>

#include "exynos2100-abox2.h"
#include "exynos2100-abox2-reg.h"

/* The amplifiers of the speakers are on UAIF2, the only path that is supported */
static const struct abox_path exynos2100_path = {
	.uaif = 2,
	.rdma = 8,
	.sifs = 1,
};

/* Raw stock SBANK values (Android idle SFR dump) */
static const struct abox_sbank exynos2100_sbanks[] = {
	{ ABOX2100_SPUS_SBANK_MIXP, 0x00802c00 },
	{ ABOX2100_SPUS_SBANK_SIDETONE, 0x00802c80 },
	{ ABOX2100_SPUS_SBANK_STMIX, 0x00802d00 },
	{ ABOX2100_SPUS_SBANK_USG, 0x00802e00 },
	{ ABOX2100_SPUS_SBANK_BQF, 0x00802f00 },
	{ ABOX2100_SPUS_SBANK_DRC, 0x00803000 },
	{ ABOX2100_SPUS_SBANK_DSG, 0x00803100 },
};

static struct snd_soc_dai_driver exynos2100_dais[] = {
	{
		.name = "abox-uaif2",
		.id = 2,
		.playback = {
			.stream_name = "Playback",
			.channels_min = 2,
			.channels_max = 2,
			.rates = SNDRV_PCM_RATE_48000,
			.formats = SNDRV_PCM_FMTBIT_S32_LE,
		},
		.ops = &abox2100_uaif_dai_ops,
	},
	{
		/* Capture: UAIF6 (slave, LIF BCLK) <- DMICs via VTS SLIF,
		 * NSRC1 -> WDMA1. S16/2ch/48k as pulpoff E990. */
		.name = "abox-uaif6",
		.id = 6,
		.capture = {
			.stream_name = "Capture",
			.channels_min = 2,
			.channels_max = 4,
			.rates = SNDRV_PCM_RATE_48000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE,
		},
		.ops = &abox2100_uaif_dai_ops,
	},
};

static const struct abox_variant exynos2100_variant = {
	.path = &exynos2100_path,
	.dai = exynos2100_dais,
	.num_dais = ARRAY_SIZE(exynos2100_dais),
	.uaif_clk = "uaif2",
	.sbanks = exynos2100_sbanks,
	.num_sbanks = ARRAY_SIZE(exynos2100_sbanks),
	.sbank_rdma_val = 0x02001000,	/* stock SBANK_RDMA8 (512B @ 0x1000) */
	.dyn_clock_off = { 0x6, 0x10000000, 0 },
	.qchannel_disable = 0x10,	/* stock idle value at +0x48 */
};

static const struct regmap_range abox_regmap_ranges[] = {
	regmap_reg_range(ABOX2100_SYSPOWER_CTRL, ABOX2100_SYSPOWER_STATUS),
	regmap_reg_range(ABOX2100_DYN_CLOCK_OFF0, ABOX2100_QCHANNEL_DISABLE),
	regmap_reg_range(ABOX2100_ROUTE_CTRL0, ABOX2100_ROUTE_CTRL0),
	regmap_reg_range(0x0200, ABOX2100_SPUS_SBANK_DSG),
	regmap_reg_range(ABOX2100_UAIF_BASE(0), ABOX2100_UAIF_BASE(6) + 0x1f),
	regmap_reg_range(ABOX2100_RDMA_BASE(0), ABOX2100_RDMA_BASE(12) + ABOX2100_RDMA_STATUS_ADD),
	regmap_reg_range(ABOX2100_WDMA_BASE(0), ABOX2100_WDMA_BASE(7) + ABOX2100_RDMA_STATUS_ADD),
	regmap_reg_range(ABOX2100_ROUTE_CTRL3, ABOX2100_ROUTE_CTRL3 + 8),
	regmap_reg_range(ABOX2100_SPUM_CTRL_FC0, ABOX2100_SPUM_SBANK_ASRC(7) + 0x80),
	regmap_reg_range(ABOX2100_SPUM_ASRC_BASE, ABOX2100_SPUM_ASRC_BASE + 0x428),
};
static const struct regmap_access_table abox_regmap_table = {
	.yes_ranges = abox_regmap_ranges,
	.n_yes_ranges = ARRAY_SIZE(abox_regmap_ranges),
};

static const struct regmap_config abox_regmap_config = {
	.reg_bits = 32,
	.val_bits = 32,
	.reg_stride = 4,
	.max_register = 0x4500,
	.rd_table = &abox_regmap_table,
	.wr_table = &abox_regmap_table,
	.volatile_table = &abox_regmap_table,
	.cache_type = REGCACHE_NONE,
	.fast_io = true,	/* direct-mode period timer runs in hrtimer ctx */
};

int abox2100_send_config(struct abox *abox, u32 msgtype, u32 param1, u32 param2)
{
	struct abox_ipc_msg msg = {
		.ipcid = ABOX_IPC_ABOX_CONFIG,
	};

	if (!abox->rproc || abox->use_direct_rdma)
		return 0;

	msg.system.msgtype = msgtype;
	msg.system.param1 = param1;
	msg.system.param2 = param2;

	return abox_ipc_send(abox->rproc, &msg, sizeof(msg));
}

void abox2100_init_hw(struct abox *abox)
{
	const struct abox_variant *variant = abox->variant;
	const struct abox_path *path = abox->path;
	int i;

	if (abox->hw_init)
		return;

	/* Block power + pad retention release (vendor abox_enable order;
	 * bypass-proven on E2100). SYSPOWER is the ABOX "DRAM on" bit. */
	regmap_update_bits(abox->regmap, ABOX2100_SYSPOWER_CTRL, 1, 1);

	regmap_write(abox->regmap, ABOX2100_DYN_CLOCK_OFF0, variant->dyn_clock_off[0]);
	regmap_write(abox->regmap, ABOX2100_DYN_CLOCK_OFF1, variant->dyn_clock_off[1]);
	regmap_write(abox->regmap, ABOX2100_DYN_CLOCK_OFF2, variant->dyn_clock_off[2]);
	regmap_write(abox->regmap, ABOX2100_QCHANNEL_DISABLE, variant->qchannel_disable);

	regmap_write(abox->regmap, ABOX2100_SPUS_SBANK_RDMA(path->rdma),
		     variant->sbank_rdma_val);
	for (i = 0; i < variant->num_sbanks; i++)
		regmap_write(abox->regmap, variant->sbanks[i].reg,
			     variant->sbanks[i].val);

	/* RDMA -> SIFS -> UAIF. Clear the ASRC bit too: direct chains must
	 * not enter an ASRC (RDMA8 stock lane has ASRC=0). */
	regmap_update_bits(abox->regmap, ABOX2100_SPUS_CTRL_FC(path->rdma),
			   ABOX2100_FC_CHAIN_MASK(path->rdma) |
			   BIT(ABOX2100_FC_SHIFT(path->rdma)),
			   ABOX2100_FC_OUT_SIFS(path->sifs) << ABOX2100_FC_SHIFT(path->rdma));
	if (path->sifs > 0)
		regmap_update_bits(abox->regmap,
				   ABOX2100_SPUS_CTRL_SIFS_SEL(path->sifs),
				   0xf << ABOX2100_SIFS_SEL_SHIFT(path->sifs),
				   path->rdma << ABOX2100_SIFS_SEL_SHIFT(path->sifs));
	regmap_update_bits(abox->regmap, ABOX2100_ROUTE_CTRL0,
			   ABOX2100_ROUTE_UAIF_SPK_MASK(path->uaif),
			   ABOX2100_ROUTE_UAIF_SPK_SIFS(path->sifs) << (8 * path->uaif));

	regmap_write(abox->regmap, ABOX2100_SPUS_CTRL_SIFS_CNT(path->sifs), 0);
	abox->hw_init = true;
}

/*
 * Unlock AUD stage-2 access via the signed-firmware transaction
 * (VERIFY copies calliope_sram.bin to SRAM+0 and HVC-verifies it,
 * then REQUEST_FW_STAGE2_AP programs the EL2 stage-2 PT). Without
 * this, AUD DMA (RDMA reads) is silently denied at S2MPU on a
 * mainline (LK) boot: stream runs, data reads as zeros, amps clock
 * but stay silent. Verified on hardware 2026-12-14 (verify -> 0x0,
 * REQUEST -> 0x0, tone became audible). Once per boot.
 */
static bool abox_stage2_done;

void abox2100_unlock_stage2(struct abox *abox)
{
	const struct firmware *fw;
	void __iomem *sram;
	u64 ret;

	if (abox_stage2_done)
		return;
	abox_stage2_done = true;

	ret = request_firmware_direct(&fw, "calliope_sram.bin", abox->dev);
	if (ret) {
		dev_warn(abox->dev, "stage2 unlock: fw load failed %d\n", (int)ret);
		return;
	}
	sram = ioremap(0x18e00000, SZ_256K);
	if (!sram) {
		release_firmware(fw);
		return;
	}
	memcpy_toio(sram, fw->data, fw->size);
	iounmap(sram);

	ret = exynos_verify_subsystem_fw("AUD", 0, 0x18e00000, fw->size,
					 0x20000);
	release_firmware(fw);
	if (ret) {
		dev_warn(abox->dev, "stage2 unlock: verify failed %#llx\n", ret);
		return;
	}
	ret = exynos_request_fw_stage2_ap("AUD");
	if (ret)
		dev_warn(abox->dev, "stage2 unlock: request failed %#llx\n", ret);
	else
		dev_info(abox->dev, "AUD stage-2 unlocked\n");
}

int abox2100_start_dsp(struct abox *abox)
{
	int ret;

	if (abox->booted)
		return 0;

	abox2100_unlock_stage2(abox);

	ret = rproc_boot(abox->rproc);
	if (ret)
		return ret;

	abox->booted = true;
	abox2100_init_hw(abox);

	/* Meaning of the message as in the downstream driver, the effect is not known */
	return abox_ipc_send(abox->rproc, &(struct abox_ipc_msg) {
		.ipcid = ABOX_IPC_SYSTEM,
		.system = { .msgtype = ABOX_SYSTEM_RECOVERY_ACTIVE, .param1 = 1 },
	}, sizeof(struct abox_ipc_msg));
}

static void abox_put_rproc(void *data)
{
	struct abox *abox = data;

	if (!abox->rproc)
		return;
	abox2100_pcm_unregister_ipc(abox);
	if (abox->booted)
		rproc_shutdown(abox->rproc);
	rproc_put(abox->rproc);
}

static int abox_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *rproc_np;
	struct abox *abox;
	void __iomem *base;
	int ret;

	abox = devm_kzalloc(dev, sizeof(*abox), GFP_KERNEL);
	if (!abox)
		return -ENOMEM;

	abox->dev = dev;
	/* RDMA buffer registers are 32-bit and the direct path uses the PA
	 * as the DMA address, so allocations must stay below 4 GiB. */
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	abox->variant = of_device_get_match_data(dev);
	abox->path = abox->variant->path;
	spin_lock_init(&abox->lock);
	INIT_DELAYED_WORK(&abox->capture_start_work, NULL);

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);

	/* CMU_AUD for UAIF mux/divider programming (shared, plain ioremap) */
	abox->cmu = devm_ioremap(dev, 0x18c00000, 0x4000);
	if (!abox->cmu)
		return -ENOMEM;

	abox->regmap = devm_regmap_init_mmio(dev, base, &abox_regmap_config);
	if (IS_ERR(abox->regmap))
		return PTR_ERR(abox->regmap);

	abox->cnt = devm_clk_get_enabled(dev, "cnt");
	if (IS_ERR(abox->cnt))
		return dev_err_probe(dev, PTR_ERR(abox->cnt), "failed to get the counter clock\n");

	abox->bclk = devm_clk_get(dev, abox->variant->uaif_clk);
	if (IS_ERR(abox->bclk))
		return dev_err_probe(dev, PTR_ERR(abox->bclk), "failed to get the UAIF clock\n");

	/* Release ABOX pad retention (PMU +0x18a0 bit11, vendor order).
	 * Best-effort: LK leaves it released in the normal boot flow. */
	{
		struct regmap *pmu = syscon_regmap_lookup_by_phandle(
			dev->of_node, "samsung,pmu-syscon");

		if (!IS_ERR(pmu))
			regmap_update_bits(pmu, 0x18a0, 0x800, 0x800);
	}

	rproc_np = of_parse_phandle(dev->of_node, "samsung,rproc", 0);
	if (rproc_np) {
		abox->rproc = rproc_get_by_phandle(rproc_np->phandle);
		of_node_put(rproc_np);
	}
	if (!abox->rproc) {
		/* No remoteproc (module not loaded): direct mode only. */
		dev_info(dev, "no DSP remoteproc: direct RDMA mode only\n");
		abox->use_direct_rdma = true;
	}

	platform_set_drvdata(pdev, abox);

	if (abox->rproc) {
		ret = abox2100_pcm_register_ipc(abox);
		if (ret) {
			rproc_put(abox->rproc);
			return ret;
		}
	}

	ret = devm_add_action_or_reset(dev, abox_put_rproc, abox);
	if (ret)
		return ret;

	return devm_snd_soc_register_component(dev, &abox2100_pcm_component, abox->variant->dai, abox->variant->num_dais);
}

static const struct of_device_id abox_of_match[] = {
	{ .compatible = "samsung,exynos2100-abox-audio", .data = &exynos2100_variant },
	{ }
};
MODULE_DEVICE_TABLE(of, abox_of_match);

static struct platform_driver abox_driver = {
	.probe = abox_probe,
	.driver = {
		.name = "exynos2100-abox2",
		.of_match_table = abox_of_match,
	},
};
module_platform_driver(abox_driver);

MODULE_AUTHOR("t2s contributors");
MODULE_DESCRIPTION("Samsung Exynos2100 ABOX audio driver");
MODULE_LICENSE("GPL");

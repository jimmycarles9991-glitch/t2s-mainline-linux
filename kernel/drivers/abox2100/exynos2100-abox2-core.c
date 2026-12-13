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
 * Adapted from nyl's Exynos2400 driver. Speaker path on E2100 (stock):
 * RDMA3 -> SIFS0 -> UAIF2 -> CS35L41 amps. SBANK values are the raw stock
 * Android idle values.
 */

#include <linux/bitfield.h>
#include <linux/clk.h>
#include <linux/dma-mapping.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/remoteproc.h>

#include "exynos2100-abox2.h"
#include "exynos2100-abox2-reg.h"

/* The amplifiers of the speakers are on UAIF2, the only path that is supported */
static const struct abox_path exynos2100_path = {
	.uaif = 2,
	.rdma = 3,
	.sifs = 0,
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

static struct snd_soc_dai_driver exynos2100_dai = {
	.name = "abox-uaif2",
	.id = 2,
	.playback = {
		.stream_name = "Playback",
		.channels_min = 2,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &abox2100_uaif_dai_ops,
};

static const struct abox_variant exynos2100_variant = {
	.path = &exynos2100_path,
	.dai = &exynos2100_dai,
	.uaif_clk = "uaif2",
	.sbanks = exynos2100_sbanks,
	.num_sbanks = ARRAY_SIZE(exynos2100_sbanks),
	.sbank_rdma_val = 0x00800600,	/* stock SBANK_RDMA3 */
	.dyn_clock_off = { 0x6, 0x10000000, 0 },
	.qchannel_disable = 0x10,	/* stock idle value at +0x48 */
};

static const struct regmap_range abox_regmap_ranges[] = {
	regmap_reg_range(ABOX2100_DYN_CLOCK_OFF0, ABOX2100_QCHANNEL_DISABLE),
	regmap_reg_range(ABOX2100_ROUTE_CTRL0, ABOX2100_ROUTE_CTRL0),
	regmap_reg_range(0x0200, ABOX2100_SPUS_SBANK_DSG),
	regmap_reg_range(ABOX2100_UAIF_BASE(0), ABOX2100_UAIF_BASE(6) + 0x1f),
	regmap_reg_range(ABOX2100_RDMA_BASE(0), ABOX2100_RDMA_BASE(12) + ABOX2100_RDMA_STATUS_ADD),
};
static const struct regmap_access_table abox_regmap_table = {
	.yes_ranges = abox_regmap_ranges,
	.n_yes_ranges = ARRAY_SIZE(abox_regmap_ranges),
};

static const struct regmap_config abox_regmap_config = {
	.reg_bits = 32,
	.val_bits = 32,
	.reg_stride = 4,
	.max_register = 0x3000,
	.rd_table = &abox_regmap_table,
	.wr_table = &abox_regmap_table,
	.volatile_table = &abox_regmap_table,
	.cache_type = REGCACHE_NONE,
};

int abox2100_send_config(struct abox *abox, u32 msgtype, u32 param1, u32 param2)
{
	struct abox_ipc_msg msg = {
		.ipcid = ABOX_IPC_ABOX_CONFIG,
	};

	msg.system.msgtype = msgtype;
	msg.system.param1 = param1;
	msg.system.param2 = param2;

	return abox_ipc_send(abox->rproc, &msg, sizeof(msg));
}

static void abox_init_hw(struct abox *abox)
{
	const struct abox_variant *variant = abox->variant;
	const struct abox_path *path = abox->path;
	int i;

	regmap_write(abox->regmap, ABOX2100_DYN_CLOCK_OFF0, variant->dyn_clock_off[0]);
	regmap_write(abox->regmap, ABOX2100_DYN_CLOCK_OFF1, variant->dyn_clock_off[1]);
	regmap_write(abox->regmap, ABOX2100_DYN_CLOCK_OFF2, variant->dyn_clock_off[2]);
	regmap_write(abox->regmap, ABOX2100_QCHANNEL_DISABLE, variant->qchannel_disable);

	regmap_write(abox->regmap, ABOX2100_SPUS_SBANK_RDMA(path->rdma),
		     variant->sbank_rdma_val);
	for (i = 0; i < variant->num_sbanks; i++)
		regmap_write(abox->regmap, variant->sbanks[i].reg,
			     variant->sbanks[i].val);

	/* RDMA -> SIFS -> UAIF (stock FC lane value for RDMA3 -> SIFS0) */
	regmap_update_bits(abox->regmap, ABOX2100_SPUS_CTRL_FC(path->rdma),
			   ABOX2100_FC_CHAIN_MASK(path->rdma),
			   ABOX2100_FC_OUT_SIFS0 << ABOX2100_FC_SHIFT(path->rdma));
	regmap_update_bits(abox->regmap, ABOX2100_ROUTE_CTRL0,
			   ABOX2100_ROUTE_UAIF_SPK_MASK(path->uaif),
			   ABOX2100_ROUTE_UAIF_SPK_SIFS(path->sifs) << (8 * path->uaif));

	regmap_write(abox->regmap, ABOX2100_SPUS_CTRL_SIFS_CNT0, 0);
}

int abox2100_start_dsp(struct abox *abox)
{
	int ret;

	if (abox->booted)
		return 0;

	ret = rproc_boot(abox->rproc);
	if (ret)
		return ret;

	abox->booted = true;
	abox_init_hw(abox);

	/* Meaning of the message as in the downstream driver, the effect is not known */
	return abox_ipc_send(abox->rproc, &(struct abox_ipc_msg) {
		.ipcid = ABOX_IPC_SYSTEM,
		.system = { .msgtype = ABOX_SYSTEM_RECOVERY_ACTIVE, .param1 = 1 },
	}, sizeof(struct abox_ipc_msg));
}

static void abox_put_rproc(void *data)
{
	struct abox *abox = data;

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
	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(36));
	if (ret)
		return ret;

	abox->variant = of_device_get_match_data(dev);
	abox->path = abox->variant->path;
	spin_lock_init(&abox->lock);

	base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(base))
		return PTR_ERR(base);

	abox->regmap = devm_regmap_init_mmio(dev, base, &abox_regmap_config);
	if (IS_ERR(abox->regmap))
		return PTR_ERR(abox->regmap);

	abox->cnt = devm_clk_get_enabled(dev, "cnt");
	if (IS_ERR(abox->cnt))
		return dev_err_probe(dev, PTR_ERR(abox->cnt), "failed to get the counter clock\n");

	abox->bclk = devm_clk_get(dev, abox->variant->uaif_clk);
	if (IS_ERR(abox->bclk))
		return dev_err_probe(dev, PTR_ERR(abox->bclk), "failed to get the UAIF clock\n");

	rproc_np = of_parse_phandle(dev->of_node, "samsung,rproc", 0);
	if (!rproc_np)
		return dev_err_probe(dev, -EINVAL, "no samsung,rproc\n");
	abox->rproc = rproc_get_by_phandle(rproc_np->phandle);
	of_node_put(rproc_np);
	if (!abox->rproc)
		return dev_err_probe(dev, -EPROBE_DEFER, "the DSP is not ready\n");

	platform_set_drvdata(pdev, abox);

	ret = abox2100_pcm_register_ipc(abox);
	if (ret) {
		rproc_put(abox->rproc);
		return ret;
	}

	ret = devm_add_action_or_reset(dev, abox_put_rproc, abox);
	if (ret)
		return ret;

	return devm_snd_soc_register_component(dev, &abox2100_pcm_component, abox->variant->dai, 1);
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

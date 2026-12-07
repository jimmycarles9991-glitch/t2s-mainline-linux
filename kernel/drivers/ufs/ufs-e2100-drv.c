// SPDX-License-Identifier: GPL-2.0
/*
 * Exynos2100 (S21 / SM-G99xB) UFS host - first-light port.
 *
 * Ported from the Samsung vendor 4.19 driver (kernel/drivers/scsi/ufs/ufs-exynos.c)
 * onto the mainline ufshcd variant-ops interface. The PHY/UniPro tuning is the
 * vendor CAL (ufs-cal-if.c + ufs-cal-2100.h), used unchanged.
 *
 * Deliberately NOT ported yet: hibernate/runtime-PM hooks, clock gating caps,
 * perf framework, pm-qos, sysfs/debug, SEC write-booster, HCI error-enable
 * writes, DT pinctrl/regulator handling (bootloader state is relied on).
 *
 * Lines marked ASSUMPTION are guesses that were not visible in the pasted
 * vendor source; each one is listed in the hand-off notes.
 */

#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <ufs/ufs.h>
#include <ufs/ufshcd.h>
#include <ufs/ufshci.h>
#include <ufs/unipro.h>
#include "ufshcd-pltfrm.h"

/* Vendor headers last: ufs-cal-if.h redefines BIT() and NULL (as the vendor tree does). */
#include "ufs-vs-mmio.h"
#include "ufs-vs-regs.h"
#include "ufs-cal-if.h"

#define E2100_SMC_FMP_SECURITY	0xC2001810UL
#define E2100_SMC_SMU		0xC2001850UL
#define E2100_CFG_DESCTYPE_3	0x3UL
#define E2100_SMU_INIT		0x0UL

/* Vendor sets sg_entry_size = sizeof(struct fmp_table_setting) = 32 dwords with FMP built in. */
#define E2100_SG_ENTRY_SIZE	128

struct e2100_ext {
	u32 offset;
	u32 mask;
	u32 val;
};

struct e2100_ufs {
	struct device *dev;
	struct ufs_hba *hba;
	struct ufs_vs_handle handle;
	struct ufs_cal_param cal;
	struct uic_pwr_mode act_pmd;

	struct regmap *pmu;
	struct regmap *sysreg;
	struct e2100_ext iocc;		/* sysreg (HSI1_UFS) */
	struct e2100_ext phy_iso;	/* PMU */
	struct e2100_ext tcxo;		/* PMU, value is shifted <<3 as in the vendor driver */

	u32 mclk_rate;
	u8 dt_lane;
	u8 dt_gear;
};

static void e2100_udelay(u32 us)
{
	udelay(us);
}

static int e2100_parse_ext(struct device *dev, const char *name, struct e2100_ext *x)
{
	struct device_node *np = of_get_child_by_name(dev->of_node, name);
	int ret;

	if (!np) {
		dev_err(dev, "missing DT child node '%s'\n", name);
		return -EINVAL;
	}
	ret = of_property_read_u32(np, "offset", &x->offset);
	if (!ret)
		ret = of_property_read_u32(np, "mask", &x->mask);
	if (!ret)
		ret = of_property_read_u32(np, "val", &x->val);
	of_node_put(np);
	if (ret)
		dev_err(dev, "bad offset/mask/val in '%s'\n", name);
	else
		dev_info(dev, "%s: offset 0x%x mask 0x%x val 0x%x\n",
			 name, x->offset, x->mask, x->val);
	return ret;
}

/* ---- vendor helpers, same register sequence as ufs-exynos.c ---------------- */

static void e2100_ctrl_clk_stop_en(struct e2100_ufs *ufs, bool en)
{
	u32 reg = hci_readl(&ufs->handle, HCI_FORCE_HCS);

	hci_writel(&ufs->handle, en ? reg | CLK_STOP_CTRL_EN_ALL
				    : reg & ~CLK_STOP_CTRL_EN_ALL, HCI_FORCE_HCS);
}

static void e2100_gate_clk(struct e2100_ufs *ufs, bool en)
{
	u32 reg = hci_readl(&ufs->handle, HCI_CLKSTOP_CTRL);

	hci_writel(&ufs->handle, en ? reg | CLK_STOP_ALL
				    : reg & ~CLK_STOP_ALL, HCI_CLKSTOP_CTRL);
}

static void e2100_config_host(struct e2100_ufs *ufs)
{
	struct ufs_vs_handle *h = &ufs->handle;
	u32 reg;

	/* auto core-clock stop off */
	reg = hci_readl(h, HCI_FORCE_HCS);
	hci_writel(h, reg & ~HCI_CORECLK_STOP_EN, HCI_FORCE_HCS);

	/* interrupt-aggregation timer base */
	reg = hci_readl(h, HCI_UFSHCI_V2P1_CTRL);
	hci_writel(h, reg | IA_TICK_SEL, HCI_UFSHCI_V2P1_CTRL);
	hci_writel(h, (ufs->mclk_rate / 1000000) & CNT_VAL_1US_MASK, HCI_1US_TO_CNT_VAL);

	hci_writel(h, 0xA, HCI_DATA_REORDER);
	hci_writel(h, PRDT_PREFECT_EN | PRDT_SET_SIZE(12), HCI_TXPRDT_ENTRY_SIZE);
	hci_writel(h, PRDT_SET_SIZE(12), HCI_RXPRDT_ENTRY_SIZE);
	hci_writel(h, 0xFFFFFFFF, HCI_UTRL_NEXUS_TYPE);
	hci_writel(h, 0xFFFFFFFF, HCI_UTMRL_NEXUS_TYPE);
	hci_writel(h, WLU_EN | BURST_LEN(3), HCI_AXIDMA_RWDATA_BURST_LEN);

	reg = hci_readl(h, HCI_IOP_ACG_DISABLE);
	hci_writel(h, reg & ~HCI_IOP_ACG_DISABLE_EN, HCI_IOP_ACG_DISABLE);

	unipro_writel(h, DBG_SUITE1_ENABLE, UNIP_PA_DBG_OPTION_SUITE_1);
	unipro_writel(h, DBG_SUITE2_ENABLE, UNIP_PA_DBG_OPTION_SUITE_2);
}

static void e2100_init_host(struct e2100_ufs *ufs)
{
	unsigned long timeout = jiffies + msecs_to_jiffies(1);

	hci_writel(&ufs->handle, UFS_SW_RST_MASK, HCI_SW_RST);
	do {
		if (!(hci_readl(&ufs->handle, HCI_SW_RST) & UFS_SW_RST_MASK)) {
			e2100_config_host(ufs);
			return;
		}
	} while (time_before(jiffies, timeout));

	dev_err(ufs->dev, "timeout on host sw-reset\n");
}

/* ---- variant ops ----------------------------------------------------------- */

static int e2100_hce_enable_notify(struct ufs_hba *hba, enum ufs_notify_change_status status)
{
	struct e2100_ufs *ufs = ufshcd_get_variant(hba);

	switch (status) {
	case PRE_CHANGE:
		dev_info(ufs->dev, "hce PRE: host sw reset + config_host + device reset\n");
		e2100_init_host(ufs);
		hci_writel(&ufs->handle, 0, HCI_GPIO_OUT);
		udelay(5);
		hci_writel(&ufs->handle, 1, HCI_GPIO_OUT);
		break;
	case POST_CHANGE:
		dev_info(ufs->dev, "hce POST: clock-stop ctrl on, gates open\n");
		e2100_ctrl_clk_stop_en(ufs, true);
		e2100_gate_clk(ufs, false);
		break;
	}
	return 0;
}

static int e2100_link_startup_notify(struct ufs_hba *hba, enum ufs_notify_change_status status)
{
	struct e2100_ufs *ufs = ufshcd_get_variant(hba);
	struct ufs_cal_param *p = &ufs->cal;
	enum ufs_cal_errno ret;

	switch (status) {
	case PRE_CHANGE:
		p->mclk_rate = ufs->mclk_rate;
		p->available_lane = ufs->dt_lane;	/* ASSUMPTION: vendor reads available lanes from UniPro */
		ret = ufs_cal_pre_link(p);
		dev_info(ufs->dev, "cal pre_link -> %d\n", ret);
		break;
	case POST_CHANGE:
		p->connected_tx_lane = unipro_readl(&ufs->handle, UNIP_PA_CONNECTEDTXDATALENS);
		p->connected_rx_lane = unipro_readl(&ufs->handle, UNIP_PA_CONNECTEDRXDATALENS);
		p->max_gear = ufs->dt_gear;		/* ASSUMPTION: vendor updates from device caps */
		ret = ufs_cal_post_link(p);
		dev_info(ufs->dev, "cal post_link -> %d (conn tx %u rx %u)\n",
			 ret, p->connected_tx_lane, p->connected_rx_lane);
		break;
	default:
		return 0;
	}
	return ret == UFS_CAL_NO_ERROR ? 0 : -EIO;
}

static int e2100_pwr_change_notify(struct ufs_hba *hba, enum ufs_notify_change_status status,
				   struct ufs_pa_layer_attr *pwr)
{
	struct e2100_ufs *ufs = ufshcd_get_variant(hba);
	struct ufs_cal_param *p = &ufs->cal;
	enum ufs_cal_errno ret;
	u8 gear, lane;

	switch (status) {
	case PRE_CHANGE:
		/* ASSUMPTION: vendor init_pmc_req clamps to DT gear/lane, HS-B, FAST mode */
		gear = min_t(u8, pwr->gear_rx, ufs->dt_gear);
		lane = min_t(u8, pwr->lane_rx, ufs->dt_lane);
		pwr->gear_rx = pwr->gear_tx = gear;
		pwr->lane_rx = pwr->lane_tx = lane;
		pwr->pwr_rx = pwr->pwr_tx = FAST_MODE;
		pwr->hs_rate = PA_HS_MODE_B;

		ufs->act_pmd.gear = gear;
		ufs->act_pmd.lane = lane;
		ufs->act_pmd.mode = FAST_MODE;
		ufs->act_pmd.hs_series = PA_HS_MODE_B;
		p->pmd = &ufs->act_pmd;
		ret = ufs_cal_pre_pmc(p);
		dev_info(ufs->dev, "cal pre_pmc -> %d (G%u L%u)\n", ret, gear, lane);
		break;
	case POST_CHANGE:
		p->active_tx_lane = pwr->lane_tx;
		p->active_rx_lane = pwr->lane_rx;
		ret = ufs_cal_post_pmc(p);
		dev_info(ufs->dev, "cal post_pmc -> %d\n", ret);
		break;
	default:
		return 0;
	}
	return ret == UFS_CAL_NO_ERROR ? 0 : -EIO;
}

static int e2100_init(struct ufs_hba *hba)
{
	ufshcd_set_sg_entry_size(hba, E2100_SG_ENTRY_SIZE);
	hba->host->max_segment_size = 4096; /* mainline ufs-exynos: DATA_UNIT_SIZE, matches PRDT_SET_SIZE(12) */
	static const char * const names[] = { "hci", "unipro", "ufsp", "pma", "cport" };
	struct device *dev = hba->dev;
	struct platform_device *pdev = to_platform_device(dev);
	struct device_node *np = dev->of_node;
	struct arm_smccc_res res;
	struct e2100_ufs *ufs;
	void __iomem *r;
	void **dst[ARRAY_SIZE(names)];
	u8 evt = 1;
	u32 board = BRD_UNIV;	/* ASSUMPTION: vendor sets board/tbl from somewhere unseen */
	u32 tbl = 0;
	int i, ret;

	ufs = devm_kzalloc(dev, sizeof(*ufs), GFP_KERNEL);
	if (!ufs)
		return -ENOMEM;
	ufs->dev = dev;
	ufs->hba = hba;

	ufs->handle.std = (void __force *)hba->mmio_base;
	ufs->handle.udelay = e2100_udelay;
	dst[0] = &ufs->handle.hci;
	dst[1] = &ufs->handle.unipro;
	dst[2] = &ufs->handle.ufsp;
	dst[3] = &ufs->handle.pma;
	dst[4] = &ufs->handle.cport;
	for (i = 0; i < ARRAY_SIZE(names); i++) {
		r = devm_platform_ioremap_resource_byname(pdev, names[i]);
		if (IS_ERR(r)) {
			dev_err(dev, "ioremap of reg '%s' failed\n", names[i]);
			return PTR_ERR(r);
		}
		*dst[i] = (void __force *)r;
		dev_info(dev, "reg %-6s -> %p\n", names[i], r);
	}

	ufs->pmu = syscon_regmap_lookup_by_phandle(np, "samsung,pmu-phandle");
	if (IS_ERR(ufs->pmu))
		return dev_err_probe(dev, PTR_ERR(ufs->pmu), "samsung,pmu-phandle\n");
	ufs->sysreg = syscon_regmap_lookup_by_phandle(np, "samsung,sysreg-phandle");
	if (IS_ERR(ufs->sysreg))
		return dev_err_probe(dev, PTR_ERR(ufs->sysreg), "samsung,sysreg-phandle\n");

	ret = e2100_parse_ext(dev, "ufs-phy-iso", &ufs->phy_iso);
	if (!ret)
		ret = e2100_parse_ext(dev, "ufs-iocc", &ufs->iocc);
	if (!ret)
		ret = e2100_parse_ext(dev, "phy-tcxo-con", &ufs->tcxo);
	if (ret)
		return ret;

	if (of_property_read_u32(np, "samsung,unipro-mclk-hz", &ufs->mclk_rate) || !ufs->mclk_rate) {
		/* ASSUMPTION: the bootloader left HCI_1US_TO_CNT_VAL = mclk in MHz */
		ufs->mclk_rate = (hci_readl(&ufs->handle, HCI_1US_TO_CNT_VAL) & CNT_VAL_1US_MASK) * 1000000;
		dev_warn(dev, "no samsung,unipro-mclk-hz; bootloader 1US_TO_CNT_VAL gives %u Hz\n", ufs->mclk_rate);
		if (!ufs->mclk_rate)
			return dev_err_probe(dev, -EINVAL, "unipro mclk rate unknown\n");
	}
	if (of_property_read_u8(np, "ufs,pmd-attr-lane", &ufs->dt_lane))
		ufs->dt_lane = 1;
	if (of_property_read_u8(np, "ufs,pmd-attr-gear", &ufs->dt_gear))
		ufs->dt_gear = 1;
	of_property_read_u8(np, "evt-ver", &evt);
	of_property_read_u32(np, "samsung,cal-board", &board);
	of_property_read_u32(np, "samsung,cal-tbl", &tbl);

	/* externals: PHY isolation bypass, IOCC, TCXO (same as config_externals) */
	regmap_update_bits(ufs->pmu, ufs->phy_iso.offset, ufs->phy_iso.mask, ufs->phy_iso.val);
	regmap_update_bits(ufs->sysreg, ufs->iocc.offset, ufs->iocc.mask,
			   of_property_read_bool(np, "dma-coherent") ? ufs->iocc.val : 0);
	regmap_update_bits(ufs->pmu, ufs->tcxo.offset, ufs->tcxo.mask, ufs->tcxo.val << 3);

	/* FMP security + SMU init, same SMCs the vendor exynos_fmp_sec_cfg() issues */
	arm_smccc_smc(E2100_SMC_FMP_SECURITY, 0, 0, E2100_CFG_DESCTYPE_3, 0, 0, 0, 0, &res);
	dev_info(dev, "smc FMP_SECURITY -> %lx\n", res.a0);
	arm_smccc_smc(E2100_SMC_SMU, E2100_SMU_INIT, 0, 0, 0, 0, 0, 0, &res);
	dev_info(dev, "smc SMU_INIT -> %lx\n", res.a0);

	hba->quirks |= UFSHCD_QUIRK_PRDT_BYTE_GRAN | UFSHCI_QUIRK_SKIP_RESET_INTR_AGGR | UFSHCI_QUIRK_BROKEN_REQ_LIST_CLR;
	hba->quirks |= UFSHCD_QUIRK_BROKEN_OCS_FATAL_ERROR; /* Exynos HCI: OCS=7 on CHECK CONDITION */
	/* TODO: copy the rest of hba->quirks from vendor ufs-exynos.c:500 */

	ufs->cal.handle = &ufs->handle;
	ufs->cal.mclk_rate = ufs->mclk_rate;
	ufs->cal.evt_ver = evt;
	ufs->cal.board = board;
	ufs->cal.tbl = tbl;
	ufs->cal.max_gear = ufs->dt_gear;
	ufs->cal.pmd = &ufs->act_pmd;
	ret = ufs_cal_init(&ufs->cal, HOST_EMBD);
	if (ret != UFS_CAL_NO_ERROR) {
		dev_err(dev, "ufs_cal_init -> %d\n", ret);
		return -EIO;
	}

	ufshcd_set_variant(hba, ufs);
	dev_info(dev, "exynos2100 ufs host initialised (mclk %u Hz, G%u L%u, evt %u)\n",
		 ufs->mclk_rate, ufs->dt_gear, ufs->dt_lane, evt);
	return 0;
}

/* Vendor setup_xfer_req/setup_task_mgmt: per-tag nexus type bit (set = SCSI cmd, clear = devman/query). */
static void e2100_setup_xfer_req(struct ufs_hba *hba, int tag, bool is_scsi)
{
	struct e2100_ufs *ufs = ufshcd_get_variant(hba);
	u32 type = hci_readl(&ufs->handle, HCI_UTRL_NEXUS_TYPE);

	if (is_scsi)
		type |= BIT(tag);
	else
		type &= ~BIT(tag);
	hci_writel(&ufs->handle, type, HCI_UTRL_NEXUS_TYPE);
}

static void e2100_setup_task_mgmt(struct ufs_hba *hba, int tag, u8 tm_func)
{
	struct e2100_ufs *ufs = ufshcd_get_variant(hba);
	u32 type = hci_readl(&ufs->handle, HCI_UTMRL_NEXUS_TYPE);

	switch (tm_func) {
	case UFS_ABORT_TASK:
	case UFS_QUERY_TASK:
		type |= BIT(tag);
		break;
	case UFS_ABORT_TASK_SET:
	case UFS_CLEAR_TASK_SET:
	case UFS_LOGICAL_RESET:
	case UFS_QUERY_TASK_SET:
		type &= ~BIT(tag);
		break;
	}
	hci_writel(&ufs->handle, type, HCI_UTMRL_NEXUS_TYPE);
}

/* Dump the vendor HCI block (0x00..0xfc) next to the core's host_regs print. */
static void e2100_dbg_register_dump(struct ufs_hba *hba)
{
	struct e2100_ufs *ufs = ufshcd_get_variant(hba);
	u32 o;

	for (o = 0; o < 0x100; o += 16)
		dev_err(hba->dev, "vs_hci %03x: %08x %08x %08x %08x\n", o,
			hci_readl(&ufs->handle, o), hci_readl(&ufs->handle, o + 4),
			hci_readl(&ufs->handle, o + 8), hci_readl(&ufs->handle, o + 12));
}

static const struct ufs_hba_variant_ops e2100_ufs_ops = {
	.name			= "exynos2100",
	.init			= e2100_init,
	.hce_enable_notify	= e2100_hce_enable_notify,
	.link_startup_notify	= e2100_link_startup_notify,
	.pwr_change_notify	= e2100_pwr_change_notify,
	.setup_xfer_req = e2100_setup_xfer_req,
	.setup_task_mgmt = e2100_setup_task_mgmt,
	.dbg_register_dump = e2100_dbg_register_dump,
};

static int e2100_probe(struct platform_device *pdev)
{
	return ufshcd_pltfrm_init(pdev, &e2100_ufs_ops);
}

static void e2100_remove(struct platform_device *pdev)
{
	ufshcd_pltfrm_remove(pdev);
}

static const struct of_device_id e2100_of_match[] = {
	{ .compatible = "samsung,exynos2100-ufs" },
	{ }
};
MODULE_DEVICE_TABLE(of, e2100_of_match);

static struct platform_driver e2100_ufs_driver = {
	.probe	= e2100_probe,
	.remove	= e2100_remove,
	.driver	= {
		.name		= "exynos2100-ufshc",
		.of_match_table	= e2100_of_match,
	},
};
module_platform_driver(e2100_ufs_driver);

MODULE_DESCRIPTION("Exynos2100 UFS host controller (vendor CAL port)");
MODULE_LICENSE("GPL");

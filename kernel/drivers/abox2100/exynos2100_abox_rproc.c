// SPDX-License-Identifier: GPL-2.0
/*
 * Remote processor driver for the Samsung Exynos2100 ABOX audio DSP.
 *
 * Adapted from nyl's Exynos2400 driver (github.com/nyl/exynos2400-mainline,
 * exynos2400-next): same Calliope IPC protocol, E2100-specific PMU core
 * registers, two-core firmware layout (stock DT offsets), IPC ring areas
 * from the stock DT (tx 0x850000 / rx 0x868000), and SysMMU buffer mapping
 * through the mainline exynos-iommu API (the AUD SysMMU is reachable
 * through the IOMMU framework on E2100, unlike on E2400).
 */

#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iommu.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mfd/syscon.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>
#include <linux/sched/clock.h>
#include <linux/remoteproc.h>
#include <linux/remoteproc/exynos2100_abox.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <soc/samsung/exynos-smc.h>

#include "remoteproc_internal.h"

static bool abox_no_irq;
module_param_named(no_irq, abox_no_irq, bool, 0644);
MODULE_PARM_DESC(no_irq, "skip AP IRQ request; poll-drain RX ring in start (diag)");

#define ABOX_SRAM_SIZE		0x40000
#define ABOX_DRAM_MAP_SIZE	0x2800000
#define ABOX_DRAM_ZERO_SIZE	0x1000000

/* E2100 stock DT: samsung,ipc-tx-area = <1 0x850000 0x18000> etc. */
#define ABOX_TX_RING_OFF	0x850000
#define ABOX_RX_RING_OFF	0x868000
#define ABOX_RING_CMDS		128
#define ABOX_RING_TOTAL_SIZE	0x18000

#define ABOX_BOOT_TIMEOUT_MS	2000
/* Gear told to the firmware at boot. Stock Android requests the maximum
 * pm-qos-aud gear (1180256 kHz from DT) and switches the hardware gear to
 * match; we cannot switch the hardware gear (no CMU_AUD clk driver), so we
 * announce the usual default gear. Verify against DSP log timestamps. */
#define ABOX_DEFAULT_GEAR_KHZ	664000	/* real CPU clk: PLL_AUD0 1179648000 / (DIVRATIO(7)+1) */

/* Calliope silent-log ring inside the DRAM firmware window (vendor abox.h) */
#define ABOX_LOG_OFF		0xb00000
#define ABOX_LOG_SIZE		SZ_1M

/* E2100 PMU (PMU_ALIVE syscon) */
#define ABOX_PMU_OPTION		0x188c	/* silent reset, ABOX_OPTION_MASK=0x4 */
#define ABOX_PMU_OPTION_MASK	0x4
#define ABOX_PMU_PAD_NORMAL	0x18a0
#define ABOX_PMU_PAD_NORMAL_MASK	0x800

/* ABOX SFR system power (SYSPOWER_CTRL/SYSPOWER_STATUS) */
#define ABOX_SFR_SYSPOWER_CTRL	0x0010
#define ABOX_SFR_SYSPOWER_STATUS	0x0014

struct abox_core_pmu {
	unsigned int power_off;
	unsigned int power_mask;
	unsigned int enable_off;
	unsigned int enable_mask;
};

/* E2100 stock DT (samsung,pmu_power / samsung,pmu_enable per core) */
static const struct abox_core_pmu abox2100_cores[] = {
	{ 0x36c0, 0x01, 0x36cc, 0x01 },	/* core0 */
	{ 0x3700, 0x01, 0x3720, 0x01 },	/* core1 */
};

/* Firmware load offsets in SRAM/DRAM windows (stock DT firmware nodes) */
static const unsigned int abox2100_fw_sram_off[] = { 0x0, 0x32000 };
static const unsigned int abox2100_fw_dram_off[] = { 0x0, 0x280000 };
#define ABOX2100_NUM_CORES	ARRAY_SIZE(abox2100_fw_sram_off)
#define ABOX2100_NUM_FW		(2 * ABOX2100_NUM_CORES)

/* Extra firmware (universal2100 DTBO ext-bin list, all DRAM area).
 * Vendor loads these on every download; missing files only warn. */
struct abox_ext_bin {
	const char *name;
	unsigned int offset;
};

static const struct abox_ext_bin abox2100_ext_bins[] = {
	{ "dax_param.bin", 0x510000 },
	{ "AP_AUDIO_SLSI.bin", 0x52e000 },
	{ "APBargeIn_AUDIO_SLSI.bin", 0x596000 },
	{ "APBiBF_AUDIO_SLSI.bin", 0x599000 },
	{ "APDV_AUDIO_SLSI.bin", 0x59a000 },
	{ "SoundBoosterParam.bin", 0x61a000 },
	{ "ATUNE_Param.bin", 0x61e000 },
	{ "bidirmic.bin", 0x680000 },
	{ "rxse.bin", 0x735000 },
	{ "avsyncmix.bin", 0x7e5000 },
	{ "txse1.bin", 0x1800000 },
	{ "txse2.bin", 0x1b00000 },
	{ "volumemonitor.bin", 0x1b32000 },
	{ "sb_music.bin", 0x1b4b000 },
	{ "sb_others.bin", 0x1c13000 },
	{ "sb_ll.bin", 0x1cdb000 },
	{ "listenbackeffect.bin", 0x1da3000 },
	{ "a2dpcom.bin", 0x1e07000 },
};

#define ABOX_GICD_CTLR		0x000
#define ABOX_GICD_IGROUPR0	0x080
#define ABOX_GICD_ISPENDR0	0x200
#define ABOX_GICD_SGIR		0xf00
#define ABOX_GICC_CTLR		0x000
#define ABOX_GICC_PMR		0x004
#define ABOX_GICC_IAR		0x00c
#define ABOX_GICC_EOIR		0x010
#define ABOX_GICC_HPPIR		0x018
#define ABOX_GIC_SPURIOUS_ID	1020

#define ABOX_SGI_FLUSH		7
#define ABOX_SGI_IPC		15

struct abox_amsg_cmd {
	s32 id;
	s32 cmd;
	s32 arg[3];
	u32 data_idx;
	u64 send;
	u64 recv;
	u64 time_put;
	u64 time_get;
} __packed;

struct abox_amsg_cq {
	s32 idx_s;
	s32 idx_e;
	struct abox_amsg_cmd elem[ABOX_RING_CMDS];
} __packed;

struct abox_amsg_dq {
	s32 idx_s;
	s32 idx_e;
	u32 len;
	s8 elem[];
} __packed;

struct abox_ipc_cb {
	struct list_head node;
	u32 ipcid;
	abox_ipc_handler_t handler;
	void *priv;
};

struct exynos2100_abox {
	struct device *dev;
	struct rproc *rproc;
	struct regmap *pmu;
	struct iommu_domain *domain;

	void __iomem *sram;
	void __iomem *sfr;
	void __iomem *gicd;
	void __iomem *gicc;
	void __iomem *dram;

	phys_addr_t gicd_pa;
	phys_addr_t gicc_pa;
	phys_addr_t sram_pa;
	resource_size_t sram_size;
	phys_addr_t dram_pa;
	resource_size_t dram_size;
	const char *fw_names[ABOX2100_NUM_FW];

	int irq;
	struct completion boot_done;
	spinlock_t tx_lock;
	spinlock_t cb_lock;
	struct list_head callbacks;
};

static int abox_gic_smc_write(phys_addr_t pa, u32 val)
{
	unsigned long ret = exynos_smc(SMC_CMD_REG, SMC_REG_ID_SFR_W(pa), val, 0);

	return (s32)ret < 0 ? (s32)ret : 0;
}

static int abox_gic_smc_read(phys_addr_t pa, u32 *val)
{
	unsigned long v = 0;
	unsigned long ret = exynos_smc_readsfr(pa, &v);

	if ((s32)ret < 0)
		return (s32)ret;
	*val = (u32)v;
	return 0;
}

static void abox_raise_sgi(struct exynos2100_abox *abox, unsigned int sgi)
{
	abox_gic_smc_write(abox->gicd_pa + ABOX_GICD_SGIR,
			   (1 << 16) | (sgi & 0xf));
}

/* Stage scratch word in DRAM (survives reboot for post-mortem via /dev/mem) */
#define ABOX_STAGE_OFF	0x1ffff00
static void abox_stage(struct exynos2100_abox *abox, u32 code)
{
	if (abox->dram)
		writel(code, abox->dram + ABOX_STAGE_OFF);
}

int abox_ipc_send(struct rproc *rproc, const struct abox_ipc_msg *msg, size_t size)
{
	struct exynos2100_abox *abox;
	void __iomem *q, *cq, *dq;
	struct abox_amsg_cmd cmd = {};
	u32 cidx_e, didx_e, dlen, dsize;
	unsigned long flags;

	if (!rproc || !msg || size < sizeof(u32) * 2 || size > sizeof(*msg))
		return -EINVAL;

	abox = rproc->priv;
	if (!abox || !abox->dram)
		return -ENODEV;

	if (msg->ipcid == ABOX_IPC_PCMPLAYBACK)
		size = min_t(size_t, size, 0x60);

	q = abox->dram + ABOX_TX_RING_OFF;
	cq = q;
	dq = q + sizeof(struct abox_amsg_cq);
	dsize = sizeof(u32) + size;

	spin_lock_irqsave(&abox->tx_lock, flags);

	cidx_e = readl(cq + offsetof(struct abox_amsg_cq, idx_e));
	didx_e = readl(dq + offsetof(struct abox_amsg_dq, idx_e));
	dlen = readl(dq + offsetof(struct abox_amsg_dq, len));
	if (!dlen)
		dlen = ABOX_RING_TOTAL_SIZE - sizeof(struct abox_amsg_cq) -
		       offsetof(struct abox_amsg_dq, elem);

	if (cidx_e >= ABOX_RING_CMDS)
		cidx_e = 0;
	if (didx_e + dsize > dlen)
		didx_e = 0;

	writel(size, dq + offsetof(struct abox_amsg_dq, elem) + didx_e);
	memcpy_toio(dq + offsetof(struct abox_amsg_dq, elem) + didx_e + sizeof(u32),
		    msg, size);

	cmd.id = msg->ipcid;
	if (msg->ipcid == ABOX_IPC_SYSTEM ||
	    msg->ipcid == ABOX_IPC_ABOX_CONFIG) {
		cmd.cmd = msg->system.msgtype;
		cmd.arg[0] = msg->system.param1;
		cmd.arg[1] = msg->system.param2;
		cmd.arg[2] = msg->system.param3;
	} else if (msg->ipcid == ABOX_IPC_PCMPLAYBACK) {
		cmd.cmd = msg->pcm.msgtype;
		cmd.arg[0] = msg->pcm.pcm_id;
	}
	cmd.data_idx = didx_e;
	cmd.time_put = ktime_get_ns();

	memcpy_toio(cq + offsetof(struct abox_amsg_cq, elem) + cidx_e * sizeof(cmd),
		    &cmd, sizeof(cmd));

	writel((didx_e + dsize) % dlen, dq + offsetof(struct abox_amsg_dq, idx_e));
	wmb();
	writel((cidx_e + 1) % ABOX_RING_CMDS, cq + offsetof(struct abox_amsg_cq, idx_e));
	wmb();

	abox_raise_sgi(abox, ABOX_SGI_IPC);

	spin_unlock_irqrestore(&abox->tx_lock, flags);

	return 0;
}
EXPORT_SYMBOL_GPL(abox_ipc_send);

int abox_ipc_register_handler(struct rproc *rproc, u32 ipcid,
			      abox_ipc_handler_t handler, void *priv)
{
	struct exynos2100_abox *abox;
	struct abox_ipc_cb *cb;
	unsigned long flags;

	if (!rproc || !handler)
		return -EINVAL;

	abox = rproc->priv;
	cb = kzalloc(sizeof(*cb), GFP_KERNEL);
	if (!cb)
		return -ENOMEM;

	cb->ipcid = ipcid;
	cb->handler = handler;
	cb->priv = priv;

	spin_lock_irqsave(&abox->cb_lock, flags);
	list_add_tail(&cb->node, &abox->callbacks);
	spin_unlock_irqrestore(&abox->cb_lock, flags);

	return 0;
}
EXPORT_SYMBOL_GPL(abox_ipc_register_handler);

void abox_ipc_unregister_handler(struct rproc *rproc, u32 ipcid,
				 abox_ipc_handler_t handler)
{
	struct exynos2100_abox *abox;
	struct abox_ipc_cb *cb, *tmp;
	unsigned long flags;

	if (!rproc || !handler)
		return;

	abox = rproc->priv;
	spin_lock_irqsave(&abox->cb_lock, flags);
	list_for_each_entry_safe(cb, tmp, &abox->callbacks, node) {
		if (cb->ipcid == ipcid && cb->handler == handler) {
			list_del(&cb->node);
			kfree(cb);
		}
	}
	spin_unlock_irqrestore(&abox->cb_lock, flags);
}
EXPORT_SYMBOL_GPL(abox_ipc_unregister_handler);

/**
 * abox_map_buffer() - make memory of the host visible to the DSP
 * @rproc: the DSP
 * @iova: address for the DSP, aligned to 1 MiB
 * @pa: physical address of the memory, aligned to 1 MiB
 * @size: size of the mapping, a multiple of 1 MiB
 *
 * The mapping is lost when the DSP stops. The DSP has to be running.
 * On E2100 the AUD SysMMU is driven by the mainline exynos-iommu driver.
 */
int abox_map_buffer(struct rproc *rproc, u32 iova, phys_addr_t pa, size_t size)
{
	struct exynos2100_abox *abox = rproc->priv;

	if (!abox->domain)
		return -ENODEV;
	if (!IS_ALIGNED(pa, PAGE_SIZE) || !IS_ALIGNED(iova, PAGE_SIZE) || !size)
		return -EINVAL;

	return iommu_map(abox->domain, iova, pa, size, IOMMU_READ | IOMMU_WRITE,
			 GFP_KERNEL);
}
EXPORT_SYMBOL_GPL(abox_map_buffer);

void abox_unmap_buffer(struct rproc *rproc, u32 iova, size_t size)
{
	struct exynos2100_abox *abox = rproc->priv;

	if (!abox->domain)
		return;

	iommu_unmap(abox->domain, iova, size);
}
EXPORT_SYMBOL_GPL(abox_unmap_buffer);

static int abox_send_system_msg(struct exynos2100_abox *abox, enum abox_system_msg type,
				s32 p1, s32 p2, s32 p3, u64 b0, u64 b1)
{
	struct abox_ipc_msg *msg;
	int ret;

	msg = kzalloc(sizeof(*msg), GFP_KERNEL);
	if (!msg)
		return -ENOMEM;

	msg->ipcid = ABOX_IPC_SYSTEM;
	msg->task_id = 0;
	msg->system.msgtype = type;
	msg->system.param1 = p1;
	msg->system.param2 = p2;
	msg->system.param3 = p3;
	memcpy(&msg->system.bundle[0], &b0, sizeof(b0));
	memcpy(&msg->system.bundle[8], &b1, sizeof(b1));

	ret = abox_ipc_send(abox->rproc, msg, sizeof(*msg));
	kfree(msg);

	return ret;
}

static void abox_dispatch_rx(struct exynos2100_abox *abox, const struct abox_ipc_msg *msg,
			     size_t size)
{
	struct abox_ipc_cb *cb;
	unsigned long flags;

	if (msg->ipcid == ABOX_IPC_SYSTEM) {
		dev_info_ratelimited(abox->dev, "rx sys msg=%u p=(%d,%d,%d)\n",
			 msg->system.msgtype, msg->system.param1,
			 msg->system.param2, msg->system.param3);
		switch (msg->system.msgtype) {
		case ABOX_SYSTEM_BOOT_DONE:
			complete(&abox->boot_done);
			break;
		case ABOX_SYSTEM_CHANGE_GEAR:
			abox_send_system_msg(abox, ABOX_SYSTEM_CHANGED_GEAR,
					     msg->system.param1, 0, 0, 0, 0);
			break;
		case ABOX_SYSTEM_REPORT_FAULT:
			dev_err(abox->dev, "DSP reported fault (%d, %d, %d)\n",
				msg->system.param1, msg->system.param2,
				msg->system.param3);
			break;
		default:
			break;
		}
	}

	spin_lock_irqsave(&abox->cb_lock, flags);
	list_for_each_entry(cb, &abox->callbacks, node) {
		if (cb->ipcid == msg->ipcid)
			cb->handler(cb->priv, msg, size);
	}
	spin_unlock_irqrestore(&abox->cb_lock, flags);
}

static irqreturn_t abox_irq_thread(int irq, void *data)
{
	struct exynos2100_abox *abox = data;
	void __iomem *q = abox->dram + ABOX_RX_RING_OFF;
	void __iomem *cq = q;
	void __iomem *dq = q + sizeof(struct abox_amsg_cq);
	struct abox_ipc_msg *msg;
	u32 idx_s, idx_e, dlen;

	if (!abox->dram)
		return IRQ_NONE;

	if (irq) {
		u32 iar = 0;
		unsigned int acked = 0;
		int wret;

		while (!abox_gic_smc_read(abox->gicc_pa + ABOX_GICC_IAR, &iar) &&
		       (iar & 0x3ff) < ABOX_GIC_SPURIOUS_ID) {
			wret = abox_gic_smc_write(abox->gicc_pa + ABOX_GICC_EOIR, iar);
			if (wret) {
				dev_err_ratelimited(abox->dev,
					"EOIR SMC write failed ret=%d iar=%u acked=%u\n",
					wret, iar, acked);
				/* Ack path broken: stop the level IRQ from
				 * storming; start()'s poll loop drains manually. */
				disable_irq_nosync(abox->irq);
				break;
			}
			if (++acked > 10000) {
				dev_warn(abox->dev, "IRQ ack loop bound hit (%u)\n", acked);
				break;
			}
		}
		if (acked > 8)
			dev_info_ratelimited(abox->dev, "acked %u IRQs\n", acked);
	}

	msg = kzalloc(sizeof(*msg), GFP_KERNEL);
	if (!msg)
		return IRQ_HANDLED;

	idx_s = readl(cq + offsetof(struct abox_amsg_cq, idx_s));
	idx_e = readl(cq + offsetof(struct abox_amsg_cq, idx_e));
	dlen = readl(dq + offsetof(struct abox_amsg_dq, len));
	if (!dlen)
		dlen = ABOX_RING_TOTAL_SIZE - sizeof(struct abox_amsg_cq) -
		       offsetof(struct abox_amsg_dq, elem);

	if (idx_s >= ABOX_RING_CMDS || idx_e >= ABOX_RING_CMDS) {
		dev_warn(abox->dev, "invalid RX ring indices: %u %u\n", idx_s, idx_e);
		kfree(msg);
		return IRQ_HANDLED;
	}

	while (idx_s != idx_e) {
		struct abox_amsg_cmd cmd;
		void __iomem *d;
		u32 size;

		rmb();
		memcpy_fromio(&cmd, cq + offsetof(struct abox_amsg_cq, elem) +
			      idx_s * sizeof(cmd), sizeof(cmd));

		d = dq + offsetof(struct abox_amsg_dq, elem) + cmd.data_idx;
		size = readl(d);
		if (size > sizeof(*msg))
			size = sizeof(*msg);

		memset(msg, 0, sizeof(*msg));
		memcpy_fromio(msg, d + sizeof(u32), size);

		abox_dispatch_rx(abox, msg, size);

		idx_s = (idx_s + 1) % ABOX_RING_CMDS;
		writel((cmd.data_idx + sizeof(u32) + size) % dlen,
		       dq + offsetof(struct abox_amsg_dq, idx_s));
		wmb();
		writel(idx_s, cq + offsetof(struct abox_amsg_cq, idx_s));
	}

	kfree(msg);
	return IRQ_HANDLED;
}

/* DSP address windows that must be mapped in the AUD SysMMU domain
 * before the cores are released (nyl E2400 setup + SRAM window: the
 * E2100 firmware faulted with an unmapped READ at IOVA 0x159ffc, the
 * last word of the stock 0x15a000-byte SRAM window). */
#define ABOX_IOVA_DRAM		0x80000000UL
#define ABOX_IOVA_VSS		0xA0000000UL
#define ABOX_IOVA_SLOG		0xE0000000UL
#define ABOX_SRAM_WINDOW_SIZE	0x15a000	/* stock DT sram reg size */

struct abox_iommu_window {
	u32 iova;
	phys_addr_t pa;
	size_t size;
};

static int abox_map_windows(struct exynos2100_abox *abox)
{
	struct abox_iommu_window windows[6];
	resource_size_t dram_map = min_t(resource_size_t, abox->dram_size,
					 ABOX_DRAM_MAP_SIZE);
	unsigned int i;
	int ret;

	windows[0] = (struct abox_iommu_window) {
		.iova = ABOX_IOVA_DRAM, .pa = abox->dram_pa, .size = dram_map,
	};
	windows[1] = (struct abox_iommu_window) {
		.iova = 0, .pa = abox->sram_pa, .size = ABOX_SRAM_WINDOW_SIZE,
	};
	windows[2] = (struct abox_iommu_window) {
		.iova = ABOX_IOVA_VSS, .pa = abox->dram_pa + 0x2000000,
		.size = SZ_8M,
	};
	/* Vendor probe identity-maps the AP<->ABOX mailbox and one
	 * page at 0x10000000, plus the silent-log carveout. The DSP
	 * crt0 polls a mailbox status bit before DRAM entry; without
	 * the identity map its access aborts/never progresses. */
	windows[3] = (struct abox_iommu_window) {
		.iova = 0x15500000UL, .pa = 0x15500000ULL,
		.size = SZ_1M,
	};
	windows[4] = (struct abox_iommu_window) {
		.iova = 0x10000000UL, .pa = 0x10000000ULL,
		.size = SZ_4K,
	};
	windows[5] = (struct abox_iommu_window) {
		.iova = ABOX_IOVA_SLOG, .pa = 0x9a800000ULL,
		.size = SZ_8M,
	};

	for (i = 0; i < ARRAY_SIZE(windows); i++) {
		ret = iommu_map(abox->domain, windows[i].iova, windows[i].pa,
				windows[i].size, IOMMU_READ | IOMMU_WRITE,
				GFP_KERNEL);
		if (ret) {
			dev_err(abox->dev, "window map %u iova %#x failed: %d\n",
				i, windows[i].iova, ret);
			while (i > 0) {
				i--;
				iommu_unmap(abox->domain, windows[i].iova,
					    windows[i].size);
			}
			return ret;
		}
	}
	dev_info(abox->dev, "DSP windows mapped (dram %zu, sram %u, vss %u)\n",
		 (size_t)dram_map, ABOX_SRAM_WINDOW_SIZE, SZ_8M);
	return 0;
}

static void abox_unmap_windows(struct exynos2100_abox *abox)
{
	resource_size_t dram_map = min_t(resource_size_t, abox->dram_size,
					 ABOX_DRAM_MAP_SIZE);

	iommu_unmap(abox->domain, ABOX_IOVA_DRAM, dram_map);
	iommu_unmap(abox->domain, 0, ABOX_SRAM_WINDOW_SIZE);
	iommu_unmap(abox->domain, ABOX_IOVA_VSS, SZ_8M);
	iommu_unmap(abox->domain, 0x15500000UL, SZ_1M);
	iommu_unmap(abox->domain, 0x10000000UL, SZ_4K);
	iommu_unmap(abox->domain, ABOX_IOVA_SLOG, SZ_8M);
}

/* Vendor abox_enable() writes 0 to ABOX_SYSREG ARAM_CTRL (0x040c)
 * under the ARAM_MODE quirk before releasing the cores. Without it
 * the SRAM alias window does not decode and the firmware's boot-type
 * peek (VA 0x159ffc) external-aborts before crt0. Mirror it here;
 * direct ioremap (no sysreg reg in our DT node). */
static void abox_set_aram_mode(struct exynos2100_abox *abox)
{
	void __iomem *sysreg = ioremap(0x18c10000, 0x10000);
	u32 before;

	if (!sysreg) {
		dev_err(abox->dev, "sysreg ioremap failed\n");
		return;
	}
	before = readl(sysreg + 0x40c);
	writel(0x0, sysreg + 0x40c);
	dev_info(abox->dev, "ARAM_CTRL %#x -> %#x\n", before,
		 readl(sysreg + 0x40c));
	iounmap(sysreg);
}

/* Vendor regmap patch (patch_2100) writes ABOX_REMAP_MASK=0xffe00000
 * (SFR+0x28) at every enable, before download/core release. The
 * LK-programmed remap is lost across our AUD PD power-cycles, which
 * leaves DSP-phys 0x159ffc undecoded (boot-type peek external abort).
 * Mirror the mask write; REMAP_ADDR is readback-logged only. */
static void abox_set_remap(struct exynos2100_abox *abox)
{
	u32 mask_before = readl(abox->sfr + 0x28);
	u32 addr = readl(abox->sfr + 0x2c);

	writel(0xffe00000U, abox->sfr + 0x28);
	wmb();
	dev_info(abox->dev, "REMAP_MASK %#x->%#x REMAP_ADDR=%#x\n",
		 mask_before, readl(abox->sfr + 0x28), addr);
}

static int abox_rproc_prepare(struct rproc *rproc)
{
	struct exynos2100_abox *abox = rproc->priv;
	int ret;

	ret = pm_runtime_resume_and_get(abox->dev);
	if (ret < 0)
		return ret;

	ret = abox_map_windows(abox);
	if (ret) {
		pm_runtime_put_sync(abox->dev);
		return ret;
	}

	abox_set_aram_mode(abox);

	abox_set_remap(abox);

	/* Flush SysMMU TLB after mapping (stale LK-era entries for the
	 * DRAM window would poison DSP fetches). API flush, not raw
	 * register writes. */
	iommu_flush_iotlb_all(abox->domain);
	dev_info(abox->dev, "sysmmu iotlb flushed after map\n");

	/* Ring data-queue lengths (vendor abox_msg_init):
	 * len = ring_size - offsetof(q_data) - offsetof(elem). Without
	 * them the firmware's IPC never consumes/produces messages. */
	{
		u32 ring_len = 0x18000 - sizeof(struct abox_amsg_cq) -
			       offsetof(struct abox_amsg_dq, elem);

		writel(ring_len, abox->dram + ABOX_TX_RING_OFF +
		       sizeof(struct abox_amsg_cq) +
		       offsetof(struct abox_amsg_dq, len));
		writel(ring_len, abox->dram + ABOX_RX_RING_OFF +
		       sizeof(struct abox_amsg_cq) +
		       offsetof(struct abox_amsg_dq, len));
		dev_info(abox->dev, "ring lens set (%u)\n", ring_len);
	}




	return 0;
}

static int abox_rproc_unprepare(struct rproc *rproc)
{
	struct exynos2100_abox *abox = rproc->priv;

	abox_stage(abox, 0xD1);
	abox_unmap_windows(abox);
	abox_stage(abox, 0xD2);
	pm_runtime_put_sync(abox->dev);
	abox_stage(abox, 0xD3);
	return 0;
}

static int abox_load_one(struct exynos2100_abox *abox, const char *name,
			 void __iomem *dst, resource_size_t dst_size,
			 resource_size_t offset)
{
	const struct firmware *fw;
	int ret;

	ret = request_firmware(&fw, name, abox->dev);
	if (ret) {
		dev_err(abox->dev, "failed to load %s: %d\n", name, ret);
		return ret;
	}
	if (fw->size > dst_size - offset) {
		dev_err(abox->dev, "%s too large: %zu (window %zu at %u)\n",
			name, fw->size, (size_t)dst_size,
			(unsigned int)offset);
		release_firmware(fw);
		return -EINVAL;
	}
	memcpy_toio(dst + offset, fw->data, fw->size);
	release_firmware(fw);
	return 0;
}

static int abox_rproc_load(struct rproc *rproc, const struct firmware *fw)
{
	struct exynos2100_abox *abox = rproc->priv;
	resource_size_t map_size = min_t(resource_size_t, abox->dram_size,
					 ABOX_DRAM_MAP_SIZE);
	unsigned int i;
	int ret;

	/* fw is core0 SRAM (fw_names[0]); order in DT: sram0, dram0, sram1, dram1 */
	if (fw->size > ABOX_SRAM_SIZE) {
		dev_err(abox->dev, "SRAM firmware too large: %zu\n", fw->size);
		return -EINVAL;
	}

	abox_stage(abox, 0x90);
	/* Vendor zeroes the full DRAM firmware window and full SRAM
	 * before loading (abox_core_download_firmware). Mirror that:
	 * firmware assumes zero-initialised memory everywhere. */
	memset_io(abox->dram, 0, map_size);

	for (i = 0; i < ABOX2100_NUM_CORES; i++) {
		ret = abox_load_one(abox, abox->fw_names[2 * i + 1], abox->dram,
				    map_size, abox2100_fw_dram_off[i]);
		if (ret)
			return ret;
	}

	memset_io(abox->sram, 0, abox->sram_size);
	memcpy_toio(abox->sram + abox2100_fw_sram_off[0], fw->data, fw->size);

	for (i = 1; i < ABOX2100_NUM_CORES; i++) {
		ret = abox_load_one(abox, abox->fw_names[2 * i], abox->sram,
				    ABOX_SRAM_SIZE, abox2100_fw_sram_off[i]);
		if (ret)
			return ret;
	}

	abox_stage(abox, 0x91);

	/* Extra firmware binaries into the DRAM window (vendor
	 * abox_download_extra_firmware). Missing files only warn. */
	for (i = 0; i < ARRAY_SIZE(abox2100_ext_bins); i++) {
		const struct abox_ext_bin *eb = &abox2100_ext_bins[i];
		const struct firmware *efw;
		int eret;

		eret = request_firmware_direct(&efw, eb->name, abox->dev);
		if (eret == -ENOENT) {
			dev_warn(abox->dev, "ext fw %s not found\n", eb->name);
			continue;
		}
		if (eret) {
			dev_err(abox->dev, "ext fw %s request failed: %d\n",
				eb->name, eret);
			continue;
		}
		if (eb->offset + efw->size > map_size) {
			dev_err(abox->dev, "ext fw %s too large at %#x\n",
				eb->name, eb->offset);
			release_firmware(efw);
			continue;
		}
		abox_stage(abox, 0xC0 + i);
		dev_info(abox->dev, "ext fw %s -> va+%#x va=%p size=%zu\n",
			 eb->name, eb->offset, abox->dram + eb->offset,
			 (size_t)efw->size);
		memcpy_toio(abox->dram + eb->offset, efw->data, efw->size);
		abox_stage(abox, 0xD0 + i);
		dev_info(abox->dev, "ext fw %s loaded at %#x (%zu bytes)\n",
			 eb->name, eb->offset, (size_t)efw->size);
		release_firmware(efw);
	}

	/* Hyp-trap untrap (vendor abox_core.c, from z3s abox-dsp-boot.c):
	 * the CA32 boots in EL1 but its SCTLR/TTBR writes trap to EL2
	 * (HCR.TVM set by LK); the stock EL2 vector at SRAM+0x14 spins
	 * forever and the firmware dies at Go-processing. Patch vector
	 * 0x14 to a stub in the SRAM cave at 0x10000 that saves HCR,
	 * clears TVM only and ERETs so the trapped write is retried.
	 * Markers at 0x10104/0x10108 (overwritten with r12/HCR when the
	 * stub runs) let us verify by reading SRAM afterwards. */
	{
		static const u32 stub[] = {
			0xe58fc0fc,	/* str r12, [pc,#252] -> 0x10104 */
			0xee91cf11,	/* mrc p15,4,r12,c1,c1,0 (HCR) */
			0xe58fc0f8,	/* str r12, [pc,#248] -> 0x10108 */
			0xe3ccc301,	/* bic r12,r12,#0x04000000 (TVM) */
			0xee81cf11,	/* mcr p15,4,r12,c1,c1,0 (HCR) */
			0xf57ff06f,	/* isb */
			0xe59fc0e4,	/* ldr r12, [pc,#228] */
			0xe160006e,	/* eret */
		};
		unsigned int j;

		for (j = 0; j < ARRAY_SIZE(stub); j++)
			writel(stub[j], abox->sram + 0x10000 + j * 4);
		writel(0xdec0adde, abox->sram + 0x10104);
		writel(0xdec0adde, abox->sram + 0x10108);
		writel(0xea003ff9, abox->sram + 0x14); /* b 0x10000 */
		wmb();
		abox_stage(abox, 0x92);
		dev_info(abox->dev, "hyp-untrap stub installed at SRAM 0x10000\n");
	}

	/* Zero capture slots (SRAM survives reboot in retention: stale
	 * words otherwise masquerade as fresh faults). */
	{
		unsigned int j;

		for (j = 0; j < 16; j++) {
			writel(0, abox->sram + 0x10110 + j * 4);
			writel(0, abox->sram + 0x3f100 + j * 4);
		}
	}
	/* Firmware page-table injection (z3s-proven approach for
	 * secure/bypass SysMMU): hook builder exit (SRAM 0x3210,
	 * replacing add sp) with a stub that adds delta 0x0d800000
	 * (phys 0x8d800000 - IOVA 0x80000000) to every section
	 * descriptor in the DRAM window (L1 idx 0x800..0x827).
	 * Stub assembled with arm-none-eabi-as; placed in SRAM BSS
	 * gap at 0x1c000 (builder runs with MMU off, flat fetch). */
	{
		static const u32 inj_stub[] = {
			0xe92d4ff0, 0xe3a04909, 0xe3a05b02, 0xe3006828,
			0xe7940105, 0xe3100002, 0x0a000001, 0xe2800536,
			0xe7840105, 0xe2855001, 0xe1550006, 0x3afffff7,
			0xe8bd4ff0, 0xe28dd014, 0xe12fff1e,
		};
		unsigned int j;

		for (j = 0; j < ARRAY_SIZE(inj_stub); j++)
			writel(inj_stub[j], abox->sram + 0x1c000 + j * 4);
		/* bl 0x1c000 from builder exit 0x3210 */
		writel(0xeb00637aU, abox->sram + 0x3210);
		dev_info(abox->dev, "fw table injection stub installed\n");
		/* Core1 builder exit (VA 0x3511c): same hook. Both cores
		 * share the L1 table at SRAM 0x24000; each builder exit
		 * re-applies the delta to freshly written descriptors. */
		writel(0xebff9bb7U, abox->sram + 0x3511c);
	}

	wmb();
	abox_stage(abox, 0x93);
	dev_info(abox->dev, "undef capture installed at SRAM 0xbe30\n");

	return 0;
}

static int abox_rproc_parse_fw(struct rproc *rproc, const struct firmware *fw)
{
	return 0;
}

static int abox_rproc_sanity_check(struct rproc *rproc, const struct firmware *fw)
{
	return 0;
}

static u64 abox_rproc_get_boot_addr(struct rproc *rproc, const struct firmware *fw)
{
	return 0x80000000ULL;	/* ABOX_IOVA_DRAM */
}

static void abox_cores_power(struct exynos2100_abox *abox, bool on)
{
	unsigned int i;

	for (i = 0; i < ABOX2100_NUM_CORES; i++) {
		const struct abox_core_pmu *c = &abox2100_cores[i];

		regmap_update_bits(abox->pmu, c->power_off, c->power_mask,
				   on ? c->power_mask : 0);
	}
}

static void abox_cores_enable(struct exynos2100_abox *abox, bool on)
{
	unsigned int i;

	for (i = 0; i < ABOX2100_NUM_CORES; i++) {
		const struct abox_core_pmu *c = &abox2100_cores[i];

		regmap_update_bits(abox->pmu, c->enable_off, c->enable_mask,
				   on ? c->enable_mask : 0);
	}
}

static int abox_rproc_start(struct rproc *rproc)
{
	struct exynos2100_abox *abox = rproc->priv;
	unsigned long timeout;
	u64 t;
	u32 val;
	int ret;

	reinit_completion(&abox->boot_done);
	abox_stage(abox, 0xA0);

	/* Silent reset off, then release the ABOX pad retention (vendor order) */
	regmap_write(abox->pmu, ABOX_PMU_OPTION, 0);
	regmap_update_bits(abox->pmu, ABOX_PMU_PAD_NORMAL,
			   ABOX_PMU_PAD_NORMAL_MASK, ABOX_PMU_PAD_NORMAL_MASK);
	abox_stage(abox, 0xA1);
	dev_info(abox->dev, "start: pad released\n");

	/* Power the ABOX SFR block so the AP-side units are reachable */
	writel(readl(abox->sfr + ABOX_SFR_SYSPOWER_CTRL) | 1U,
	       abox->sfr + ABOX_SFR_SYSPOWER_CTRL);
	{
		unsigned long deadline = jiffies + msecs_to_jiffies(50);

		while (time_before(jiffies, deadline) &&
		       !(readl(abox->sfr + ABOX_SFR_SYSPOWER_STATUS) & 1U))
			udelay(10);
	}

	dev_info(abox->dev, "start: syspower status=%08x\n",
		 readl(abox->sfr + ABOX_SFR_SYSPOWER_STATUS));
	abox_stage(abox, 0xA2);

	/* Ungate CMU_AUD QCH clocks the DSP firmware needs at boot
	 * (stock cmucal-sfr.h offsets; ENABLE+CLOCK_REQ bits [1:0], same
	 * pattern as the sysmmu QCH ungate in s2mpu initcall): ACLK,
	 * CNT (timer tick), CPU0/CPU1 SW-reset sync. Without CNT the
	 * firmware scheduler never ticks and it hangs before BOOT_DONE. */
	{
		void __iomem *cmu = ioremap(0x18c00000, 0x4000);
		/* SW_RESET QCH regs (0x305c/0x3060) deliberately excluded:
		 * writing them appears to pulse core resets (execution
		 * vanished after they were added). ACLK/CNT only. */
		static const u16 qch_off[] = { 0x301c, 0x3044 };
		unsigned int i;

		if (cmu) {
			for (i = 0; i < ARRAY_SIZE(qch_off); i++) {
				u32 v = readl(cmu + qch_off[i]);

				writel(v | 0x3, cmu + qch_off[i]);
				dev_info(abox->dev, "qch +%04x %08x -> %08x\n",
					 qch_off[i], v, readl(cmu + qch_off[i]));
			}
			dev_info(abox->dev, "div_cpu=%08x div_cnt=%08x\n",
				 readl(cmu + 0x1824), readl(cmu + 0x180c));
			iounmap(cmu);
		} else {
			dev_err(abox->dev, "CMU_AUD ioremap failed\n");
		}
	}
	abox_stage(abox, 0xA9);

	/* Enable ABOX bus/cnt clock gates in CMU_AUD (vendor enables
	 * clk_cpu/audif; z3s stable set {bus,audif,cnt}). HWACG gate
	 * semantics (cmucal ra_set_gate): MANUAL(bit20) -> CG_VAL(bit21);
	 * else clear AUTO(bit28). Gates: BUSD 0x2074, BUSP 0x2070,
	 * CNT 0x2018, CNT_RSTN 0x2078. */
	{
		void __iomem *cmu2 = ioremap(0x18c00000, 0x4000);
		static const unsigned int gate_off[] = {
			0x2074, 0x2070, 0x2018, 0x2078,
		};
		unsigned int gi;

		if (cmu2) {
			for (gi = 0; gi < ARRAY_SIZE(gate_off); gi++) {
				u32 v = readl(cmu2 + gate_off[gi]);
				u32 before = v;

				if (v & (1U << 20))
					v |= (1U << 21);
				else
					v &= ~(1U << 28);
				writel(v, cmu2 + gate_off[gi]);
				dev_info(abox->dev, "cmu_gate +%04x %#x -> %#x\n",
					 gate_off[gi], before,
					 readl(cmu2 + gate_off[gi]));
			}
			iounmap(cmu2);
		} else {
			dev_err(abox->dev, "CMU_AUD ioremap failed (gates)\n");
		}
	}

	/* Start ABOX timers 0 and 2 (vendor abox_start_timer: CTRL0 = 1<<START_L;
	 * preset left 0 = free-running) and enable DSP-GIC SGIs 7 (flush) and
	 * 15 (IPC) in the distributor (vendor abox_gic_enable): ISENABLER0
	 * write-1-to-enable + ITARGETSR bytes -> CPU0. */
	/* Start ABOX timers 0 and 2 (vendor abox_start_timer on the
	 * 0x18ce0000 timer regmap: CTRL0(x)=base+0x600+x*0x20, START=1).
	 * Vendor cold boot starts them after download; starting them
	 * here (before core release) is equivalent for a free-running
	 * tick. Also open SGI7/SGI15 targets to both DSP CPUs and
	 * enable them (vendor abox_gic_enable). */
	/* BX: timer/SGI pokes removed - z3s boots with neither;
	 * AP-side timer writes may race the now-running firmware. */
	abox_stage(abox, 0xAC);

	/* Initialise the DSP-local GIC over the EL3 SFR passthrough */
	dev_info(abox->dev, "start: gic smc pmr ret=%d\n",
		 abox_gic_smc_write(abox->gicc_pa + ABOX_GICC_PMR, 0xff));
	abox_stage(abox, 0xA3);
	dev_info(abox->dev, "start: gic smc gicd ret=%d\n",
		 abox_gic_smc_write(abox->gicd_pa + ABOX_GICD_CTLR, 3));
	abox_stage(abox, 0xA4);
	dev_info(abox->dev, "start: gic smc gicc ret=%d\n",
		 abox_gic_smc_write(abox->gicc_pa + ABOX_GICC_CTLR, 3));
	/* CTLR stays 3 (init_gic state): the =1 experiment correlated
	 * with loss of crt0 execution traces, reverted for attribution. */
	abox_stage(abox, 0xA5);

	/* Boot-type magics the reset stubs peek for: core0 compares the
	 * SRAM tail word (sram_size-4) against 'CINP'/'init', core1
	 * compares SRAM+0x30000 against 'init'. LK leaves them set;
	 * AUD PD power-cycles wipe them. Write 'init' (normal boot). */
	/* Tail magic removed: 'init' at tail sends core0 down the
	 * type-2 path (0xc468) which wedges the phone; type-0 path
	 * (fallthrough) reaches crt0/main cleanly. Keep core1 word. */
	writel(0x696e6974U, abox->sram + 0x30000);
	wmb();
	dev_info(abox->dev, "core1 peek word=%08x (was %08x)\n",
		 readl(abox->sram + 0x30000), readl(abox->sram + 0x159ffc));

	/* Vendor order: enable off, power off, power on, enable on */
	abox_cores_enable(abox, false);
	abox_cores_power(abox, false);
	usleep_range(1000, 2000);
	abox_cores_power(abox, true);
	abox_cores_enable(abox, true);
	abox_stage(abox, 0xA6);
	{
		static const unsigned int pmu_off[] = { 0x36c0, 0x36c4, 0x36cc, 0x36e4,
							0x3700, 0x3704, 0x3720, 0x3724 };
		unsigned int pi;

		for (pi = 0; pi < ARRAY_SIZE(pmu_off); pi++) {
			u32 v = 0;

			regmap_read(abox->pmu, pmu_off[pi], &v);
			dev_info(abox->dev, "pmu+%#x = %#x\n", pmu_off[pi], v);
		}
	}
	dev_info(abox->dev, "start: cores released (no resume/gear sends: BV)\n");
	dev_info(abox->dev, "start: post-release l1_800=%08x\n", readl(abox->sram + 0x26000));

	abox_stage(abox, 0xA8);

	{
		unsigned int poll;

		for (poll = 0; poll < 30; poll++) {
			writel(0xB0000000U | poll, abox->dram + ABOX_STAGE_OFF);
			if (wait_for_completion_timeout(&abox->boot_done,
							msecs_to_jiffies(1000)))
				break;
			if (abox_no_irq)
				abox_irq_thread(0, abox);
			dev_info(abox->dev, "start: poll %u rx=%u l1_800=%08x\n", poll,
				 readl(abox->dram + ABOX_RX_RING_OFF +
				       offsetof(struct abox_amsg_cq, idx_e)),
				 readl(abox->sram + 0x26000));
		}
		timeout = poll < 30;
	}
	if (!timeout) {
		u32 rx_idx_e = readl(abox->dram + ABOX_RX_RING_OFF +
				     offsetof(struct abox_amsg_cq, idx_e));

		/* No printk here: the previous build wedged exactly at the
		 * dev_err below stage AF (printk/console path), losing all
		 * later logs. Record rx_idx_e in the scratch word instead. */
		writel(0xAF000000U | (rx_idx_e & 0xffffU),
		       abox->dram + ABOX_STAGE_OFF);
		abox_stage(abox, 0xE8);
		if (rx_idx_e) {
			dev_warn(abox->dev,
				 "DSP wrote RX ring without IRQ; draining manually\n");
			abox_irq_thread(0, abox);
			if (completion_done(&abox->boot_done))
				goto booted;
		}
		{
			u32 gpr0[8], gpr1[8];
			unsigned int gi;

			for (gi = 0; gi < 8; gi++) {
				gpr0[gi] = readl(abox->sfr + 0x5000 + 4 * gi);
				gpr1[gi] = readl(abox->sfr + 0x5080 + 4 * gi);
			}
			dev_info(abox->dev, "timeout GPR0: %08x %08x %08x %08x %08x %08x %08x %08x\n",
				 gpr0[0], gpr0[1], gpr0[2], gpr0[3],
				 gpr0[4], gpr0[5], gpr0[6], gpr0[7]);
			dev_info(abox->dev, "timeout GPR1: %08x %08x %08x %08x %08x %08x %08x %08x status=%08x\n",
				 gpr1[0], gpr1[1], gpr1[2], gpr1[3],
				 gpr1[4], gpr1[5], gpr1[6], gpr1[7],
				 readl(abox->sfr + 0x5100));
			abox_stage(abox, 0xB8);
		}
		abox_cores_enable(abox, false);
		abox_cores_power(abox, false);
		abox_stage(abox, 0xE9);
		return -ETIMEDOUT;
	}

booted:
	abox_stage(abox, 0xAA);
	dev_info(abox->dev, "start: BOOT_DONE received\n");
	t = ktime_get_ns();
	ret = abox_send_system_msg(abox, ABOX_SYSTEM_RESUME, 0, 0, 0, t, 0);
	if (ret)
		dev_warn(abox->dev, "RESUME msg failed: %d\n", ret);

	{
		unsigned long long time = sched_clock();
		unsigned long rem = do_div(time, NSEC_PER_SEC);

		ret = abox_send_system_msg(abox, ABOX_SYSTEM_CHANGED_GEAR,
					   ABOX_DEFAULT_GEAR_KHZ,
					   (s32)time, (s32)rem, 0, 0);
		if (ret)
			dev_warn(abox->dev, "CHANGED_GEAR msg failed: %d\n", ret);
	}

	return 0;
}

static int abox_rproc_stop(struct rproc *rproc)
{
	struct exynos2100_abox *abox = rproc->priv;

	abox_stage(abox, 0xC1);
	abox_send_system_msg(abox, ABOX_SYSTEM_SUSPEND, 0, 0, 0, 0, 0);
	abox_stage(abox, 0xC2);
	abox_raise_sgi(abox, ABOX_SGI_FLUSH);
	abox_stage(abox, 0xC3);
	usleep_range(5000, 6000);

	abox_gic_smc_write(abox->gicc_pa + ABOX_GICC_CTLR, 0);
	abox_gic_smc_write(abox->gicd_pa + ABOX_GICD_CTLR, 0);
	abox_stage(abox, 0xC4);

	abox_cores_enable(abox, false);
	abox_cores_power(abox, false);
	abox_stage(abox, 0xC5);

	return 0;
}

static const struct rproc_ops abox_rproc_ops = {
	.prepare	= abox_rproc_prepare,
	.unprepare	= abox_rproc_unprepare,
	.start		= abox_rproc_start,
	.stop		= abox_rproc_stop,
	.load		= abox_rproc_load,
	.parse_fw	= abox_rproc_parse_fw,
	.sanity_check	= abox_rproc_sanity_check,
	.get_boot_addr	= abox_rproc_get_boot_addr,
};

static ssize_t log_read(struct file *f, struct kobject *kobj,
			const struct bin_attribute *attr, char *buf,
			loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct rproc *rproc = dev_get_drvdata(dev);
	struct exynos2100_abox *abox = rproc->priv;

	if (!abox || !abox->dram || off >= ABOX_LOG_SIZE)
		return 0;
	if (off == 0) {
		abox_raise_sgi(abox, ABOX_SGI_FLUSH);
		usleep_range(2000, 3000);
	}
	if (off + count > ABOX_LOG_SIZE)
		count = ABOX_LOG_SIZE - off;
	memcpy_fromio(buf, abox->dram + ABOX_LOG_OFF + off, count);
	return count;
}
static const BIN_ATTR_RO(log, ABOX_LOG_SIZE);

static int exynos2100_abox_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct device_node *mem_np;
	struct reserved_mem *rmem;
	struct exynos2100_abox *abox;
	struct rproc *rproc;
	struct resource *res;
	const char *fw_names[ABOX2100_NUM_FW];
	unsigned int i;
	int ret;

	for (i = 0; i < ABOX2100_NUM_FW; i++) {
		ret = of_property_read_string_index(np, "firmware-name", i,
						    &fw_names[i]);
		if (ret)
			return dev_err_probe(dev, ret,
					     "missing firmware-name[%u]\n", i);
	}

	mem_np = of_parse_phandle(np, "memory-region", 0);
	if (!mem_np)
		return dev_err_probe(dev, -EINVAL, "missing memory-region\n");
	rmem = of_reserved_mem_lookup(mem_np);
	of_node_put(mem_np);
	if (!rmem)
		return dev_err_probe(dev, -EINVAL, "failed to look up memory-region\n");

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(40));
	if (ret)
		return ret;

	rproc = devm_rproc_alloc(dev, dev_name(dev), &abox_rproc_ops,
				 fw_names[0], sizeof(*abox));
	if (!rproc)
		return -ENOMEM;

	rproc->auto_boot = false;
	abox = rproc->priv;
	abox->dev = dev;
	abox->rproc = rproc;
	abox->dram_pa = rmem->base;
	abox->dram_size = rmem->size;
	init_completion(&abox->boot_done);
	spin_lock_init(&abox->tx_lock);
	spin_lock_init(&abox->cb_lock);
	INIT_LIST_HEAD(&abox->callbacks);

	memcpy(abox->fw_names, fw_names, sizeof(fw_names));

	abox->pmu = syscon_regmap_lookup_by_phandle(np, "samsung,pmu-syscon");
	if (IS_ERR(abox->pmu))
		return dev_err_probe(dev, PTR_ERR(abox->pmu),
				     "failed to look up PMU syscon\n");

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "sram");
	if (!res)
		return -EINVAL;
	abox->sram_pa = res->start;
	abox->sram_size = resource_size(res);
	abox->sram = devm_platform_ioremap_resource_byname(pdev, "sram");
	if (IS_ERR(abox->sram))
		return PTR_ERR(abox->sram);

	/* SFR window is shared with the ASoC component: map it
	 * non-exclusively so the ASoC driver can request it too. */
	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "sfr");
	if (!res)
		return -EINVAL;
	abox->sfr = devm_ioremap(dev, res->start, resource_size(res));
	if (!abox->sfr)
		return -ENOMEM;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "gicd");
	if (!res)
		return -EINVAL;
	abox->gicd_pa = res->start;
	abox->gicd = devm_ioremap_resource(dev, res);
	if (IS_ERR(abox->gicd))
		return PTR_ERR(abox->gicd);

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, "gicc");
	if (!res)
		return -EINVAL;
	abox->gicc_pa = res->start;
	abox->gicc = devm_ioremap_resource(dev, res);
	if (IS_ERR(abox->gicc))
		return PTR_ERR(abox->gicc);

	abox->dram = devm_ioremap_wc(dev, abox->dram_pa,
				     min_t(resource_size_t, abox->dram_size,
					   ABOX_DRAM_MAP_SIZE));
	if (!abox->dram)
		return -ENOMEM;
	dev_info(dev, "dram pa=%pa size=%zu va=%p map=%zu\n", &abox->dram_pa,
		 (size_t)abox->dram_size, abox->dram,
		 (size_t)min_t(resource_size_t, abox->dram_size,
			       ABOX_DRAM_MAP_SIZE));

	/*
	 * exynos-iommu attach only calls __sysmmu_enable() when the
	 * SysMMU device is runtime-active; at probe time it is suspended
	 * (autosuspend), so VM stays disabled and RDMA/DSP DMA passes
	 * IOVAs through as physical addresses (garbage data). Resume it
	 * first and hold the reference for the module lifetime.
	 */
	{
		struct device_node *iommu_np =
			of_parse_phandle(np, "iommus", 0);
		struct platform_device *sysmmu_pdev = iommu_np ?
			of_find_device_by_node(iommu_np) : NULL;

		if (sysmmu_pdev) {
			pm_runtime_get_sync(&sysmmu_pdev->dev);
			dev_info(dev, "sysmmu %s runtime-resumed\n",
				 dev_name(&sysmmu_pdev->dev));
			put_device(&sysmmu_pdev->dev);
		}
		of_node_put(iommu_np);
	}

	/*
	 * Ungate SysMMU_AUD Q-channel clocks (CMU_AUD +0x3068/0x306c,
	 * ENABLE|CLOCK_REQ). With VM enabled but QCH gated, DMA
	 * translations silently return zeros (verified: tone only
	 * audible after ungating). Bypass module did this by accident.
	 */
	{
		void __iomem *cmu = ioremap(0x18c00000, 0x4000);

		if (cmu) {
			writel(readl(cmu + 0x3068) | 3U, cmu + 0x3068);
			writel(readl(cmu + 0x306c) | 3U, cmu + 0x306c);
			dev_info(dev, "sysmmu qch S1=%08x S2=%08x\n",
				 readl(cmu + 0x3068), readl(cmu + 0x306c));
			iounmap(cmu);
		}
	}

	abox->domain = iommu_get_domain_for_dev(dev);
	if (!abox->domain)
		return dev_err_probe(dev, -EPROBE_DEFER,
				     "AUD SysMMU domain not ready\n");

	abox->irq = platform_get_irq(pdev, 0);
	if (abox->irq < 0)
		return abox->irq;

	if (abox_no_irq) {
		dev_info(dev, "no_irq=1: AP IRQ skipped, poll-drain only\n");
	} else {
		ret = devm_request_threaded_irq(dev, abox->irq, NULL, abox_irq_thread,
						IRQF_ONESHOT, dev_name(dev), abox);
		if (ret)
			return dev_err_probe(dev, ret, "failed to request IRQ\n");
	}

	pm_runtime_enable(dev);
	platform_set_drvdata(pdev, rproc);

	if (device_create_bin_file(dev, &bin_attr_log))
		dev_warn(dev, "failed to create log sysfs file\n");

	ret = devm_rproc_add(dev, rproc);
	if (ret) {
		device_remove_bin_file(dev, &bin_attr_log);
		pm_runtime_disable(dev);
		return dev_err_probe(dev, ret, "failed to register remoteproc\n");
	}

	return 0;
}

static void exynos2100_abox_remove(struct platform_device *pdev)
{
	device_remove_bin_file(&pdev->dev, &bin_attr_log);
	pm_runtime_disable(&pdev->dev);
}

static const struct of_device_id exynos2100_abox_of_match[] = {
	{ .compatible = "samsung,exynos2100-abox-rproc" },
	{ }
};
MODULE_DEVICE_TABLE(of, exynos2100_abox_of_match);

static struct platform_driver exynos2100_abox_driver = {
	.probe = exynos2100_abox_probe,
	.remove = exynos2100_abox_remove,
	.driver = {
		.name = "exynos2100-abox-rproc",
		.of_match_table = exynos2100_abox_of_match,
	},
};
module_platform_driver(exynos2100_abox_driver);

MODULE_AUTHOR("t2s contributors");
MODULE_DESCRIPTION("Samsung Exynos2100 ABOX audio DSP remoteproc driver");
MODULE_LICENSE("GPL");

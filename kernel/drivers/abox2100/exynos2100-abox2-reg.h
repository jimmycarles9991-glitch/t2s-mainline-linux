/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Registers of the Samsung Exynos2100 ABOX audio block (v3.1 SFR map,
 * abox_soc_31.h). Adapted from nyl's Exynos2400 map; differences applied:
 * UAIF stride is 0x10 (E2400 uses 0x20). FC lane value for RDMA3->SIFS0
 * taken verbatim from the stock Android SFR dump (0x204 = 0x00030000).
 */

#ifndef __SND_SOC_EXYNOS2100_ABOX2_REG_H
#define __SND_SOC_EXYNOS2100_ABOX2_REG_H

#include <linux/bits.h>

/* Block power (SYSPOWER: "DRAM on") */
#define ABOX2100_SYSPOWER_CTRL		0x0010
#define ABOX2100_SYSPOWER_STATUS	0x0014

/* Clock gating of the block */
#define ABOX2100_DYN_CLOCK_OFF0		0x0030
#define ABOX2100_DYN_CLOCK_OFF1		0x0034
#define ABOX2100_DYN_CLOCK_OFF2		0x0038
#define ABOX2100_QCHANNEL_DISABLE	0x0048

/* Routing of the mixers to the interfaces */
#define ABOX2100_ROUTE_CTRL0		0x0060
#define ABOX2100_ROUTE_UAIF_SPK_MASK(n)	GENMASK(8 * (n) + 3, 8 * (n))
/* Source of the speaker path of a UAIF: the SIFS n is selected with n + 1 */
#define ABOX2100_ROUTE_UAIF_SPK_SIFS(n)	((n) + 1)

/*
 * SPUS, the mixer of the playback streams. The function chain of two RDMA is
 * in each ABOX_SPUS_CTRL_FC register, 16 bits for each (vendor abox_soc_31.h
 * FUNC_CHAIN_SRC: IN bits 6:5, OUT bits 4:1, ASRC bit 0). OUT encoding
 * (vendor spus_outx_values): SIFS0=1, SIFS1=2, SIFS2=4, ... i.e. the lane
 * holds (n ? n << 1 : 1) << 1 for SIFS n. Stock RDMA3 lane is 0x3
 * (ASRC | OUT=SIFS0); RDMA8 has no ASRC (chains 8-11 are ASRC-free, the
 * basis of pulpoff's AP-direct route on E990).
 */
#define ABOX2100_SPUS_CTRL_FC(rdma)	(0x0200 + 4 * ((rdma) / 2))
#define ABOX2100_FC_SHIFT(rdma)		(16 * ((rdma) % 2))
/* IN+OUT fields of the lane (ASRC bit preserved separately by caller) */
#define ABOX2100_FC_CHAIN_MASK(rdma)	(GENMASK(6, 1) << ABOX2100_FC_SHIFT(rdma))
#define ABOX2100_FC_OUT_SIFS(n)		(((n) ? ((n) << 1) : 1) << 1)
/* Which SPUS chain feeds SIFS n>0: SIFS_SEL0 at 0x240, 4 bits per SIFS */
#define ABOX2100_SPUS_CTRL_SIFS_SEL(sifs)	(0x0240 + 4 * (((sifs) - 1) / 4))
#define ABOX2100_SIFS_SEL_SHIFT(sifs)		(8 * (((sifs) - 1) % 4))
#define ABOX2100_SPUS_CTRL_MIXP_FORMAT	0x0260
/* Format of the samples that the mixers of the SPUS work with */
#define ABOX2100_MIXP_FORMAT		GENMASK(4, 0)
#define ABOX2100_STMIX_FORMAT		GENMASK(20, 16)
#define ABOX2100_SPUS_CTRL_SIFS_CH_CTRL0	0x0264
#define ABOX2100_SIFS_CH_NUM_MASK(n)	GENMASK(8 * (n) + 2, 8 * (n))
#define ABOX2100_SIFS_CH_EN(n)		BIT(8 * (n) + 3)
#define ABOX2100_SPUS_CTRL_SIFS_CH_SEL0	0x0290
#define ABOX2100_SIFS_CH_SEL_SHIFT(n)	(8 * (n))
#define ABOX2100_SPUS_CTRL_SIFS_CNT(n)	(0x02a0 + 4 * (n))
#define ABOX2100_SPUS_CTRL_FLUSH		0x0270
/* SIFS flush bit: SIFS1 -> bit0 (vendor SIFS_FLUSH_L(x) = x-1) */
#define ABOX2100_SIFS_FLUSH(n)		BIT((n) - 1)
#define ABOX2100_FLUSH_MIXP		(BIT(28) | BIT(29))
#define ABOX2100_SPUS_LATENCY_CTRL0	0x02d0
/* ASRCx dummy-start bits 0..11 of LATENCY_CTRL0 */
#define ABOX2100_ASRC_DUMMY_START(n)	BIT(n)

/* Banks of the SRAM of the block that are used by the units of the SPUS */
#define ABOX2100_SPUS_SBANK_RDMA(rdma)	(0x0300 + 4 * (rdma))
#define ABOX2100_SPUS_SBANK_MIXP		0x0380
#define ABOX2100_SPUS_SBANK_SIDETONE	0x0390
#define ABOX2100_SPUS_SBANK_STMIX		0x0394
#define ABOX2100_SPUS_SBANK_USG		0x03a0
#define ABOX2100_SPUS_SBANK_BQF		0x03b0
#define ABOX2100_SPUS_SBANK_DRC		0x03c0
#define ABOX2100_SPUS_SBANK_DSG		0x03d0

/* UAIF, the digital audio interfaces (E2100 stride is 0x10) */
#define ABOX2100_UAIF_BASE(n)		(0x0c00 + 0x10 * (n))
#define ABOX2100_UAIF_CTRL0		0x00
#define ABOX2100_UAIF_CTRL0_START_FIFO_DIFF_SPK	GENMASK(27, 24)
#define ABOX2100_UAIF_CTRL0_START_FIFO_SIZE_SPK	GENMASK(19, 16)
#define ABOX2100_UAIF_CTRL0_SPK_FUNC		GENMASK(11, 9)
#define ABOX2100_UAIF_CTRL0_MODE			BIT(2)	/* 1: provides the clocks */
#define ABOX2100_UAIF_CTRL0_MIC_ENABLE		BIT(1)
#define ABOX2100_UAIF_CTRL0_SPK_ENABLE		BIT(0)
#define ABOX2100_UAIF_CTRL0_RESET		0x01880010
#define ABOX2100_UAIF_CTRL1		0x04
#define ABOX2100_UAIF_CTRL1_FORMAT			GENMASK(28, 24)
#define ABOX2100_UAIF_CTRL1_BCLK_POLARITY		BIT(23)
#define ABOX2100_UAIF_CTRL1_WS_MODE			BIT(22)	/* 1: DSP_A */
#define ABOX2100_UAIF_CTRL1_WS_POLAR		BIT(21)
#define ABOX2100_UAIF_CTRL1_SLOT_MAX		GENMASK(20, 18)
#define ABOX2100_UAIF_CTRL1_SBIT_MAX		GENMASK(17, 12)
#define ABOX2100_UAIF_CTRL1_VALID_STR		GENMASK(11, 6)
#define ABOX2100_UAIF_CTRL1_VALID_END		GENMASK(5, 0)
#define ABOX2100_UAIF_SPK_VOL_FACTOR	0x0c
#define ABOX2100_UAIF_SPK_VOL_UNITY		0x800000

/* RDMA, the DMA that reads the playback streams */
#define ABOX2100_RDMA_BASE(n)		(0x1000 + 0x100 * (n))
#define ABOX2100_RDMA_CTRL			0x00
#define ABOX2100_RDMA_CTRL_ENABLE		BIT(0)
#define ABOX2100_RDMA_CTRL_DUMMY_START	BIT(1)
#define ABOX2100_RDMA_CTRL_BUF_UPDATE	BIT(5)
#define ABOX2100_RDMA_CTRL_FORMAT		GENMASK(12, 8)
#define ABOX2100_RDMA_CTRL_BURST_LEN		GENMASK(22, 19)
#define ABOX2100_RDMA_BUF_STR		0x08
#define ABOX2100_RDMA_BUF_END		0x0c
#define ABOX2100_RDMA_BUF_OFFSET		0x10
#define ABOX2100_RDMA_STR_POINT		0x14
#define ABOX2100_RDMA_VOL_FACTOR		0x18
#define ABOX2100_RDMA_VOL_UNITY		0x800000
#define ABOX2100_RDMA_BIT_CTRL		0x24
#define ABOX2100_RDMA_BIT_CTRL_DST_BIT_WIDTH	GENMASK(17, 16)
#define ABOX2100_RDMA_STATUS		0x30
#define ABOX2100_RDMA_STATUS_PROGRESS		BIT(31)
/* v3.1 STATUS: period index and bytes-in-period (16-byte units) */
#define ABOX2100_RDMA_STATUS_RBUF_OFFSET	GENMASK(27, 20)
#define ABOX2100_RDMA_STATUS_RBUF_CNT	GENMASK(19, 0)
/* Address the RDMA reads from now, shifted by 4 (E2400 STATUS_ADD layout) */
#define ABOX2100_RDMA_STATUS_ADD		0x38
#define ABOX2100_RDMA_STATUS_ADD_ADDR		GENMASK(30, 0)

/* SPUM (capture side), vendor abox_soc_31.h offsets */
#define ABOX2100_ROUTE_CTRL3		0x0070
#define ABOX2100_SPUM_CTRL_FC0		0x0400
#define ABOX2100_SPUM_CTRL_SIFM_CH_CTRL0	0x0464
#define ABOX2100_SPUM_CTRL_ASRC_ID0	0x0480
#define ABOX2100_SPUM_SBANK_NSRC(n)	(0x0500 + 4 * (n))
#define ABOX2100_SPUM_SBANK_ASRC(n)	(0x0540 + 4 * (n))
#define ABOX2100_SPUM_ASRC_BASE		0x4000
#define ABOX2100_SPUM_ASRC_ITV		0x0100

/* WDMA, same register layout as RDMA */
#define ABOX2100_WDMA_BASE(n)		(0x3000 + 0x100 * (n))
#define ABOX2100_WDMA_CTRL		0x00
#define ABOX2100_WDMA_BUF_STR		0x08
#define ABOX2100_WDMA_BUF_END		0x0c
#define ABOX2100_WDMA_BUF_OFFSET	0x10
#define ABOX2100_WDMA_STR_POINT		0x14
#define ABOX2100_WDMA_VOL_FACTOR	0x18
#define ABOX2100_WDMA_VOL_CHANGE	0x1c
#define ABOX2100_WDMA_BIT_CTRL		0x24
#define ABOX2100_WDMA_STATUS		0x30

#endif /* __SND_SOC_EXYNOS2100_ABOX2_REG_H */

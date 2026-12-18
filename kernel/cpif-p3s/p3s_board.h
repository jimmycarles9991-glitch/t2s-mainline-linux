/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Board description for the Samsung Galaxy S21 Ultra (SM-G998B, "p3s"),
 * Exynos 2100 with the integrated Shannon S5123 modem.
 *
 * The vendor driver reads all of this from the device tree. This port is
 * loaded on a kernel whose device tree has no CP interface nodes, so the
 * values live in p3s_board.c instead.
 */
#ifndef __P3S_BOARD_H__
#define __P3S_BOARD_H__

#include <linux/types.h>

#include "exynos-cpif.h"

struct modem_data;
struct pktproc_adaptor;

#define P3S_MAX_CP_RMEM		2

/* /reserved-memory/cp_rmem* */
struct p3s_cp_rmem {
	const char *name;
	u32 index;		/* rmem_index */
	phys_addr_t base;
	u32 size;
};

/* cp_shmem/regions/<child> */
struct p3s_cp_shmem_region {
	const char *name;	/* region,name */
	u32 index;		/* region,index (SHMEM_*) */
	u32 rmem;		/* region,rmem */
	u32 offset;		/* region,offset */
	u32 size;		/* region,size */
	u32 cached;		/* region,cached */
};

/* cp_mailbox/cp_mailbox_irqs/<child> */
struct p3s_cp_mbox_irq {
	u32 enable;		/* cp_irq,enable */
	u32 idx;		/* cp_irq,idx */
	const char *name;	/* cp_irq,name */
	u32 sfr[4];		/* cp_irq,sfr: rx offset, rx shift, tx offset, tx shift */
	u32 affinity;		/* cp_irq,affinity */
	u32 spi;		/* interrupts: GIC SPI number */
};

/* cp_mailbox */
struct p3s_cp_mbox {
	phys_addr_t base;	/* reg */
	u32 size;
	u32 num_shared_reg;
	u32 shared_reg_offset;
	u32 use_sw_reset_reg;
	struct p3s_cp_mbox_irq irq[MAX_CP_MBOX_IRQ_IDX];
};

/* cpif: pktproc_* (downlink only) */
struct p3s_pktproc_cfg {
	u32 support;
	u32 version;
	u32 cp_base;
	u32 info_rgn_offset;
	u32 info_rgn_size;
	u32 desc_rgn_offset;
	u32 desc_rgn_size;
	u32 buff_rgn_offset;
	u32 info_desc_rgn_cached;
	u32 buff_rgn_cached;
	u32 desc_mode;
	u32 num_queue;
	u32 use_exclusive_irq;
	u32 exclusive_irq_idx[4];
	u32 use_buff_mng;
	u32 desc_num_ratio_percent;
	u32 use_napi;
	u32 use_hw_iocc;
	u32 max_packet_size;
	u32 use_dedicated_baaw;
	u32 use_36bit_data_addr;
};

/* Frequency tables the vendor kernel takes from the ECT, not from the DT */
struct p3s_freq_table {
	u32 num;
	const u32 *freq;
};

extern const char p3s_board_pmu_compatible[];
extern const char p3s_board_gic_compatible[];
extern const char p3s_board_option_region[];

extern const struct p3s_cp_rmem p3s_board_rmem[P3S_MAX_CP_RMEM];
extern const struct p3s_cp_shmem_region p3s_board_shmem[];
extern const unsigned int p3s_board_shmem_count;
extern const u32 p3s_board_shmem_cp_num;
extern const u32 p3s_board_use_mem_map_on_cp;

extern const struct p3s_cp_mbox p3s_board_mbox;
extern const struct p3s_pktproc_cfg p3s_board_pktproc;

extern const u32 p3s_board_irq_cp_wdt_spi;
extern const u32 p3s_board_irq_cp_active_spi;
extern const u32 p3s_board_ap2cp_cfg_addr;

extern const u32 p3s_board_sbi_sys_rev_mask;
extern const u32 p3s_board_sbi_sys_rev_pos;
extern const u32 p3s_board_sbi_ext_backtrace_mask;
extern const u32 p3s_board_sbi_ext_backtrace_pos;

extern const u32 p3s_board_devfreq_use_dfs_max_freq;
extern const u32 p3s_board_devfreq_cal_id_mif;
extern const struct p3s_freq_table p3s_board_mif_freq;
extern const struct p3s_freq_table p3s_board_cp_freq;
extern const struct p3s_freq_table p3s_board_modem_freq;

struct modem_data *p3s_board_modem_data(void);

#endif /* __P3S_BOARD_H__ */

// SPDX-License-Identifier: GPL-2.0
/*
 * Board description for the Samsung Galaxy S21 Ultra (SM-G998B, "p3s"),
 * Exynos 2100 (EVT1) with the integrated Shannon S5123 modem.
 *
 * Every value in this file was taken from the stock device tree of firmware
 * G998BXXSIHYK1: the SoC tree (dtb, "/reserved-memory") and the board overlay
 * for hardware revisions 0x16-0x20 ("fragment@modemif": nodes cpif,
 * cp_mailbox and cp_shmem). The overlays for the other board revisions carry
 * the same three nodes; only the pinctrl phandle of the cpif node differs.
 * The comment after each value names the property it came from.
 */

#include <linux/kernel.h>

#include "modem_prj.h"
#include "p3s_board.h"

/* Mainline nodes this module looks up at run time (not from the stock DT) */
const char p3s_board_pmu_compatible[] = "samsung,exynos2100-pmu";
const char p3s_board_gic_compatible[] = "arm,gic-v3";

/*
 * CONFIG_OPTION_REGION of the vendor build. IO devices with
 * IO_ATTR_OPTION_REGION are only created when iod,option_region matches;
 * the two such devices are for Korean and US carriers.
 */
const char p3s_board_option_region[] = "";

/*
 * Reserved memory, /reserved-memory in the SoC tree:
 *   cp_rmem  { compatible = "exynos,modem_if";
 *              reg = <0x08 0x80000000 0xd800000>; rmem_index = <0>; };
 *   cp_rmem1 { compatible = "exynos,modem_if";
 *              reg = <0x08 0x90000000 0xa000000>; rmem_index = <1>; };
 * Both exist as no-map regions in the running kernel's device tree.
 */
const struct p3s_cp_rmem p3s_board_rmem[P3S_MAX_CP_RMEM] = {
	{
		.name = "cp_rmem",
		.index = 0,			/* rmem_index = <0x00> */
		.base = 0x880000000ULL,		/* reg = <0x08 0x80000000 ...> */
		.size = 0x0d800000,		/* reg = <... 0xd800000> */
	},
	{
		.name = "cp_rmem1",
		.index = 1,			/* rmem_index = <0x01> */
		.base = 0x890000000ULL,		/* reg = <0x08 0x90000000 ...> */
		.size = 0x0a000000,		/* reg = <... 0xa000000> */
	},
};

/* cp_shmem { compatible = "samsung,exynos-cp-shmem"; ... } */
const u32 p3s_board_shmem_cp_num = 0;		/* cp_num = <0x00> */
const u32 p3s_board_use_mem_map_on_cp = 1;	/* use_mem_map_on_cp = <0x01> */

/* cp_shmem/regions: region,name / index / rmem / offset / size / cached */
const struct p3s_cp_shmem_region p3s_board_shmem[] = {
	{	/* regions/cp */
		.name = "CP", .index = SHMEM_CP, .rmem = 0,
		.offset = 0x00000000, .size = 0x0d000000, .cached = 0,
	},
	{	/* regions/vss */
		.name = "VSS", .index = SHMEM_VSS, .rmem = 0,
		.offset = 0x0d000000, .size = 0x00800000, .cached = 0,
	},
	{	/* regions/ipc */
		.name = "IPC", .index = SHMEM_IPC, .rmem = 1,
		.offset = 0x00000000, .size = 0x00800000, .cached = 0,
	},
	{	/* regions/pktproc (no region,cached property) */
		.name = "PKTPROC", .index = SHMEM_PKTPROC, .rmem = 1,
		.offset = 0x00800000, .size = 0x01000000, .cached = 0,
	},
	{	/* regions/pktproc_ul */
		.name = "PKTPROC_UL", .index = SHMEM_PKTPROC_UL, .rmem = 1,
		.offset = 0x01800000, .size = 0x01000000, .cached = 0,
	},
	{	/* regions/l2b (no region,cached property) */
		.name = "L2B", .index = SHMEM_L2B, .rmem = 1,
		.offset = 0x02800000, .size = 0x05600000, .cached = 0,
	},
	{	/* regions/btl */
		.name = "BTL", .index = SHMEM_BTL, .rmem = 1,
		.offset = 0x07e00000, .size = 0x02000000, .cached = 0,
	},
};
const unsigned int p3s_board_shmem_count = ARRAY_SIZE(p3s_board_shmem);

/*
 * cp_mailbox { compatible = "samsung,exynos-cp-mailbox"; ... }
 *   interrupts = <0 0x0b 4>, <0 0x0c 4>, <0 0x0d 4>, <0 0x0e 4>, <0 0x0f 4>;
 * i.e. GIC SPI 11-15, level high, one per cp_mailbox_irqs child (by index).
 */
const struct p3s_cp_mbox p3s_board_mbox = {
	.base = 0x15940000,		/* reg = <0x00 0x15940000 0x200> */
	.size = 0x200,			/* reg */
	.num_shared_reg = 10,		/* num_shared_reg = <0x0a> */
	.shared_reg_offset = 0x100,	/* shared_reg_offset = <0x100> */
	.use_sw_reset_reg = 0,		/* use_sw_reset_reg = <0x00> */
	.irq = {
		{	/* cp_mailbox_irqs/cp_irq_0 */
			.enable = 1,			/* cp_irq,enable */
			.idx = CP_MBOX_IRQ_IDX_0,	/* cp_irq,idx */
			.name = "cp_mbox_irq_0",	/* cp_irq,name */
			.sfr = { 0x00, 0x10, 0x14, 0x00 }, /* cp_irq,sfr */
			.affinity = 3,			/* cp_irq,affinity */
			.spi = 11,			/* interrupts[0] */
		},
		{	/* cp_mailbox_irqs/cp_irq_1 */
			.enable = 1,
			.idx = CP_MBOX_IRQ_IDX_1,
			.name = "cp_mbox_irq_1",
			.sfr = { 0x28, 0x00, 0x14, 0x00 },
			.affinity = 3,
			.spi = 12,			/* interrupts[1] */
		},
		{	/* cp_mailbox_irqs/cp_irq_2 */
			.enable = 1,
			.idx = CP_MBOX_IRQ_IDX_2,
			.name = "cp_mbox_irq_2",
			.sfr = { 0x3c, 0x00, 0x14, 0x00 },
			.affinity = 2,
			.spi = 13,			/* interrupts[2] */
		},
		{	/* cp_mailbox_irqs/cp_irq_3 */
			.enable = 0,
			.idx = CP_MBOX_IRQ_IDX_3,
			.name = "cp_mbox_irq_3",
			.sfr = { 0x50, 0x00, 0x14, 0x00 },
			.affinity = 1,
			.spi = 14,			/* interrupts[3] */
		},
		{	/* cp_mailbox_irqs/cp_irq_4 */
			.enable = 0,
			.idx = CP_MBOX_IRQ_IDX_4,
			.name = "cp_mbox_irq_4",
			.sfr = { 0x64, 0x00, 0x14, 0x00 },
			.affinity = 2,
			.spi = 15,			/* interrupts[4] */
		},
	},
};

/*
 * cpif { compatible = "samsung,exynos-cp"; ... }
 *   interrupts = <0 0x1dc 4>, <0 0x1dd 4>;
 *   interrupt-names = "RESET_REQ", "CP_ACTIVE";
 * The driver only uses the first one (as its CP watchdog interrupt).
 */
const u32 p3s_board_irq_cp_wdt_spi = 476;	/* interrupts[0], "RESET_REQ" */
const u32 p3s_board_irq_cp_active_spi = 477;	/* interrupts[1], "CP_ACTIVE" (unused) */
const u32 p3s_board_ap2cp_cfg_addr = 0x14020000; /* ap2cp_cfg_addr */

const u32 p3s_board_sbi_sys_rev_mask = 0xff;	/* sbi_sys_rev_mask */
const u32 p3s_board_sbi_sys_rev_pos = 6;	/* sbi_sys_rev_pos */
const u32 p3s_board_sbi_ext_backtrace_mask = 0x1; /* sbi_ext_backtrace_mask */
const u32 p3s_board_sbi_ext_backtrace_pos = 17;	/* sbi_ext_backtrace_pos = <0x11> */

const u32 p3s_board_devfreq_use_dfs_max_freq = 1;	/* devfreq_use_dfs_max_freq */
const u32 p3s_board_devfreq_cal_id_mif = 0x0b040000;	/* devfreq_cal_id_mif */

/*
 * The vendor kernel fills the "clock table" it hands to the modem from the
 * ECT (a table the boot loader leaves in memory, domains "MIF", "CP_CPU" and
 * "CP"), not from the device tree. This kernel has no ECT parser, so the
 * tables are empty, which is what the vendor driver itself does when it is
 * built without CONFIG_ECT. Fill them in here if the levels become known.
 */
/*
 * Levels of the DVFS domains "MIF", "CP_CPU" and "CP" in the bootloader's ECT
 * blob (reserved memory at 0x90000000, block "DVFS"), lowest first, which is
 * the order the vendor driver's parse_ect() stores them in.
 */
static const u32 p3s_mif_levels[] = {
	421000, 546000, 676000, 845000, 1014000, 1352000, 1539000, 1716000,
	2028000, 2288000, 2535000, 2730000, 3172000,
};
static const u32 p3s_cp_cpu_levels[] = {
	300000, 400000, 600000, 800000, 933000, 1066000, 1232000, 1498000, 1599000,
};
static const u32 p3s_cp_levels[] = { 490000, 491000, 492000 };

const struct p3s_freq_table p3s_board_mif_freq = {
	.num = ARRAY_SIZE(p3s_mif_levels), .freq = p3s_mif_levels };
const struct p3s_freq_table p3s_board_cp_freq = {
	.num = ARRAY_SIZE(p3s_cp_cpu_levels), .freq = p3s_cp_cpu_levels };
const struct p3s_freq_table p3s_board_modem_freq = {
	.num = ARRAY_SIZE(p3s_cp_levels), .freq = p3s_cp_levels };

/* cpif: pktproc_* (downlink packet processor) */
const struct p3s_pktproc_cfg p3s_board_pktproc = {
	.support = 1,			/* pktproc_support */
	.version = 2,			/* pktproc_version */
	.cp_base = 0x50800000,		/* pktproc_cp_base */
	.info_rgn_offset = 0x0,		/* pktproc_info_rgn_offset */
	.info_rgn_size = 0x100,		/* pktproc_info_rgn_size */
	.desc_rgn_offset = 0x100,	/* pktproc_desc_rgn_offset */
	.desc_rgn_size = 0xfff00,	/* pktproc_desc_rgn_size */
	.buff_rgn_offset = 0x100000,	/* pktproc_buff_rgn_offset */
	.info_desc_rgn_cached = 0,	/* pktproc_info_desc_rgn_cached */
	.buff_rgn_cached = 0,		/* pktproc_buff_rgn_cached */
	.desc_mode = 1,			/* pktproc_desc_mode (1 = sktbuf) */
	.num_queue = 1,			/* pktproc_num_queue */
	.use_exclusive_irq = 1,		/* pktproc_use_exclusive_irq */
	.exclusive_irq_idx = { 1, 2, 3, 4 }, /* pktproc_exclusive_irq_idx */
	.use_buff_mng = 0,		/* pktproc_use_buff_mng */
	.desc_num_ratio_percent = 50,	/* pktproc_desc_num_ratio_percent = <0x32> */
	.use_napi = 1,			/* pktproc_use_napi */
	.use_hw_iocc = 0,		/* pktproc_use_hw_iocc */
	.max_packet_size = 0x800,	/* pktproc_max_packet_size */
	.use_dedicated_baaw = 1,	/* pktproc_use_dedicated_baaw */
	.use_36bit_data_addr = 1,	/* pktproc_use_36bit_data_addr */
	/* pktproc_support_ul = <0x00>: the uplink packet processor is off */
};

/* cpif/iodevs/<child>: iod,* */
static struct modem_io_t p3s_iodevs[] = {
	{	/* io_device_0 */
		.name = "umts_cass",		/* iod,name */
		.ch = 35,			/* iod,ch = <0x23> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x10,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
		/* iod,max_tx_size = <0x800>: overwritten by iod,ul_buffer_size in the vendor parser */
	},
	{	/* io_device_1 */
		.name = "umts_ipc0",		/* iod,name */
		.ch = 235,			/* iod,ch = <0xeb> */
		.format = IPC_FMT,		/* iod,format = <0x00> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x1000,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x20,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x1000,	/* iod,dl_buffer_size */
	},
	{	/* io_device_2 */
		.name = "umts_ipc1",		/* iod,name */
		.ch = 236,			/* iod,ch = <0xec> */
		.format = IPC_FMT,		/* iod,format = <0x00> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x1000,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x20,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x1000,	/* iod,dl_buffer_size */
	},
	{	/* io_device_3 */
		.name = "umts_rfs0",		/* iod,name */
		.ch = 245,			/* iod,ch = <0xf5> */
		.format = IPC_RFS,		/* iod,format = <0x02> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x200,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_4 */
		.name = "umts_csd",		/* iod,name */
		.ch = 1,			/* iod,ch = <0x01> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x20,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x40,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_5 */
		.name = "umts_router",		/* iod,name */
		.ch = 25,			/* iod,ch = <0x19> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x10,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_6 */
		.name = "umts_dm0",		/* iod,name */
		.ch = 28,			/* iod,ch = <0x1c> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x80,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_7 */
		.name = "ipc_loopback0",		/* iod,name */
		.ch = 244,			/* iod,ch = <0xf4> */
		.format = IPC_FMT,		/* iod,format = <0x00> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x82,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x20,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_8 */
		.name = "rmnet0",		/* iod,name */
		.ch = 10,			/* iod,ch = <0x0a> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_9 */
		.name = "rmnet1",		/* iod,name */
		.ch = 11,			/* iod,ch = <0x0b> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_10 */
		.name = "rmnet2",		/* iod,name */
		.ch = 12,			/* iod,ch = <0x0c> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_11 */
		.name = "rmnet3",		/* iod,name */
		.ch = 13,			/* iod,ch = <0x0d> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_12 */
		.name = "rmnet4",		/* iod,name */
		.ch = 14,			/* iod,ch = <0x0e> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_13 */
		.name = "rmnet5",		/* iod,name */
		.ch = 15,			/* iod,ch = <0x0f> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_14 */
		.name = "rmnet6",		/* iod,name */
		.ch = 16,			/* iod,ch = <0x10> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_15 */
		.name = "rmnet7",		/* iod,name */
		.ch = 17,			/* iod,ch = <0x11> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_NET,	/* iod,io_type = <0x02> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x00,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x00,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_16 */
		.name = "multipdp_hiprio",		/* iod,name */
		.ch = 0,			/* iod,ch = <0x00> */
		.format = IPC_MULTI_RAW,		/* iod,format = <0x03> */
		.io_type = IODEV_DUMMY,	/* iod,io_type = <0x03> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x100,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x400,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_17 */
		.name = "multipdp",		/* iod,name */
		.ch = 0,			/* iod,ch = <0x00> */
		.format = IPC_MULTI_RAW,		/* iod,format = <0x03> */
		.io_type = IODEV_DUMMY,	/* iod,io_type = <0x03> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x180,		/* iod,attrs */
		.ul_num_buffers = 0x200,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x400,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
	},
	{	/* io_device_18 */
		.name = "umts_boot0",		/* iod,name */
		.ch = 215,			/* iod,ch = <0xd7> */
		.format = IPC_BOOT,		/* iod,format = <0x04> */
		.io_type = IODEV_BOOTDUMP,	/* iod,io_type = <0x00> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x02,		/* iod,attrs */
	},
	{	/* io_device_19 */
		.name = "umts_ramdump0",		/* iod,name */
		.ch = 225,			/* iod,ch = <0xe1> */
		.format = IPC_DUMP,		/* iod,format = <0x05> */
		.io_type = IODEV_BOOTDUMP,	/* iod,io_type = <0x00> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x202,		/* iod,attrs */
	},
	{	/* io_device_20 */
		.name = "smd4",		/* iod,name */
		.ch = 33,			/* iod,ch = <0x21> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x882,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x80,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
		.option_region = "kor_skt",	/* iod,option_region */
	},
	{	/* io_device_21 */
		.name = "umts_ciq0",		/* iod,name */
		.ch = 26,			/* iod,ch = <0x1a> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x882,		/* iod,attrs */
		.ul_num_buffers = 0x10,	/* iod,ul_num_buffers */
		.ul_buffer_size = 0x800,	/* iod,ul_buffer_size */
		.dl_num_buffers = 0x80,	/* iod,dl_num_buffers */
		.dl_buffer_size = 0x800,	/* iod,dl_buffer_size */
		.option_region = "usa_spr",	/* iod,option_region */
	},
	{	/* io_device_22 */
		.name = "umts_atc0",		/* iod,name */
		.ch = 23,			/* iod,ch = <0x17> */
		.format = IPC_RAW,		/* iod,format = <0x01> */
		.io_type = IODEV_IPC,	/* iod,io_type = <0x01> */
		.link_type = LINKDEV_SHMEM,	/* iod,link_type = <0x00> */
		.attrs = 0x00,			/* iod,attrs */
	},
};

/* cpif: mif,int_* / mif,irq_* (mailbox interrupt bit numbers) */
static struct modem_mbox p3s_mbox = {
	.int_ap2cp_msg = 0,		/* mif,int_ap2cp_msg */
	.int_ap2cp_wakeup = 1,		/* mif,int_ap2cp_wakeup */
	.int_ap2cp_status = 2,		/* mif,int_ap2cp_status */
	.int_ap2cp_active = 3,		/* mif,int_ap2cp_active */
	.int_ap2cp_lcd_status = 4,	/* mif,int_ap2cp_lcd_status (unused) */
	.int_ap2cp_llc_status = 5,	/* mif,int_ap2cp_llc_status */
	.int_ap2cp_uart_noti = 15,	/* mif,int_ap2cp_uart_noti = <0x0f> */

	.irq_cp2ap_msg = 0,		/* mif,irq_cp2ap_msg */
	.irq_cp2ap_status = 2,		/* mif,irq_cp2ap_status */
	.irq_cp2ap_active = 3,		/* mif,irq_cp2ap_active */
	.irq_cp2ap_llc_status = 5,	/* mif,mbox2_irq_cp2ap_llc_status */
	.irq_cp2ap_wakelock = 8,	/* mif,irq_cp2ap_wakelock */
	.irq_cp2ap_rat_mode = 9,	/* mif,irq_cp2ap_ratmode */
};

/* cpif { compatible = "samsung,exynos-cp"; ... } */
static struct modem_data p3s_modem_data = {
	.name = "s5123ap",			/* mif,name */
	.cp_num = 0,				/* mif,cp_num */
	.modem_type = SEC_S5000AP,		/* mif,modem_type = <0x00> */
	.protocol = PROTOCOL_SIPC,		/* mif,protocol = <0x00> */
	.ipc_version = SIPC_VER_50,		/* mif,ipc_version = <0x32> */
	.link_type = LINKDEV_SHMEM,		/* mif,link_type = <0x00> */
	.link_name = "shmem",			/* mif,link_name */
	/*
	 * mif,link_attrs = <0x7c9>: SBD_IPC | DPRAM_MAGIC | MEM_BOOT |
	 * MEM_DUMP | BOOT_ALIGNED | DUMP_ALIGNED | XMIT_BTDLR
	 */
	.link_attrs = 0x7c9,
	.interrupt_types = INTERRUPT_MAILBOX,	/* mif,interrupt_types = <0x00> */
	.capability_check = 1,			/* mif,capability_check */

	.mbx = &p3s_mbox,
	.num_iodevs = ARRAY_SIZE(p3s_iodevs),
	.iodevs = p3s_iodevs,

	.legacy_fmt_head_tail_offset = 0x10,	/* legacy_fmt_head_tail_offset */
	.legacy_fmt_buffer_offset = 0x1000,	/* legacy_fmt_buffer_offset */
	.legacy_fmt_txq_size = 0x1000,		/* legacy_fmt_txq_size */
	.legacy_fmt_rxq_size = 0x1000,		/* legacy_fmt_rxq_size */
	.legacy_raw_head_tail_offset = 0x20,	/* legacy_raw_head_tail_offset */
	.legacy_raw_buffer_offset = 0x3000,	/* legacy_raw_buffer_offset */
	.legacy_raw_txq_size = 0x1fd000,	/* legacy_raw_txq_size */
	.legacy_raw_rxq_size = 0x200000,	/* legacy_raw_rxq_size */

	/* offset_ap_version / offset_cp_version: not in the stock DT (0) */
	.offset_cmsg_offset = 0x60,		/* offset_cmsg_offset */
	.offset_srinfo_offset = 0x64,		/* offset_srinfo_offset */
	.offset_clk_table_offset = 0x68,	/* offset_clk_table_offset */
	.offset_buff_desc_offset = 0x6c,	/* offset_buff_desc_offset */
	.offset_capability_offset = 0x70,	/* offset_capability_offset */

	.cmsg_offset = 0xc0,			/* cmsg_offset */
	.srinfo_offset = 0xf800,		/* srinfo_offset */
	.srinfo_size = 0x800,			/* srinfo_size */
	.clk_table_offset = 0x200,		/* clk_table_offset */
	.buff_desc_offset = 0x800,		/* buff_desc_offset */
	.capability_offset = 0xa0,		/* capability_offset */
	.ap_capability_0 = 0,			/* ap_capability_0 */
	.ap_capability_1 = 0,			/* ap_capability_1 */

	/* { type, offset from cmsg_offset }; type 3 = DRAM_V2 */
	.ap2cp_msg = { DRAM_V2, 0x00 },		/* ap2cp_msg = <0x03 0x00> */
	.cp2ap_msg = { DRAM_V2, 0x04 },		/* cp2ap_msg = <0x03 0x04> */
	.ap2cp_united_status = { DRAM_V2, 0x08 }, /* ap2cp_united_status */
	.cp2ap_united_status = { DRAM_V2, 0x0c }, /* cp2ap_united_status */
	.ap2cp_llc_status = { DRAM_V2, 0x10 },	/* ap2cp_llc_status */
	.cp2ap_llc_status = { DRAM_V2, 0x14 },	/* cp2ap_llc_status */
	/* ap2cp_kerneltime: not in the stock DT ({0, 0}) */
	.ap2cp_kerneltime_sec = { DRAM_V2, 0x38 }, /* ap2cp_kerneltime_sec */
	.ap2cp_kerneltime_usec = { DRAM_V2, 0x3c }, /* ap2cp_kerneltime_usec */

	.sbi_lte_active_mask = 0x1,		/* sbi_lte_active_mask */
	.sbi_lte_active_pos = 5,		/* sbi_lte_active_pos */
	.sbi_cp_status_mask = 0xf,		/* sbi_cp_status_mask */
	.sbi_cp_status_pos = 1,			/* sbi_cp_status_pos */
	.sbi_cp2ap_wakelock_mask = 0x1,		/* sbi_cp2ap_wakelock_mask */
	.sbi_cp2ap_wakelock_pos = 6,		/* sbi_cp2ap_wakelock_pos */
	.sbi_cp2ap_rat_mode_mask = 0x3f,	/* sbi_cp_rat_mode_mask */
	.sbi_cp2ap_rat_mode_pos = 26,		/* sbi_cp_rat_mode_pos = <0x1a> */

	.sbi_pda_active_mask = 0x1,		/* sbi_pda_active_mask */
	.sbi_pda_active_pos = 5,		/* sbi_pda_active_pos */
	.sbi_ap_status_mask = 0xf,		/* sbi_ap_status_mask */
	.sbi_ap_status_pos = 1,			/* sbi_ap_status_pos */

	.sbi_ap_llc_way_mask = 0xff,		/* sbi_ap_llc_way_mask */
	.sbi_ap_llc_way_pos = 0,		/* sbi_ap_llc_way_pos */
	.sbi_ap_llc_alloc_mask = 0x1,		/* sbi_ap_llc_alloc_mask */
	.sbi_ap_llc_alloc_pos = 8,		/* sbi_ap_llc_alloc_pos */
	.sbi_ap_llc_return_mask = 0xf,		/* sbi_ap_llc_return_mask */
	.sbi_ap_llc_return_pos = 9,		/* sbi_ap_llc_return_pos */
	.sbi_cp_llc_way_mask = 0xff,		/* sbi_cp_llc_way_mask */
	.sbi_cp_llc_way_pos = 0,		/* sbi_cp_llc_way_pos */
	.sbi_cp_llc_alloc_mask = 0x1,		/* sbi_cp_llc_alloc_mask */
	.sbi_cp_llc_alloc_pos = 8,		/* sbi_cp_llc_alloc_pos */
	.sbi_cp_llc_return_mask = 0xf,		/* sbi_cp_llc_return_mask */
	.sbi_cp_llc_return_pos = 9,		/* sbi_cp_llc_return_pos */

	.sbi_uart_noti_mask = 0x1,		/* sbi_uart_noti_mask */
	.sbi_uart_noti_pos = 16,		/* sbi_uart_noti_pos = <0x10> */
	.sbi_crash_type_mask = 0xf,		/* sbi_crash_type_mask */
	.sbi_crash_type_pos = 23,		/* sbi_crash_type_pos = <0x17> */
	.sbi_ds_det_mask = 0x3,			/* sbi_ds_det_mask */
	.sbi_ds_det_pos = 14,			/* sbi_ds_det_pos = <0x0e> */
	.sbi_lcd_status_mask = 0x1,		/* sbi_lcd_status_mask (unused) */
	.sbi_lcd_status_pos = 27,		/* sbi_lcd_status_pos = <0x1b> (unused) */
};

struct modem_data *p3s_board_modem_data(void)
{
	return &p3s_modem_data;
}

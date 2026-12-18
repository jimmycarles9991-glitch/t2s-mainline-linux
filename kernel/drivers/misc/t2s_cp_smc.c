// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_cp_smc.c - Exynos CP (Shannon modem) bring-up on Galaxy S21 (t2s).
 *
 * The CP power/reset/firmware verification is owned by the secure firmware
 * (EL3 harx) and reached from EL1 through SMC calls (stock cpif modem_v1.h:
 * SMC_ID 0x82000700, SMC_ID_CLK 0x82001011).  CP_CTRL_S/CP_CTRL_NS in the PMU
 * are also only reachable through the same SMC (READ_CTRL=3, WRITE_CTRL=4);
 * all other CP PMU registers are plain MMIO at PMU_BASE (exynos2100 layout
 * from stock pmucal_cp_exynos2100.h).
 *
 * Staged bring-up through the module parameter "stage":
 *   0 - nothing (only the legacy "mode" SMC is issued)
 *   1 - read-only state dump (PMU CP block + CP_CTRL_S/NS via SMC)
 *   2 - CP power init (stock cal_cp_init sequence, if CP is off)
 *   3 - + RE_INIT security request (mode 2)
 *   4 - + load BOOT/MAIN from radio and TOC check (mode 7)
 *   5 - + VSS verify (mode 12)
 *   6 - + MAIN / normal boot SMC (mode 0, continue loop mode 8)
 *
 * Load manually: insmod t2s_cp_smc.ko stage=N
 * Progress is fsync'ed to /root/cpboot.log so a CP/SMC-induced reset does
 * not hide how far the sequence got.
 */
#include <linux/module.h>
#include <linux/io.h>
#include <linux/sizes.h>
#include <linux/fs.h>
#include <linux/kernel_read_file.h>
#include <linux/firmware.h>
#include <linux/unaligned.h>
#include <linux/moduleparam.h>
#include <linux/arm-smccc.h>
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/interrupt.h>
#include <linux/miscdevice.h>
#include <linux/poll.h>
#include <linux/skbuff.h>
#include <linux/wait.h>
#include <linux/uaccess.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/irqdomain.h>

#define SMC_ID			0x82000700UL
#define SMC_ID_CLK		0x82001011UL
#define SSS_CLK_ENABLE		0
#define SSS_CLK_DISABLE		1

/* SMC sub-commands on SMC_ID (stock pmucal_cp.h) */
#define SMC_READ_CTRL		3
#define SMC_WRITE_CTRL		4
#define CP_CTRL_S_IDX		0
#define CP_CTRL_NS_IDX		1

#define CP_BOOT_MODE_NORMAL		0
#define CP_BOOT_RE_INIT			2
#define CP_BOOT_MODE_MANUAL		7
#define CP_BOOT_MODE_VSS		12
#define CP_BOOT_REQ_CP_RAM_LOGGING	5
#define CP_CHECK_SIGN_NOT_FINISH	0x100
#define MODE_CP_CHECK_CONTINUE		0x8

/* PMU block (exynos2100: base 0x15860000, offsets from stock
 * pmucal_cp_exynos2100.h / pmucal_cp.h) */
#define PMU_BASE		0x15860000UL
#define PMU_VGPIO_TX_MONITOR	0x0a10
#define PMU_CP_CONFIGURATION	0x3900
#define PMU_CP_STATUS		0x3904
#define PMU_CP_CTRL_NS		0x3910
#define PMU_CP_CTRL_S		0x3914
#define PMU_CP_OUT		0x3920
#define PMU_CP_IN		0x3924
#define PMU_CP_INT_EN		0x3944
#define PMU_SYSTEM_OUT		0x3c20

/* CP firmware TOC in the radio partition (sda16), decoded 2026-12-17:
 * header: magic TOC, cp_addr 0x40000000, toc_size 0x410, 6 entries;
 * entry: name[16], cp_offset u32, size u32, crc u32, id u32;
 * payloads start at file offset 0x420, 0x1000-aligned, TOC order. */
#define RADIO_DEV	"/dev/sda16"
#define TOC_ENTRIES_MAX	17
#define CP_VIEW_BASE	0x40000000UL

static int mode = CP_BOOT_REQ_CP_RAM_LOGGING;
module_param(mode, int, 0644);
MODULE_PARM_DESC(mode, "legacy SMC mode issued at load (default 5 = REQ_CP_RAM_LOGGING, benign)");
static bool shmem_init = true;
module_param(shmem_init, bool, 0644);
MODULE_PARM_DESC(shmem_init, "initialise the CP IPC shmem header (DRAM only, safe)");
static int stage;
module_param(stage, int, 0644);
MODULE_PARM_DESC(stage, "bring-up stage 0..6 (see file header)");
static bool boot;
module_param(boot, bool, 0644);
MODULE_PARM_DESC(boot, "deprecated alias for stage=6");
static ulong smc_base = 0x880000000UL;
module_param(smc_base, ulong, 0644);
MODULE_PARM_DESC(smc_base, "CP base address passed to the boot SMC (EL3 view)");
static bool mapdump;
module_param(mapdump, bool, 0644);
MODULE_PARM_DESC(mapdump, "only dump LK's CP TOC + memory map, do not load");
static bool reset_cp = true;
module_param(reset_cp, bool, 0644);
MODULE_PARM_DESC(reset_cp, "reset the CP first when it is already powered (stage>=2)");
static u32 boot_magic = 0x424f4f54;
module_param(boot_magic, uint, 0644);
MODULE_PARM_DESC(boot_magic, "IPC magic written before the boot SMC (\"BOOT\" default)");

static void __iomem *pmu;

/* progress log to /root/cpboot.log, fsync'ed per line: a CP/SMC-induced
 * reset must not hide how far the boot sequence got */
static void cp_log(const char *fmt, ...)
{
	char buf[256];
	va_list ap;
	int n;
	struct file *f;

	va_start(ap, fmt);
	n = vscnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	f = filp_open("/root/cpboot.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
	if (IS_ERR(f))
		return;
	kernel_write(f, buf, n, NULL);
	vfs_fsync(f, 0);
	filp_close(f, NULL);
}

#define FMT_CH_ID	2	/* umts_ipc0 */
#define RFS_CH_ID	10	/* umts_rfs0 */

static struct {
	struct miscdevice misc;
	wait_queue_head_t wq;
	spinlock_t lock;	/* tx/rx ring access */
	struct sk_buff_head rxq;
	void __iomem *mb;
	void __iomem *ipc;
	unsigned int irq;
	bool started;
} cpdev;

static void cp_boot_drain(void);

/* ---- PMU CP block helpers ------------------------------------------- */

static u32 pmu_rd(u32 off)
{
	return readl(pmu + off);
}

static void pmu_wr(u32 off, u32 val)
{
	writel(val, pmu + off);
}

static void pmu_set(u32 off, u32 mask)
{
	pmu_wr(off, pmu_rd(off) | mask);
}

static void pmu_clr(u32 off, u32 mask)
{
	pmu_wr(off, pmu_rd(off) & ~mask);
}

static int pmu_wait(u32 off, u32 mask, u32 val, u32 timeout_us,
		    const char *what)
{
	u32 t = 0;

	while ((pmu_rd(off) & mask) != val) {
		if (t++ > timeout_us) {
			cp_log("t2s-cp: WAIT TIMEOUT %s off=%#x val=%#x\n",
			       what, off, pmu_rd(off));
			return -ETIMEDOUT;
		}
		udelay(1);
	}
	cp_log("t2s-cp: wait %s ok (%#x)\n", what, pmu_rd(off));
	return 0;
}

/* CP_CTRL_S/NS live behind EL3: returns 0 and the value, or the EL3 error
 * (stock pmucal_smc_read: low 16 bits error, data in the high 16 bits). */
static long cp_ctrl_rd(u32 idx, u32 *val)
{
	struct arm_smccc_res lo, hi;

	arm_smccc_smc(SMC_ID, SMC_READ_CTRL, 0, idx, 0, 0, 0, 0, &lo);
	if (lo.a0 & 0xffff)
		return (long)(lo.a0 & 0xffff);
	arm_smccc_smc(SMC_ID, SMC_READ_CTRL, 1, idx, 0, 0, 0, 0, &hi);
	if (hi.a0 & 0xffff)
		return (long)(hi.a0 & 0xffff);
	*val = (((hi.a0 >> 16) & 0xffff) << 16) | ((lo.a0 >> 16) & 0xffff);
	return 0;
}

static long cp_ctrl_wr(u32 idx, u32 val)
{
	struct arm_smccc_res r;

	arm_smccc_smc(SMC_ID, SMC_WRITE_CTRL, val, idx, 0, 0, 0, 0, &r);
	return (long)r.a0;
}

static long cp_ctrl_set(u32 idx, u32 bits)
{
	u32 v;
	long ret = cp_ctrl_rd(idx, &v);

	if (ret)
		return ret;
	cp_log("t2s-cp: ctrl%d %#x -> %#x\n", idx, v, v | bits);
	return cp_ctrl_wr(idx, v | bits);
}

static long cp_ctrl_clr(u32 idx, u32 bits)
{
	u32 v;
	long ret = cp_ctrl_rd(idx, &v);

	if (ret)
		return ret;
	cp_log("t2s-cp: ctrl%d %#x -> %#x\n", idx, v, v & ~bits);
	return cp_ctrl_wr(idx, v & ~bits);
}

static void cp_state_dump(const char *tag)
{
	u32 s = 0, ns = 0;
	long rs, rns;

	rs = cp_ctrl_rd(CP_CTRL_S_IDX, &s);
	rns = cp_ctrl_rd(CP_CTRL_NS_IDX, &ns);
	cp_log("t2s-cp: [%s] CFG=%#x STATUS=%#x OUT=%#x IN=%#x INT_EN=%#x "
	       "SYS_OUT=%#x VGPIO=%#x CTRL_S=%#x(%ld) CTRL_NS=%#x(%ld)\n",
	       tag, pmu_rd(PMU_CP_CONFIGURATION), pmu_rd(PMU_CP_STATUS),
	       pmu_rd(PMU_CP_OUT), pmu_rd(PMU_CP_IN),
	       pmu_rd(PMU_CP_INT_EN), pmu_rd(PMU_SYSTEM_OUT),
	       pmu_rd(PMU_VGPIO_TX_MONITOR), s, rs, ns, rns);
}

/* stock cal_cp_init: power the CP block */
static int cp_power_init(void)
{
	long ret;
	int err;

	cp_log("t2s-cp: power init\n");
	pmu_clr(PMU_CP_OUT, 1 << 16);		/* disable dump pc no pg */
	ret = cp_ctrl_set(CP_CTRL_S_IDX, 1 << 3);
	cp_log("t2s-cp: CP_CTRL_S |= bit3 ret=%#lx\n", ret);
	if (ret)
		return -EIO;
	pmu_set(PMU_SYSTEM_OUT, 1 << 9);
	err = pmu_wait(PMU_VGPIO_TX_MONITOR, 1 << 29, 1 << 29, 200000,
		       "VGPIO_TX_MONITOR");
	if (err)
		return err;
	udelay(0x118);
	pmu_set(PMU_CP_OUT, 1 << 22);
	pmu_set(PMU_CP_CONFIGURATION, 1);
	err = pmu_wait(PMU_CP_STATUS, 1, 1, 200000, "CP_STATUS");
	if (err)
		return err;
	return pmu_wait(PMU_CP_IN, 1 << 4, 1 << 4, 200000, "CP_IN bit4");
}

/* stock cal_cp_reset_assert + cal_cp_reset_release (+ dump_pc_no_pg off) */
static int cp_power_reset(void)
{
	long ret;
	int err;

	cp_log("t2s-cp: power reset (assert)\n");
	pmu_clr(PMU_CP_OUT, 1 << 16);
	pmu_clr(PMU_CP_CONFIGURATION, 1);
	err = pmu_wait(PMU_CP_STATUS, 1, 0, 200000, "CP_STATUS==0");
	if (err)
		return err;
	udelay(5000);
	cp_log("t2s-cp: power reset (release)\n");
	pmu_set(PMU_SYSTEM_OUT, 1 << 9);
	err = pmu_wait(PMU_VGPIO_TX_MONITOR, 1 << 29, 1 << 29, 200000,
		       "VGPIO_TX_MONITOR");
	if (err)
		return err;
	udelay(0x118);
	ret = cp_ctrl_set(CP_CTRL_NS_IDX, 1 << 5);
	cp_log("t2s-cp: CP_CTRL_NS |= bit5 ret=%#lx\n", ret);
	if (ret)
		return -EIO;
	ret = cp_ctrl_clr(CP_CTRL_NS_IDX, 1 << 4);
	cp_log("t2s-cp: CP_CTRL_NS &= ~bit4 ret=%#lx\n", ret);
	if (ret)
		return -EIO;
	pmu_set(PMU_CP_CONFIGURATION, 1);
	err = pmu_wait(PMU_CP_STATUS, 1, 1, 200000, "CP_STATUS");
	if (err)
		return err;
	err = pmu_wait(PMU_CP_IN, 1 << 4, 1 << 4, 200000, "CP_IN bit4");
	if (err)
		return err;
	pmu_set(PMU_CP_INT_EN, 1 << 3);
	cp_log("t2s-cp: CP_INT_EN |= bit3 (%#x)\n", pmu_rd(PMU_CP_INT_EN));
	return 0;
}

/* ---- CP firmware TOC ------------------------------------------------- */

struct cp_toc_entry {
	char name[13];
	u32 cp_off, size, crc, id;
	u32 b_off;
};

/* TOC header (entry 0): magic[12], b_off, m_off = CP address, size, crc, cnt */
static int cp_toc_parse(struct cp_toc_entry *ents, int max,
			struct cp_toc_entry *toc_hdr)
{
	struct file *f;
	u8 *hdr;
	ssize_t n;
	u32 nents;
	int i, cnt = 0;

	f = filp_open(RADIO_DEV, O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);
	hdr = kzalloc(0x1000, GFP_KERNEL);
	if (!hdr) {
		filp_close(f, NULL);
		return -ENOMEM;
	}
	n = kernel_read(f, hdr, 0x1000, NULL);
	if (n < 0x40 || memcmp(hdr, "TOC", 3)) {
		pr_err("t2s-cp-smc: radio TOC magic missing (n=%zd)\n", n);
		kfree(hdr);
		filp_close(f, NULL);
		return -EINVAL;
	}
	nents = get_unaligned_le32(hdr + 0x1c);
	if (toc_hdr) {
		memcpy(toc_hdr->name, hdr, 12);
		toc_hdr->name[12] = 0;
		toc_hdr->b_off = get_unaligned_le32(hdr + 0x0c);
		toc_hdr->cp_off = get_unaligned_le32(hdr + 0x10);
		toc_hdr->size = get_unaligned_le32(hdr + 0x14);
		toc_hdr->crc = get_unaligned_le32(hdr + 0x18);
		toc_hdr->id = nents;
	}
	cp_log("t2s-cp: radio TOC cp_addr=%#x toc_size=%#x entries=%u\n",
	       get_unaligned_le32(hdr + 0x10), get_unaligned_le32(hdr + 0x14),
	       nents);
	for (i = 0; i < nents && i < max; i++) {
		const u8 *e = hdr + i * 0x20;

		memcpy(ents[cnt].name, e, 12);
		ents[cnt].name[12] = 0;
		ents[cnt].b_off = get_unaligned_le32(e + 12);
		ents[cnt].cp_off = get_unaligned_le32(e + 16);
		ents[cnt].size = get_unaligned_le32(e + 20);
		ents[cnt].crc = get_unaligned_le32(e + 24);
		ents[cnt].id = get_unaligned_le32(e + 28);
		cp_log("t2s-cp:   %-8s b_off=%#010x cp_off=%#010x size=%#010x crc=%#010x cnt=%u\n",
		       ents[cnt].name, ents[cnt].b_off, ents[cnt].cp_off,
		       ents[cnt].size, ents[cnt].crc, ents[cnt].id);
		cnt++;
	}
	kfree(hdr);
	filp_close(f, NULL);
	return cnt;
}

/* Copy one TOC payload from radio into SHMEM_CP at its CP-view offset. */
static int cp_load_payload(struct cp_toc_entry *ent, void __iomem *cp_base)
{
	struct file *f;
	void __iomem *dst;
	u8 *buf;
	u64 done = 0;
	loff_t pos;
	int ret = 0;

	if (ent->cp_off < CP_VIEW_BASE) {
		cp_log("t2s-cp: %s cp_off %#x below CP view base\n",
		       ent->name, ent->cp_off);
		return -EINVAL;
	}
	f = filp_open(RADIO_DEV, O_RDONLY, 0);
	if (IS_ERR(f))
		return PTR_ERR(f);
	buf = kmalloc(SZ_1M, GFP_KERNEL);
	if (!buf) {
		filp_close(f, NULL);
		return -ENOMEM;
	}
	dst = cp_base + (ent->cp_off - CP_VIEW_BASE);
	pos = ent->b_off;
	while (done < ent->size) {
		u32 len = min_t(u64, SZ_1M, ent->size - done);
		ssize_t n = kernel_read(f, buf, len, &pos);

		if (n != len) {
			cp_log("t2s-cp: %s read %#llx+%u -> %zd\n",
			       ent->name, done, len, n);
			ret = -EIO;
			break;
		}
		memcpy_toio(dst + done, buf, len);
		done += len;
		if (!(done & (SZ_8M - 1)))
			cp_log("t2s-cp: %s copied %#llx\n", ent->name, done);
	}
	cp_log("t2s-cp: %s loaded %llu bytes @%#lx\n", ent->name, done,
	       ent->cp_off - CP_VIEW_BASE);
	kfree(buf);
	filp_close(f, NULL);
	return ret;
}

/* CP shared memory regions (from Android's live DT cp_shmem/regions,
 * documented in docs/MODEM.md). rmem1 base 0x8_90000000. */
#define CP_IPC_BASE	0x890000000ULL
#define CP_IPC_SIZE	SZ_8M

/* ---- boot sequence --------------------------------------------------- */

/* Legacy raw ring in the IPC region (stock link_device_memory_legacy.c):
 * +0x20 tx head, +0x24 tx tail, +0x28 rx head, +0x2c rx tail;
 * tx buffer 0x3000/0x1fd000, rx buffer 0x200000/0x200000. */
#define IPC_RAW_HT_OFF		0x20
#define IPC_RAW_TX_BUFF		0x3000
#define IPC_RAW_TX_SIZE		0x1fd000
#define IPC_RAW_RX_BUFF		0x200000
#define IPC_RAW_RX_SIZE		0x200000
#define SHM_IPC_MAGIC		0xaa
#define SIPC5_CFG_START		0xf8
#define SIPC5_CH_BOOT0		0xd7
#define UDL_DONE_REQ		0x900d
#define UDL_DONE_RESP		0xa00d
#define UDL_START_REQ		0x9f00	/* (15 << 8) | 0x9000 */
#define UDL_START_RESP		0xaf00

/* Send one 8-byte SIPC5 boot frame (4-byte header + u32 payload) and wait
 * for the CP's u32 reply. The CP bootloader polls the ring, so no mailbox
 * doorbell is required for the handshake. */
static bool mbox_ready;
static void cp_mbox_ring(void);

static int cp_boot_txrx(void __iomem *ipc, u32 req, u32 expect, u32 timeout_ms)
{
	u8 frame[8] = { SIPC5_CFG_START, SIPC5_CH_BOOT0, 8, 0, 0, 0, 0, 0 };
	u8 rx[8];
	u32 head, tail, pos, got;
	ktime_t deadline;
	u32 last_log = 0;

	put_unaligned_le32(req, frame + 4);
	head = readl(ipc + IPC_RAW_HT_OFF);
	pos = head % IPC_RAW_TX_SIZE;
	memcpy_toio(ipc + IPC_RAW_TX_BUFF + pos, frame, 8);
	writel(head + 8, ipc + IPC_RAW_HT_OFF);
	cp_log("t2s-cp: boot tx head=%u req=%#x (rx head=%u tail=%u)\n", head, req,
	       readl(ipc + IPC_RAW_HT_OFF + 8), readl(ipc + IPC_RAW_HT_OFF + 12));
	if (mbox_ready)
		cp_mbox_ring();

	deadline = ktime_add_ms(ktime_get(), timeout_ms);
	while (readl(ipc + IPC_RAW_HT_OFF + 8) == readl(ipc + IPC_RAW_HT_OFF + 12)) {
		if (ktime_after(ktime_get(), deadline)) {
			cp_log("t2s-cp: boot rx timeout (rx head=%u tail=%u tx head=%u)\n",
			       readl(ipc + IPC_RAW_HT_OFF + 8),
			       readl(ipc + IPC_RAW_HT_OFF + 12),
			       readl(ipc + IPC_RAW_HT_OFF));
			return -ETIMEDOUT;
		}
		usleep_range(100, 200);
		if (ktime_to_ms(ktime_get()) - last_log > 1000) {
			last_log = ktime_to_ms(ktime_get());
			cp_log("t2s-cp: waiting rx: head=%u tail=%u tx=%u/%u\n",
			       readl(ipc + IPC_RAW_HT_OFF + 8),
			       readl(ipc + IPC_RAW_HT_OFF + 12),
			       readl(ipc + IPC_RAW_HT_OFF),
			       readl(ipc + IPC_RAW_HT_OFF + 4));
		}
	}
	tail = readl(ipc + IPC_RAW_HT_OFF + 12);
	pos = tail % IPC_RAW_RX_SIZE;
	memcpy_fromio(rx, ipc + IPC_RAW_RX_BUFF + pos, 8);
	writel(tail + 8, ipc + IPC_RAW_HT_OFF + 12);
	got = get_unaligned_le32(rx + 4);
	cp_log("t2s-cp: boot rx tail=%u frame=%02x %02x %02x %02x %02x %02x %02x %02x\n",
	       tail, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5], rx[6], rx[7]);
	if (got != expect) {
		cp_log("t2s-cp: boot resp %#x != expected %#x\n", got, expect);
		return -EIO;
	}
	return 0;
}

static int cp_ring_init(void __iomem *ipc)
{
	/* magic selects the bootloader personality: "BOOT" (0x424f4f54)
	 * enters the SIPC boot handshake, 0xbdbd the normal IPC loop */
	writel(boot_magic, ipc);
	writel(1, ipc + 4);
	/* clear the legacy raw ring indices so the CP bootloader starts at 0 */
	writel(0, ipc + IPC_RAW_HT_OFF);
	writel(0, ipc + IPC_RAW_HT_OFF + 4);
	writel(0, ipc + IPC_RAW_HT_OFF + 8);
	writel(0, ipc + IPC_RAW_HT_OFF + 12);
	/* clear the CP bootloader's log ring counter (IPC+0x7ff000): with a
	 * stale count the bootloader discards its own log messages */
	writel(0, ipc + 0x7ff000);
	cp_log("t2s-cp: ipc magic=%#x access=%#x rings zeroed\n",
	       readl(ipc), readl(ipc + 4));
	return 0;
}

/* AP2CP interface config register (stock cpif ap2cp_cfg_addr): must be 1
 * before the CP bootloader proceeds. */
#define AP2CP_CFG_ADDR	0x14020000UL
#define IPC_CMSG_OFF	0xc0
#define IPC_CMSG_LEN	0x40
#define SBI_CP_STATUS_MASK 0xf
#define SBI_CP_STATUS_POS  1

static u32 ap2cp_write4;
module_param(ap2cp_write4, uint, 0644);
MODULE_PARM_DESC(ap2cp_write4, "experiment: value written to AP2CP+4 (0 = none)");

static int cp_ap2cp_cfg(void)
{
	void __iomem *cfg = ioremap(AP2CP_CFG_ADDR, SZ_64);
	u32 v;

	if (!cfg)
		return -ENOMEM;
	cp_log("t2s-cp: AP2CP before %#x %#x %#x %#x\n", readl(cfg),
	       readl(cfg + 4), readl(cfg + 8), readl(cfg + 12));
	writel(1, cfg);
	if (ap2cp_write4) {
		writel(ap2cp_write4, cfg + 4);
		cp_log("t2s-cp: AP2CP+4 <- %#x\n", ap2cp_write4);
	}
	v = readl(cfg);
	cp_log("t2s-cp: AP2CP after %#x %#x %#x %#x\n", v, readl(cfg + 4),
	       readl(cfg + 8), readl(cfg + 12));
	iounmap(cfg);
	return v == 1 ? 0 : -EIO;
}

/* Mailbox clock gates live in CMU_ALIVE at 0x15800000 (mainline
 * exynos2200.dtsi cmu_alive). The gate registers follow the CMU gate
 * convention: bit20 MANUAL, bit21 CG_VAL. */
#define CMU_ALIVE_BASE		0x15800000UL
#define CMU_ALIVE_SIZE		0x8000
#define CP_MBOX_BASE		0x15940000UL
#define CP_MBOX_SIZE		0x200
#define GATE_MANUAL_CGVAL	0x300000
/* APM_CP, AP_CP, AP_CP_S, CP_CHUB, SHARED_SRAM, APM_CP_1 */
static const u32 cp_mbox_gates[] = { 0x2074, 0x2084, 0x2088, 0x2094,
				    0x20a0, 0x20b8 };

/* stock mcu_ipc irq set 0: rx INTGR0(0x8) bit16, init INTMR0/INTCR0 */
#define MBOX_RX_INTGR		0x8
#define MBOX_RX_INTCR		0xc
#define MBOX_RX_INTMR		0x10
#define MBOX_TX_INTGR		0x1c
#define MBOX_RX_MASK		0xffff0000
#define MBOX_TX_MSG_BIT		0x1

static int cp_mbox_clk_enable(void)
{
	void __iomem *cmu = ioremap(CMU_ALIVE_BASE, CMU_ALIVE_SIZE);
	int i;

	if (!cmu)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(cp_mbox_gates); i++) {
		u32 off = cp_mbox_gates[i];
		u32 v;

		cp_log("t2s-cp: gate %#x reading\n", off);
		v = readl(cmu + off);
		if (stage < 9) {
			cp_log("t2s-cp: gate %#x = %#x (read-only)\n", off, v);
			continue;
		}
		cp_log("t2s-cp: gate %#x = %#x, forcing MANUAL|CG_VAL\n", off, v);
		writel(v | GATE_MANUAL_CGVAL, cmu + off);
		cp_log("t2s-cp: gate %#x -> %#x\n", off, readl(cmu + off));
	}
	iounmap(cmu);
	return 0;
}

static int cp_mbox_init(void)
{
	void __iomem *mb = ioremap(CP_MBOX_BASE, CP_MBOX_SIZE);
	int err = 0;

	if (!mb)
		return -ENOMEM;
	cp_log("t2s-cp: mbox sr regs %#x %#x %#x %#x %#x %#x %#x %#x\n",
	       readl(mb + 0x100), readl(mb + 0x104), readl(mb + 0x108),
	       readl(mb + 0x10c), readl(mb + 0x110), readl(mb + 0x114),
	       readl(mb + 0x118), readl(mb + 0x11c));
	cp_log("t2s-cp: mbox gr=%#x cr=%#x mr=%#x sr=%#x msr=%#x tx=%#x\n",
	       readl(mb + MBOX_RX_INTGR), readl(mb + MBOX_RX_INTCR),
	       readl(mb + MBOX_RX_INTMR), readl(mb + 0x14), readl(mb + 0x18),
	       readl(mb + MBOX_TX_INTGR));
	if (stage >= 9) {
		writel(MBOX_RX_MASK, mb + MBOX_RX_INTMR);
		writel(MBOX_RX_MASK, mb + MBOX_RX_INTCR);
		cp_log("t2s-cp: mbox after gr=%#x cr=%#x mr=%#x sr=%#x tx=%#x\n",
		       readl(mb + MBOX_RX_INTGR), readl(mb + MBOX_RX_INTCR),
		       readl(mb + MBOX_RX_INTMR), readl(mb + 0x14),
		       readl(mb + MBOX_TX_INTGR));
		mbox_ready = true;
	}
	iounmap(mb);
	return err;
}

/* AP2CP doorbell for the message interrupt (int_ap2cp_msg = 0) */
static void cp_mbox_ring(void)
{
	void __iomem *mb = ioremap(CP_MBOX_BASE, CP_MBOX_SIZE);

	if (!mb)
		return;
	writel(MBOX_TX_MSG_BIT, mb + MBOX_TX_INTGR);
	cp_log("t2s-cp: mbox ring tx=%#x\n", readl(mb + MBOX_TX_INTGR));
	iounmap(mb);
}

/* post-handshake: dump mailbox state and wait briefly for a CP2AP IRQ */
static void cp_mbox_poll(u32 timeout_ms)
{
	void __iomem *mb = ioremap(CP_MBOX_BASE, CP_MBOX_SIZE);
	ktime_t deadline;
	u32 sr;

	if (!mb)
		return;
	deadline = ktime_add_ms(ktime_get(), timeout_ms);
	do {
		sr = readl(mb + 0x14);
		if (sr)
			break;
		usleep_range(1000, 2000);
	} while (!ktime_after(ktime_get(), deadline));
	cp_log("t2s-cp: mbox post gr=%#x cr=%#x mr=%#x sr=%#x msr=%#x tx=%#x\n",
	       readl(mb + MBOX_RX_INTGR), readl(mb + MBOX_RX_INTCR),
	       readl(mb + MBOX_RX_INTMR), sr, readl(mb + 0x18),
	       readl(mb + MBOX_TX_INTGR));
	if (sr)
		writel(sr, mb + MBOX_RX_INTCR);
	iounmap(mb);
}

/* Post-boot AP2CP state: the CP writes its mailbox messages into this
 * block (CP view 0x82020000). Read-only unless ap2cp_write4 is set. */
static void cp_ap2cp_post(void)
{
	void __iomem *cfg = ioremap(AP2CP_CFG_ADDR, SZ_64);

	if (!cfg)
		return;
	cp_log("t2s-cp: post AP2CP %#x %#x %#x %#x %#x %#x %#x %#x\n",
	       readl(cfg), readl(cfg + 4), readl(cfg + 8), readl(cfg + 12),
	       readl(cfg + 16), readl(cfg + 20), readl(cfg + 24),
	       readl(cfg + 28));
	if (ap2cp_write4) {
		writel(ap2cp_write4, cfg + 4);
		cp_log("t2s-cp: AP2CP+4 <- %#x, readback %#x\n",
		       ap2cp_write4, readl(cfg + 4));
	}
	iounmap(cfg);
	{
		void __iomem *mb = ioremap(CP_MBOX_BASE, CP_MBOX_SIZE);
		int i;

		if (!mb)
			return;
		cp_log("t2s-cp: post MBOX %#x %#x gr=%#x cr=%#x mr=%#x sr=%#x tx=%#x\n",
		       readl(mb), readl(mb + 4),
		       readl(mb + MBOX_RX_INTGR), readl(mb + MBOX_RX_INTCR),
		       readl(mb + MBOX_RX_INTMR), readl(mb + 0x14),
		       readl(mb + MBOX_TX_INTGR));
		for (i = 0; i < 10; i += 2)
			cp_log("t2s-cp: post MBOX SR%d=%#x SR%d=%#x\n", i,
			       readl(mb + 0x100 + 4 * i), i + 1,
			       readl(mb + 0x104 + 4 * i));
		iounmap(mb);
	}
}

static int __maybe_unused cp_wait_status(void __iomem *ipc, u32 timeout_ms)
{
	ktime_t deadline = ktime_add_ms(ktime_get(), timeout_ms);
	u32 v, last_log = 0;

	while (!(((v = readl(ipc + IPC_CMSG_OFF + 0x0c)) >> SBI_CP_STATUS_POS) &
		 SBI_CP_STATUS_MASK)) {
		if (ktime_after(ktime_get(), deadline)) {
			cp_log("t2s-cp: CP status timeout, cp2ap_united=%#x\n", v);
			return -ETIMEDOUT;
		}
		usleep_range(100, 200);
		if (ktime_to_ms(ktime_get()) - last_log > 1000) {
			last_log = ktime_to_ms(ktime_get());
			cp_log("t2s-cp: waiting CP status, cp2ap_united=%#x ap2cp=%#x\n",
			       readl(ipc + IPC_CMSG_OFF + 0x0c),
			       readl(ipc + IPC_CMSG_OFF + 0x08));
		}
	}
	cp_log("t2s-cp: CP status set: cp2ap_united=%#x\n", v);
	return 0;
}

static int cp_boot_handshake(void __iomem *ipc)
{
	int err;

	err = cp_boot_txrx(ipc, UDL_DONE_REQ, UDL_DONE_RESP, 30000);
	if (!err)
		err = cp_boot_txrx(ipc, UDL_START_REQ, UDL_START_RESP, 30000);
	cp_log("t2s-cp: handshake err=%d\n", err);
	return err;
}

/* ---- boot channel device (/dev/umts_boot0) --------------------------- */

static void ring_copy_to(void __iomem *base, u32 ring_off, u32 size, u32 pos,
			 const void *src, u32 len)
{
	u32 first = min(len, size - pos);

	memcpy_toio(base + ring_off + pos, src, first);
	if (len > first)
		memcpy_toio(base + ring_off, (const u8 *)src + first, len - first);
}

static void ring_copy_from(void __iomem *base, u32 ring_off, u32 size,
			   u32 pos, void *dst, u32 len)
{
	u32 first = min(len, size - pos);

	memcpy_fromio(dst, base + ring_off + pos, first);
	if (len > first)
		memcpy_fromio((u8 *)dst + first, base + ring_off, len - first);
}

/* drain the legacy raw rx ring into the boot device queue */
static void cp_boot_drain(void)
{
	unsigned long flags;
	u32 head, tail, hdr, cfg, ch, len;
	struct sk_buff *skb;

	spin_lock_irqsave(&cpdev.lock, flags);
	while ((head = readl(cpdev.ipc + IPC_RAW_HT_OFF + 8)) !=
	       (tail = readl(cpdev.ipc + IPC_RAW_HT_OFF + 12))) {
		ring_copy_from(cpdev.ipc, IPC_RAW_RX_BUFF, IPC_RAW_RX_SIZE,
			       tail % IPC_RAW_RX_SIZE, &hdr, 4);
		hdr = get_unaligned_le32(&hdr);
		cfg = hdr & 0xff;
		ch = (hdr >> 8) & 0xff;
		len = hdr >> 16;
		if (len < 4 || len > 0x4000) {
			pr_err("t2s-cp: bad frame hdr=%#x\n", hdr);
			writel(head, cpdev.ipc + IPC_RAW_HT_OFF + 12);
			break;
		}
		if (len > 4) {
			skb = alloc_skb(len - 4, GFP_ATOMIC);
			if (!skb)
				break;
			skb_put(skb, len - 4);
			ring_copy_from(cpdev.ipc, IPC_RAW_RX_BUFF,
				       IPC_RAW_RX_SIZE,
				       (tail + 4) % IPC_RAW_RX_SIZE,
				       skb->data, len - 4);
			skb_queue_tail(&cpdev.rxq, skb);
		}
		pr_info("t2s-cp: rx ch=%#x cfg=%#x len=%u\n", ch, cfg, len);
		writel(tail + ALIGN(len, 4), cpdev.ipc + IPC_RAW_HT_OFF + 12);
	}
	spin_unlock_irqrestore(&cpdev.lock, flags);
	wake_up_interruptible(&cpdev.wq);
}

static irqreturn_t cp_mbox_irq(int irq, void *data)
{
	u32 sr = readl(cpdev.mb + 0x14);

	if (!sr)
		return IRQ_NONE;
	writel(sr, cpdev.mb + MBOX_RX_INTCR);
	pr_info("t2s-cp: mbox irq sr=%#x\n", sr);
	cp_boot_drain();
	return IRQ_HANDLED;
}

static int cp_boot_send(const u8 *data, size_t count)
{
	unsigned long flags;
	u8 hdr[4];
	u32 head, tail, pos, total = ALIGN(4 + count, 4);
	int err = 0;

	if (count > 0xfffc)
		return -EINVAL;
	hdr[0] = SIPC5_CFG_START;
	hdr[1] = SIPC5_CH_BOOT0;
	put_unaligned_le16(4 + count, hdr + 2);

	spin_lock_irqsave(&cpdev.lock, flags);
	head = readl(cpdev.ipc + IPC_RAW_HT_OFF);
	tail = readl(cpdev.ipc + IPC_RAW_HT_OFF + 4);
	if (((head - tail) & (IPC_RAW_TX_SIZE - 1)) + total > IPC_RAW_TX_SIZE) {
		err = -EAGAIN;
		goto out;
	}
	pos = head % IPC_RAW_TX_SIZE;
	ring_copy_to(cpdev.ipc, IPC_RAW_TX_BUFF, IPC_RAW_TX_SIZE, pos,
		     hdr, 4);
	ring_copy_to(cpdev.ipc, IPC_RAW_TX_BUFF, IPC_RAW_TX_SIZE,
		     (pos + 4) % IPC_RAW_TX_SIZE, data, count);
	writel(head + total, cpdev.ipc + IPC_RAW_HT_OFF);
out:
	spin_unlock_irqrestore(&cpdev.lock, flags);
	if (!err)
		cp_mbox_ring();
	return err ? err : count;
}

static ssize_t cp_boot_read(struct file *filp, char __user *buf, size_t count,
			   loff_t *ppos)
{
	struct sk_buff *skb;
	size_t n;
	int ret;

	cp_boot_drain();	/* poll mode: pull frames from the ring */
	if (skb_queue_empty(&cpdev.rxq)) {
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(cpdev.wq,
					       !skb_queue_empty(&cpdev.rxq));
		if (ret)
			return ret;
	}
	skb = skb_dequeue(&cpdev.rxq);
	if (!skb)
		return -EAGAIN;
	n = min(count, skb->len);
	if (copy_to_user(buf, skb->data, n)) {
		dev_kfree_skb(skb);
		return -EFAULT;
	}
	if (n < skb->len) {
		skb_pull(skb, n);
		skb_queue_head(&cpdev.rxq, skb);
	} else {
		dev_kfree_skb(skb);
	}
	return n;
}

static ssize_t cp_boot_write(struct file *filp, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	u8 *kbuf;
	ssize_t ret;

	kbuf = kmalloc(count, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;
	if (copy_from_user(kbuf, buf, count)) {
		kfree(kbuf);
		return -EFAULT;
	}
	ret = cp_boot_send(kbuf, count);
	kfree(kbuf);
	return ret;
}

static __poll_t cp_boot_poll(struct file *filp, poll_table *wait)
{
	__poll_t mask = 0;

	cp_boot_drain();
	poll_wait(filp, &cpdev.wq, wait);
	if (!skb_queue_empty(&cpdev.rxq))
		mask |= EPOLLIN | EPOLLRDNORM;
	return mask;
}

static const struct file_operations cp_boot_fops = {
	.owner = THIS_MODULE,
	.read = cp_boot_read,
	.write = cp_boot_write,
	.poll = cp_boot_poll,
};

static int cp_ipc_dev_start(void __iomem *ipc)
{
	struct device_node *gic;
	struct irq_domain *dom;
	unsigned int virq;
	int ret;

	init_waitqueue_head(&cpdev.wq);
	spin_lock_init(&cpdev.lock);
	skb_queue_head_init(&cpdev.rxq);
	cpdev.ipc = ipc;
	cpdev.mb = ioremap(CP_MBOX_BASE, CP_MBOX_SIZE);
	if (!cpdev.mb)
		return -ENOMEM;
	/* the GIC virq mapping is dynamic: resolve SPI 11 (hwirq 43) the
	 * same way a DT user would */
	gic = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	dom = gic ? irq_find_host(gic) : NULL;
	if (!dom) {
		cp_log("t2s-cp: GIC irq domain not found\n");
		iounmap(cpdev.mb);
		return -ENODEV;
	}
	virq = irq_create_mapping(dom, 32 + 11);
	cp_log("t2s-cp: SPI11 -> virq %u\n", virq);
	ret = request_irq(virq, cp_mbox_irq, IRQF_NO_THREAD,
			  "t2s-cp-mbox", NULL);
	cp_log("t2s-cp: request_irq(%u) ret=%d\n", virq, ret);
	if (ret) {
		/* no IRQ: the device still works in poll mode (read()
		 * drains the ring on demand) */
		cp_log("t2s-cp: continuing without IRQ (poll mode)\n");
		cpdev.irq = 0;
	} else {
		cpdev.irq = virq;
	}
	cpdev.misc.minor = MISC_DYNAMIC_MINOR;
	cpdev.misc.name = "umts_boot0";
	cpdev.misc.fops = &cp_boot_fops;
	ret = misc_register(&cpdev.misc);
	cp_log("t2s-cp: misc_register(umts_boot0) ret=%d\n", ret);
	cpdev.started = true;
	return ret;
}

/* ---- SBD descriptor region (stock sbd.h layout) --------------------- */

#define SBD_DESC_RGN_OFF	0x800
#define SBD_DESC_RGN_SIZE	0xf800
#define SBD_BUFF_RGN_OFF	0x10000
#define SBD_MAX_LINK_IDS	32

struct sbd_rb_desc {
	u16 ch, reserved, direction, signaling;
	u32 sig_mask;
	u16 length, id, buff_size, payload_offset;
} __packed;

struct sbd_rb_channel {
	u32 rb_desc_offset, buff_pos_array_offset;
} __packed;

struct sbd_global_desc {
	u32 version, num_channels, rpwp_array_offset;
	struct sbd_rb_channel rb_ch[SBD_MAX_LINK_IDS][2];
	struct sbd_rb_desc rb_desc[SBD_MAX_LINK_IDS][2];
} __packed;

/* SBD channels exactly as the stock t2s kernel enumerates them
 * (captured from /sys/devices/platform/cpif/sbd/region on Android,
 * 2026-12-18; saved in artifacts/modem-work/android_sbd_region.txt).
 * Order matters: the CP indexes its rings by these IDs.
 * (id, ch, ul_n, ul_size, dl_n, dl_size) */
struct sbd_chan {
	u16 ch;
	u16 ul_n, ul_size, dl_n, dl_size;
};
static const struct sbd_chan sbd_chans[] = {
	{ 0x23, 16, 0x800, 16, 0x800 },		/* cass */
	{ 0xeb, 16, 0x1000, 32, 0x1000 },		/* ipc0 */
	{ 0xec, 16, 0x1000, 32, 0x1000 },		/* ipc1 */
	{ 0xf5, 16, 0x800, 512, 0x800 },		/* rfs0 */
	{ 0x01, 32, 0x800, 64, 0x800 },		/* csd */
	{ 0x19, 16, 0x800, 16, 0x800 },		/* router */
	{ 0x1c, 16, 0x800, 128, 0x800 },		/* dm0 */
	{ 0xf4, 16, 0x800, 32, 0x800 },		/* loopback */
	{ 0x0a, 256, 0x800, 1024, 0x800 },	/* multi raw 0 (QoS hiprio) */
	{ 0x0b, 512, 0x800, 1024, 0x800 },	/* multi raw 1 */
};

struct sbd_rt {
	u32 ul_pos, ul_len, dl_pos, dl_len;	/* byte offsets in IPC */
	u32 ul_rp, ul_wp, dl_rp, dl_wp;		/* rpwp offsets in IPC */
	u32 ul_n, dl_n, ul_size, dl_size;
};
static struct sbd_rt sbd_rt[12];

/* Fill the SBD descriptor region like stock init_sbd_link/ create_sbd_mem_map. */
static void cp_sbd_init(void __iomem *ipc)
{
	struct sbd_global_desc *gd = (struct sbd_global_desc *)((u8 __iomem *)ipc + SBD_DESC_RGN_OFF);
	u16 *rpwp;
	u32 off, boff = SBD_BUFF_RGN_OFF;
	int i, dir, idx, nch = ARRAY_SIZE(sbd_chans);

	memset_io(ipc + SBD_DESC_RGN_OFF, 0, SBD_DESC_RGN_SIZE);
	gd->version = 1;
	gd->num_channels = nch;
	gd->rpwp_array_offset = SBD_DESC_RGN_OFF + sizeof(*gd);
	rpwp = (u16 *)((u8 __iomem *)ipc + gd->rpwp_array_offset);
	off = gd->rpwp_array_offset + 4 * sizeof(u16) * nch;
	for (i = 0; i < nch; i++) {
		for (dir = 0; dir < 2; dir++) {
			u32 n = dir ? sbd_chans[i].dl_n : sbd_chans[i].ul_n;
			u32 sz = dir ? sbd_chans[i].dl_size : sbd_chans[i].ul_size;
			u32 poff = off, loff = off + n * 4;

			memset_io((u8 __iomem *)ipc + poff, 0, n * 4);
			memset_io((u8 __iomem *)ipc + loff, 0, n * 4);
			for (idx = 0; idx < n; idx++)
				writel(boff + idx * sz,
				       (u8 __iomem *)ipc + poff + idx * 4);
			boff += n * sz;
			off = loff + n * 4;

			gd->rb_desc[i][dir].ch = sbd_chans[i].ch;
			gd->rb_desc[i][dir].direction = dir;
			gd->rb_desc[i][dir].signaling = 1;
			gd->rb_desc[i][dir].sig_mask = 0x80 | 0x01;
			gd->rb_desc[i][dir].length = n;
			gd->rb_desc[i][dir].id = i;
			gd->rb_desc[i][dir].buff_size = sz;
			gd->rb_desc[i][dir].payload_offset = 0;
			gd->rb_ch[i][dir].rb_desc_offset =
				SBD_DESC_RGN_OFF +
				offsetof(struct sbd_global_desc, rb_desc) +
				(i * 2 + dir) * sizeof(struct sbd_rb_desc);
			gd->rb_ch[i][dir].buff_pos_array_offset = poff;
			if (dir) {
				sbd_rt[i].dl_pos = poff;
				sbd_rt[i].dl_len = loff;
				sbd_rt[i].dl_n = n;
				sbd_rt[i].dl_size = sz;
			} else {
				sbd_rt[i].ul_pos = poff;
				sbd_rt[i].ul_len = loff;
				sbd_rt[i].ul_n = n;
				sbd_rt[i].ul_size = sz;
			}
		}
		sbd_rt[i].ul_rp = gd->rpwp_array_offset + 2 * i;
		sbd_rt[i].ul_wp = gd->rpwp_array_offset + 2 * (nch + i);
		sbd_rt[i].dl_rp = gd->rpwp_array_offset + 2 * (2 * nch + i);
		sbd_rt[i].dl_wp = gd->rpwp_array_offset + 2 * (3 * nch + i);
	}
	cp_log("t2s-cp: sbd init nch=%d desc_end=%#x buff_end=%#x\n",
	       nch, off, boff);
}

/* Drain one legacy rx ring: log SIPC5 frames and advance the tail. */
static void cp_drain_ring(void __iomem *ipc, u32 ht, u32 buff, u32 size,
			  const char *tag)
{
	u32 head = readl(ipc + ht), tail = readl(ipc + ht + 4);

	while (head != tail) {
		u8 tmp[64];
		u32 hdr, len, n;

		ring_copy_from(ipc, buff, size, tail % size, &hdr, 4);
		hdr = get_unaligned_le32(&hdr);
		len = hdr >> 16;
		if (len < 4 || len > size) {
			cp_log("t2s-cp: %s bad hdr %#x at %u\n", tag, hdr, tail);
			writel(head, ipc + ht + 4);
			break;
		}
		n = min(len, (u32)sizeof(tmp));
		ring_copy_from(ipc, buff, size, tail % size, tmp, n);
		cp_log("t2s-cp: %s ch=%#x cfg=%#x len=%u: %*phN\n", tag,
		       (hdr >> 8) & 0xff, hdr & 0xff, len, n, tmp);
		writel(tail + ALIGN(len, 4), ipc + ht + 4);
		tail = readl(ipc + ht + 4);
		head = readl(ipc + ht);
	}
}

/* ---- userspace SIPC channel devices (umts_ipc0 / umts_rfs0) ---------- */

struct cp_sipc_dev {
	struct miscdevice misc;
	const char *name;
	int sbd_id;
	u16 ch;
	wait_queue_head_t wq;
	struct sk_buff_head q;
	bool opened;
};
static struct cp_sipc_dev ipc_dev = { .name = "umts_ipc0", .sbd_id = FMT_CH_ID, .ch = 0xeb };
static struct cp_sipc_dev rfs_dev = { .name = "umts_rfs0", .sbd_id = RFS_CH_ID, .ch = 0xf5 };

/* queue an IPC4.1 payload for userspace */
static void cp_sipc_rx(struct cp_sipc_dev *d, const u8 *data, u32 len)
{
	struct sk_buff *skb = alloc_skb(len, GFP_ATOMIC);

	if (!skb)
		return;
	skb_put_data(skb, data, len);
	skb_queue_tail(&d->q, skb);
	wake_up_interruptible(&d->wq);
}

static void cp_sbd_drain(void __iomem *ipc, int id, const char *tag, bool serve);

/* misc_open stores the struct miscdevice in file->private_data */
static struct cp_sipc_dev *to_sipc(struct file *filp)
{
	return container_of(filp->private_data, struct cp_sipc_dev, misc);
}

static ssize_t cp_sipc_read(struct file *filp, char __user *buf, size_t count,
			   loff_t *ppos)
{
	struct cp_sipc_dev *d = to_sipc(filp);
	struct sk_buff *skb;
	size_t n;
	int ret;

	cp_boot_drain();	/* poll mode: pull from the rings */
	if (cpdev.ipc) {
		if (d == &ipc_dev)
			cp_sbd_drain(cpdev.ipc, FMT_CH_ID, "fmt", false);
		else if (d == &rfs_dev)
			cp_sbd_drain(cpdev.ipc, RFS_CH_ID, "rfs", true);
	}
	if (skb_queue_empty(&d->q)) {
		if (filp->f_flags & O_NONBLOCK)
			return -EAGAIN;
		ret = wait_event_interruptible(d->wq, !skb_queue_empty(&d->q));
		if (ret)
			return ret;
	}
	skb = skb_dequeue(&d->q);
	if (!skb)
		return -EAGAIN;
	n = min(count, (size_t)skb->len);
	if (copy_to_user(buf, skb->data, n)) {
		dev_kfree_skb(skb);
		return -EFAULT;
	}
	if (n < skb->len) {
		skb_pull(skb, n);
		skb_queue_head(&d->q, skb);
	} else {
		dev_kfree_skb(skb);
	}
	return n;
}

static ssize_t cp_sipc_write(struct file *filp, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	struct cp_sipc_dev *d = to_sipc(filp);
	u8 *kbuf, hdr[4];
	u32 total = ALIGN(4 + count, 4);
	unsigned long flags;
	u32 head, tail, pos;
	int ret;

	if (count > 0x1000)
		return -EINVAL;
	kbuf = kmalloc(count, GFP_KERNEL);
	if (!kbuf)
		return -ENOMEM;
	if (copy_from_user(kbuf, buf, count)) {
		kfree(kbuf);
		return -EFAULT;
	}
	hdr[0] = SIPC5_CFG_START;
	hdr[1] = d->ch;
	put_unaligned_le16(4 + count, hdr + 2);

	spin_lock_irqsave(&cpdev.lock, flags);
	head = readl(cpdev.ipc + sbd_rt[d->sbd_id].ul_wp);
	tail = readl(cpdev.ipc + sbd_rt[d->sbd_id].ul_rp);
	if ((head + 1) % sbd_rt[d->sbd_id].ul_n == tail) {
		spin_unlock_irqrestore(&cpdev.lock, flags);
		kfree(kbuf);
		return -EAGAIN;
	}
	pos = readl(cpdev.ipc + sbd_rt[d->sbd_id].ul_pos + 4 * head);
	memcpy_toio(cpdev.ipc + pos, hdr, 4);
	memcpy_toio(cpdev.ipc + pos + 4, kbuf, count);
	kfree(kbuf);
	writel(total, cpdev.ipc + sbd_rt[d->sbd_id].ul_len + 4 * head);
	wmb();
	writew((head + 1) % sbd_rt[d->sbd_id].ul_n,
	       cpdev.ipc + sbd_rt[d->sbd_id].ul_wp);
	spin_unlock_irqrestore(&cpdev.lock, flags);
	cp_mbox_ring();
	return count;
}

static __poll_t cp_sipc_poll(struct file *filp, poll_table *wait)
{
	struct cp_sipc_dev *d = to_sipc(filp);

	cp_boot_drain();
	poll_wait(filp, &d->wq, wait);
	return skb_queue_empty(&d->q) ? 0 : (EPOLLIN | EPOLLRDNORM);
}

static int cp_sipc_open(struct inode *inode, struct file *filp)
{
	to_sipc(filp)->opened = true;
	return 0;
}

static int cp_sipc_release(struct inode *inode, struct file *filp)
{
	to_sipc(filp)->opened = false;
	return 0;
}

static const struct file_operations cp_sipc_fops = {
	.owner = THIS_MODULE,
	.open = cp_sipc_open,
	.release = cp_sipc_release,
	.read = cp_sipc_read,
	.write = cp_sipc_write,
	.poll = cp_sipc_poll,
};

static int cp_sipc_dev_register(struct cp_sipc_dev *d)
{
	int ret;

	init_waitqueue_head(&d->wq);
	skb_queue_head_init(&d->q);
	d->misc.minor = MISC_DYNAMIC_MINOR;
	d->misc.name = d->name;
	d->misc.fops = &cp_sipc_fops;
	ret = misc_register(&d->misc);
	cp_log("t2s-cp: misc_register(%s) ret=%d\n", d->name, ret);
	return ret;
}

/* ---- RFS/NV service -------------------------------------------------- */

#define NV_SIZE		(1 << 20)
#define RFS_NV_READ	0x01
#define RFS_NV_WRITE	0x02
#define RFS_HDR_LEN	6

static char *nv_path = "/root/nv_data.bin";
module_param(nv_path, charp, 0644);
MODULE_PARM_DESC(nv_path, "NV image served to the CP over RFS (1 MiB, loaded into RAM)");
static u32 serve_s;
module_param(serve_s, uint, 0644);
MODULE_PARM_DESC(serve_s, "seconds to serve FMT/RFS after INIT_END");
static u8 *nv_buf;
/* RFS frames can span many SBD buffers: reassemble before handling */
#define RFS_RASM_SIZE	0x40000
static u8 *rfs_rbuf;
static u32 rfs_total, rfs_have;

static int cp_nv_load(void)
{
	struct file *f = filp_open(nv_path, O_RDONLY, 0);
	ssize_t n;

	if (IS_ERR(f))
		return PTR_ERR(f);
	nv_buf = kmalloc(NV_SIZE, GFP_KERNEL);
	if (!nv_buf) {
		filp_close(f, NULL);
		return -ENOMEM;
	}
	n = kernel_read(f, nv_buf, NV_SIZE, NULL);
	filp_close(f, NULL);
	if (n != NV_SIZE) {
		kfree(nv_buf);
		nv_buf = NULL;
		return -EIO;
	}
	return 0;
}

static u32 cp_rfs_handle(const u8 *in, u32 flen, u8 *out, u32 outmax)
{
	u32 total, off, len, rl, ok;
	u8 cmd, id;

	if (flen < RFS_HDR_LEN)
		return 0;
	total = get_unaligned_le32(in);
	cmd = in[4];
	id = in[5];
	if (total < RFS_HDR_LEN || total > flen)
		return 0;
	if (cmd == RFS_NV_READ && total >= 14) {
		off = get_unaligned_le32(in + 6);
		len = get_unaligned_le32(in + 10);
		len = min_t(u32, len, outmax - RFS_HDR_LEN - 9);
		ok = nv_buf && off <= NV_SIZE && len <= NV_SIZE - off;
		if (ok)
			memcpy(out + RFS_HDR_LEN + 9, nv_buf + off, len);
		out[6] = ok;
		put_unaligned_le32(off, out + 7);
		put_unaligned_le32(ok ? len : 0, out + 11);
		rl = RFS_HDR_LEN + 9 + (ok ? len : 0);
	} else if (cmd == RFS_NV_WRITE && total >= 14) {
		off = get_unaligned_le32(in + 6);
		len = get_unaligned_le32(in + 10);
		len = min_t(u32, len, total - 14);
		ok = nv_buf && off <= NV_SIZE && len <= NV_SIZE - off;
		if (ok)
			memcpy(nv_buf + off, in + 14, len);
		out[6] = ok;
		put_unaligned_le32(off, out + 7);
		put_unaligned_le32(len, out + 11);
		rl = RFS_HDR_LEN + 9;
	} else {
		return 0;
	}
	put_unaligned_le32(rl, out);
	out[4] = cmd;
	out[5] = id;
	return rl;
}

static void cp_sbd_reply(void __iomem *ipc, int id, const u8 *data, u32 len);

/* Feed one RFS fragment (SIPC5 header already stripped). */
static void cp_rfs_feed(void __iomem *ipc, const u8 *frag, u32 len)
{
	while (len && rfs_rbuf) {
		u32 n;

		if (!rfs_total && rfs_have >= 4) {
			rfs_total = get_unaligned_le32(rfs_rbuf);
			if (rfs_total < RFS_HDR_LEN || rfs_total > RFS_RASM_SIZE) {
				cp_log("t2s-cp: rfs bad total %#x, resync\n", rfs_total);
				rfs_total = 0;
				rfs_have = 0;
				/* skip one byte and retry */
				frag++;
				len--;
				continue;
			}
		}
		if (rfs_total) {
			n = min(len, rfs_total - rfs_have);
			memcpy(rfs_rbuf + rfs_have, frag, n);
			rfs_have += n;
			frag += n;
			len -= n;
			if (rfs_have == rfs_total) {
				u8 reply[2048];
				u32 rl;

				if (rfs_dev.opened) {
					cp_sipc_rx(&rfs_dev, rfs_rbuf, rfs_total);
				} else {
					rl = cp_rfs_handle(rfs_rbuf, rfs_total,
							   reply, sizeof(reply));
					cp_log("t2s-cp: rfs frame total=%u -> reply %u\n",
					       rfs_total, rl);
					if (rl)
						cp_sbd_reply(ipc, RFS_CH_ID, reply, rl);
				}
				rfs_total = 0;
				rfs_have = 0;
			}
		} else {
			n = min(len, 4 - rfs_have);
			memcpy(rfs_rbuf + rfs_have, frag, n);
			rfs_have += n;
			frag += n;
			len -= n;
		}
	}
}

static void cp_sbd_reply(void __iomem *ipc, int id, const u8 *data, u32 len)
{
	struct sbd_rt *r = &sbd_rt[id];
	u16 wp = readw(ipc + r->ul_wp);
	u16 rp = readw(ipc + r->ul_rp);
	u32 pos = readl(ipc + r->ul_pos + 4 * wp);

	if ((wp + 1) % r->ul_n == rp) {
		cp_log("t2s-cp: %d ul ring full\n", id);
		return;
	}
	if (len > r->ul_size)
		len = r->ul_size;
	memcpy_toio(ipc + pos, data, len);
	writel(len, ipc + r->ul_len + 4 * wp);
	wmb();
	writew((wp + 1) % r->ul_n, ipc + r->ul_wp);
	cp_mbox_ring();
}

static void cp_sbd_drain(void __iomem *ipc, int id, const char *tag, bool serve)
{
	struct sbd_rt *r = &sbd_rt[id];
	u16 rp = readw(ipc + r->dl_rp);
	u16 wp = readw(ipc + r->dl_wp);
	int cnt = 0;

	while (rp != wp && cnt++ < 64) {
		u8 frame[2048];
		u32 len = readl(ipc + r->dl_len + 4 * rp) & 0xffff;

		if (len > sizeof(frame))
			len = sizeof(frame);
		memcpy_fromio(frame, ipc + readl(ipc + r->dl_pos + 4 * rp), len);
		if (serve) {
			if (len > 4)
				cp_rfs_feed(ipc, frame + 4, len - 4);
		} else {
			/* SIPC5 hdr(4) + IPC4.1: len16, mseq, aseq, main, sub, type */
			cp_log("t2s-cp: %s len=%u mseq=%u aseq=%u main=%#x sub=%u type=%u\n",
			       tag, len, frame[6], frame[7], frame[8], frame[9],
			       frame[10]);
			if (len > 4)
				cp_sipc_rx(&ipc_dev, frame + 4, len - 4);
		}
		rp = (rp + 1) % r->dl_n;
		writew(rp, ipc + r->dl_rp);
	}
}

static void cp_ipc_service(void __iomem *ipc, u32 seconds)
{
	ktime_t deadline = ktime_add_ms(ktime_get(), seconds * 1000);

	if (!nv_buf) {
		int err = cp_nv_load();

		cp_log("t2s-cp: nv load %s err=%d\n", nv_path, err);
	}
	if (!rfs_rbuf) {
		rfs_rbuf = kzalloc(RFS_RASM_SIZE, GFP_KERNEL);
		rfs_total = rfs_have = 0;
	}
	cp_log("t2s-cp: service start (%us)\n", seconds);
	while (!ktime_after(ktime_get(), deadline)) {
		cp_sbd_drain(ipc, FMT_CH_ID, "fmt", false);
		cp_sbd_drain(ipc, RFS_CH_ID, "rfs", true);
		usleep_range(1000, 2000);
	}
	cp_log("t2s-cp: service end\n");
}

/* Minimal IPC bring-up exchange: the CP announces INIT_START
 * (cp2ap_msg = INT_VALID|CMD_VALID|CMD_INIT_START); stock replies
 * PIF_INIT_DONE after link init. Log every CP message seen. */
static void cp_ipc_exchange(void __iomem *ipc, u32 timeout_ms)
{
	ktime_t deadline = ktime_add_ms(ktime_get(), timeout_ms);
	u32 last_msg = readl(ipc + IPC_CMSG_OFF + 0x04);
	u32 last_us = readl(ipc + IPC_CMSG_OFF + 0x0c);
	bool replied = false, init_end = false;

	cp_log("t2s-cp: exchange start cp2ap_msg=%#x cp2ap_united=%#x\n",
	       last_msg, last_us);
	while (!ktime_after(ktime_get(), deadline)) {
		u32 msg = readl(ipc + IPC_CMSG_OFF + 0x04);
		u32 us = readl(ipc + IPC_CMSG_OFF + 0x0c);

		if (msg != last_msg || us != last_us) {
			cp_log("t2s-cp: cp2ap_msg %#x -> %#x united %#x -> %#x\n",
			       last_msg, msg, last_us, us);
			last_msg = msg;
			last_us = us;
		}
		if (!replied && (msg & 0xc0) == 0xc0 && (msg & 0x3f) == 0x01) {
			cp_sbd_init(ipc);
			writel(0x40 | 0x80 | 0x0d,
			       ipc + IPC_CMSG_OFF);	/* PIF_INIT_DONE */
			cp_log("t2s-cp: sent PIF_INIT_DONE\n");
			cp_mbox_ring();
			replied = true;
		}
		if ((msg & 0xc0) == 0x80 && (msg & 0x3f) == 0x03) {
			/* CP requests AP active (CMD_REQ_ACTIVE) */
			writel(0x40 | 0x80 | 0x04,
			       ipc + IPC_CMSG_OFF);	/* RES_ACTIVE */
			cp_log("t2s-cp: sent RES_ACTIVE\n");
			cp_mbox_ring();
		}
		if (!init_end && (msg & 0xc0) == 0xc0 && (msg & 0x3f) == 0x08) {
			/* stock cmd_phone_start_handler: re-init the legacy
			 * rings, then INIT_END */
			writel(0, ipc + 0x10);
			writel(0, ipc + 0x14);
			writel(0, ipc + 0x18);
			writel(0, ipc + 0x1c);
			writel(0, ipc + IPC_RAW_HT_OFF);
			writel(0, ipc + IPC_RAW_HT_OFF + 4);
			writel(0, ipc + IPC_RAW_HT_OFF + 8);
			writel(0, ipc + IPC_RAW_HT_OFF + 12);
			writel(SHM_IPC_MAGIC, ipc);
			writel(1, ipc + 4);
			writel(0x40 | 0x80 | 0x02,
			       ipc + IPC_CMSG_OFF);	/* INIT_END */
			cp_log("t2s-cp: sent INIT_END\n");
			cp_mbox_ring();
			init_end = true;
		}
		if (init_end) {
			cp_drain_ring(ipc, 0x18, 0x2000, 0x1000, "fmt");
			cp_drain_ring(ipc, IPC_RAW_HT_OFF + 8, IPC_RAW_RX_BUFF,
				      IPC_RAW_RX_SIZE, "raw");
		}
		usleep_range(500, 1000);
	}
	cp_log("t2s-cp: exchange end, rings tx=%u/%u rx=%u/%u\n",
	       readl(ipc + IPC_RAW_HT_OFF), readl(ipc + IPC_RAW_HT_OFF + 4),
	       readl(ipc + IPC_RAW_HT_OFF + 8),
	       readl(ipc + IPC_RAW_HT_OFF + 12));
	if (serve_s)
		cp_ipc_service(ipc, serve_s);
}

static void cp_ipc_dev_stop(void)
{
	if (!cpdev.started)
		return;
	misc_deregister(&cpdev.misc);
	if (cpdev.irq)
		free_irq(cpdev.irq, NULL);
	skb_queue_purge(&cpdev.rxq);
	iounmap(cpdev.mb);
	cpdev.started = false;
}

static int cp_boot_stage(void)
{
	struct cp_toc_entry ents[TOC_ENTRIES_MAX], toc_hdr = {};
	void __iomem *cp_base = NULL, *ipc = NULL;
	struct arm_smccc_res ret;
	u32 main_size = 0, vss_size = 0, vss_off = 0, load_end = 0;
	int n, i, boot_i = -1, main_i = -1, err = 0;

	cp_log("t2s-cp: stage %d start\n", stage);
	cp_state_dump("entry");
	if (stage <= 1)
		return 0;

	/* stock power_on: only init when the CP reports off; if it is
	 * already powered, stock power_reset asserts and releases it */
	if (!(pmu_rd(PMU_CP_STATUS) & 1)) {
		err = cp_power_init();
		cp_log("t2s-cp: power init err=%d\n", err);
		if (err) {
			/* half-powered leftovers: full assert/release */
			cp_log("t2s-cp: falling back to power reset\n");
			err = cp_power_reset();
			cp_log("t2s-cp: power reset err=%d\n", err);
			if (err)
				return err;
		}
	} else if (reset_cp) {
		err = cp_power_reset();
		cp_log("t2s-cp: power reset err=%d\n", err);
		if (err)
			return err;
	} else {
		cp_log("t2s-cp: CP already powered (no reset)\n");
	}
	cp_state_dump("powered");
	if (stage <= 2)
		return 0;

	/* stock order: RE_INIT -> load images -> TOC -> VSS -> MAIN */
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_ENABLE, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID, CP_BOOT_RE_INIT, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_DISABLE, 0, 0, 0, 0, 0, 0, &ret);
	cp_log("t2s-cp: RE_INIT smc ret=%#lx\n", ret.a0);
	if (stage <= 3)
		return 0;

	/* CP memory access window (stock cp_btl_create does this at probe) */
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_ENABLE, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID, CP_BOOT_REQ_CP_RAM_LOGGING, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_DISABLE, 0, 0, 0, 0, 0, 0, &ret);
	cp_log("t2s-cp: cpmem enable smc ret=%#lx\n", ret.a0);

	n = cp_toc_parse(ents, TOC_ENTRIES_MAX, &toc_hdr);
	cp_log("t2s-cp: toc entries=%d hdr cp_off=%#x size=%#x\n", n,
	       toc_hdr.cp_off, toc_hdr.size);
	if (n < 0)
		return n;
	for (i = 0; i < n; i++) {
		if (!strcmp(ents[i].name, "BOOT"))
			boot_i = i;
		if (!strcmp(ents[i].name, "MAIN"))
			main_i = i;
		if (!strcmp(ents[i].name, "VSS")) {
			vss_size = ents[i].size;
			vss_off = ents[i].cp_off - CP_VIEW_BASE;
		}
		if (ents[i].size != ents[i].b_off &&
		    ents[i].cp_off >= CP_VIEW_BASE)
			load_end = max(load_end,
				       ents[i].cp_off - CP_VIEW_BASE + ents[i].size);
	}
	if (boot_i < 0 || main_i < 0) {
		cp_log("t2s-cp: BOOT/MAIN entries missing\n");
		return -EINVAL;
	}
	main_size = ents[main_i].size;
	cp_log("t2s-cp: boot=%#x main=%#x vss=%#x@%#x load_end=%#x\n",
	       ents[boot_i].size, main_size, vss_size, vss_off, load_end);

	cp_base = ioremap_wc(smc_base, ALIGN(load_end, SZ_1M));
	if (!cp_base) {
		cp_log("t2s-cp: SHMEM_CP ioremap failed\n");
		return -ENOMEM;
	}
	/* dump LK's CP TOC + memory map (mem-map-on-cp) before overwriting */
	{
		u32 img = readl(cp_base + 0x2c);
		u32 tmem = readl(cp_base + 0x30);
		u32 tsize = readl(cp_base + 0x34);

		cp_log("t2s-cp: shmem toc img=%#x mem=%#x size=%#x\n",
		       img, tmem, tsize);
		if (img < 0x8000000) {
			void __iomem *m = cp_base + img + 0xA0;
			u32 ver = readl(m), sec = readl(m + 4);
			u32 ns = readl(m + 8), cnt = readl(m + 12);
			int k;

			cp_log("t2s-cp: map ver=%#x sec=%#x ns=%#x cnt=%u\n",
			       ver, sec, ns, cnt);
			for (k = 0; k < cnt && k < 10; k++)
				cp_log("t2s-cp:  ns%d name=%#x off=%#x size=%#x\n",
				       k, readl(m + 16 + k * 12),
				       readl(m + 20 + k * 12),
				       readl(m + 24 + k * 12));
		}
	}
	if (mapdump) {
		iounmap(cp_base);
		cp_log("t2s-cp: mapdump only\n");
		return 0;
	}
	for (i = 0; i < n; i++) {
		if (ents[i].size == ents[i].b_off)
			continue;	/* OFFSET table: not a payload */
		if (!strcmp(ents[i].name, "NV")) {
			cp_log("t2s-cp: skipping NV (needs nv_data.bin)\n");
			continue;
		}
		cp_log("t2s-cp: loading %s (%#x bytes)\n", ents[i].name,
		       ents[i].size);
		if (cp_load_payload(&ents[i], cp_base)) {
			iounmap(cp_base);
			return -EIO;
		}
	}
	iounmap(cp_base);
	cp_base = NULL;

	/* TOC check (stock: mode MANUAL, param2 = CP base + TOC cp_offset,
	 * param3 = TOC size) */
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_ENABLE, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID, CP_BOOT_MODE_MANUAL,
		      smc_base + (toc_hdr.cp_off & 0x3fffffff), toc_hdr.size,
		      0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_DISABLE, 0, 0, 0, 0, 0, 0, &ret);
	cp_log("t2s-cp: TOC smc mode7 p2=%#lx p3=%#x ret=%#lx\n",
	       smc_base + (toc_hdr.cp_off & 0x3fffffff), toc_hdr.size, ret.a0);
	if (stage <= 4)
		return 0;

	/* VSS verify (stock: mode VSS, param2 = CP base + VSS cp_offset,
	 * param3 = (SHMEM_VSS size << 32) | VSS size) */
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_ENABLE, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID, CP_BOOT_MODE_VSS, smc_base + vss_off,
		      ((u64)0x800000 << 32) | vss_size, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_DISABLE, 0, 0, 0, 0, 0, 0, &ret);
	cp_log("t2s-cp: VSS smc mode12 p2=%#lx p3=%#llx ret=%#lx\n",
	       smc_base + vss_off, ((u64)0x800000 << 32) | vss_size, ret.a0);
	if (stage <= 5)
		return 0;

	if (stage >= 8)
		cp_mbox_clk_enable();

	if (stage >= 7) {
		ipc = ioremap_wc(CP_IPC_BASE, CP_IPC_SIZE);
		if (!ipc)
			return -ENOMEM;
		/* stock init_control_messages: clear the ctrl msg block */
		for (i = 0; i < IPC_CMSG_LEN; i += 4)
			writel(0, ipc + IPC_CMSG_OFF + i);
		cp_ring_init(ipc);
	}

	/* MAIN / normal boot. mem-map-on-cp is active (LK TOC "MEM" map),
	 * so stock ORs the CP base into the mode. */
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_ENABLE, 0, 0, 0, 0, 0, 0, &ret);
	arm_smccc_smc(SMC_ID, CP_BOOT_MODE_NORMAL | smc_base, ents[boot_i].size,
		      main_size, 0, 0, 0, 0, &ret);
	cp_log("t2s-cp: BOOT smc mode0(%#lx) p2=%#x p3=%#x ret=%#lx a1=%#lx a2=%#lx a3=%#lx\n",
	       CP_BOOT_MODE_NORMAL | smc_base, ents[boot_i].size, main_size,
	       ret.a0, ret.a1, ret.a2, ret.a3);
	/* stock: keep polling MODE_CP_CHECK_CONTINUE while EL3 is still
	 * checking the signature */
	for (i = 0; ret.a0 == CP_CHECK_SIGN_NOT_FINISH && i < 0x1000; i++)
		arm_smccc_smc(SMC_ID, MODE_CP_CHECK_CONTINUE, 0, 0, 0, 0, 0, 0,
			      &ret);
	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_DISABLE, 0, 0, 0, 0, 0, 0, &ret);
	cp_log("t2s-cp: BOOT smc final ret=%#lx (continues=%d)\n", ret.a0, i);

	if (stage >= 7) {
		/* stock start_normal_boot: AP2CP_CFG, mailbox, then the
		 * UDL handshake (the CP bootloader accepts it without the
		 * status bit; status is logged before and after) */
		if (!ret.a0 && !cp_ap2cp_cfg()) {
			if (stage >= 8) {
				cp_mbox_init();
				/* ap_status + pda_active bits (live DT) */
				writel((1 << 1) | (1 << 5),
				       ipc + IPC_CMSG_OFF + 0x08);
			}
			cp_log("t2s-cp: pre-handshake ap2cp=%#x cp2ap=%#x\n",
			       readl(ipc + IPC_CMSG_OFF + 0x08),
			       readl(ipc + IPC_CMSG_OFF + 0x0c));
			cp_boot_handshake(ipc);
			cp_log("t2s-cp: post-handshake cp2ap=%#x rings tx=%u/%u rx=%u/%u\n",
			       readl(ipc + IPC_CMSG_OFF + 0x0c),
			       readl(ipc + IPC_RAW_HT_OFF),
			       readl(ipc + IPC_RAW_HT_OFF + 4),
			       readl(ipc + IPC_RAW_HT_OFF + 8),
			       readl(ipc + IPC_RAW_HT_OFF + 12));
			if (stage >= 10) {
				/* keep the IPC mapping for the boot device */
				if (!cp_ipc_dev_start(ipc)) {
					if (stage >= 11)
						cp_ipc_exchange(ipc, 10000);
					if (stage >= 12)
						cp_ap2cp_post();
					ipc = NULL;
				}
			} else if (stage >= 9) {
				cp_mbox_poll(3000);
			}
		}
		if (ipc)
			iounmap(ipc);
	}
	return 0;
}

/* IPC shmem header offsets (live DT cpif values) */
#define IPC_OFF_CMSG		0xc0
#define IPC_OFF_SRINFO		0xf800
#define IPC_OFF_CLK_TABLE	0x200
#define IPC_OFF_BUFF_DESC	0x800
#define IPC_OFF_CAPABILITY	0xa0
#define IPC_OFF_TABLE_CMSG	0x60
#define IPC_OFF_TABLE_SRINFO	0x64
#define IPC_OFF_TABLE_CLKTBL	0x68
#define IPC_OFF_TABLE_BUFFD	0x6c
#define IPC_OFF_TABLE_CAP	0x70

/* Initialise the IPC control block exactly like stock link_device.c
 * (create_memory_link_device): the offset table at +0x60..+0x70 holds
 * the offsets of the cmsg / srinfo / clk_table / buff_desc / capability
 * regions; capability words are zeroed. DRAM only - no CP interaction. */
static int t2s_cp_shmem_init(void)
{
	void __iomem *base = ioremap_wc(CP_IPC_BASE, CP_IPC_SIZE);
	u32 v;

	if (!base)
		return -ENOMEM;
	writel(IPC_OFF_CMSG,	   base + IPC_OFF_TABLE_CMSG);
	writel(IPC_OFF_SRINFO,	   base + IPC_OFF_TABLE_SRINFO);
	writel(IPC_OFF_CLK_TABLE,   base + IPC_OFF_TABLE_CLKTBL);
	writel(IPC_OFF_BUFF_DESC,   base + IPC_OFF_TABLE_BUFFD);
	writel(IPC_OFF_CAPABILITY,  base + IPC_OFF_TABLE_CAP);
	writel(0, base + IPC_OFF_CAPABILITY + 0x0);
	writel(0, base + IPC_OFF_CAPABILITY + 0x4);
	writel(0, base + IPC_OFF_CAPABILITY + 0x8);
	writel(0, base + IPC_OFF_CAPABILITY + 0xc);
	v = readl(base + IPC_OFF_TABLE_CMSG);
	pr_info("t2s-cp-smc: shmem header init: table[0x60]=0x%x (expect 0x%x)\n",
		v, IPC_OFF_CMSG);
	iounmap(base);
	return 0;
}

static int __init t2s_cp_smc_init(void)
{
	struct arm_smccc_res clk, ret;

	pmu = ioremap(PMU_BASE, SZ_64K);
	if (!pmu) {
		pr_err("t2s-cp-smc: PMU ioremap failed\n");
		return -ENOMEM;
	}
	if (boot && stage < 6)
		stage = 6;
	if (shmem_init)
		t2s_cp_shmem_init();
	if (stage) {
		cp_boot_stage();
		if (stage >= 10) {
			cp_sipc_dev_register(&ipc_dev);
			cp_sipc_dev_register(&rfs_dev);
		}
		return 0;
	}

	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_ENABLE, 0, 0, 0, 0, 0, 0, &clk);
	pr_info("t2s-cp-smc: clk enable ret=0x%lx\n", clk.a0);

	arm_smccc_smc(SMC_ID, mode, 0, 0, 0, 0, 0, 0, &ret);
	pr_info("t2s-cp-smc: mode %d ret=0x%lx (%ld) a1=%ld a2=%ld a3=%ld\n",
		mode, ret.a0, (long)ret.a0, (long)ret.a1, (long)ret.a2,
		(long)ret.a3);

	arm_smccc_smc(SMC_ID_CLK, SSS_CLK_DISABLE, 0, 0, 0, 0, 0, 0, &clk);
	pr_info("t2s-cp-smc: clk disable ret=0x%lx\n", clk.a0);

	return 0;
}

static void __exit t2s_cp_smc_exit(void)
{
	cp_ipc_dev_stop();
	misc_deregister(&ipc_dev.misc);
	misc_deregister(&rfs_dev.misc);
	if (stage >= 2 && pmu && (pmu_rd(PMU_CP_STATUS) & 1)) {
		/* power the CP down again: leave no unowned modem running */
		pmu_clr(PMU_CP_CONFIGURATION, 1);
		cp_log("t2s-cp: exit power-down status=%#x\n",
		       pmu_rd(PMU_CP_STATUS));
	}
	kfree(nv_buf);
	kfree(rfs_rbuf);
	if (pmu)
		iounmap(pmu);
}

module_init(t2s_cp_smc_init);
module_exit(t2s_cp_smc_exit);

MODULE_DESCRIPTION("t2s Exynos CP bring-up (power, shmem, boot SMC)");
MODULE_LICENSE("GPL");

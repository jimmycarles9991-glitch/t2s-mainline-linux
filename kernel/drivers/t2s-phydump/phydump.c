// SPDX-License-Identifier: GPL-2.0
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/io.h>
#include <linux/uaccess.h>
#include <linux/slab.h>

struct range { const char *name; phys_addr_t base; size_t len; };
static const struct range ranges[] = {
	{ "DECON2",		0x19f02000, 0x1000 },
	{ "DECON0",		0x19f00000, 0x6000 },
	{ "DECON_SUB",		0x19f20000, 0x10000 },
	{ "WINREGS",		0x19f10000, 0x10000 },
	{ "WINCON0",		0x19f30000, 0x10000 },
	{ "WINCON2",		0x19f50000, 0x10000 },
	{ "DPP2_DMA",		0x19cb2000, 0x1000 },
	{ "DPP2_REGS",		0x19cd2000, 0x1000 },
	{ "DPP1_DMA",		0x19cb1000, 0x1000 },
	{ "DP_CTRL",		0x10ab0000, 0x6da8 },
	{ "CMU_DPUF0",		0x19c00000, 0x3100 },
	{ "SYSMMU_D0",		0x19d00000, 0x9000 },
	{ "SYSMMU_D1",		0x19d10000, 0x9000 },
	{ "PMU",		0x15860000, 0x800 },
	{ "ABOX_SFR",	0x18c50000, 0x8000 },
	{ "CMU_AUD",	0x18c00000, 0x2000 },
};
static int cur_range;

static int phydump_show(struct seq_file *m, void *v)
{
	const struct range *rg = &ranges[cur_range];
	void __iomem *base;
	size_t off;

	pr_info("phydump: range %d %s start\n", cur_range, rg->name);
	base = ioremap(rg->base, rg->len);
	seq_printf(m, "== %s %pa len=0x%zx ==\n", rg->name, &rg->base, rg->len);
	if (!base) {
		seq_puts(m, "ioremap failed\n");
		return 0;
	}
	for (off = 0; off + 4 <= rg->len; off += 4) {
		u32 val = readl(base + off);

		if (val)
			seq_printf(m, "+0x%04zx = 0x%08x\n", off, val);
	}
	iounmap(base);
	pr_info("phydump: range %d %s done\n", cur_range, rg->name);
	return 0;
}

static ssize_t phydump_write(struct file *f, const char __user *ubuf,
			     size_t len, loff_t *pos)
{
	char buf[16];
	long idx;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	if (kstrtol(buf, 10, &idx) || idx < 0 || idx >= ARRAY_SIZE(ranges))
		return -EINVAL;
	cur_range = idx;
	return len;
}

static int phydump_open(struct inode *inode, struct file *file)
{
	return single_open(file, phydump_show, NULL);
}

static const struct file_operations phydump_fops = {
	.owner = THIS_MODULE,
	.open = phydump_open,
	.read = seq_read,
	.write = phydump_write,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init phydump_init(void)
{
	proc_create("phydump", 0644, NULL, &phydump_fops);
	return 0;
}

static void __exit phydump_exit(void)
{
	remove_proc_entry("phydump", NULL);
}

module_init(phydump_init);
module_exit(phydump_exit);
MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("DeX register dumper v2");

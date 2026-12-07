// SPDX-License-Identifier: GPL-2.0
/* t2s: manual Samsung SMC trigger for Exynos2100 UFS bring-up. /proc/t2s_smc
 *   echo fmp > /proc/t2s_smc            FMP_SECURITY(0, fmp_id=0, CFG_DESCTYPE_3)   (what exynos_fmp_sec_cfg does first)
 *   echo smu > /proc/t2s_smc            SMC_CMD_SMU(SMU_INIT, smu_id=0, 0)
 *   echo all > /proc/t2s_smc            both, in that order
 *   echo "smc CMD A0 A1 A2" > ...       raw call, hex numbers (a1,a2,a3 registers)
 *   cat /proc/t2s_smc                   results of the last call(s)
 * Nothing runs at boot: you decide when. */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/arm-smccc.h>

static char last[512];

static unsigned long t2s_smc(unsigned long cmd, unsigned long a0, unsigned long a1, unsigned long a2)
{
	struct arm_smccc_res r;
	size_t n = strlen(last);

	arm_smccc_smc(cmd, a0, a1, a2, 0, 0, 0, 0, &r);
	snprintf(last + n, sizeof(last) - n, "smc %lx(%lx,%lx,%lx) -> a0=%lx a1=%lx a2=%lx a3=%lx\n",
		 cmd, a0, a1, a2, r.a0, r.a1, r.a2, r.a3);
	pr_info("t2s_smc: %lx(%lx,%lx,%lx) -> %lx\n", cmd, a0, a1, a2, r.a0);
	return r.a0;
}

static ssize_t t2s_write(struct file *f, const char __user *u, size_t len, loff_t *off)
{
	char buf[128];
	unsigned long c, a, b, d;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, u, len))
		return -EFAULT;
	buf[len] = 0;
	last[0] = 0;
	if (!strncmp(buf, "fmp", 3) || !strncmp(buf, "all", 3))
		t2s_smc(0xC2001810, 0, 0, 3);
	if (!strncmp(buf, "smu", 3) || !strncmp(buf, "all", 3))
		t2s_smc(0xC2001850, 0, 0, 0);
	if (!strncmp(buf, "smc ", 4) && sscanf(buf + 4, "%lx %lx %lx %lx", &c, &a, &b, &d) == 4)
		t2s_smc(c, a, b, d);
	return len;
}

static int t2s_show(struct seq_file *m, void *v)
{
	seq_puts(m, last[0] ? last : "(no call yet)\n");
	return 0;
}

static int t2s_open(struct inode *i, struct file *f)
{
	return single_open(f, t2s_show, NULL);
}

static const struct proc_ops t2s_ops = {
	.proc_open = t2s_open,
	.proc_read = seq_read,
	.proc_write = t2s_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init t2s_smc_init(void)
{
	proc_create("t2s_smc", 0600, NULL, &t2s_ops);
	return 0;
}
device_initcall(t2s_smc_init);

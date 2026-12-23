// SPDX-License-Identifier: GPL-2.0
/*
 * t2s_pmic_regs - debugfs access to the PMIC registers behind ACPM IPC.
 *
 * For bring-up experiments (e.g. checking/enabling S2MPS23 rails that the
 * mainline DT does not model). Nothing is written unless userspace asks.
 *
 *   /sys/kernel/debug/t2s-pmic-regs/access
 *     write "r <chan> <type> <reg> <off> [count]"   read registers
 *           "w <chan> <type> <reg> <off> <value>"   write one register
 *     read  hex dump of the result of the last operation
 *
 * Example (S2MPS23 on ACPM ch2, type 1, page 0):
 *   echo "r 2 1 0x30 0 8" > access && cat access
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/debugfs.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>

#define MAX_RESULT	256
#define ACPM_NODE	"samsung,exynos2100-acpm-ipc"

static struct acpm_handle *acpm;
static u8 result[MAX_RESULT];
static int result_len;

static ssize_t access_write(struct file *file, const char __user *ubuf,
			    size_t len, loff_t *ppos)
{
	char buf[128];
	char op;
	unsigned int chan, type, reg, off, count = 1, val = 0;
	int n, ret;

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	n = sscanf(buf, "%c %x %x %x %x %x %x", &op, &chan, &type, &reg, &off,
		   &count, &val);
	if (n < 5)
		return -EINVAL;

	if (op == 'r') {
		if (count == 0 || count > MAX_RESULT)
			return -EINVAL;
		ret = acpm->ops->pmic.bulk_read(acpm, chan, type, reg, off,
					       count, result);
		if (ret)
			return ret;
		result_len = count;
		return len;
	}
	if (op == 'w') {
		/* "w chan type reg off value" - value is the 6th number */
		if (n < 6)
			return -EINVAL;
		ret = acpm->ops->pmic.write_reg(acpm, chan, type, reg, off, count);
		if (ret)
			return ret;
		result[0] = count;
		result_len = 1;
		return len;
	}
	return -EINVAL;
}

static ssize_t access_read(struct file *file, char __user *ubuf,
			   size_t len, loff_t *ppos)
{
	char buf[MAX_RESULT * 3 + 2];
	int i, n = 0;

	if (*ppos)
		return 0;
	for (i = 0; i < result_len; i++)
		n += scnprintf(buf + n, sizeof(buf) - n, "%02x ", result[i]);
	n += scnprintf(buf + n, sizeof(buf) - n, "\n");
	if (n > len)
		n = len;
	if (copy_to_user(ubuf, buf, n))
		return -EFAULT;
	*ppos += n;
	return n;
}

static const struct file_operations access_fops = {
	.owner = THIS_MODULE,
	.read = access_read,
	.write = access_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static struct platform_device *regs_pdev;
static struct dentry *regs_dir;

static int __init pmic_regs_init(void)
{
	struct device_node *np;
	u8 id = 0;
	int ret;

	np = of_find_compatible_node(NULL, NULL, ACPM_NODE);
	if (!np)
		return -ENODEV;

	regs_pdev = platform_device_register_simple("t2s-pmic-regs", -1, NULL, 0);
	if (IS_ERR(regs_pdev)) {
		ret = PTR_ERR(regs_pdev);
		goto out_put;
	}

	acpm = devm_acpm_get_by_node(&regs_pdev->dev, np);
	if (IS_ERR(acpm)) {
		ret = PTR_ERR(acpm);
		goto out_unregister;
	}

	ret = acpm->ops->pmic.read_reg(acpm, 2, 0, 0x0d, 0, &id);
	pr_info("t2s-pmic-regs: PMICID(0x0d)=0x%02x ret=%d\n", id, ret);

	regs_dir = debugfs_create_dir("t2s-pmic-regs2", NULL);
	if (!regs_dir) {
		ret = -ENOMEM;
		goto out_unregister;
	}
	debugfs_create_file("access", 0600, regs_dir, NULL, &access_fops);
	return 0;

out_unregister:
	platform_device_unregister(regs_pdev);
out_put:
	of_node_put(np);
	return ret;
}

static void __exit pmic_regs_exit(void)
{
	debugfs_remove_recursive(regs_dir);
	platform_device_unregister(regs_pdev);
}

module_init(pmic_regs_init);
module_exit(pmic_regs_exit);
MODULE_DESCRIPTION("Debugfs access to ACPM PMIC registers (t2s bring-up)");
MODULE_LICENSE("GPL");

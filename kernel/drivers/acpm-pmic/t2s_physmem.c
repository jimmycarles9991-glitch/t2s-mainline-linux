// SPDX-License-Identifier: GPL-2.0
/*
 * t2s_physmem - read-only debugfs window onto physical memory via ioremap.
 *
 * For bring-up inspection of reserved regions that /dev/mem refuses
 * (no-map reserved memory). The region is ioremapped on request and can be
 * read through the "data" file. Nothing is ever written to the mapping.
 *
 *   echo "<phys> <size>" > /sys/kernel/debug/t2s-physmem/map
 *   dd if=/sys/kernel/debug/t2s-physmem/data bs=4096 count=1 | od -Ax -tx1z
 *   echo "0 0" > map      # unmap
 */
#include <linux/module.h>
#include <linux/io.h>
#include <linux/memremap.h>
#include <linux/debugfs.h>
#include <linux/fs.h>
#include <linux/uaccess.h>

#define MAX_MAP_SIZE	(256UL << 20)

static void *map;
static bool map_cached;
static size_t map_size;
static unsigned long long map_phys;

static ssize_t map_write(struct file *file, const char __user *ubuf,
			 size_t len, loff_t *ppos)
{
	char buf[64];
	unsigned long long phys, size;

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = '\0';
	if (sscanf(buf, "%llx %llx", &phys, &size) != 2)
		return -EINVAL;

	if (map) {
		if (map_cached)
			memunmap(map);
		else
			iounmap((void __iomem *)map);
		map = NULL;
		map_size = 0;
	}
	if (size == 0)
		return len;
	if (size > MAX_MAP_SIZE)
		return -EINVAL;
	map = ioremap(phys, size);
	map_cached = false;
	if (!map) {
		/* linearly mapped RAM: ioremap conflicts, use the direct map */
		map = memremap(phys, size, MEMREMAP_WB);
		map_cached = true;
	}
	if (!map)
		return -ENOMEM;
	map_phys = phys;
	map_size = size;
	pr_info("t2s-physmem: mapped %#llx+%#llx\n", phys, size);
	return len;
}

static ssize_t data_read(struct file *file, char __user *ubuf,
			 size_t len, loff_t *ppos)
{
	size_t n;
	u8 *tmp;

	if (!map)
		return -ENODEV;
	if (*ppos >= map_size)
		return 0;
	n = min(len, map_size - (size_t)*ppos);
	tmp = kmalloc(n, GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;
	if (map_cached)
		memcpy(tmp, map + *ppos, n);
	else
		memcpy_fromio(tmp, map + *ppos, n);
	if (copy_to_user(ubuf, tmp, n))
		n = -EFAULT;
	else
		*ppos += n;
	kfree(tmp);
	return n;
}

static const struct file_operations map_fops = {
	.owner = THIS_MODULE,
	.write = map_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static const struct file_operations data_fops = {
	.owner = THIS_MODULE,
	.read = data_read,
	.open = simple_open,
	.llseek = default_llseek,
};

static struct dentry *dir;

static int __init physmem_init(void)
{
	dir = debugfs_create_dir("t2s-physmem", NULL);
	if (!dir)
		return -ENOMEM;
	debugfs_create_file("map", 0200, dir, NULL, &map_fops);
	debugfs_create_file("data", 0400, dir, NULL, &data_fops);
	return 0;
}

static void __exit physmem_exit(void)
{
	if (map) {
		if (map_cached)
			memunmap(map);
		else
			iounmap((void __iomem *)map);
	}
	debugfs_remove_recursive(dir);
}

module_init(physmem_init);
module_exit(physmem_exit);
MODULE_DESCRIPTION("Read-only physical memory window via ioremap (t2s bring-up)");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0
/*
 * Out-of-tree build of the Samsung CP interface driver ("cpif") for the
 * Galaxy S21 Ultra (SM-G998B, Exynos 2100, Shannon S5123 modem) on a
 * mainline-based kernel.
 *
 * The running device tree has no CP interface nodes and is not changed: the
 * module registers its own platform device ("cpif") and takes every board
 * value from p3s_board.c.
 *
 * Loading the module does not change the power state of the modem. With
 * autoprobe=1 (default) the driver probes: it maps the mailbox and the
 * shared memory, registers the character and network devices and requests
 * its interrupts with every mailbox interrupt masked. With autoprobe=0 only
 * the debugfs file is created and nothing else is touched.
 */

#include <linux/debugfs.h>
#include <linux/err.h>
#include <linux/irq.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>

#include <dt-bindings/interrupt-controller/arm-gic.h>
#include <dt-bindings/interrupt-controller/irq.h>

#include "mcu_ipc.h"
#include "shm_ipc.h"
#include "p3s_board.h"
#include "p3s_cal_cp.h"
#include "p3s_platform.h"

static bool autoprobe = true;
module_param(autoprobe, bool, 0444);

int p3s_param_verbose;
module_param_named(verbose, p3s_param_verbose, int, 0644);
MODULE_PARM_DESC(verbose, "1 = log informational messages (default 0: errors only)");
MODULE_PARM_DESC(autoprobe,
	"1 (default): create the cpif device and probe at load; 0: load only");

int p3s_param_mem_map_on_cp = 1;
module_param_named(mem_map_on_cp, p3s_param_mem_map_on_cp, int, 0444);
MODULE_PARM_DESC(mem_map_on_cp,
	"shared memory layout: 0 board table; 1 (default) read the map from the CP image region like the vendor driver; 2 board table, flag reported as set");

int p3s_param_hw_rev;
module_param_named(hw_rev, p3s_param_hw_rev, int, 0444);
MODULE_PARM_DESC(hw_rev,
	"board revision reported to the modem (sys_rev field); the vendor module build reports 0");

static struct platform_device *cpif_pdev;
static struct dentry *cpif_debugfs;
static bool cpif_driver_registered;

/*
 * The stock device tree gives the interrupts as GIC SPIs, level, active high.
 * Map them through the GIC's interrupt domain, as the device tree core would.
 */
int p3s_map_spi(u32 spi)
{
	struct irq_fwspec fwspec;
	struct device_node *np;
	unsigned int virq;

	np = of_find_compatible_node(NULL, NULL, p3s_board_gic_compatible);
	if (!np) {
		pr_err("cpif: no %s node\n", p3s_board_gic_compatible);
		return -ENODEV;
	}

	if (!irq_find_host(np)) {
		pr_err("cpif: no interrupt domain for %pOF\n", np);
		of_node_put(np);
		return -ENODEV;
	}

	fwspec.fwnode = of_fwnode_handle(np);
	fwspec.param_count = 3;
	fwspec.param[0] = GIC_SPI;
	fwspec.param[1] = spi;
	fwspec.param[2] = IRQ_TYPE_LEVEL_HIGH;

	virq = irq_create_fwspec_mapping(&fwspec);
	of_node_put(np);
	if (!virq) {
		pr_err("cpif: cannot map SPI %u\n", spi);
		return -ENXIO;
	}

	return virq;
}

/* Read-only state: plain PMU registers, mailbox mask/status, memory layout */
static int cpif_status_show(struct seq_file *m, void *v)
{
	seq_printf(m, "autoprobe %d bound %d\n", autoprobe,
		   cpif_pdev && cpif_pdev->dev.driver ? 1 : 0);

	if (cpif_pdev && cpif_pdev->dev.driver) {
		p3s_cal_cp_dump(m);
		cp_mbox_dump(m);
		cp_shmem_dump(m);
	}

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(cpif_status);

static int __init p3s_cpif_init(void)
{
	int ret;

	cpif_debugfs = debugfs_create_dir("p3s_cpif", NULL);
	debugfs_create_file("status", 0400, cpif_debugfs, NULL, &cpif_status_fops);

	if (!autoprobe) {
		pr_info("cpif: loaded with autoprobe=0, nothing probed\n");
		return 0;
	}

	ret = platform_driver_register(&cpif_driver);
	if (ret)
		goto err_debugfs;
	cpif_driver_registered = true;

	cpif_pdev = platform_device_register_simple("cpif", PLATFORM_DEVID_NONE,
						    NULL, 0);
	if (IS_ERR(cpif_pdev)) {
		ret = PTR_ERR(cpif_pdev);
		cpif_pdev = NULL;
		goto err_driver;
	}

	if (!cpif_pdev->dev.driver)
		pr_err("cpif: probe failed, see the messages above\n");

	return 0;

err_driver:
	platform_driver_unregister(&cpif_driver);
	cpif_driver_registered = false;
err_debugfs:
	debugfs_remove_recursive(cpif_debugfs);
	return ret;
}

/*
 * Only reachable while the module is not pinned, i.e. with autoprobe=0 or
 * after a probe that failed before the link device was created (in which
 * case the probe function has already released everything it had set up).
 */
static void __exit p3s_cpif_exit(void)
{
	if (cpif_pdev)
		platform_device_unregister(cpif_pdev);
	if (cpif_driver_registered)
		platform_driver_unregister(&cpif_driver);
	debugfs_remove_recursive(cpif_debugfs);
}

module_init(p3s_cpif_init);
module_exit(p3s_cpif_exit);

MODULE_DESCRIPTION("Exynos CP interface driver (S5123, Galaxy S21 Ultra), out-of-tree port");
MODULE_LICENSE("GPL");

// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_acpm_cpufreq.c - Galaxy S21+ (Exynos 2100) cpufreq over ACPM DVFS.
 *
 * v4 (2026-12-14): synchronous transitions, vendor shape. v1 wedged at
 * registration; v2/v3 used a 2ms step worker that pipelined FREQ_REQs
 * into the single-buffer ACPM ch5 while firmware was still ramping
 * voltage/PLL -> silent userspace corruption during transitions
 * (fixed-freq runs at the same OPPs were stable). Vendor exynos-acme
 * issues ONE synchronous request under mutex with 5ms transition
 * latency; firmware owns voltage+PLL sequencing. This driver now
 * does exactly that: .target_index calls set_rate inline, waits out
 * the 5ms budget, and only then returns. Boost OPPs above stock caps
 * (2210/2808/2912 MHz) are excluded from the tables like vendor.
 * GPU: one-shot fixed raise to 767 MHz at init (ACPM id 11, firmware
 * applies ECT ASV voltage; no AP voltage work). Full GPU DVFS via
 * devfreq is future work.
 *
 * live_dvfs=0 (default): display-only (target returns -EINVAL, .get
 * returns cached boot OPPs). live_dvfs=1: synchronous real DVFS.
 */
#include <linux/cpufreq.h>
#include <linux/debugfs.h>
#include <linux/uaccess.h>
#include <linux/debugfs.h>
#include <linux/uaccess.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/units.h>

#define T2S_DVFS_CHAN	5
#define T2S_GPU_ID	11
#define T2S_GPU_RATE_HZ	767000000UL
#define T2S_SETTLE_US	5000

static bool t2s_cpufreq_live_dvfs;
module_param_named(live_dvfs, t2s_cpufreq_live_dvfs, bool, 0644);
MODULE_PARM_DESC(live_dvfs, "1=enable synchronous ACPM DVFS (default 0=display-only)");

struct t2s_cluster {
	unsigned int acpm_id;
	unsigned int lo, hi;
	const unsigned int *freqs;	/* kHz, ascending, <= stock cap */
	unsigned int nfreqs;
	unsigned int cur_khz;
	unsigned int max_cap_khz;
};

static const unsigned int t2s_freq_cl0[] = {
	177000, 266000, 400000, 533000, 650000, 754000, 858000, 962000,
	1066000, 1170000, 1274000, 1378000, 1482000, 1586000, 1690000,
	1794000, 1898000, 2002000, 2106000, 2210000,
};
static const unsigned int t2s_freq_cl1[] = {
	177000, 266000, 400000, 533000, 624000, 728000, 832000, 936000,
	1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000,
	1768000, 1872000, 1976000, 2080000, 2184000, 2288000, 2392000,
	2496000, 2600000, 2704000, 2808000,
};
static const unsigned int t2s_freq_cl2[] = {
	177000, 266000, 400000, 533000, 624000, 728000, 832000, 936000,
	1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000,
	1768000, 1872000, 1976000, 2080000, 2184000, 2288000, 2392000,
	2496000, 2600000, 2704000, 2808000, 2912000,
};

static struct t2s_cluster t2s_clusters[] = {
	{ .acpm_id = 2, .lo = 0, .hi = 3, .freqs = t2s_freq_cl0,
	  .nfreqs = ARRAY_SIZE(t2s_freq_cl0), .cur_khz = 1066000, .max_cap_khz = 2210000 },
	{ .acpm_id = 3, .lo = 4, .hi = 6, .freqs = t2s_freq_cl1,
	  .nfreqs = ARRAY_SIZE(t2s_freq_cl1), .cur_khz = 1040000, .max_cap_khz = 2808000 },
	{ .acpm_id = 4, .lo = 7, .hi = 7, .freqs = t2s_freq_cl2,
	  .nfreqs = ARRAY_SIZE(t2s_freq_cl2), .cur_khz = 1040000, .max_cap_khz = 2912000 },
};

static struct t2s_cluster *t2s_cluster_for_cpu(unsigned int cpu)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(t2s_clusters); i++)
		if (cpu >= t2s_clusters[i].lo && cpu <= t2s_clusters[i].hi)
			return &t2s_clusters[i];
	return NULL;
}

static struct acpm_handle *t2s_cpufreq_acpm;
static struct platform_device *t2s_cpufreq_pdev;
static DEFINE_MUTEX(t2s_cpufreq_lock);

static int t2s_cpufreq_target_index(struct cpufreq_policy *policy,
				    unsigned int index)
{
	struct t2s_cluster *cl = policy->driver_data;
	unsigned int khz = policy->freq_table[index].frequency;
	ktime_t t0;
	s64 elapsed_us;
	int ret;

	if (!t2s_cpufreq_live_dvfs)
		return -EINVAL;

	mutex_lock(&t2s_cpufreq_lock);
	t0 = ktime_get();
	ret = t2s_cpufreq_acpm->ops->dvfs.set_rate(t2s_cpufreq_acpm,
						  T2S_DVFS_CHAN, cl->acpm_id,
						  (unsigned long)khz * HZ_PER_KHZ);
	elapsed_us = ktime_to_us(ktime_sub(ktime_get(), t0));
	if (!ret) {
		cl->cur_khz = khz;
		/* Vendor transition_latency budget: never return (and
		 * never issue the next request) before the firmware had
		 * its 5ms to ramp voltage+PLL and settle. */
		if (elapsed_us < T2S_SETTLE_US)
			usleep_range(T2S_SETTLE_US - elapsed_us,
				     T2S_SETTLE_US - elapsed_us + 500);
	}
	mutex_unlock(&t2s_cpufreq_lock);

	pr_info_ratelimited("t2s-cpufreq: cl%u -> %u kHz ret=%d latency=%lld us\n",
			    cl->acpm_id, khz, ret, elapsed_us);
	return ret;
}

static unsigned int t2s_cpufreq_get(unsigned int cpu)
{
	struct t2s_cluster *cl = t2s_cluster_for_cpu(cpu);

	return cl ? cl->cur_khz : 0;
}

static int t2s_cpufreq_init(struct cpufreq_policy *policy)
{
	struct t2s_cluster *cl = t2s_cluster_for_cpu(policy->cpu);
	struct cpufreq_frequency_table *ft;
	unsigned int i, cpu;

	if (!cl)
		return -ENODEV;

	ft = kcalloc(cl->nfreqs + 1, sizeof(*ft), GFP_KERNEL);
	if (!ft)
		return -ENOMEM;
	for (i = 0; i < cl->nfreqs; i++)
		ft[i].frequency = cl->freqs[i];
	ft[cl->nfreqs].frequency = CPUFREQ_TABLE_END;

	for (cpu = cl->lo; cpu <= cl->hi; cpu++)
		if (cpu_possible(cpu))
			cpumask_set_cpu(cpu, policy->cpus);

	policy->freq_table = ft;
	policy->driver_data = cl;
	policy->cpuinfo.transition_latency = 5 * NSEC_PER_MSEC;
	policy->cpuinfo.min_freq = cl->freqs[0];
	policy->cpuinfo.max_freq = cl->max_cap_khz;

	pr_info("t2s-cpufreq: init policy cpu%u acpm%u cur=%u cap=%u\n",
		policy->cpu, cl->acpm_id, cl->cur_khz, cl->max_cap_khz);
	return 0;
}

static void t2s_cpufreq_exit(struct cpufreq_policy *policy)
{
	kfree(policy->freq_table);
}

static struct cpufreq_driver t2s_cpufreq_driver = {
	.name		= "t2s-acpm-cpufreq",
	.flags		= CPUFREQ_NEED_INITIAL_FREQ_CHECK |
			  CPUFREQ_HAVE_GOVERNOR_PER_POLICY |
			  CPUFREQ_IS_COOLING_DEV,
	.verify		= cpufreq_generic_frequency_table_verify,
	.target_index	= t2s_cpufreq_target_index,
	.get		= t2s_cpufreq_get,
	.init		= t2s_cpufreq_init,
	.exit		= t2s_cpufreq_exit,
};

/* GPU rate knob for the profile TUI: read=get_rate(11) (may be stale
 * on E2100), write=Hz -> synchronous ACPM set_rate under the same
 * mutex/settle discipline as CPU transitions. */
static ssize_t gpu_rate_read(struct file *f, char __user *buf,
			     size_t count, loff_t *ppos)
{
	unsigned long hz;
	char out[32];
	int len;

	hz = t2s_cpufreq_acpm->ops->dvfs.get_rate(t2s_cpufreq_acpm,
						 T2S_DVFS_CHAN, T2S_GPU_ID);
	len = snprintf(out, sizeof(out), "%lu\n", hz);
	return simple_read_from_buffer(buf, count, ppos, out, len);
}

static ssize_t gpu_rate_write(struct file *f, const char __user *ubuf,
			      size_t count, loff_t *ppos)
{
	char tmp[32];
	unsigned long hz;
	int ret;

	if (count >= sizeof(tmp))
		return -EINVAL;
	if (copy_from_user(tmp, ubuf, count))
		return -EFAULT;
	tmp[count] = 0;
	ret = kstrtoul(tmp, 10, &hz);
	if (ret)
		return ret;
	mutex_lock(&t2s_cpufreq_lock);
	ret = t2s_cpufreq_acpm->ops->dvfs.set_rate(t2s_cpufreq_acpm,
						  T2S_DVFS_CHAN, T2S_GPU_ID, hz);
	mutex_unlock(&t2s_cpufreq_lock);
	pr_info("t2s-cpufreq: GPU set %lu Hz ret=%d\n", hz, ret);
	return ret ? ret : count;
}

static const struct file_operations gpu_rate_fops = {
	.read = gpu_rate_read,
	.write = gpu_rate_write,
	.llseek = default_llseek,
};


static int __init t2s_cpufreq_module_init(void)
{
	struct device_node *np;
	int ret;

	t2s_cpufreq_pdev = platform_device_register_simple("t2s-acpm-cpufreq",
							   PLATFORM_DEVID_NONE,
							   NULL, 0);
	if (IS_ERR(t2s_cpufreq_pdev))
		return PTR_ERR(t2s_cpufreq_pdev);

	np = of_find_compatible_node(NULL, NULL, "samsung,exynos2100-acpm-ipc");
	if (!np) {
		ret = -ENODEV;
		goto err;
	}
	t2s_cpufreq_acpm = devm_acpm_get_by_node(&t2s_cpufreq_pdev->dev, np);
	of_node_put(np);
	if (IS_ERR(t2s_cpufreq_acpm)) {
		ret = PTR_ERR(t2s_cpufreq_acpm);
		goto err;
	}

	{
		struct dentry *dir = debugfs_create_dir("t2s-cpufreq", NULL);

		if (!IS_ERR(dir))
			debugfs_create_file("gpu_rate", 0644, dir, NULL,
					    &gpu_rate_fops);
	}



	ret = cpufreq_register_driver(&t2s_cpufreq_driver);
	if (ret) {
		pr_err("t2s-cpufreq: register_driver ret %d\n", ret);
		goto err;
	}

	/*
	 * One-shot GPU fixed raise (same synchronous ACPM path; firmware
	 * owns ECT ASV voltage). 585 MHz stays below the 858 MHz stock
	 * sustained max until G3D thermal readback exists. Log the
	 * get_rate readback (may be stale on E2100, like CPU).
	 */
	{
		unsigned long before =
			t2s_cpufreq_acpm->ops->dvfs.get_rate(t2s_cpufreq_acpm,
							    T2S_DVFS_CHAN,
							    T2S_GPU_ID);
		unsigned long after;

		ret = t2s_cpufreq_acpm->ops->dvfs.set_rate(t2s_cpufreq_acpm,
							  T2S_DVFS_CHAN,
							  T2S_GPU_ID,
							  T2S_GPU_RATE_HZ);
		after = t2s_cpufreq_acpm->ops->dvfs.get_rate(t2s_cpufreq_acpm,
							    T2S_DVFS_CHAN,
							    T2S_GPU_ID);
		pr_info("t2s-cpufreq: GPU id%u %lu -> %lu Hz (set ret=%d, readback %lu)\n",
			T2S_GPU_ID, before, T2S_GPU_RATE_HZ, ret, after);
	}
	return 0;
err:
	platform_device_unregister(t2s_cpufreq_pdev);
	return ret;
}
static void __exit t2s_cpufreq_module_exit(void)
{
	cpufreq_unregister_driver(&t2s_cpufreq_driver);
	platform_device_unregister(t2s_cpufreq_pdev);
}

module_init(t2s_cpufreq_module_init);
module_exit(t2s_cpufreq_module_exit);

MODULE_DESCRIPTION("Exynos2100 ACPM cpufreq driver (t2s, synchronous v4)");
MODULE_LICENSE("GPL");

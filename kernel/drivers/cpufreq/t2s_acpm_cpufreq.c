// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_acpm_cpufreq.c - Galaxy S21+ (Exynos 2100) cpufreq over ACPM DVFS.
 *
 * Three cluster policies (A55 x4 = ACPM id 2, A78 x3 = id 3, X1 x1 = id 4,
 * channel 5) driving the same acpm->ops->dvfs.set_rate() the debugfs
 * t2s-dvfs/t2s-gov experiments in t2s_acpm_rtc.c already use. Voltage
 * selection for a given frequency is done by the APM firmware.
 * Frequency tables are the vendor exynos-acme cpufreq_domainN
 * freq-table values from the live DT (kHz).
 *
 * Note: the debugfs t2s-gov polling governor in t2s_acpm_rtc.c also calls
 * set_rate; it is off unless enabled via debugfs - leave it off now that
 * cpufreq owns the rates.
 */
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#define T2S_DVFS_CHAN	5

struct t2s_cluster {
	unsigned int acpm_id;
	const unsigned int *freqs;	/* kHz, ascending */
	unsigned int nfreqs;
	struct cpufreq_frequency_table *table;	/* built in init */
	unsigned int cur_khz;		/* cached current rate (boot OPP) */
	unsigned int max_cap_khz;	/* initial policy->max clamp */
};

static const unsigned int t2s_freq_cl0[] = {
	177, 266, 400, 533, 650, 754, 858, 962,
	1066, 1170, 1274, 1378, 1482, 1586, 1690, 1794,
	1898, 2002, 2106, 2210, 2314, 2392,
};
static const unsigned int t2s_freq_cl1[] = {
	177, 266, 400, 533, 624, 728, 832, 936,
	1040, 1144, 1248, 1352, 1456, 1560, 1664, 1768,
	1872, 1976, 2080, 2184, 2288, 2392, 2496, 2600,
	2704, 2808, 2912, 2990,
};
static const unsigned int t2s_freq_cl2[] = {
	177, 266, 400, 533, 624, 728, 832, 936,
	1040, 1144, 1248, 1352, 1456, 1560, 1664, 1768,
	1872, 1976, 2080, 2184, 2288, 2392, 2496, 2600,
	2704, 2808, 2912, 2990,
};

/* v124 retry: cur/max_cap start at the known-good boot OPPs
 * (A55 1066 / A78 1040 / X1 1040 MHz, t2s-dvfs debugfs defaults).
 * v100 died ~6 s after registering, most likely the performance
 * governor pinning max clocks at boot (thermal/power). Clamping
 * policy->max to the boot OPPs for the first test exercises the
 * governor without the boost; raise via sysfs once stable. */
static struct t2s_cluster t2s_clusters[] = {
	{ .acpm_id = 2, .freqs = t2s_freq_cl0, .nfreqs = ARRAY_SIZE(t2s_freq_cl0),
	  .cur_khz = 1066, .max_cap_khz = 1066 },
	{ .acpm_id = 3, .freqs = t2s_freq_cl1, .nfreqs = ARRAY_SIZE(t2s_freq_cl1),
	  .cur_khz = 1040, .max_cap_khz = 1040 },
	{ .acpm_id = 4, .freqs = t2s_freq_cl2, .nfreqs = ARRAY_SIZE(t2s_freq_cl2),
	  .cur_khz = 1040, .max_cap_khz = 1040 },
};

/* cpu_logical index ranges per cluster (DTS order: 0-3 A55, 4-6 A78, 7 X1) */
static const struct { unsigned int lo, hi; } t2s_cluster_cpus[] = {
	{ 0, 3 }, { 4, 6 }, { 7, 7 },
};

static struct acpm_handle *t2s_cpufreq_acpm;
static DEFINE_MUTEX(t2s_cpufreq_lock);

static int t2s_cpufreq_target_index(struct cpufreq_policy *policy,
				    unsigned int index)
{
	struct t2s_cluster *cl = policy->driver_data;
	unsigned long freq = cl->freqs[index] * 1000UL;
	int ret;

	mutex_lock(&t2s_cpufreq_lock);
	ret = t2s_cpufreq_acpm->ops->dvfs.set_rate(t2s_cpufreq_acpm,
						  T2S_DVFS_CHAN, cl->acpm_id, freq);
	if (!ret)
		cl->cur_khz = cl->freqs[index];
	mutex_unlock(&t2s_cpufreq_lock);
	if (ret)
		pr_warn_ratelimited("t2s-cpufreq: set_rate cl%u %lu Hz failed: %d\n",
				    cl->acpm_id, freq, ret);
	return ret;
}

/* Cached-rate get: the ACPM get_rate mailbox op does not track the
 * live clock (see t2s-dvfs notes) and a mailbox read in policy init
 * is an unnecessary hang risk. Report the last rate we set (boot
 * OPP initially, which t2s_acpm_rtc's boot defaults programmed). */
static unsigned int t2s_cpufreq_get(unsigned int cpu)
{
	struct t2s_cluster *cl;

	if (cpu > 7)
		return 0;
	cl = &t2s_clusters[cpu <= 3 ? 0 : (cpu <= 6 ? 1 : 2)];
	return cl->cur_khz;
}

static int t2s_cpufreq_verify(struct cpufreq_policy_data *policy)
{
	cpufreq_verify_within_cpu_limits(policy);
	return 0;
}

static int t2s_cpufreq_init(struct cpufreq_policy *policy)
{
	struct t2s_cluster *cl;
	unsigned int i, cpu = policy->cpu;
	int ret;

	if (cpu > 7)
		return -ENODEV;
	cl = &t2s_clusters[cpu <= 3 ? 0 : (cpu <= 6 ? 1 : 2)];
	if (!cl->table) {
		cl->table = kcalloc(cl->nfreqs + 1, sizeof(*cl->table),
				    GFP_KERNEL);
		if (!cl->table)
			return -ENOMEM;
		for (i = 0; i < cl->nfreqs; i++)
			cl->table[i].frequency = cl->freqs[i];
		cl->table[i].frequency = CPUFREQ_TABLE_END;
	}
	policy->driver_data = cl;
	cpufreq_generic_init(policy, cl->table, 1000000);	/* ~1 ms mailbox */
	/* generic_init setall()s the mask; restrict to this cluster */
	cpumask_clear(policy->cpus);
	for (i = t2s_cluster_cpus[cl - t2s_clusters].lo;
	     i <= t2s_cluster_cpus[cl - t2s_clusters].hi; i++)
		cpumask_set_cpu(i, policy->cpus);
	policy->cpuinfo.min_freq = cl->freqs[0];
	policy->cpuinfo.max_freq = cl->freqs[cl->nfreqs - 1];
	policy->min = policy->cpuinfo.min_freq;
	policy->max = cl->max_cap_khz;	/* clamped for first bring-up test */
	policy->cur = cl->cur_khz;
	pr_info("t2s-cpufreq: policy cpu%u cluster acpm%u cur=%u max_cap=%u (table max %u)\n",
		cpu, cl->acpm_id, policy->cur, policy->max, policy->cpuinfo.max_freq);
	ret = cpufreq_table_validate_and_sort(policy);
	return ret;
}

static struct cpufreq_driver t2s_cpufreq_driver = {
	.name		= "t2s-acpm-cpufreq",
	.flags		= CPUFREQ_CONST_LOOPS,
	.verify		= t2s_cpufreq_verify,
	.target_index	= t2s_cpufreq_target_index,
	.get		= t2s_cpufreq_get,
	.init		= t2s_cpufreq_init,
};

static int t2s_cpufreq_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	int ret;

	pr_info("t2s-cpufreq: probe enter\n");
	if (dev->parent && dev->parent->of_node)
		t2s_cpufreq_acpm = devm_acpm_get_by_node(dev, dev->parent->of_node);
	else
		t2s_cpufreq_acpm = devm_acpm_get_by_phandle(dev);
	if (IS_ERR(t2s_cpufreq_acpm))
		return dev_err_probe(dev, PTR_ERR(t2s_cpufreq_acpm), "no acpm\n");
	pr_info("t2s-cpufreq: acpm acquired, registering driver\n");

	ret = cpufreq_register_driver(&t2s_cpufreq_driver);
	pr_info("t2s-cpufreq: register_driver ret %d\n", ret);
	return ret;
}

static void t2s_cpufreq_remove(struct platform_device *pdev)
{
	cpufreq_unregister_driver(&t2s_cpufreq_driver);
}

static const struct of_device_id t2s_cpufreq_match[] = {
	{ .compatible = "t2s,acpm-cpufreq" },
	{ }
};

static struct platform_driver t2s_cpufreq_driver_main = {
	.probe = t2s_cpufreq_probe,
	.remove = t2s_cpufreq_remove,
	.driver = {
		.name = "t2s-acpm-cpufreq",
		.of_match_table = t2s_cpufreq_match,
	},
};
builtin_platform_driver(t2s_cpufreq_driver_main);

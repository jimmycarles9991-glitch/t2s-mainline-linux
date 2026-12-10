// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_acpm_cpufreq.c - Galaxy S21+ (Exynos 2100) cpufreq over ACPM DVFS.
 *
 * Pattern follows Bentlybro/z3s-mainline-linux exynos990-cpufreq (same
 * ACPM DVFS channel 5, clusters id 2/3/4): cached .get (firmware
 * get_rate unreliable), manual freq-table/mask setup in .init (no
 * cpufreq_generic_init), NEED_INITIAL_FREQ_CHECK + per-policy-governor
 * flags, generic verify. Frequency tables are the vendor ECT OPPs
 * from the live DT (kHz).
 *
 * v2 (2026-12-10): DISPLAY-FIRST. v1 .target_index called ACPM
 * set_rate from governor init paths and wedged the kernel 5x with
 * no log line (HANDOFF). v2 default: .target_index is a NO-OP
 * (zero hardware access in this driver), .get returns the cached
 * boot OPPs (1066/1040/1040 MHz - the true fixed rates), so
 * scaling_cur_freq displays correctly in monitors. Load with
 * live_dvfs=1 to re-enable real ACPM set_rate (test from SSH only,
 * watching thermal zones; if it wedges, reboot - never built-in).
 * cpuinfo.max_freq capped mid-table until thermals proven.
 */
#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/units.h>

#define T2S_DVFS_CHAN	5

static bool t2s_cpufreq_live_dvfs;
module_param_named(live_dvfs, t2s_cpufreq_live_dvfs, bool, 0644);
MODULE_PARM_DESC(live_dvfs, "1=enable real ACPM set_rate (default 0=display-only no-op)");

struct t2s_cluster {
	unsigned int acpm_id;
	unsigned int lo, hi;		/* cpu range */
	const unsigned int *freqs;	/* kHz, ascending */
	unsigned int nfreqs;
	unsigned int cur_khz;		/* cached current rate */
	unsigned int want_khz;		/* last requested rate (live) */
	struct delayed_work dvfs_work;
	unsigned int max_cap_khz;	/* initial cpuinfo.max_freq cap */
};

/* v3: tables must be kHz for cpufreq core (v1/v2 used MHz numbers,
 * so scaling_cur_freq read 1066 kHz = 0.00 GHz in monitors). */
static const unsigned int t2s_freq_cl0[] = {
	177000, 266000, 400000, 533000, 650000, 754000, 858000, 962000,
	1066000, 1170000, 1274000, 1378000, 1482000, 1586000, 1690000,
	1794000, 1898000, 2002000, 2106000, 2210000, 2314000, 2392000,
};
static const unsigned int t2s_freq_cl1[] = {
	177000, 266000, 400000, 533000, 624000, 728000, 832000, 936000,
	1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000,
	1768000, 1872000, 1976000, 2080000, 2184000, 2288000, 2392000,
	2496000, 2600000, 2704000, 2808000, 2912000, 2990000,
};
static const unsigned int t2s_freq_cl2[] = {
	177000, 266000, 400000, 533000, 624000, 728000, 832000, 936000,
	1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000,
	1768000, 1872000, 1976000, 2080000, 2184000, 2288000, 2392000,
	2496000, 2600000, 2704000, 2808000, 2912000, 2990000,
};

static struct t2s_cluster t2s_clusters[] = {
	{ .acpm_id = 2, .lo = 0, .hi = 3, .freqs = t2s_freq_cl0,
	  .nfreqs = ARRAY_SIZE(t2s_freq_cl0), .cur_khz = 1066000, .max_cap_khz = 1482000 },
	{ .acpm_id = 3, .lo = 4, .hi = 6, .freqs = t2s_freq_cl1,
	  .nfreqs = ARRAY_SIZE(t2s_freq_cl1), .cur_khz = 1040000, .max_cap_khz = 1560000 },
	{ .acpm_id = 4, .lo = 7, .hi = 7, .freqs = t2s_freq_cl2,
	  .nfreqs = ARRAY_SIZE(t2s_freq_cl2), .cur_khz = 1040000, .max_cap_khz = 1560000 },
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

/*
 * Step-limited DVFS worker: ramp toward want_khz one OPP entry at a
 * time. Full-range jumps (e.g. 936MHz idle -> 2990MHz) corrupted
 * userspace JIT compilation (silent bit corruption -> JVM fatal
 * "unhandled bytecode" in Minecraft's C1 compiler, 3/3 launches);
 * fixed-frequency runs at the same top OPP are stable, so the
 * transitions themselves are the hazard. 2ms per step keeps full
 * ramps under ~40ms with no governor-visible failure/spam.
 */
static void t2s_dvfs_step_work(struct work_struct *w)
{
	struct t2s_cluster *cl = container_of(to_delayed_work(w),
					      struct t2s_cluster, dvfs_work);
	unsigned int cur = cl->cur_khz, want = cl->want_khz, next = cur;
	int ret, i;

	for (i = 0; i < cl->nfreqs; i++) {
		if (cl->freqs[i] == cur) {
			if (want > cur && i + 1 < cl->nfreqs)
				next = cl->freqs[i + 1];
			else if (want < cur && i > 0)
				next = cl->freqs[i - 1];
			break;
		}
	}
	if (next == cur)
		return;
	mutex_lock(&t2s_cpufreq_lock);
	ret = t2s_cpufreq_acpm->ops->dvfs.set_rate(t2s_cpufreq_acpm,
						  T2S_DVFS_CHAN, cl->acpm_id,
						  (unsigned long)next * HZ_PER_KHZ);
	if (!ret)
		cl->cur_khz = next;
	mutex_unlock(&t2s_cpufreq_lock);
	if (ret)
		pr_warn_ratelimited("t2s-cpufreq: step cl%u -> %u kHz failed: %d\n",
				    cl->acpm_id, next, ret);
	else if (cl->cur_khz != cl->want_khz)
		schedule_delayed_work(&cl->dvfs_work, msecs_to_jiffies(2));
}

static int t2s_cpufreq_target_index(struct cpufreq_policy *policy,
				    unsigned int index)
{
	struct t2s_cluster *cl = policy->driver_data;
	unsigned int khz = policy->freq_table[index].frequency;
	int ret;

	if (!t2s_cpufreq_live_dvfs)
		/*
		 * Display-only: never touch ACPM (v1 hung here). Return
		 * an error so the core leaves policy->cur at the initial
		 * .get value (true boot OPP); returning 0 would let the
		 * governor's fiction overwrite scaling_cur_freq.
		 * (.get values are in-table, so the core's
		 * NEED_INITIAL_FREQ_CHECK BUG_ON(ret) path is not taken.)
		 */
		return -EINVAL;

	/* Live: ramp via step worker (see t2s_dvfs_step_work). */
	cl->want_khz = khz;
	schedule_delayed_work(&cl->dvfs_work, 0);
	return 0;

	return 0;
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
	policy->cpuinfo.transition_latency = 2 * NSEC_PER_MSEC;
	policy->cpuinfo.min_freq = cl->freqs[0];
	policy->cpuinfo.max_freq = cl->max_cap_khz;

	pr_err("t2s-cpufreq: init policy cpu%u acpm%u cur=%u cap=%u\n",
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
			  CPUFREQ_HAVE_GOVERNOR_PER_POLICY,
	.verify		= cpufreq_generic_frequency_table_verify,
	.target_index	= t2s_cpufreq_target_index,
	.get		= t2s_cpufreq_get,
	.init		= t2s_cpufreq_init,
	.exit		= t2s_cpufreq_exit,
	/* no .attr: generic attrs are core-provided in this kernel */
};

static int __init t2s_cpufreq_module_init(void)
{
	struct device_node *np;
	int ret;

	pr_err("t2s-cpufreq: late init enter\n");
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
		int i;

		for (i = 0; i < ARRAY_SIZE(t2s_clusters); i++) {
			t2s_clusters[i].want_khz = t2s_clusters[i].cur_khz;
			INIT_DELAYED_WORK(&t2s_clusters[i].dvfs_work,
					  t2s_dvfs_step_work);
		}
	}
	pr_err("t2s-cpufreq: acpm acquired, registering driver\n");

	ret = cpufreq_register_driver(&t2s_cpufreq_driver);
	pr_err("t2s-cpufreq: register_driver ret %d\n", ret);
	if (ret)
		goto err;
	return 0;
err:
	platform_device_unregister(t2s_cpufreq_pdev);
	return ret;
}
static void __exit t2s_cpufreq_module_exit(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(t2s_clusters); i++)
		cancel_delayed_work_sync(&t2s_clusters[i].dvfs_work);
	cpufreq_unregister_driver(&t2s_cpufreq_driver);
	platform_device_unregister(t2s_cpufreq_pdev);
}

module_init(t2s_cpufreq_module_init);
module_exit(t2s_cpufreq_module_exit);

MODULE_DESCRIPTION("Exynos2100 ACPM cpufreq driver (t2s)");
MODULE_LICENSE("GPL");

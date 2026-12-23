// SPDX-License-Identifier: GPL-2.0
// read-only S2MPS23 RTC over ACPM channel 2 (type 2), binary + 24h mode
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/rtc.h>
#include <linux/thermal.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>

#define T2S_CH       2
#define T2S_TYPE_RTC 2
#define REG_CTRL     0x00
#define REG_UPDATE   0x02
#define REG_SEC      0x05
#define RUDR         BIT(0)
#define WUDR         BIT(1)
#define UPD_CLEAR    (BIT(0) | BIT(1) | BIT(2) | BIT(4))

struct t2s_rtc {
	struct acpm_handle *acpm;
	struct mutex lock;
	u8 upd_keep;
};

static int t2s_rtc_read_time(struct device *dev, struct rtc_time *tm)
{
	struct t2s_rtc *r = dev_get_drvdata(dev);
	const struct acpm_pmic_ops *o = &r->acpm->ops->pmic;
	u8 d[7];
	int ret;

	mutex_lock(&r->lock);
	ret = o->write_reg(r->acpm, T2S_CH, T2S_TYPE_RTC, REG_UPDATE, 0, r->upd_keep | RUDR);
	if (!ret) {
		usleep_range(1000, 1500);
		ret = o->bulk_read(r->acpm, T2S_CH, T2S_TYPE_RTC, REG_SEC, 0, 7, d);
	}
	mutex_unlock(&r->lock);
	if (ret)
		return ret;

	tm->tm_sec  = d[0] & 0x7f;
	tm->tm_min  = d[1] & 0x7f;
	tm->tm_hour = d[2] & 0x1f;
	tm->tm_wday = (d[3] & 0x7f) ? __fls(d[3] & 0x7f) : 0;
	tm->tm_mday = d[4] & 0x1f;
	tm->tm_mon  = (d[5] & 0x0f) - 1;
	tm->tm_year = (d[6] & 0x7f) + 100;
	return rtc_valid_tm(tm);
}

static int t2s_rtc_set_time(struct device *dev, struct rtc_time *tm)
{
	struct t2s_rtc *r = dev_get_drvdata(dev);
	const struct acpm_pmic_ops *o = &r->acpm->ops->pmic;
	u8 d[7];
	int ret;

	if (tm->tm_year < 100)
		return -EINVAL;
	d[0] = tm->tm_sec;
	d[1] = tm->tm_min;
	d[2] = tm->tm_hour | (tm->tm_hour >= 12 ? BIT(6) : 0);
	d[3] = BIT(tm->tm_wday);
	d[4] = tm->tm_mday;
	d[5] = tm->tm_mon + 1;
	d[6] = tm->tm_year - 100;

	mutex_lock(&r->lock);
	ret = o->bulk_write(r->acpm, T2S_CH, T2S_TYPE_RTC, REG_SEC, 0, 7, d);
	if (!ret) {
		ret = o->write_reg(r->acpm, T2S_CH, T2S_TYPE_RTC, REG_UPDATE, 0, r->upd_keep | WUDR);
		if (!ret)
			usleep_range(1000, 1500);
	}
	mutex_unlock(&r->lock);
	return ret;
}

static const struct rtc_class_ops t2s_rtc_ops = {
	.read_time = t2s_rtc_read_time,
	.set_time = t2s_rtc_set_time,
};

/* t2s experiment: debugfs DVFS control. echo "<id> <kHz>" > /sys/kernel/debug/t2s-dvfs/set */
#include <linux/debugfs.h>
static struct acpm_handle *t2s_dvfs_acpm;
static DEFINE_MUTEX(t2s_dvfs_lock);
static const unsigned int t2s_opp_cl0[] = { 177000, 266000, 400000, 533000, 650000, 754000,
	858000, 962000, 1066000, 1170000, 1274000, 1378000, 1482000, 1586000, 1690000, 1794000,
	1898000, 2002000, 2106000, 2210000 };
static const unsigned int t2s_opp_cl1[] = { 177000, 266000, 400000, 533000, 624000, 728000,
	832000, 936000, 1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000, 1768000,
	1872000, 1976000, 2080000, 2184000, 2288000, 2392000, 2496000, 2600000, 2704000, 2808000 };
static const unsigned int t2s_opp_cl2[] = { 177000, 266000, 400000, 533000, 624000, 728000,
	832000, 936000, 1040000, 1144000, 1248000, 1352000, 1456000, 1560000, 1664000, 1768000,
	1872000, 1976000, 2080000, 2184000, 2288000, 2392000, 2496000, 2600000, 2704000, 2808000,
	2912000 };

static bool t2s_opp_ok(unsigned int id, unsigned int khz)
{
	const unsigned int *t;
	size_t n, i;

	switch (id) {
	case 2: t = t2s_opp_cl0; n = ARRAY_SIZE(t2s_opp_cl0); break;
	case 3: t = t2s_opp_cl1; n = ARRAY_SIZE(t2s_opp_cl1); break;
	case 4: t = t2s_opp_cl2; n = ARRAY_SIZE(t2s_opp_cl2); break;
	default: return false;
	}
	for (i = 0; i < n; i++)
		if (t[i] == khz)
			return true;
	return false;
}

static ssize_t t2s_dvfs_set_write(struct file *f, const char __user *ubuf, size_t len, loff_t *pos)
{
	char buf[32];
	unsigned int id, khz;
	unsigned long got;

	if (len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	if (sscanf(buf, "%u %u", &id, &khz) != 2)
		return -EINVAL;
	if (!t2s_opp_ok(id, khz)) {
		pr_err("t2s-dvfs: id %u %u kHz is not in the allowed OPP list\n", id, khz);
		return -EINVAL;
	}
	mutex_lock(&t2s_dvfs_lock);
	{
		int ret = t2s_dvfs_acpm->ops->dvfs.set_rate(t2s_dvfs_acpm, 5, id, khz * 1000UL);

		got = t2s_dvfs_acpm->ops->dvfs.get_rate(t2s_dvfs_acpm, 5, id);
		pr_info("t2s-dvfs: set id %u -> %u kHz: ret %d, readback %lu Hz\n", id, khz, ret, got);
	}
	mutex_unlock(&t2s_dvfs_lock);
	return len;
}

static ssize_t t2s_dvfs_get_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	char buf[96];
	int n, id;

	mutex_lock(&t2s_dvfs_lock);
	n = 0;
	for (id = 2; id <= 4; id++)
		n += scnprintf(buf + n, sizeof(buf) - n, "id %d: %lu Hz\n", id,
					   t2s_dvfs_acpm->ops->dvfs.get_rate(t2s_dvfs_acpm, 5, id));
	mutex_unlock(&t2s_dvfs_lock);
	return simple_read_from_buffer(ubuf, len, pos, buf, n);
}

static const struct file_operations t2s_dvfs_set_fops = {
	.owner = THIS_MODULE, .write = t2s_dvfs_set_write, .open = simple_open };
static const struct file_operations t2s_dvfs_get_fops = {
	.owner = THIS_MODULE, .read = t2s_dvfs_get_read, .open = simple_open };

static void t2s_dvfs_dbg_init(struct acpm_handle *acpm)
{
	struct dentry *d = debugfs_create_dir("t2s-dvfs", NULL);

	t2s_dvfs_acpm = acpm;
	debugfs_create_file("set", 0200, d, NULL, &t2s_dvfs_set_fops);
	debugfs_create_file("get", 0444, d, NULL, &t2s_dvfs_get_fops);

	{
		/* t2s boot default: moderate OPPs, no thermal protection exists yet */
		static const unsigned int t2s_boot_khz[3] = { 1066000, 1040000, 1040000 };
		unsigned int id;

		for (id = 2; id <= 4; id++) {
			unsigned int khz = t2s_boot_khz[id - 2];
			int ret;

			if (!t2s_opp_ok(id, khz))
				continue;
			ret = acpm->ops->dvfs.set_rate(acpm, 5, id, khz * 1000UL);
			pr_info("t2s-dvfs: boot default id %u -> %u kHz ret %d\n", id, khz, ret);
		}
	}
}

/* t2s experiment: read-only ACPM TMU temperatures (channel 9, no INIT) */
static struct acpm_handle *t2s_tmu_acpm;

static int t2s_tmu_dump(char *buf, size_t size)
{
	static const char *const nm[8] = { "BIG", "MID", "LITTLE", "G3D", "ISP", "NPU", "CP", "tz7" };
	int tz, n = 0;

	for (tz = 0; tz < 8; tz++) {
		int t = 0;
		int r = t2s_tmu_acpm->ops->tmu.read_temp(t2s_tmu_acpm, 9, tz, &t);

		n += scnprintf(buf + n, size - n, "tz %d %s ret %d temp %d\n", tz, nm[tz], r, t);
	}
	return n;
}

static ssize_t t2s_tmu_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	char buf[400];
	int n;

	mutex_lock(&t2s_dvfs_lock);
	n = t2s_tmu_dump(buf, sizeof(buf));
	mutex_unlock(&t2s_dvfs_lock);
	return simple_read_from_buffer(ubuf, len, pos, buf, n);
}

static const struct file_operations t2s_tmu_fops = {
	.owner = THIS_MODULE, .read = t2s_tmu_read, .open = simple_open };

/* Thermal zones over ACPM TMU (channel 9), mirroring t2s-tmu dump. */
static int t2s_tz_get_temp(struct thermal_zone_device *tz, int *temp)
{
	int id = (int)(uintptr_t)thermal_zone_device_priv(tz);
	int t = 0, ret;

	mutex_lock(&t2s_dvfs_lock);
	ret = t2s_tmu_acpm->ops->tmu.read_temp(t2s_tmu_acpm, 9, id, &t);
	mutex_unlock(&t2s_dvfs_lock);
	if (ret)
		return ret;
	*temp = t * 1000;
	return 0;
}

static const struct thermal_zone_device_ops t2s_tz_ops = {
	.get_temp = t2s_tz_get_temp,
};

static void t2s_tz_register(struct device *dev)
{
	static const char *const names[8] = {
		"big", "mid", "little", "g3d", "isp", "npu", "cp", "tz7"
	};
	int i;

	for (i = 0; i < 7; i++) {
		struct thermal_zone_device *tz;

		/* v125: prefer DT-defined zones so trips and cooling maps
		 * (cpufreq / GPU devfreq cooling devices) can bind. */
		if (dev) {
			tz = devm_thermal_of_zone_register(dev, i,
							  (void *)(uintptr_t)i,
							  &t2s_tz_ops);
			if (!IS_ERR(tz))
				continue;
			if (PTR_ERR(tz) != -ENODEV) {
				pr_err("t2s-tmu: of zone %d register failed %ld\n",
				       i, PTR_ERR(tz));
				continue;
			}
		}
		tz = thermal_tripless_zone_device_register(names[i],
						  (void *)(uintptr_t)i,
						  &t2s_tz_ops, NULL);
		if (IS_ERR(tz))
			pr_err("t2s-tmu: zone %s register failed %ld\n",
			       names[i], PTR_ERR(tz));
	}
}

static void t2s_tmu_dbg_init(struct device *dev, struct acpm_handle *acpm)
{
	char buf[400];
	char *p, *e;
	struct dentry *d = debugfs_create_dir("t2s-tmu", NULL);

	t2s_tmu_acpm = acpm;
	t2s_tz_register(dev);
	debugfs_create_file("temp", 0444, d, NULL, &t2s_tmu_fops);
	t2s_tmu_dump(buf, sizeof(buf));
	for (p = buf; (e = strchr(p, '\n')); p = e + 1) {
		*e = 0;
		pr_info("t2s-tmu: %s\n", p);
	}
}

/* t2s experiment: polling thermal governor (off by default; see debugfs t2s-gov) */
#include <linux/workqueue.h>
#include <linux/uaccess.h>

static const unsigned int t2s_gov_khz[3][5] = {
	{ 1066000, 1274000, 1482000, 1690000, 1794000 },	/* id 2 A55 */
	{ 1040000, 1248000, 1456000, 1664000, 2080000 },	/* id 3 A78 */
	{ 1040000, 1248000, 1456000, 1664000, 2080000 },	/* id 4 X1  */
};
/* thresholds in C, tunable at runtime via debugfs t2s-gov/{hot,cool,crit} */
static u32 t2s_gov_hot = 62;   /* step down at/above, every 100 ms */
static u32 t2s_gov_cool = 57;  /* step up at/below, at most once per 1 s */
static u32 t2s_gov_crit = 65;  /* straight to level 0 */

static struct delayed_work t2s_gov_work;
static bool t2s_gov_on;
static int t2s_gov_level, t2s_gov_max = 4, t2s_gov_hold, t2s_gov_tmax;

static void t2s_gov_apply(int lvl)
{
	int i;

	for (i = 0; i < 3; i++)
		t2s_dvfs_acpm->ops->dvfs.set_rate(t2s_dvfs_acpm, 5, i + 2,
						  t2s_gov_khz[i][lvl] * 1000UL);
	pr_info("t2s-gov: level %d -> %d (tmax %d C)\n", t2s_gov_level, lvl, t2s_gov_tmax);
	t2s_gov_level = lvl;
}

static void t2s_gov_fn(struct work_struct *w)
{
	int tz, t, m = 0, lvl, bad = 0;
	int hot, cool, crit;

	mutex_lock(&t2s_dvfs_lock);
	if (!t2s_gov_on) {
		mutex_unlock(&t2s_dvfs_lock);
		return;
	}
	for (tz = 0; tz < 4; tz++) {
		t = 0;
		if (t2s_tmu_acpm->ops->tmu.read_temp(t2s_tmu_acpm, 9, tz, &t))
			bad = 1;
		if (t > m)
			m = t;
	}
	t2s_gov_tmax = m;
	hot = clamp_t(int, t2s_gov_hot, 20, 120);
	cool = t2s_gov_cool;
	crit = t2s_gov_crit;
	if (cool >= hot)
		cool = hot - 1;
	if (crit <= hot)
		crit = hot + 1;
	lvl = t2s_gov_level;
	if (bad || m >= crit) {
		lvl = 0;
		t2s_gov_hold = 0;
	} else if (m >= hot) {
		if (lvl > 0)
			lvl--;
		t2s_gov_hold = 0;
	} else if (m <= cool) {
		if (++t2s_gov_hold >= 10 && lvl < t2s_gov_max) {
			lvl++;
			t2s_gov_hold = 0;
		}
	} else {
		t2s_gov_hold = 0;
	}
	if (lvl > t2s_gov_max)
		lvl = t2s_gov_max;
	if (lvl != t2s_gov_level)
		t2s_gov_apply(lvl);
	mutex_unlock(&t2s_dvfs_lock);
	schedule_delayed_work(&t2s_gov_work, msecs_to_jiffies(100));
}

static ssize_t t2s_gov_ctl_write(struct file *f, const char __user *ubuf, size_t len, loff_t *pos)
{
	char buf[32];
	int n;

	if (len == 0 || len >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;
	buf[len] = 0;
	mutex_lock(&t2s_dvfs_lock);
	if (!strncmp(buf, "on", 2)) {
		t2s_gov_on = true;
		t2s_gov_hold = 0;
		mod_delayed_work(system_wq, &t2s_gov_work, 0);
	} else if (!strncmp(buf, "off", 3)) {
		t2s_gov_on = false;
		if (t2s_gov_level)
			t2s_gov_apply(0);
	} else if (sscanf(buf, "max %d", &n) == 1 && n >= 0 && n <= 4) {
		t2s_gov_max = n;
	} else {
		mutex_unlock(&t2s_dvfs_lock);
		return -EINVAL;
	}
	mutex_unlock(&t2s_dvfs_lock);
	return len;
}

static ssize_t t2s_gov_status_read(struct file *f, char __user *ubuf, size_t len, loff_t *pos)
{
	char buf[200];
	int n;

	mutex_lock(&t2s_dvfs_lock);
	n = scnprintf(buf, sizeof(buf), "on %d level %d max %d tmax %d khz %u/%u/%u hot %u cool %u crit %u\n",
		      t2s_gov_on, t2s_gov_level, t2s_gov_max, t2s_gov_tmax,
		      t2s_gov_khz[0][t2s_gov_level], t2s_gov_khz[1][t2s_gov_level],
		      t2s_gov_khz[2][t2s_gov_level],
		      t2s_gov_hot, t2s_gov_cool, t2s_gov_crit);
	mutex_unlock(&t2s_dvfs_lock);
	return simple_read_from_buffer(ubuf, len, pos, buf, n);
}

static const struct file_operations t2s_gov_ctl_fops = {
	.owner = THIS_MODULE, .write = t2s_gov_ctl_write, .open = simple_open };
static const struct file_operations t2s_gov_status_fops = {
	.owner = THIS_MODULE, .read = t2s_gov_status_read, .open = simple_open };

static void t2s_gov_dbg_init(void)
{
	struct dentry *d = debugfs_create_dir("t2s-gov", NULL);

	INIT_DELAYED_WORK(&t2s_gov_work, t2s_gov_fn);
	debugfs_create_file("ctl", 0200, d, NULL, &t2s_gov_ctl_fops);
	debugfs_create_file("status", 0444, d, NULL, &t2s_gov_status_fops);
	debugfs_create_u32("hot", 0644, d, &t2s_gov_hot);
	debugfs_create_u32("cool", 0644, d, &t2s_gov_cool);
	debugfs_create_u32("crit", 0644, d, &t2s_gov_crit);
}

/* ---- G3D bring-up step 1: READ-ONLY probe (notes 11.10). No writes. ---- */
#include <linux/debugfs.h>
#include <linux/seq_file.h>
#include <linux/mfd/syscon.h>
#include <linux/regmap.h>
#include <soc/samsung/exynos-hvc.h>

#define T2S_G3D_PMU_CFG		0x2300	/* EMBEDDED_G3D_CONFIGURATION */
#define T2S_G3D_PMU_STAT	0x2304	/* EMBEDDED_G3D_STATUS, bit0 = powered */

static int t2s_g3d_probe_show(struct seq_file *m, void *unused)
{
	struct regmap *pmu;
	unsigned int cfg = 0, stat = 0;
	unsigned long bm;
	int r1, r2;

	bm = exynos_hvc(HVC_FID_GET_S2MPU_PD_BITMAP, 0, 0, 0, 0);
	if (bm == (unsigned long)HVC_UNK)
		seq_puts(m, "s2mpu_pd_bitmap: HVC_UNK (not supported / failed)\n");
	else
		seq_printf(m, "s2mpu_pd_bitmap: 0x%lx\n", bm);

	pmu = syscon_regmap_lookup_by_compatible("samsung,exynos2100-pmu");
	if (IS_ERR(pmu)) {
		seq_printf(m, "pmu regmap: error %ld\n", PTR_ERR(pmu));
		return 0;
	}

	r1 = regmap_read(pmu, T2S_G3D_PMU_CFG, &cfg);
	r2 = regmap_read(pmu, T2S_G3D_PMU_STAT, &stat);
	seq_printf(m, "PMU+0x2300 CONFIGURATION: ret %d val 0x%08x\n", r1, cfg);
	seq_printf(m, "PMU+0x2304 STATUS:        ret %d val 0x%08x\n", r2, stat);
	seq_printf(m, "G3D power state (STATUS bit0): %u\n", stat & 1);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_g3d_probe);

/* ---- G3D step 1b: READ-ONLY CMU register reads (notes 11.10/11.11) ---- */
static int t2s_g3d_rd(phys_addr_t base, u32 off, u32 *val)
{
	void __iomem *va = ioremap(base, 0x1000);

	if (!va)
		return -ENOMEM;
	*val = readl(va + off);
	iounmap(va);
	return 0;
}

static int t2s_g3d_cmu_show(struct seq_file *m, void *unused)
{
	static const struct {
		phys_addr_t base;
		u32 off;
		const char *name;
	} regs[] = {
		{ 0x1a330000, 0x100, "CMU_TOP PLL_CON0_PLL_G3D" },
		{ 0x1a330000, 0x104, "CMU_TOP PLL_CON1_PLL_G3D" },
		{ 0x18400000, 0x600, "CMU_G3D MUX_SHADER_USER" },
		{ 0x18400000, 0x630, "CMU_G3D MUX_BUSD_USER" },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		u32 v = 0;
		int r = t2s_g3d_rd(regs[i].base, regs[i].off, &v);

		seq_printf(m, "%08llx+0x%03x %-26s ret %d val 0x%08x bit4 %u\n",
			   (unsigned long long)regs[i].base, regs[i].off,
			   regs[i].name, r, v, (v >> 4) & 1);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_g3d_cmu);

/* ---- G3D step 1c: single GPU_ID read (notes 11.12). No writes. ---- */
static int t2s_g3d_gpuid_show(struct seq_file *m, void *unused)
{
	u32 v = 0;
	int r = t2s_g3d_rd(0x18500000, 0x0, &v);

	seq_printf(m, "GPU_ID (0x18500000+0x0): ret %d val 0x%08x\n", r, v);
	if (!r)
		seq_printf(m, "product 0x%04x  major %u  minor %u  status %u\n",
			   v >> 16, (v >> 12) & 0xf, (v >> 4) & 0xff, v & 0xf);
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_g3d_gpuid);

/* ---- G3D step 1d: READ-ONLY GPU_CONTROL dump (notes 11.14). No writes. ---- */
static int t2s_g3d_regs_show(struct seq_file *m, void *unused)
{
	static const struct {
		u32 off;
		const char *name;
	} regs[] = {
		{ 0x000, "GPU_ID" },
		{ 0x004, "GPU_L2_FEATURES" },
		{ 0x008, "GPU_CORE_FEATURES" },
		{ 0x00c, "GPU_TILER_FEATURES" },
		{ 0x010, "GPU_MEM_FEATURES" },
		{ 0x014, "GPU_MMU_FEATURES" },
		{ 0x018, "GPU_AS_PRESENT" },
		{ 0x01c, "GPU_JS_PRESENT" },
		{ 0x020, "GPU_INT_RAWSTAT" },
		{ 0x028, "GPU_INT_MASK" },
		{ 0x034, "GPU_STATUS" },
		{ 0x03c, "GPU_FAULT_STATUS" },
		{ 0x0a0, "GPU_THREAD_MAX_THREADS" },
		{ 0x0a4, "GPU_THREAD_MAX_WORKGROUP_SIZE" },
		{ 0x0a8, "GPU_THREAD_MAX_BARRIER_SIZE" },
		{ 0x0ac, "GPU_THREAD_FEATURES" },
		{ 0x100, "GPU_SHADER_PRESENT_LO" },
		{ 0x104, "GPU_SHADER_PRESENT_HI" },
		{ 0x110, "GPU_TILER_PRESENT_LO" },
		{ 0x140, "SHADER_READY_LO" },
		{ 0x144, "SHADER_READY_HI" },
		{ 0x150, "TILER_READY_LO" },
		{ 0x160, "L2_READY_LO" },
	};
	void __iomem *va = ioremap(0x18500000, 0x1000);
	u32 sh_lo = 0, sh_hi = 0;
	int i;

	if (!va) {
		seq_puts(m, "ioremap failed\n");
		return 0;
	}
	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		u32 v = readl(va + regs[i].off);

		if (regs[i].off == 0x100)
			sh_lo = v;
		if (regs[i].off == 0x104)
			sh_hi = v;
		seq_printf(m, "+0x%03x %-30s 0x%08x\n", regs[i].off,
			   regs[i].name, v);
	}
	iounmap(va);
	seq_printf(m, "shader cores present (popcount): %u\n",
		   hweight32(sh_lo) + hweight32(sh_hi));
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(t2s_g3d_regs);

static void t2s_g3d_dbg_init(void)
{
	struct dentry *d = debugfs_create_dir("t2s-g3d", NULL);

	debugfs_create_file("probe", 0444, d, NULL, &t2s_g3d_probe_fops);
	debugfs_create_file("cmu", 0444, d, NULL, &t2s_g3d_cmu_fops);
	debugfs_create_file("gpuid", 0444, d, NULL, &t2s_g3d_gpuid_fops);
	debugfs_create_file("regs", 0444, d, NULL, &t2s_g3d_regs_fops);
}

static int t2s_rtc_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct t2s_rtc *r;
	struct rtc_device *rtc;
	u8 ctrl = 0, upd = 0;
	int ret;

	r = devm_kzalloc(dev, sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;
	mutex_init(&r->lock);

	r->acpm = devm_acpm_get_by_node(dev, dev->parent->of_node);
	if (IS_ERR(r->acpm))
		return dev_err_probe(dev, PTR_ERR(r->acpm), "no acpm\n");

	{ /* t2s-dvfs-probe: read-only get_rate on ACPM DVFS channel 5 */
		unsigned int id;

		for (id = 2; id <= 4; id++)
			dev_info(dev, "t2s-dvfs: id %u rate %lu Hz\n", id,
				 r->acpm->ops->dvfs.get_rate(r->acpm, 5, id));
	}
	t2s_dvfs_dbg_init(r->acpm);
	t2s_tmu_dbg_init(dev, r->acpm);
	t2s_gov_dbg_init();
	t2s_g3d_dbg_init();
	ret = r->acpm->ops->pmic.read_reg(r->acpm, T2S_CH, T2S_TYPE_RTC, REG_CTRL, 0, &ctrl);
	if (ret)
		return dev_err_probe(dev, ret, "CTRL read failed\n");
	if (ctrl & BIT(0))
		return dev_err_probe(dev, -EINVAL, "RTC in BCD mode (ctrl=0x%02x), not supported\n", ctrl);
	ret = r->acpm->ops->pmic.read_reg(r->acpm, T2S_CH, T2S_TYPE_RTC, REG_UPDATE, 0, &upd);
	if (ret)
		return dev_err_probe(dev, ret, "UPDATE read failed\n");
	r->upd_keep = upd & ~UPD_CLEAR;
	dev_info(dev, "RTC ctrl=0x%02x update=0x%02x\n", ctrl, upd);

	platform_set_drvdata(pdev, r);
	rtc = devm_rtc_allocate_device(dev);
	if (IS_ERR(rtc))
		return PTR_ERR(rtc);
	rtc->ops = &t2s_rtc_ops;
	rtc->range_min = RTC_TIMESTAMP_BEGIN_2000;
	rtc->range_max = RTC_TIMESTAMP_END_2099;
	return devm_rtc_register_device(rtc);
}

static const struct of_device_id t2s_rtc_match[] = { { .compatible = "t2s,acpm-rtc" }, {} };
static struct platform_driver t2s_rtc_driver = {
	.probe = t2s_rtc_probe,
	.driver = { .name = "t2s-acpm-rtc", .of_match_table = t2s_rtc_match },
};
builtin_platform_driver(t2s_rtc_driver);

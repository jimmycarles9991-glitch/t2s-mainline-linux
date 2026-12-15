// SPDX-License-Identifier: GPL-2.0-only
/*
 * clk-t2s-acpm-gpu - GPU clock provider for Exynos2100 via ACPM DVFS.
 *
 * Panfrost devfreq drives this clock with clk_set_rate(); the actual
 * frequency/voltage transition is done by ACPM firmware (id 11 on
 * DVFS channel 5, same synchronous discipline as the CPU cpufreq
 * driver: one request at a time under mutex, 5ms settle budget).
 * get_rate readback is stale on E2100 (firmware replies boot/min
 * value), so we cache the last requested rate. Initial cache = the
 * 767 MHz one-shot the cpufreq module also applies at load.
 */
#include <linux/clk-provider.h>
#include <linux/delay.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#define T2S_GPU_CHAN	5
#define T2S_GPU_ID	11
#define T2S_GPU_INIT_HZ	767000000UL

struct t2s_gpu_clk {
	struct clk_hw hw;
	struct acpm_handle *acpm;
	unsigned long cur_hz;
	struct mutex lock;
};

static unsigned long t2s_gpu_recalc(struct clk_hw *hw, unsigned long parent)
{
	struct t2s_gpu_clk *c = container_of(hw, struct t2s_gpu_clk, hw);

	return c->cur_hz;
}

static int t2s_gpu_determine_rate(struct clk_hw *hw,
				  struct clk_rate_request *req)
{
	/* Panfrost devfreq passes exact OPP frequencies; accept as-is. */
	req->best_parent_rate = req->rate;
	return 0;
}

static int t2s_gpu_set_rate(struct clk_hw *hw, unsigned long rate,
			    unsigned long parent_rate)
{
	struct t2s_gpu_clk *c = container_of(hw, struct t2s_gpu_clk, hw);
	ktime_t t0 = ktime_get();
	s64 elapsed;
	int ret;

	mutex_lock(&c->lock);
	ret = c->acpm->ops->dvfs.set_rate(c->acpm, T2S_GPU_CHAN, T2S_GPU_ID,
					 rate);
	if (!ret) {
		c->cur_hz = rate;
		elapsed = ktime_to_us(ktime_sub(ktime_get(), t0));
		if (elapsed < 5000)
			usleep_range(5000 - elapsed, 5000 - elapsed + 500);
	}
	mutex_unlock(&c->lock);
	pr_info_ratelimited("t2s-acpm-gpu: set %lu Hz ret=%d\n", rate, ret);
	return ret;
}

static const struct clk_ops t2s_gpu_ops = {
	.recalc_rate = t2s_gpu_recalc,
	.determine_rate = t2s_gpu_determine_rate,
	.set_rate = t2s_gpu_set_rate,
};

static int t2s_gpu_clk_probe(struct platform_device *pdev)
{
	struct t2s_gpu_clk *c;
	struct device_node *np;
	struct clk_init_data init = {};
	int ret;

	c = devm_kzalloc(&pdev->dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	mutex_init(&c->lock);
	c->cur_hz = T2S_GPU_INIT_HZ;

	np = of_find_compatible_node(NULL, NULL, "samsung,exynos2100-acpm-ipc");
	if (!np)
		return -ENODEV;
	c->acpm = devm_acpm_get_by_node(&pdev->dev, np);
	of_node_put(np);
	if (IS_ERR(c->acpm))
		return PTR_ERR(c->acpm);

	init.name = "t2s-acpm-gpu";
	init.ops = &t2s_gpu_ops;
	c->hw.init = &init;
	ret = devm_clk_hw_register(&pdev->dev, &c->hw);
	if (ret)
		return ret;
	return devm_of_clk_add_hw_provider(&pdev->dev, of_clk_hw_simple_get,
					   &c->hw);
}

static const struct of_device_id t2s_gpu_clk_of_match[] = {
	{ .compatible = "samsung,t2s-acpm-gpu-clock" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_gpu_clk_of_match);

static struct platform_driver t2s_gpu_clk_driver = {
	.driver = {
		.name = "t2s-acpm-gpu-clock",
		.of_match_table = t2s_gpu_clk_of_match,
	},
	.probe = t2s_gpu_clk_probe,
};
module_platform_driver(t2s_gpu_clk_driver);

MODULE_DESCRIPTION("Exynos2100 GPU clock via ACPM DVFS (t2s)");
MODULE_LICENSE("GPL");

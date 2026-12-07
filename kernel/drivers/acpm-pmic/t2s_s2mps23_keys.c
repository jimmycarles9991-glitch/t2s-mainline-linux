// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_s2mps23_keys.c - Galaxy S21+ (Exynos 2100) power key over ACPM.
 *
 * The side power button is not a GPIO: it is S2MPS23 PMIC PWRON, readable
 * only through the APM firmware. Port of the XNU side (s21xnu patch 0125
 * sweet_s21keys.c, user-verified on hardware):
 *   ACPM MFD protocol, channel 2, type 1 (PMIC page), speedy channel 0,
 *   reg 0x0e = S2MPS23 STATUS1, bit 0 = PWRON (1 = held).
 * The Linux exynos-acpm core already serialises channel access (per-channel
 * tx/rx mutexes), so polling here is safe alongside t2s_acpm_rtc.
 *
 * Volume up/down stay on gpio-keys-polled (gpa0-3/gpa0-4, see the DTS).
 *
 * Events: KEY_POWER, debounced over 2 equal samples at the poll interval
 * (50 ms default, so ~100 ms to register). Long-press / suspend /
 * poweroff policy is left to userspace (logind/init). ACPM errors keep the
 * last reported state and are retried on the next poll - the key comes
 * back on its own if the channel hiccups.
 */
#include <linux/delay.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>
#include <linux/input.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define S2MPS23_REG_STATUS1	0x0e
#define S2MPS23_STATUS1_PWRON	BIT(0)
#define T2S_PWR_POLL_MS		50
#define T2S_PWR_DEBOUNCE	2	/* equal samples in a row to flip */

struct t2s_pwrkey {
	struct acpm_handle *acpm;
	struct input_dev *idev;
	struct delayed_work work;
	struct mutex lock;		/* serialises work vs remove */
	u32 acpm_chan, pmic_type, pmic_chan, poll_ms;
	int state;			/* last reported state (0/1) */
	int cand;			/* candidate state being debounced */
	int cand_cnt;
	unsigned int err_cnt;
	bool stopped;
};

static int t2s_pwrkey_read(struct t2s_pwrkey *k)
{
	const struct acpm_pmic_ops *o = &k->acpm->ops->pmic;
	u8 v = 0;
	int ret;

	ret = o->read_reg(k->acpm, k->acpm_chan, k->pmic_type,
			  S2MPS23_REG_STATUS1, k->pmic_chan, &v);
	if (ret)
		return ret;
	return (v & S2MPS23_STATUS1_PWRON) ? 1 : 0;
}

static void t2s_pwrkey_work(struct work_struct *w)
{
	struct t2s_pwrkey *k = container_of(to_delayed_work(w),
					    struct t2s_pwrkey, work);
	int now;

	mutex_lock(&k->lock);
	if (k->stopped) {
		mutex_unlock(&k->lock);
		return;
	}
	now = t2s_pwrkey_read(k);
	if (now < 0) {
		k->err_cnt++;
		dev_warn_ratelimited(k->idev->dev.parent,
				     "STATUS1 read failed (%d), count %u; keeping state %d\n",
				     now, k->err_cnt, k->state);
	} else {
		k->err_cnt = 0;
		if (now != k->state) {
			if (now == k->cand)
				k->cand_cnt++;
			else {
				k->cand = now;
				k->cand_cnt = 1;
			}
			if (k->cand_cnt >= T2S_PWR_DEBOUNCE) {
				k->state = now;
				k->cand_cnt = 0;
				input_report_key(k->idev, KEY_POWER, now);
				input_sync(k->idev);
				dev_info(k->idev->dev.parent,
					 "power key %s\n", now ? "down" : "up");
				if (now && device_may_wakeup(k->idev->dev.parent))
					pm_wakeup_event(k->idev->dev.parent, 0);
			}
		} else {
			k->cand = k->state;
			k->cand_cnt = 0;
		}
	}
	mutex_unlock(&k->lock);
	schedule_delayed_work(&k->work, msecs_to_jiffies(k->poll_ms));
}

static int t2s_pwrkey_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct t2s_pwrkey *k;
	struct input_dev *idev;
	int ret, init_state;

	k = devm_kzalloc(dev, sizeof(*k), GFP_KERNEL);
	if (!k)
		return -ENOMEM;
	mutex_init(&k->lock);

	k->poll_ms = T2S_PWR_POLL_MS;
	of_property_read_u32(np, "poll-interval-ms", &k->poll_ms);
	if (!k->poll_ms)
		k->poll_ms = T2S_PWR_POLL_MS;
	k->acpm_chan = 2;
	k->pmic_type = 1;
	k->pmic_chan = 0;
	of_property_read_u32(np, "acpm-channel", &k->acpm_chan);
	of_property_read_u32(np, "pmic-type", &k->pmic_type);
	of_property_read_u32(np, "pmic-chan", &k->pmic_chan);

	/* child of acpm_ipc (like t2s,acpm-rtc); fall back to a phandle prop */
	if (dev->parent && dev->parent->of_node)
		k->acpm = devm_acpm_get_by_node(dev, dev->parent->of_node);
	else
		k->acpm = devm_acpm_get_by_phandle(dev);
	if (IS_ERR(k->acpm))
		return dev_err_probe(dev, PTR_ERR(k->acpm), "no acpm handle\n");

	idev = devm_input_allocate_device(dev);
	if (!idev)
		return -ENOMEM;
	idev->name = "t2s-s2mps23-pwrkey";
	idev->phys = "t2s-s2mps23/input0";
	idev->id.bustype = BUS_HOST;
	idev->dev.parent = dev;
	input_set_capability(idev, EV_KEY, KEY_POWER);
	k->idev = idev;

	/* Sample the initial state (retry once, like XNU) without reporting
	 * an event, so a key held during boot is not seen as a fresh press. */
	init_state = t2s_pwrkey_read(k);
	if (init_state < 0)
		init_state = t2s_pwrkey_read(k);
	if (init_state < 0) {
		dev_warn(dev, "initial STATUS1 read failed (%d), assuming released\n",
			 init_state);
		init_state = 0;
	}
	k->state = init_state;
	k->cand = init_state;

	ret = input_register_device(idev);
	if (ret)
		return dev_err_probe(dev, ret, "input register failed\n");

	if (of_property_read_bool(np, "wakeup-source"))
		device_init_wakeup(dev, true);

	INIT_DELAYED_WORK(&k->work, t2s_pwrkey_work);
	platform_set_drvdata(pdev, k);
	schedule_delayed_work(&k->work, msecs_to_jiffies(k->poll_ms));

	dev_info(dev, "power key on ACPM ch%u type%u chan%u, STATUS1=%d (poll %u ms)\n",
		 k->acpm_chan, k->pmic_type, k->pmic_chan, init_state, k->poll_ms);
	return 0;
}

static void t2s_pwrkey_remove(struct platform_device *pdev)
{
	struct t2s_pwrkey *k = platform_get_drvdata(pdev);

	mutex_lock(&k->lock);
	k->stopped = true;
	mutex_unlock(&k->lock);
	cancel_delayed_work_sync(&k->work);
}

static const struct of_device_id t2s_pwrkey_match[] = {
	{ .compatible = "t2s,s2mps23-keys" },
	{ }
};

static struct platform_driver t2s_pwrkey_driver = {
	.probe = t2s_pwrkey_probe,
	.remove = t2s_pwrkey_remove,
	.driver = {
		.name = "t2s-s2mps23-keys",
		.of_match_table = t2s_pwrkey_match,
	},
};
builtin_platform_driver(t2s_pwrkey_driver);

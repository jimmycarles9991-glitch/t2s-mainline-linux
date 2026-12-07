// read-only: one PMICID read at probe, then a few common-block regs
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/firmware/samsung/exynos-acpm-protocol.h>

static int peek_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct acpm_handle *acpm;
	u8 val = 0, bulk[8] = {0};
	int ret;

	acpm = devm_acpm_get_by_node(dev, dev->parent->of_node);
	if (IS_ERR(acpm))
		return dev_err_probe(dev, PTR_ERR(acpm), "no acpm\n");

	ret = acpm->ops->pmic.read_reg(acpm, 2, 0, 0x0d, 0, &val);
	dev_info(dev, "PMICID(0x0d) = 0x%02x ret=%d (expect 0x19, 0)\n", val, ret);
	ret = acpm->ops->pmic.bulk_read(acpm, 2, 2, 0x05, 0, 7, bulk);
	dev_info(dev, "RTC 05..0b = %*phC ret=%d\n", 7, bulk, ret);
	return 0;
}

static const struct of_device_id peek_match[] = { { .compatible = "t2s,acpm-peek" }, {} };
static struct platform_driver peek_driver = {
	.probe = peek_probe,
	.driver = { .name = "t2s-acpm-peek", .of_match_table = peek_match },
};
builtin_platform_driver(peek_driver);

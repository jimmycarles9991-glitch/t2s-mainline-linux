// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_s2mpb02_torch.c - Galaxy S21+ (Exynos 2100) rear flash torch/flashlight
 *
 * The dual-LED camera flash on the S21+ is driven by the S2MPB02 companion
 * PMIC (I2C 0x59 on hsi2c@14f00000), not by the MAX77705. This is a minimal
 * mainline-style driver for torch mode only, modelled on the register
 * sequence used by the stock vendor leds-s2mpb02 driver in GPIO turn-way:
 *
 *   1. FLED_CTRL1 (0x12): clear enable/mode bits (0xC0) - GPIO control way
 *   2. FLED_CUR1  (0x14): torch+flash channel currents (4 bits each,
 *      20 mA/step, max 15 = 300 mA per channel); both channels are lit
 *      together for a dual-tone (white+warm) torch
 *   3. GPIOs: flash pin low, torch pin high (torch mode select)
 *
 * Brightness is exposed as a normal led_classdev "torch" (0..15).
 * The camera flash strobe mode is intentionally not implemented.
 *
 * GPIO polarity follows the stock DT specifiers (both GPIO_ACTIVE_LOW):
 * logical high = asserted, matching the vendor driver's gpio_direction_output.
 */

#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>

#define S2MPB02_REG_ID		0x00
#define S2MPB02_REG_FLED_CTRL1	0x12
#define S2MPB02_REG_FLED_CUR1	0x14

#define FLED_CTRL1_EN_MODE_MASK	0xC0	/* enable (bit7) + mode (bit6) */
#define TORCH_MAX_BRIGHTNESS	0x0f	/* 15 * 20 mA = 300 mA/channel */

struct t2s_torch {
	struct i2c_client *client;
	struct led_classdev cdev;
	struct gpio_desc *torch_gpio;
	struct gpio_desc *flash_gpio;
	struct mutex lock;
};

static int t2s_torch_update_bits(struct t2s_torch *t, u8 reg, u8 mask, u8 val)
{
	int ret;

	ret = i2c_smbus_read_byte_data(t->client, reg);
	if (ret < 0)
		return ret;

	return i2c_smbus_write_byte_data(t->client, reg,
					 (ret & ~mask) | (val & mask));
}

static int t2s_torch_set(struct t2s_torch *t, unsigned int value)
{
	int ret;

	if (value > TORCH_MAX_BRIGHTNESS)
		value = TORCH_MAX_BRIGHTNESS;

	if (value == 0) {
		gpiod_set_value_cansleep(t->flash_gpio, 0);
		gpiod_set_value_cansleep(t->torch_gpio, 0);
		ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CUR1, 0xff, 0);
		if (ret)
			return ret;
		return t2s_torch_update_bits(t, S2MPB02_REG_FLED_CTRL1,
					     FLED_CTRL1_EN_MODE_MASK, 0);
	}

	/* GPIO turn-way: disable I2C enable bits, program current, assert pins. */
	ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CTRL1,
				    FLED_CTRL1_EN_MODE_MASK, 0);
	if (ret)
		return ret;

	ret = i2c_smbus_write_byte_data(t->client, S2MPB02_REG_FLED_CUR1,
					(u8)((value << 4) | value));
	if (ret)
		return ret;

	gpiod_set_value_cansleep(t->flash_gpio, 0);
	gpiod_set_value_cansleep(t->torch_gpio, 1);
	return 0;
}

static int t2s_torch_brightness_set(struct led_classdev *cdev,
				    enum led_brightness value)
{
	struct t2s_torch *t = container_of(cdev, struct t2s_torch, cdev);
	int ret;

	mutex_lock(&t->lock);
	ret = t2s_torch_set(t, value);
	mutex_unlock(&t->lock);
	return ret;
}

static int t2s_torch_probe(struct i2c_client *client)
{
	struct t2s_torch *t;
	int ret;

	t = devm_kzalloc(&client->dev, sizeof(*t), GFP_KERNEL);
	if (!t)
		return -ENOMEM;

	t->client = client;
	mutex_init(&t->lock);

	t->torch_gpio = devm_gpiod_get(&client->dev, "torch", GPIOD_OUT_LOW);
	if (IS_ERR(t->torch_gpio))
		return dev_err_probe(&client->dev, PTR_ERR(t->torch_gpio),
				     "failed to get torch gpio\n");

	t->flash_gpio = devm_gpiod_get(&client->dev, "flash", GPIOD_OUT_LOW);
	if (IS_ERR(t->flash_gpio))
		return dev_err_probe(&client->dev, PTR_ERR(t->flash_gpio),
				     "failed to get flash gpio\n");

	ret = i2c_smbus_read_byte_data(client, S2MPB02_REG_ID);
	if (ret < 0)
		return dev_err_probe(&client->dev, ret,
				     "cannot read S2MPB02 ID register\n");
	dev_info(&client->dev, "S2MPB02 ID=0x%02x, torch ready\n", ret);

	t->cdev.name = "torch";
	t->cdev.max_brightness = TORCH_MAX_BRIGHTNESS;
	t->cdev.brightness_set_blocking = t2s_torch_brightness_set;

	ret = led_classdev_register(&client->dev, &t->cdev);
	if (ret)
		return ret;

	i2c_set_clientdata(client, t);
	return 0;
}

static void t2s_torch_remove(struct i2c_client *client)
{
	struct t2s_torch *t = i2c_get_clientdata(client);

	led_classdev_unregister(&t->cdev);
	mutex_lock(&t->lock);
	t2s_torch_set(t, 0);
	mutex_unlock(&t->lock);
}

static const struct of_device_id t2s_torch_of_match[] = {
	{ .compatible = "t2s,s2mpb02-torch" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2s_torch_of_match);

static struct i2c_driver t2s_torch_driver = {
	.driver = {
		.name = "t2s_s2mpb02_torch",
		.of_match_table = t2s_torch_of_match,
	},
	.probe = t2s_torch_probe,
	.remove = t2s_torch_remove,
};
module_i2c_driver(t2s_torch_driver);

MODULE_DESCRIPTION("S2MPB02 torch/flashlight driver for Galaxy S21+ (t2s)");
MODULE_LICENSE("GPL");

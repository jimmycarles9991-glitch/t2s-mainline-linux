// SPDX-License-Identifier: GPL-2.0-only
/*
 * t2s_s2mpb02_torch.c - Galaxy S21+ (Exynos 2100) rear flash torch/flashlight
 *
 * The dual-LED camera flash on the S21+ is driven by the S2MPB02 companion
 * PMIC (I2C 0x59 on hsi2c@14f00000), not by the MAX77705. Mainline has no
 * driver for this chip, so this is a minimal torch-only driver.
 *
 * Register sequence modelled on the stock vendor drivers: probe mirrors
 * s2mpb02_led_setup() (LV-mode off, FLED_TIME1 timeout max, CTRL2 torch
 * nibble), and the torch-on sequence is the stock camera path
 * (is-flash-s2mpb02 + s2mpb02_set_torch_current(), GPIO turn-way):
 *   1. FLED_CTRL1 (0x12): enable/mode bits cleared (GPIO control way)
 *   2. FLED_CUR1  (0x14): torch-channel current (low nibble, 20 mA/step,
 *      max 15 = 300 mA)
 *   3. GPIOs: flash pin low, torch pin high (torch-mode select)
 * Brightness is exposed as a normal led_classdev "torch" (0..15).
 * The camera flash strobe mode is intentionally not implemented.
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
#define S2MPB02_REG_FLED_CTRL2	0x13
#define S2MPB02_REG_FLED_CUR1	0x14
#define S2MPB02_REG_FLED_TIME1	0x15
#define S2MPB02_REG_BST_CTRL2	0x1d
#define S2MPB02_REG_BB1CTRL1	0x0f
#define S2MPB02_REG_BB1CTRL2	0x10

#define FLED_CTRL1_EN_MODE_MASK	0xC0	/* enable (bit7) + mode (bit6) */
#define FLED_CTRL1_LV_EN_MASK	0x08
#define FLED_TORCH_ON		0xC0	/* enable | torch mode */
#define FLED_TIMEOUT_MAX	0x0f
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

/* Mirror stock s2mpb02_led_setup(): LV-mode off, default current/timeout. */
static int t2s_torch_setup(struct t2s_torch *t)
{
	int ret;

	ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CTRL1,
				    FLED_CTRL1_LV_EN_MASK, 0);
	if (ret)
		return ret;

	/* Default torch current 0 (off), timeout max on both channels. */
	ret = i2c_smbus_write_byte_data(t->client, S2MPB02_REG_FLED_CUR1, 0);
	if (ret)
		return ret;

	ret = i2c_smbus_write_byte_data(t->client, S2MPB02_REG_FLED_TIME1,
					(u8)((FLED_TIMEOUT_MAX << 4) |
					     FLED_TIMEOUT_MAX));
	if (ret)
		return ret;

	ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CTRL1,
				    FLED_CTRL1_EN_MODE_MASK, 0);
	if (ret)
		return ret;

	/* Stock setup writes 0x04 into the FLED_CTRL2 torch nibble. */
	ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CTRL2, 0x0f, 0x04);
	if (ret)
		return ret;

	/*
	 * Enable the BB buck (stock: regulator-boot-on/always-on, enabled
	 * by the vendor regulator driver writing BUCK_ENABLE_MASK 0xC0
	 * into BB1CTRL2). The FLED block is supplied from this rail and
	 * stays dark without it; the bootloader leaves it disabled.
	 */
	ret = t2s_torch_update_bits(t, S2MPB02_REG_BB1CTRL2, 0xc0, 0xc0);
	if (ret)
		return ret;

	return 0;
}

static int t2s_torch_set(struct t2s_torch *t, unsigned int value)
{
	int ret;

	if (value > TORCH_MAX_BRIGHTNESS)
		value = TORCH_MAX_BRIGHTNESS;

	/* GPIO turn-way (stock camera path): CTRL1 enable bits off, program
	 * the torch-channel current (CUR1 low nibble), assert torch GPIO.
	 */
	ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CTRL1,
				    FLED_CTRL1_EN_MODE_MASK, 0);
	if (ret)
		return ret;

	ret = t2s_torch_update_bits(t, S2MPB02_REG_FLED_CUR1, 0x0f, value);
	if (ret)
		return ret;

	gpiod_set_value_cansleep(t->flash_gpio, 0);
	gpiod_set_value_cansleep(t->torch_gpio, value ? 1 : 0);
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
	int id, ctrl, cur, tim, bst;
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

	id = i2c_smbus_read_byte_data(client, S2MPB02_REG_ID);
	if (id < 0)
		return dev_err_probe(&client->dev, id,
				     "cannot read S2MPB02 ID register\n");

	ret = t2s_torch_setup(t);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "S2MPB02 torch setup failed\n");

	ctrl = i2c_smbus_read_byte_data(client, S2MPB02_REG_FLED_CTRL1);
	cur = i2c_smbus_read_byte_data(client, S2MPB02_REG_FLED_CUR1);
	tim = i2c_smbus_read_byte_data(client, S2MPB02_REG_FLED_TIME1);
	bst = i2c_smbus_read_byte_data(client, S2MPB02_REG_BST_CTRL2);
	dev_info(&client->dev,
		 "S2MPB02 ID=0x%02x CTRL1=0x%02x CUR1=0x%02x TIME1=0x%02x BST2=0x%02x, torch ready\n",
		 id, ctrl, cur, tim, bst);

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

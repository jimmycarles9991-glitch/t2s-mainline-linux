// SPDX-License-Identifier: GPL-2.0
/*
 * AMS TSL2510 ambient light sensor
 *
 * The TSL2510 is the rear-camera ALS/flicker sensor on the Samsung
 * Galaxy S21+ (SM-G996B, Exynos 2100). It sits on hsi2c@105b0000
 * (the NFC bus) at address 0x29 and is reached directly from the AP.
 *
 * Register map, gain tables and the lux formula are derived from the
 * GPL-2.0 vendor driver (drivers/optics/tsl2510.c) shipped in the
 * Samsung t2s kernel source.
 *
 * This driver implements the ambient-light (ALS) part only: power,
 * chip identification, the ALS measurement setup and illuminance
 * reporting. Flicker detection is left to a future addition.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>

#include <linux/iio/iio.h>
#include <linux/iio/types.h>

/* Register map */
#define TSL2510_REG_ENABLE		0x80
#define TSL2510_REG_SAMPLE_TIME0	0x83
#define TSL2510_REG_SAMPLE_TIME1	0x84
#define TSL2510_REG_ALS_NR_SAMPLES0	0x85
#define TSL2510_REG_ALS_NR_SAMPLES1	0x86
#define TSL2510_REG_AILT0		0x8A
#define TSL2510_REG_AILT1		0x8B
#define TSL2510_REG_AILT2		0x8C
#define TSL2510_REG_AIHT0		0x8D
#define TSL2510_REG_AIHT1		0x8E
#define TSL2510_REG_AIHT2		0x8F
#define TSL2510_REG_AUXID		0x90
#define TSL2510_REG_REVID		0x91
#define TSL2510_REG_ID			0x92
#define TSL2510_REG_ALS_STATUS		0x94
#define TSL2510_REG_ALS_DATAL0		0x95
#define TSL2510_REG_ALS_DATAH0		0x96
#define TSL2510_REG_ALS_DATAL1		0x97
#define TSL2510_REG_ALS_DATAH1		0x98
#define TSL2510_REG_ALS_STATUS2		0x9B
#define TSL2510_REG_STATUS2		0x9D
#define TSL2510_REG_CFG5		0xA6
#define TSL2510_REG_CFG8		0xA9
#define TSL2510_REG_AGC_NR_SAMPLES_LO	0xAC
#define TSL2510_REG_AGC_NR_SAMPLES_HI	0xAD
#define TSL2510_REG_INTENAB		0xBA
#define TSL2510_REG_CONTROL		0xB1
#define TSL2510_REG_SEQR_STEP0_GAINX_L	0xD4
#define TSL2510_REG_SEQR_STEP0_SMUX_L	0xDC
#define TSL2510_REG_SEQR_STEP0_SMUX_H	0xDD
#define TSL2510_REG_SEQR_STEP1_SMUX_H	0xDF
#define TSL2510_REG_SEQR_STEP2_SMUX_H	0xE1
#define TSL2510_REG_MOD_CALIB_CFG0	0xE4
#define TSL2510_REG_MOD_CALIB_CFG2	0xE6

/* ENABLE bits */
#define TSL2510_PON			BIT(0)
#define TSL2510_AEN			BIT(1)

/* CONTROL bits */
#define TSL2510_SOFT_RESET		BIT(3)

/* STATUS2 bits */
#define TSL2510_ALS_DATA_VALID		BIT(6)

/* ALS_STATUS bits */
#define TSL2510_ALS_DATA1_SCALED	BIT(1)
#define TSL2510_ALS_DATA0_SCALED	BIT(2)

/* Field masks */
#define TSL2510_MASK_APERS		0x0F
#define TSL2510_MASK_AGAIN0		0x0F
#define TSL2510_MASK_AGAIN1		0xF0
#define TSL2510_MASK_AGC_ASAT		0xF0
#define TSL2510_MASK_AGC_PREDICT	0xF0
#define TSL2510_MASK_AGC_ENABLE		0x20
#define TSL2510_MASK_MAX_MOD_GAIN	0xF0

#define TSL2510_USEC_PER_TICK		1389	/* 1.389 us */
#define TSL2510_DEVICE_ID		0x5C

#define TSL2510_SAMPLE_TIME_US		781
#define TSL2510_ALS_TIME_US		50000
#define TSL2510_AGC_MAX_GAIN		4096000
#define TSL2510_AGC_NUM_SAMPLES		20

#define TSL2510_GAIN_FACTOR		1000
#define TSL2510_WIDEBAND_CONST		1600
#define TSL2510_CLEAR_CONST		2000
#define TSL2510_COEF_A			61
#define TSL2510_COEF_B			45

struct tsl2510_data {
	struct i2c_client *client;
	struct regmap *regmap;
	struct mutex lock;
	struct regulator *vdd_1p8;
	struct regulator *i2c_1p8;
	bool powered;
};

static const u32 tsl2510_gain_conversion[] = {
	1000, 2000, 4000, 8000, 16000, 32000, 64000, 128000,
	256000, 512000, 1024000, 2048000, 4096000, 8192000,
};

static u8 tsl2510_gain_to_reg(u32 gain)
{
	int i;

	for (i = ARRAY_SIZE(tsl2510_gain_conversion) - 1; i != 0; i--)
		if (gain >= tsl2510_gain_conversion[i])
			break;

	return i;
}

static u16 tsl2510_sample_time_to_reg(u32 usec)
{
	return (usec * 1000) / TSL2510_USEC_PER_TICK;
}

static int tsl2510_power(struct tsl2510_data *data, bool on)
{
	int ret;

	if (data->powered == on)
		return 0;

	if (on) {
		if (data->i2c_1p8) {
			ret = regulator_enable(data->i2c_1p8);
			if (ret)
				return ret;
		}
		if (data->vdd_1p8) {
			ret = regulator_enable(data->vdd_1p8);
			if (ret) {
				if (data->i2c_1p8)
					regulator_disable(data->i2c_1p8);
				return ret;
			}
		}
		/* the sensor needs its rails stable before the first access */
		msleep(2);
	} else {
		if (data->vdd_1p8)
			regulator_disable(data->vdd_1p8);
		if (data->i2c_1p8)
			regulator_disable(data->i2c_1p8);
	}

	data->powered = on;
	return 0;
}

static int tsl2510_set_field(struct tsl2510_data *data, u8 reg, u8 val, u8 mask)
{
	return regmap_update_bits(data->regmap, reg, mask, val & mask);
}

static int tsl2510_chip_init(struct tsl2510_data *data)
{
	u16 sample_reg = tsl2510_sample_time_to_reg(TSL2510_SAMPLE_TIME_US);
	u16 sample_time_us;
	u16 als_samples;
	u8 gain_reg = tsl2510_gain_to_reg(16000);
	int ret;

	/* Power on the oscillator */
	ret = regmap_write(data->regmap, TSL2510_REG_ENABLE, TSL2510_PON);
	if (ret)
		return ret;

	/* Soft reset while keeping PON asserted */
	ret = regmap_update_bits(data->regmap, TSL2510_REG_CONTROL,
				 TSL2510_SOFT_RESET, TSL2510_SOFT_RESET);
	if (ret)
		return ret;
	msleep(1);
	ret = regmap_write(data->regmap, TSL2510_REG_ENABLE, TSL2510_PON);
	if (ret)
		return ret;

	/* Measurement sample time (chip tick base) */
	ret = regmap_write(data->regmap, TSL2510_REG_SAMPLE_TIME0,
			   sample_reg & 0xFF);
	if (ret)
		return ret;
	ret = regmap_write(data->regmap, TSL2510_REG_SAMPLE_TIME1,
			   (sample_reg >> 8) & 0x07);
	if (ret)
		return ret;

	/* Automatic gain control */
	ret = tsl2510_set_field(data, TSL2510_REG_SEQR_STEP1_SMUX_H,
				0xFF, TSL2510_MASK_AGC_ASAT);
	if (ret)
		return ret;
	ret = tsl2510_set_field(data, TSL2510_REG_SEQR_STEP2_SMUX_H,
				0xFF, TSL2510_MASK_AGC_PREDICT);
	if (ret)
		return ret;
	ret = regmap_write(data->regmap, TSL2510_REG_MOD_CALIB_CFG0, 0x01);
	if (ret)
		return ret;
	ret = tsl2510_set_field(data, TSL2510_REG_MOD_CALIB_CFG2,
				0xFF, TSL2510_MASK_AGC_ENABLE);
	if (ret)
		return ret;
	ret = tsl2510_set_field(data, TSL2510_REG_CFG8,
				tsl2510_gain_to_reg(TSL2510_AGC_MAX_GAIN) << 4,
				TSL2510_MASK_MAX_MOD_GAIN);
	if (ret)
		return ret;
	ret = regmap_write(data->regmap, TSL2510_REG_AGC_NR_SAMPLES_LO,
			   (TSL2510_AGC_NUM_SAMPLES - 1) & 0xFF);
	if (ret)
		return ret;
	ret = regmap_write(data->regmap, TSL2510_REG_AGC_NR_SAMPLES_HI,
			   ((TSL2510_AGC_NUM_SAMPLES - 1) >> 8) & 0xFF);
	if (ret)
		return ret;

	/*
	 * ALS integration time. The vendor driver derives this from the
	 * sample time read back from the chip:
	 *   samples = time_us / sample_time_us - 1
	 */
	sample_time_us = ((sample_reg + 1) * TSL2510_USEC_PER_TICK) / 1000;
	als_samples = (TSL2510_ALS_TIME_US / sample_time_us) - 1;
	ret = regmap_write(data->regmap, TSL2510_REG_ALS_NR_SAMPLES0,
			   als_samples & 0xFF);
	if (ret)
		return ret;
	ret = regmap_write(data->regmap, TSL2510_REG_ALS_NR_SAMPLES1,
			   (als_samples >> 8) & 0xFF);
	if (ret)
		return ret;

	/* Persistence: none in ambient-light mode */
	ret = tsl2510_set_field(data, TSL2510_REG_CFG5, 0x00,
				TSL2510_MASK_APERS);
	if (ret)
		return ret;

	/* Wide interrupt window; the driver polls instead of using it */
	ret = regmap_write(data->regmap, TSL2510_REG_AILT0, 0xFF);
	ret = regmap_write(data->regmap, TSL2510_REG_AILT1, 0xFF);
	ret = regmap_write(data->regmap, TSL2510_REG_AILT2, 0x00);
	ret = regmap_write(data->regmap, TSL2510_REG_AIHT0, 0x00);
	ret = regmap_write(data->regmap, TSL2510_REG_AIHT1, 0x00);
	ret = regmap_write(data->regmap, TSL2510_REG_AIHT2, 0x00);
	if (ret)
		return ret;

	/* Both ALS channels at the same gain */
	ret = tsl2510_set_field(data, TSL2510_REG_SEQR_STEP0_GAINX_L,
				gain_reg, TSL2510_MASK_AGAIN0);
	if (ret)
		return ret;
	ret = tsl2510_set_field(data, TSL2510_REG_SEQR_STEP0_GAINX_L,
				gain_reg << 4, TSL2510_MASK_AGAIN1);
	if (ret)
		return ret;

	/* Ambient-light mode: two photodiodes (1 clear + 1 wideband) */
	ret = regmap_write(data->regmap, TSL2510_REG_SEQR_STEP0_SMUX_L, 0x06);
	if (ret)
		return ret;
	ret = regmap_write(data->regmap, TSL2510_REG_SEQR_STEP0_SMUX_H, 0x00);
	if (ret)
		return ret;

	/* No interrupts: the driver polls STATUS2 */
	ret = regmap_write(data->regmap, TSL2510_REG_INTENAB, 0x00);
	if (ret)
		return ret;

	/* Enable the ALS and keep the oscillator running */
	return regmap_write(data->regmap, TSL2510_REG_ENABLE,
			    TSL2510_PON | TSL2510_AEN);
}

struct tsl2510_sample {
	u32 clear;
	u32 wideband;
	u32 ir;
	u32 lux;
};

static int tsl2510_read_sample(struct tsl2510_data *data,
			       struct tsl2510_sample *sample)
{
	u8 buf[4];
	unsigned int status2, als_status, als_status2;
	u64 wb, clear, lux;
	u32 cw_ratio;
	int ret, tries;

	/* Wait for a fresh conversion (ALS time is 50 ms) */
	for (tries = 0; tries < 30; tries++) {
		ret = regmap_read(data->regmap, TSL2510_REG_STATUS2, &status2);
		if (ret)
			return ret;
		if (status2 & TSL2510_ALS_DATA_VALID)
			break;
		msleep(10);
	}
	if (!(status2 & TSL2510_ALS_DATA_VALID))
		return -ETIMEDOUT;

	ret = regmap_read(data->regmap, TSL2510_REG_ALS_STATUS, &als_status);
	if (ret)
		return ret;
	ret = regmap_read(data->regmap, TSL2510_REG_ALS_STATUS2, &als_status2);
	if (ret)
		return ret;
	ret = regmap_bulk_read(data->regmap, TSL2510_REG_ALS_DATAL0, buf,
			      sizeof(buf));
	if (ret)
		return ret;

	clear = buf[0] | (buf[1] << 8);
	wb = buf[2] | (buf[3] << 8);

	/*
	 * Normalise by the hardware gain: the status registers carry the
	 * shift the chip applied to each channel.
	 */
	if (!(als_status & TSL2510_ALS_DATA0_SCALED))
		clear <<= 4;
	if (!(als_status & TSL2510_ALS_DATA1_SCALED))
		wb <<= 4;

	if ((als_status2 & 0x0F) == 0)
		clear <<= 1;	/* 0.5x gain */
	else
		clear >>= ((als_status2 & 0x0F) - 1);

	if (((als_status2 & 0xF0) >> 4) == 0)
		wb <<= 1;
	else
		wb >>= (((als_status2 & 0xF0) >> 4) - 1);

	/* IR = wideband - clear, in the vendor's fixed-point scale */
	sample->ir = 0;
	if (wb >= clear) {
		u64 temp_wb = (u64)TSL2510_WIDEBAND_CONST * wb;
		u64 temp_clear = (u64)TSL2510_CLEAR_CONST * clear;

		if (temp_wb > temp_clear)
			sample->ir = (temp_wb - temp_clear) / TSL2510_GAIN_FACTOR;
	}

	if (!wb) {
		cw_ratio = 15;
	} else {
		cw_ratio = clear / wb;
		if (cw_ratio > 15)
			cw_ratio = 15;
	}

	if (!cw_ratio)
		lux = clear * ((TSL2510_COEF_A * clear / wb) + TSL2510_COEF_B);
	else
		lux = clear * ((TSL2510_COEF_A * cw_ratio) + TSL2510_COEF_B);
	lux >>= 10;

	sample->clear = clear;
	sample->wideband = wb;
	sample->lux = lux;

	return 0;
}

static int tsl2510_read_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int *val, int *val2, long mask)
{
	struct tsl2510_data *data = iio_priv(indio_dev);
	struct tsl2510_sample sample;
	int ret;

	if (mask != IIO_CHAN_INFO_RAW && mask != IIO_CHAN_INFO_PROCESSED)
		return -EINVAL;

	mutex_lock(&data->lock);
	ret = tsl2510_read_sample(data, &sample);
	mutex_unlock(&data->lock);
	if (ret)
		return ret;

	switch (chan->type) {
	case IIO_LIGHT:
		*val = (mask == IIO_CHAN_INFO_RAW) ? sample.clear : sample.lux;
		return IIO_VAL_INT;
	case IIO_INTENSITY:
		*val = (chan->channel2 == IIO_MOD_LIGHT_IR) ?
			sample.ir : sample.wideband;
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static const struct iio_info tsl2510_info = {
	.read_raw = tsl2510_read_raw,
};

static const struct iio_chan_spec tsl2510_channels[] = {
	{
		.type = IIO_LIGHT,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |
				      BIT(IIO_CHAN_INFO_PROCESSED),
	},
	{
		.type = IIO_INTENSITY,
		.channel = 0,
		.modified = 1,
		.channel2 = IIO_MOD_LIGHT_CLEAR,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	},
	{
		.type = IIO_INTENSITY,
		.channel = 1,
		.modified = 1,
		.channel2 = IIO_MOD_LIGHT_IR,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	},
};

static const struct regmap_config tsl2510_regmap_config = {
	.name = "tsl2510",
	.reg_bits = 8,
	.val_bits = 8,
	.max_register = 0xFF,
};

static int tsl2510_probe(struct i2c_client *client)
{
	struct tsl2510_data *data;
	struct iio_dev *indio_dev;
	unsigned int id, revid, auxid;
	int ret;

	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	data = iio_priv(indio_dev);
	data->client = client;
	mutex_init(&data->lock);

	data->regmap = devm_regmap_init_i2c(client, &tsl2510_regmap_config);
	if (IS_ERR(data->regmap))
		return dev_err_probe(&client->dev, PTR_ERR(data->regmap),
				     "failed to initialise register map\n");

	data->vdd_1p8 = devm_regulator_get_optional(&client->dev, "vdd_1p8");
	if (IS_ERR(data->vdd_1p8)) {
		ret = PTR_ERR(data->vdd_1p8);
		if (ret != -ENODEV)
			return dev_err_probe(&client->dev, ret,
					     "failed to get vdd_1p8 supply\n");
		data->vdd_1p8 = NULL;
	}
	data->i2c_1p8 = devm_regulator_get_optional(&client->dev, "i2c_1p8");
	if (IS_ERR(data->i2c_1p8)) {
		ret = PTR_ERR(data->i2c_1p8);
		if (ret != -ENODEV)
			return dev_err_probe(&client->dev, ret,
					     "failed to get i2c_1p8 supply\n");
		data->i2c_1p8 = NULL;
	}

	ret = tsl2510_power(data, true);
	if (ret)
		return dev_err_probe(&client->dev, ret, "failed to power on\n");

	ret = regmap_read(data->regmap, TSL2510_REG_ID, &id);
	if (ret)
		return dev_err_probe(&client->dev, ret, "failed to read chip ID\n");
	ret = regmap_read(data->regmap, TSL2510_REG_REVID, &revid);
	if (ret)
		return dev_err_probe(&client->dev, ret, "failed to read revision\n");
	ret = regmap_read(data->regmap, TSL2510_REG_AUXID, &auxid);
	if (ret)
		return dev_err_probe(&client->dev, ret, "failed to read aux ID\n");

	if (id != TSL2510_DEVICE_ID)
		return dev_err_probe(&client->dev, -ENODEV,
				     "unexpected chip ID 0x%02x (want 0x%02x)\n",
				     id, TSL2510_DEVICE_ID);

	dev_info(&client->dev, "TSL2510 revID 0x%02x auxID 0x%02x\n",
		 revid, auxid);

	ret = tsl2510_chip_init(data);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to initialise chip\n");

	indio_dev->name = "tsl2510";
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->info = &tsl2510_info;
	indio_dev->channels = tsl2510_channels;
	indio_dev->num_channels = ARRAY_SIZE(tsl2510_channels);

	ret = devm_iio_device_register(&client->dev, indio_dev);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "failed to register IIO device\n");

	i2c_set_clientdata(client, indio_dev);

	return 0;
}

static const struct of_device_id tsl2510_of_match[] = {
	{ .compatible = "ams,tsl2510" },
	{ }
};
MODULE_DEVICE_TABLE(of, tsl2510_of_match);

static const struct i2c_device_id tsl2510_i2c_id[] = {
	{ "tsl2510", 0 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, tsl2510_i2c_id);

static struct i2c_driver tsl2510_driver = {
	.driver = {
		.name = "tsl2510",
		.of_match_table = tsl2510_of_match,
	},
	.probe = tsl2510_probe,
	.id_table = tsl2510_i2c_id,
};
module_i2c_driver(tsl2510_driver);

MODULE_DESCRIPTION("AMS TSL2510 ambient light sensor");
MODULE_LICENSE("GPL");

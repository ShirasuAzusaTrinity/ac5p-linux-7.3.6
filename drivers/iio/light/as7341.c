// SPDX-License-Identifier: GPL-2.0-only
/*
 * AS7341 11-channel spectral sensor - IIO driver
 *
 * Written for the DJI Osmo Action 5 Pro (AC5P / SM8550 "kailua").
 *
 * WHY THIS DRIVER EXISTS
 * ---------------------
 * The vendor ships AS7341 support inside camera.ko as a *misc* device, used
 * only by the camera's AWB / flicker-detection path:
 *
 *   $ strings camera.ko | grep -c as7341
 *   45        (plus "register as7341 misc device fail", "as7341 set smux fail", ...)
 *
 * and modules.alias in the stock 5.15.123-ab534 tree maps
 *   alias of:N*T*Cams,as7341 camera
 *
 * Upstream Linux has no as7341 driver at all (drivers/iio/light/ only carries
 * as73211.c, which is a different part with a different register map). So the
 * Android side cannot get LIGHT / spectral data unless we write one.
 *
 * HARDWARE FACTS (measured, not assumed)
 * --------------------------------------
 *   - I2C: i2c_hub_2 = QUP i2c@988000, SDA/SCL on GPIO20/21 ("i2chub0_se2")
 *   - address 0x39, ID register 0x92, ID field = 0x09 in bits [7:2]
 *     => full byte reads back 0x24, the driver matches (id & 0xFC) == 0x24
 *   - supply: stock DTS uses rgb-sensor-supply = <&pm_humu_l1> (ldob1, 1.8 V)
 *   - interrupt: stock DTS has gpio-irq = <&tlmm 24 0> and NO "interrupts"
 *     property, so the vendor driver polls. We do the same and expose the
 *     sensor as a plain polled IIO device, which needs no IRQ at all.
 *
 * REGISTER SEMANTICS
 * ------------------
 * Every bit position below is taken from the ams reference driver that ships
 * with the Adafruit AS7341 library (BSD, "adapted from an example with
 * Copyright ... Written by Sijo John @ ams AG"), which is the only public
 * source that states the bit fields rather than just the byte addresses:
 *
 *   ENABLE   0x80  bit0 PON, bit1 SP_EN, bit4 SMUXEN
 *   CONFIG   0x70  (whole byte) 0x00 = spectral measurement mode
 *   ATIME    0x81  integration steps
 *   ASTEP_L  0xCA / ASTEP_H 0xCB   step size, 16 bit
 *   CFG1     0xAA  [3:0] AGAIN   (0 = 0.5x ... 10 = 512x)
 *   CFG0     0xA9  bit4 REG_BANK
 *   CFG6     0xAF  [4:3] SMUX_CMD (0 = ROM reset, 1 = read, 2 = write RAM)
 *   STATUS2  0xA3  bit6 AVALID
 *   CH0..CH5 0x95..0xA0, little endian, 6 x 16 bit contiguous
 *   ID       0x92
 *
 * SMUX: 20 bytes at 0x00..0x13. Because only 6 ADCs exist for 11 channels,
 * a full read is two passes: F1..F4 + Clear + NIR, then F5..F8 + Clear + NIR.
 * The two tables are the ams reference tables, verbatim.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>

#include <linux/iio/iio.h>

#define AS7341_DRV_NAME		"as7341"

/* Register map (ams datasheet + Adafruit reference driver) */
#define AS7341_REG_CONFIG	0x70
#define AS7341_REG_ENABLE	0x80
#define AS7341_REG_ATIME	0x81
#define AS7341_REG_WTIME	0x83
#define AS7341_REG_AUXID	0x90
#define AS7341_REG_REVID	0x91
#define AS7341_REG_ID		0x92
#define AS7341_REG_STATUS2	0xA3
#define AS7341_REG_CFG1		0xAA
#define AS7341_REG_CFG6		0xAF
#define AS7341_REG_ASTEP_L	0xCA
#define AS7341_REG_ASTEP_H	0xCB
#define AS7341_REG_CH0_DATA_L	0x95

/* ENABLE bits */
#define AS7341_ENABLE_PON	BIT(0)
#define AS7341_ENABLE_SP_EN	BIT(1)
#define AS7341_ENABLE_SMUXEN	BIT(4)

/* CFG6 SMUX command, bits [4:3] */
#define AS7341_CFG6_SMUX_CMD_MASK	GENMASK(4, 3)
#define AS7341_CFG6_SMUX_CMD_ROM	0
#define AS7341_CFG6_SMUX_CMD_READ	1
#define AS7341_CFG6_SMUX_CMD_WRITE	2

/* STATUS2 bit6 = AVALID: spectral data ready */
#define AS7341_STATUS2_AVALID	BIT(6)

#define AS7341_ID_MASK		0xFC
#define AS7341_ID_VALUE		0x24	/* 0x09 << 2 */

#define AS7341_CHANNELS		6
#define AS7341_SMUX_BYTES	20
/* Both reference drivers allow 1000 ms for SMUXEN to self-clear. */
#define AS7341_SMUX_TIMEOUT_MS	1000

/* Integration time = (ATIME + 1) * (ASTEP + 1) * 2.78 us.
 *
 * ATIME=29, ASTEP=599 -> 30 * 600 * 2.78us = 50 ms.
 *
 * This is the pair the two public reference implementations actually use:
 *   ESPHome as7341 component : ATIME 29, ASTEP 599
 *   Adafruit_AS7341 (ams)    : leave both at reset, i.e. 0xFF / 0x03E7
 * 50 ms is short enough that a 5 Hz light sensor never blocks, and long enough
 * that an indoor scene still uses a useful part of the 16-bit range.
 *
 * WTIME is deliberately left at its reset value, exactly as both references
 * do (Adafruit's header literally annotates AS7341_WTIME as "unused"). WTIME
 * only adds wait time between integrations; it does not affect the result.
 */
#define AS7341_DEFAULT_ATIME	29
#define AS7341_DEFAULT_ASTEP	599

/* Two SMUX banks. Values are the ams reference tables, verbatim. */
static const u8 as7341_smux_f1f4[AS7341_SMUX_BYTES] = {
	0x30, 0x01, 0x00, 0x00, 0x00, 0x42, 0x00, 0x00,
	0x50, 0x00, 0x00, 0x00, 0x20, 0x04, 0x00, 0x30,
	0x01, 0x50, 0x00, 0x06,
};

static const u8 as7341_smux_f5f8[AS7341_SMUX_BYTES] = {
	0x00, 0x00, 0x00, 0x40, 0x02, 0x00, 0x10, 0x03,
	0x50, 0x10, 0x03, 0x00, 0x00, 0x00, 0x24, 0x00,
	0x00, 0x50, 0x00, 0x06,
};

/*
 * Channel layout. bank=0 means "read in the F1..F4 pass", bank=1 the F5..F8
 * pass. addr is the ADC slot (0..5) inside that pass, i.e. CH0_DATA_L + 2*addr.
 */
struct as7341_chan_desc {
	const char *name;
	u8 bank;
	u8 addr;
};

static const struct as7341_chan_desc as7341_chan_descs[] = {
	{ "F1_415nm",	0, 0 },
	{ "F2_445nm",	0, 1 },
	{ "F3_480nm",	0, 2 },
	{ "F4_515nm",	0, 3 },
	{ "Clear1",	0, 4 },
	{ "NIR1",	0, 5 },
	{ "F5_555nm",	1, 0 },
	{ "F6_590nm",	1, 1 },
	{ "F7_630nm",	1, 2 },
	{ "F8_680nm",	1, 3 },
	{ "Clear2",	1, 4 },
	{ "NIR2",	1, 5 },
};

#define AS7341_NUM_SPECTRAL	ARRAY_SIZE(as7341_chan_descs)

struct as7341_data {
	struct i2c_client *client;
	struct mutex lock;		/* serialises the SMUX state machine */
	u16 spectral[AS7341_NUM_SPECTRAL];
	bool spectral_valid;
	bool powered;
	u8 atime;
	u16 astep;
	u8 gain;			/* CFG1[3:0] */
};

/* ------------------------------------------------------------------ */
/* low level I2C                                                       */
/* ------------------------------------------------------------------ */

static int as7341_write(struct as7341_data *data, u8 reg, u8 val)
{
	struct i2c_client *client = data->client;
	int ret;

	ret = i2c_smbus_write_byte_data(client, reg, val);
	if (ret < 0)
		dev_err(&client->dev, "write reg 0x%02x failed: %d\n", reg, ret);
	return ret;
}

static int as7341_read(struct as7341_data *data, u8 reg, u8 *val)
{
	struct i2c_client *client = data->client;
	int ret;

	ret = i2c_smbus_read_byte_data(client, reg);
	if (ret < 0) {
		dev_err(&client->dev, "read reg 0x%02x failed: %d\n", reg, ret);
		return ret;
	}
	*val = ret;
	return 0;
}

static int as7341_update_bits(struct as7341_data *data, u8 reg, u8 mask, u8 val)
{
	u8 old;
	int ret;

	ret = as7341_read(data, reg, &old);
	if (ret)
		return ret;
	return as7341_write(data, reg, (old & ~mask) | (val & mask));
}

static int as7341_read_block(struct as7341_data *data, u8 reg, u8 *buf, int len)
{
	struct i2c_client *client = data->client;
	int ret;

	ret = i2c_smbus_read_i2c_block_data(client, reg, len, buf);
	if (ret < 0) {
		dev_err(&client->dev, "block read 0x%02x failed: %d\n", reg, ret);
		return ret;
	}
	return ret == len ? 0 : -EIO;
}

/* ------------------------------------------------------------------ */
/* SMUX / measurement                                                  */
/* ------------------------------------------------------------------ */

static int as7341_power_on(struct as7341_data *data)
{
	int ret;

	if (data->powered)
		return 0;

	/* CONFIG must be 0x00 (spectral mode) before the oscillator runs. */
	ret = as7341_write(data, AS7341_REG_CONFIG, 0x00);
	if (ret)
		return ret;

	ret = as7341_write(data, AS7341_REG_ATIME, data->atime);
	if (ret)
		return ret;

	ret = as7341_write(data, AS7341_REG_ASTEP_L, data->astep & 0xFF);
	if (ret)
		return ret;

	ret = as7341_write(data, AS7341_REG_ASTEP_H, data->astep >> 8);
	if (ret)
		return ret;

	ret = as7341_update_bits(data, AS7341_REG_CFG1, GENMASK(3, 0), data->gain);
	if (ret)
		return ret;

	ret = as7341_update_bits(data, AS7341_REG_ENABLE,
				 AS7341_ENABLE_PON, AS7341_ENABLE_PON);
	if (ret)
		return ret;

	/* Let the oscillator settle before the first SMUX load. */
	usleep_range(10000, 15000);
	data->powered = true;

	return 0;
}

static int as7341_power_off(struct as7341_data *data)
{
	int ret;

	if (!data->powered)
		return 0;

	/* SP_EN first, then PON: leaves the die in its ~1 uA standby state. */
	ret = as7341_update_bits(data, AS7341_REG_ENABLE,
				 AS7341_ENABLE_SP_EN | AS7341_ENABLE_PON, 0);
	if (ret)
		return ret;

	data->powered = false;
	return 0;
}

static int as7341_apply_smux(struct as7341_data *data, const u8 *smux)
{
	int i, ret;

	/* Spectral measurement must be idle while the SMUX chain is loaded. */
	ret = as7341_update_bits(data, AS7341_REG_ENABLE, AS7341_ENABLE_SP_EN, 0);
	if (ret)
		return ret;

	/* Command bits first, then the 20 RAM bytes, then execute. */
	ret = as7341_update_bits(data, AS7341_REG_CFG6,
				 AS7341_CFG6_SMUX_CMD_MASK,
				 AS7341_CFG6_SMUX_CMD_WRITE << 3);
	if (ret)
		return ret;

	for (i = 0; i < AS7341_SMUX_BYTES; i++) {
		ret = as7341_write(data, i, smux[i]);
		if (ret)
			return ret;
	}

	/* SMUXEN makes the chip consume the RAM image; it self-clears. */
	ret = as7341_update_bits(data, AS7341_REG_ENABLE,
				 AS7341_ENABLE_SMUXEN, AS7341_ENABLE_SMUXEN);
	if (ret)
		return ret;

	/*
	 * Poll SMUXEN down instead of guessing a delay. Both reference drivers
	 * do exactly this (Adafruit: "while (smux_enable_bit.read()) delay(1)";
	 * ESPHome: same loop). While SMUXEN is set the chip ignores SP_EN, so
	 * skipping this wait is the difference between getting a spectrum and
	 * getting -ETIMEDOUT.
	 */
	for (i = 0; i < AS7341_SMUX_TIMEOUT_MS; i++) {
		u8 en;

		ret = as7341_read(data, AS7341_REG_ENABLE, &en);
		if (ret)
			return ret;
		if (!(en & AS7341_ENABLE_SMUXEN))
			return 0;
		usleep_range(1000, 2000);
	}

	dev_err(&data->client->dev, "SMUXEN did not clear\n");
	return -ETIMEDOUT;
}

static int as7341_wait_avalid(struct as7341_data *data)
{
	/*
	 * One integration is (ATIME+1)*(ASTEP+1)*2.78 us, and the chip inserts
	 * one (WTIME+1)*2.78 us wait after it. WTIME is left at its reset value
	 * 0xFF (see the note above AS7341_DEFAULT_ATIME), which adds 0.71 ms -
	 * negligible but accounted for. The extra 50 ms covers the SMUX load
	 * and the oscillator start-up on the very first measurement.
	 */
	unsigned int timeout_ms =
		50 + div_u64((u64)(data->atime + 1) * (data->astep + 1) * 278, 100000);
	unsigned int waited = 0;
	u8 status;
	int ret;

	while (waited <= timeout_ms) {
		ret = as7341_read(data, AS7341_REG_STATUS2, &status);
		if (ret)
			return ret;
		if (status & AS7341_STATUS2_AVALID)
			return 0;
		usleep_range(2000, 3000);
		waited += 2;
	}

	dev_err(&data->client->dev, "AVALID timeout after %u ms\n", timeout_ms);
	return -ETIMEDOUT;
}

static int as7341_read_bank(struct as7341_data *data, const u8 *smux, u16 *out)
{
	u8 buf[AS7341_CHANNELS * 2];
	int i, ret;
	u8 status;

	/*
	 * Put spectral measurement back into standby and throw away the AVALID
	 * flag of the previous integration. STATUS2.AVALID is a level that
	 * stays set until the next integration completes, so without this the
	 * wait below would return immediately and the data registers would
	 * still hold the PREVIOUS bank's counts - i.e. every odd measurement
	 * would silently report stale data.
	 */
	ret = as7341_update_bits(data, AS7341_REG_ENABLE, AS7341_ENABLE_SP_EN, 0);
	if (ret)
		return ret;
	ret = as7341_read(data, AS7341_REG_STATUS2, &status);
	if (ret)
		return ret;

	ret = as7341_apply_smux(data, smux);
	if (ret)
		return ret;

	ret = as7341_update_bits(data, AS7341_REG_ENABLE,
				 AS7341_ENABLE_SP_EN, AS7341_ENABLE_SP_EN);
	if (ret)
		return ret;

	ret = as7341_wait_avalid(data);
	if (ret)
		return ret;

	ret = as7341_read_block(data, AS7341_REG_CH0_DATA_L, buf, sizeof(buf));
	if (ret)
		return ret;

	for (i = 0; i < AS7341_CHANNELS; i++)
		out[i] = buf[2 * i] | (buf[2 * i + 1] << 8);

	return 0;
}

/*
 * One full 12-channel sweep. The chip only has 6 ADCs, so this is two
 * integrations; the caller sees a single consistent snapshot.
 */
static int as7341_measure_all(struct as7341_data *data)
{
	u16 lo[AS7341_CHANNELS], hi[AS7341_CHANNELS];
	int i, ret;

	ret = as7341_read_bank(data, as7341_smux_f1f4, lo);
	if (ret)
		return ret;

	ret = as7341_read_bank(data, as7341_smux_f5f8, hi);
	if (ret)
		return ret;

	for (i = 0; i < AS7341_NUM_SPECTRAL; i++) {
		const struct as7341_chan_desc *d = &as7341_chan_descs[i];

		data->spectral[i] = d->bank ? hi[d->addr] : lo[d->addr];
	}
	data->spectral_valid = true;

	return 0;
}

/* ------------------------------------------------------------------ */
/* IIO                                                                 */
/* ------------------------------------------------------------------ */

static int as7341_read_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int *val, int *val2, long mask)
{
	struct as7341_data *data = iio_priv(indio_dev);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		if (!iio_device_claim_direct(indio_dev))
			return -EBUSY;

		mutex_lock(&data->lock);
		ret = as7341_power_on(data);
		if (!ret) {
			ret = as7341_measure_all(data);
			if (!ret)
				*val = data->spectral[chan->channel];
		}
		/*
		 * The chip draws ~1 mA while PON is set and the board keeps its
		 * 1.8 V rail always-on, so this driver never leaves it running
		 * between reads.
		 */
		if (as7341_power_off(data) && !ret)
			ret = -EIO;
		mutex_unlock(&data->lock);

		iio_device_release_direct(indio_dev);
		return ret ? ret : IIO_VAL_INT;

	case IIO_CHAN_INFO_INT_TIME:
		mutex_lock(&data->lock);
		*val = 0;
		*val2 = DIV_ROUND_CLOSEST((data->atime + 1) *
					  (data->astep + 1) * 278U, 100U);
		mutex_unlock(&data->lock);
		return IIO_VAL_INT_PLUS_MICRO;

	case IIO_CHAN_INFO_HARDWAREGAIN:
		mutex_lock(&data->lock);
		*val = data->gain;
		mutex_unlock(&data->lock);
		return IIO_VAL_INT;

	case IIO_CHAN_INFO_SCALE:
		/*
		 * Full scale is 65535 counts over 2^fullscale_range, but the
		 * count is what the framework and the HAL actually want; report
		 * a unity scale so a raw read is a count, not a fabricated lux.
		 */
		*val = 1;
		*val2 = 0;
		return IIO_VAL_INT;

	default:
		return -EINVAL;
	}
}

static int as7341_write_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int val, int val2, long mask)
{
	struct as7341_data *data = iio_priv(indio_dev);
	unsigned int steps;
	int ret = 0;

	switch (mask) {
	case IIO_CHAN_INFO_INT_TIME:
		if (val || val2 <= 0 || val2 >= 1000000)
			return -EINVAL;

		mutex_lock(&data->lock);
		steps = DIV_ROUND_CLOSEST(val2 * 100U, (data->astep + 1) * 278U);
		if (!steps || steps > 256) {
			ret = -EINVAL;
		} else {
			if (data->powered)
				ret = as7341_write(data, AS7341_REG_ATIME, steps - 1);
			if (!ret)
				data->atime = steps - 1;
		}
		mutex_unlock(&data->lock);
		return ret;

	case IIO_CHAN_INFO_HARDWAREGAIN:
		if (val < 0 || val > 10 || val2)
			return -EINVAL;

		mutex_lock(&data->lock);
		if (data->powered)
			ret = as7341_update_bits(data, AS7341_REG_CFG1, GENMASK(3, 0), val);
		if (!ret)
			data->gain = val;
		mutex_unlock(&data->lock);
		return ret;

	default:
		return -EINVAL;
	}
}

/*
 * One IIO channel per spectral band, addressed by index, plus the shared
 * integration-time / gain controls on channel 0.
 *
 * extend_name has to be a compile-time constant, so the table is spelled out
 * instead of generated from as7341_chan_descs[].
 */
static const struct iio_chan_spec as7341_channels[] = {
	{ .type = IIO_INTENSITY, .channel = 0, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .info_mask_shared_by_all = BIT(IIO_CHAN_INFO_INT_TIME) |
				     BIT(IIO_CHAN_INFO_HARDWAREGAIN),
	  .extend_name = "F1_415nm" },
	{ .type = IIO_INTENSITY, .channel = 1, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F2_445nm" },
	{ .type = IIO_INTENSITY, .channel = 2, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F3_480nm" },
	{ .type = IIO_INTENSITY, .channel = 3, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F4_515nm" },
	{ .type = IIO_INTENSITY, .channel = 4, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "Clear1" },
	{ .type = IIO_INTENSITY, .channel = 5, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "NIR1" },
	{ .type = IIO_INTENSITY, .channel = 6, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F5_555nm" },
	{ .type = IIO_INTENSITY, .channel = 7, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F6_590nm" },
	{ .type = IIO_INTENSITY, .channel = 8, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F7_630nm" },
	{ .type = IIO_INTENSITY, .channel = 9, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "F8_680nm" },
	{ .type = IIO_INTENSITY, .channel = 10, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "Clear2" },
	{ .type = IIO_INTENSITY, .channel = 11, .indexed = 1,
	  .info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
	  .extend_name = "NIR2" },
};

static const struct iio_info as7341_info = {
	.read_raw = as7341_read_raw,
	.write_raw = as7341_write_raw,
};

/*
 * Probe-time bring-up. The chip is powered up just long enough to prove it
 * responds and to program the defaults, then parked in standby so an idle
 * device does not sit there burning ~1 mA on an always-on rail.
 */
static int as7341_chip_init(struct as7341_data *data)
{
	int ret;

	ret = as7341_power_on(data);
	if (ret)
		return ret;

	return as7341_power_off(data);
}

static int as7341_probe(struct i2c_client *client)
{
	struct as7341_data *data;
	struct iio_dev *indio_dev;
	u8 id;
	int ret;

	if (!i2c_check_functionality(client->adapter,
				     I2C_FUNC_SMBUS_BYTE_DATA |
				     I2C_FUNC_SMBUS_I2C_BLOCK))
		return dev_err_probe(&client->dev, -EOPNOTSUPP,
				     "adapter lacks SMBUS byte/block transfers\n");

	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*data));
	if (!indio_dev)
		return -ENOMEM;

	i2c_set_clientdata(client, indio_dev);
	data = iio_priv(indio_dev);
	data->client = client;
	data->atime = AS7341_DEFAULT_ATIME;
	data->astep = AS7341_DEFAULT_ASTEP;
	data->gain = 4;			/* 8x, a sane indoor default */
	mutex_init(&data->lock);

	/*
	 * The stock DT names the rail rgb-sensor-supply, but no upstream driver
	 * consumes that name, so the board DTS gives us plain vdd. Regulators
	 * are optional: the stock board keeps ldob1 always-on, and failing the
	 * probe over a missing rail would hide a working sensor.
	 */
	ret = devm_regulator_get_enable_optional(&client->dev, "vdd");
	if (ret == -EPROBE_DEFER)
		return ret;
	if (ret)
		dev_warn(&client->dev, "vdd not enabled (%d), continuing\n", ret);

	ret = as7341_read(data, AS7341_REG_ID, &id);
	if (ret)
		return dev_err_probe(&client->dev, ret,
				     "cannot read ID register 0x92\n");

	if ((id & AS7341_ID_MASK) != AS7341_ID_VALUE)
		return dev_err_probe(&client->dev, -ENODEV,
				     "wrong chip id 0x%02x (expected 0x%02x)\n",
				     id & AS7341_ID_MASK, AS7341_ID_VALUE);

	ret = as7341_chip_init(data);
	if (ret)
		return dev_err_probe(&client->dev, ret, "chip init failed\n");

	indio_dev->name = AS7341_DRV_NAME;
	indio_dev->info = &as7341_info;
	indio_dev->modes = INDIO_DIRECT_MODE;
	indio_dev->channels = as7341_channels;
	indio_dev->num_channels = ARRAY_SIZE(as7341_channels);

	ret = devm_iio_device_register(&client->dev, indio_dev);
	if (ret)
		return ret;

	dev_info(&client->dev,
		 "AS7341 at 0x%02x, id=0x%02x, atime=%u astep=%u gain=%u\n",
		 client->addr, id, data->atime, data->astep, data->gain);

	return 0;
}

static void as7341_remove(struct i2c_client *client)
{
	struct iio_dev *indio_dev = i2c_get_clientdata(client);
	struct as7341_data *data = iio_priv(indio_dev);

	mutex_lock(&data->lock);
	as7341_power_off(data);
	mutex_unlock(&data->lock);
}

static const struct of_device_id as7341_of_match[] = {
	{ .compatible = "ams,as7341" },
	{ }
};
MODULE_DEVICE_TABLE(of, as7341_of_match);

static const struct i2c_device_id as7341_id[] = {
	{ "as7341" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, as7341_id);

static struct i2c_driver as7341_driver = {
	.driver = {
		.name = AS7341_DRV_NAME,
		.of_match_table = as7341_of_match,
	},
	.probe = as7341_probe,
	.remove = as7341_remove,
	.id_table = as7341_id,
};
module_i2c_driver(as7341_driver);

MODULE_AUTHOR("AC5P bring-up");
MODULE_DESCRIPTION("AMS AS7341 11-channel spectral sensor IIO driver");
MODULE_LICENSE("GPL v2");

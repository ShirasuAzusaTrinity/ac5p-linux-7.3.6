// SPDX-License-Identifier: GPL-2.0
/*
 * OmniVision OV50H40 50MP MIPI C-PHY CMOS Image Sensor driver
 * for DJI Osmo Action 5 Pro (QCS8550 / SM8550)
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-subdev.h>

#include "ov50h40_regs.h"

#define OV50H40_REG_CHIP_ID_H		0x300b
#define OV50H40_REG_CHIP_ID_L		0x300c
#define OV50H40_CHIP_ID			0x5046
#define OV50H40_REG_STREAM		0x0100
#define OV50H40_REG_SW_RESET		0x0103
#define OV50H40_REG_EXPOSURE_H		0x3500
#define OV50H40_REG_EXPOSURE_M		0x3501
#define OV50H40_REG_EXPOSURE_L		0x3502
#define OV50H40_REG_GAIN_H		0x3508
#define OV50H40_REG_GAIN_L		0x3509
#define OV50H40_REG_TEST_PATTERN	0x50c1

#define OV50H40_XCLK_FREQ		24000000
#define OV50H40_LINK_FREQ		1330000000ULL
#define OV50H40_PIXEL_RATE		480000000ULL

static unsigned int force_vts;
module_param(force_vts, uint, 0644);
MODULE_PARM_DESC(force_vts, "Override sensor VTS (0 = use mode default)");

/*
 * Bring-up debug knobs.  The user-space exposure/gain controls are honoured on
 * the very first frame and then overridden from frame two onwards, which is the
 * signature of the sensor's own AEC still running.  These parameters let us
 * (a) force the manual AEC/AGC bits, (b) poke one register, and (c) dump a
 * contiguous register window, all after the stream-on table has been written.
 */
static unsigned int aec_off;
module_param(aec_off, uint, 0644);
MODULE_PARM_DESC(aec_off, "Write 0x3503=<value> after stream on (3 = manual AEC+AGC)");

static unsigned int wr_addr = 0xffff;
module_param(wr_addr, uint, 0644);
MODULE_PARM_DESC(wr_addr, "Register address to write once after stream on");

static unsigned int wr_val;
module_param(wr_val, uint, 0644);
MODULE_PARM_DESC(wr_val, "Value for wr_addr");

static unsigned int dump_base = 0xffff;
module_param(dump_base, uint, 0644);
MODULE_PARM_DESC(dump_base, "First register address to dump after stream on");

static unsigned int dump_len;
module_param(dump_len, uint, 0644);
MODULE_PARM_DESC(dump_len, "Number of registers to dump from dump_base");

struct ov50h40_mode {
	u32 width;
	u32 height;
	u32 hts;
	u32 vts;
	const struct ov50h40_reg *regs;
	size_t nregs;
};

static const struct ov50h40_mode ov50h40_modes[] = {
	{
		.width = 2048,
		.height = 1536,
		.hts = 692,
		.vts = 452,
		.regs = ov50h40_mode_2048x1536_raw10,
		.nregs = ARRAY_SIZE(ov50h40_mode_2048x1536_raw10),
	},
	{
		.width = 4096,
		.height = 3072,
		.hts = 692,
		.vts = 904,
		.regs = ov50h40_mode_4096x3072_raw10,
		.nregs = ARRAY_SIZE(ov50h40_mode_4096x3072_raw10),
	},
	{
		.width = 8192,
		.height = 6144,
		.hts = 768,
		.vts = 3256,
		.regs = ov50h40_mode_8192x6144_raw10,
		.nregs = ARRAY_SIZE(ov50h40_mode_8192x6144_raw10),
	},
};

static const s64 ov50h40_link_freqs[] = {
	OV50H40_LINK_FREQ,
};

static const char * const ov50h40_test_pattern_menu[] = {
	"Disabled",
	"Color Bar",
};

struct ov50h40 {
	struct i2c_client *client;
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct v4l2_ctrl_handler ctrl_handler;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *gain;
	struct v4l2_ctrl *test_pattern;
	struct clk *xclk;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *pwr_sw_gpio;
	struct gpio_desc *pwr_volt_sw_gpio;
	const struct ov50h40_mode *cur_mode;
	struct mutex lock;
	bool streaming;
	u32 vts;		/* frame length currently programmed */
};

static inline struct ov50h40 *to_ov50h40(struct v4l2_subdev *sd)
{
	return container_of(sd, struct ov50h40, sd);
}

static int ov50h40_read_reg(struct i2c_client *client, u16 reg, u8 *val)
{
	u8 wbuf[2] = { reg >> 8, reg & 0xff };
	u8 rbuf[1] = { 0 };
	struct i2c_msg msgs[2] = {
		{ .addr = client->addr, .flags = 0,        .len = 2, .buf = wbuf },
		{ .addr = client->addr, .flags = I2C_M_RD, .len = 1, .buf = rbuf },
	};
	int ret = i2c_transfer(client->adapter, msgs, 2);
	if (ret == 2) {
		*val = rbuf[0];
		return 0;
	}
	return ret < 0 ? ret : -EIO;
}

static int ov50h40_write_reg(struct i2c_client *client, u16 reg, u8 val)
{
	u8 buf[3] = { reg >> 8, reg & 0xff, val };
	struct i2c_msg msg = {
		.addr = client->addr, .flags = 0, .len = 3, .buf = buf,
	};
	int ret = i2c_transfer(client->adapter, &msg, 1);
	if (ret == 1)
		return 0;
	dev_err(&client->dev, "i2c write 0x%04x=0x%02x failed (%d)\n", reg, val, ret);
	return ret < 0 ? ret : -EIO;
}

static int ov50h40_write_table(struct i2c_client *client,
			       const struct ov50h40_reg *regs, size_t n)
{
	size_t i;
	int ret;

	for (i = 0; i < n; i++) {
		ret = ov50h40_write_reg(client, regs[i].addr, regs[i].val);
		if (ret)
			return ret;
		if (regs[i].addr == OV50H40_REG_SW_RESET && regs[i].val == 0x01)
			msleep(5);
		else if (regs[i].delay_us)
			usleep_range(regs[i].delay_us, regs[i].delay_us + 200);
	}
	return 0;
}

static int ov50h40_power_on(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct ov50h40 *ov = to_ov50h40(sd);
	int ret;

	/* Exact 5-step power-up from com.qti.sensormodule.ofilm_ov50h40.bin */
	gpiod_set_value_cansleep(ov->reset_gpio, 1); /* assert reset LOW */
	gpiod_set_value_cansleep(ov->pwr_sw_gpio, 0);
	gpiod_set_value_cansleep(ov->pwr_volt_sw_gpio, 0);
	msleep(120);
	gpiod_set_value_cansleep(ov->pwr_volt_sw_gpio, 0);
	msleep(30);
	gpiod_set_value_cansleep(ov->pwr_sw_gpio, 1);
	msleep(5);

	ret = clk_set_rate(ov->xclk, OV50H40_XCLK_FREQ);
	if (ret)
		dev_warn(dev, "xclk set_rate failed (%d)\n", ret);
	ret = clk_prepare_enable(ov->xclk);
	if (ret) {
		dev_err(dev, "xclk enable failed (%d)\n", ret);
		gpiod_set_value_cansleep(ov->pwr_sw_gpio, 0);
		return ret;
	}
	msleep(5);

	gpiod_set_value_cansleep(ov->reset_gpio, 0); /* release reset HIGH */
	msleep(60);
	dev_info(dev, "power_on done: reset=%d pwr=%d volt=%d\n",
		 gpiod_get_value_cansleep(ov->reset_gpio),
		 gpiod_get_value_cansleep(ov->pwr_sw_gpio),
		 gpiod_get_value_cansleep(ov->pwr_volt_sw_gpio));
	return 0;
}

static int ov50h40_power_off(struct device *dev)
{
	struct v4l2_subdev *sd = dev_get_drvdata(dev);
	struct ov50h40 *ov = to_ov50h40(sd);

	clk_disable_unprepare(ov->xclk);
	msleep(2);
	gpiod_set_value_cansleep(ov->reset_gpio, 1);
	msleep(2);
	gpiod_set_value_cansleep(ov->pwr_sw_gpio, 0);
	gpiod_set_value_cansleep(ov->pwr_volt_sw_gpio, 0);
	msleep(5);
	return 0;
}

/*
 * Print a register window, eight per line, so a 0xa0-byte AEC block is
 * readable in dmesg.
 */
static void ov50h40_dump_win(struct i2c_client *client, const char *tag,
			     unsigned int base, unsigned int len)
{
	unsigned int i;

	for (i = 0; i < len; i += 8) {
		char buf[160];
		unsigned int k, off = 0;
		off += scnprintf(buf + off, sizeof buf - off, "%s %04x:",
				 tag, base + i);
		for (k = i; k < i + 8 && k < len; k++) {
			u8 v = 0;
			if (!ov50h40_read_reg(client, base + k, &v))
				off += scnprintf(buf + off, sizeof buf - off,
						 " %02x", v);
			else
				off += scnprintf(buf + off, sizeof buf - off,
						 " ??");
		}
		dev_err(&client->dev, "%s\n", buf);
	}
}

/*
 * The sensor silently clamps the exposure to the frame length: a control value
 * larger than VTS is not "brighter", it is just VTS, and 8000 / 30000 / 65520
 * all render identically.  Growing the frame length to whatever the exposure
 * needs (plus a small margin for readout overhead) and shrinking it back when
 * the exposure drops is what the stock ISP does.  VTS is 16-bit at 0x380e/f.
 */
#define OV50H40_REG_VTS_H	0x380e
#define OV50H40_REG_VTS_L	0x380f
#define OV50H40_VTS_MARGIN	64
#define OV50H40_VTS_HYST	64

static int ov50h40_apply_vts(struct i2c_client *client, struct ov50h40 *ov,
			     u32 want)
{
	u32 floor_vts = force_vts ? force_vts : ov->cur_mode->vts;
	u32 vts = want;
	int ret;

	if (vts < floor_vts)
		vts = floor_vts;
	if (vts > 0xfffe)
		vts = 0xfffe;

	/* Only move when it matters, and prefer the smaller shape. */
	if (vts > ov->vts)
		;
	else if (vts + OV50H40_VTS_HYST < ov->vts)
		;
	else
		return 0;

	ret = ov50h40_write_reg(client, OV50H40_REG_VTS_H, (vts >> 8) & 0xff);
	if (!ret)
		ret = ov50h40_write_reg(client, OV50H40_REG_VTS_L, vts & 0xff);
	if (ret)
		return ret;

	ov->vts = vts;
	dev_err(&client->dev, "vts -> %u (want %u) streaming=%d\n",
		vts, want, ov->streaming);
	return 0;
}

static int ov50h40_set_ctrl(struct v4l2_ctrl *ctrl)

{
	struct ov50h40 *ov = container_of(ctrl->handler, struct ov50h40, ctrl_handler);
	struct i2c_client *client = ov->client;
	int ret = 0;

	if (!pm_runtime_get_if_in_use(&client->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		/* Let the frame grow first: with VTS below the exposure the
		 * sensor would clamp and the write would be invisible. */
		ret = ov50h40_apply_vts(client, ov,
					(u32)ctrl->val + OV50H40_VTS_MARGIN);
		if (!ret)
			ret = ov50h40_write_reg(client, OV50H40_REG_EXPOSURE_H, (ctrl->val >> 16) & 0xff);
		if (!ret)
			ret = ov50h40_write_reg(client, OV50H40_REG_EXPOSURE_M, (ctrl->val >> 8) & 0xff);
		if (!ret)
			ret = ov50h40_write_reg(client, OV50H40_REG_EXPOSURE_L, ctrl->val & 0xff);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		ret = ov50h40_write_reg(client, OV50H40_REG_GAIN_H, (ctrl->val >> 8) & 0xff);
		if (!ret)
			ret = ov50h40_write_reg(client, OV50H40_REG_GAIN_L, ctrl->val & 0xff);
		break;
	case V4L2_CID_TEST_PATTERN:
		ret = ov50h40_write_reg(client, OV50H40_REG_TEST_PATTERN, ctrl->val ? 0x01 : 0x00);
		break;
	case V4L2_CID_LINK_FREQ:
	case V4L2_CID_PIXEL_RATE:
		break;
	default:
		ret = -EINVAL;
		break;
	}

	pm_runtime_put(&client->dev);
	return ret;
}

static const struct v4l2_ctrl_ops ov50h40_ctrl_ops = {
	.s_ctrl = ov50h40_set_ctrl,
};

static int ov50h40_init_controls(struct ov50h40 *ov)
{
	struct v4l2_ctrl_handler *hdl = &ov->ctrl_handler;
	int ret;

	v4l2_ctrl_handler_init(hdl, 5);
	hdl->lock = &ov->lock;

	ov->link_freq = v4l2_ctrl_new_int_menu(hdl, &ov50h40_ctrl_ops,
					       V4L2_CID_LINK_FREQ,
					       ARRAY_SIZE(ov50h40_link_freqs) - 1,
					       0, ov50h40_link_freqs);
	if (ov->link_freq)
		ov->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;

	ov->pixel_rate = v4l2_ctrl_new_std(hdl, &ov50h40_ctrl_ops,
					   V4L2_CID_PIXEL_RATE,
					   OV50H40_PIXEL_RATE, OV50H40_PIXEL_RATE,
					   1, OV50H40_PIXEL_RATE);
	if (ov->pixel_rate)
		ov->pixel_rate->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	ov->exposure = v4l2_ctrl_new_std(hdl, &ov50h40_ctrl_ops,
					 V4L2_CID_EXPOSURE, 4, 0xfff0, 1, 0x0200);
	ov->gain = v4l2_ctrl_new_std(hdl, &ov50h40_ctrl_ops,
				     V4L2_CID_ANALOGUE_GAIN, 0x0100, 0x3f00, 1, 0x0200);
	ov->test_pattern = v4l2_ctrl_new_std_menu_items(hdl, &ov50h40_ctrl_ops,
							V4L2_CID_TEST_PATTERN,
							ARRAY_SIZE(ov50h40_test_pattern_menu) - 1,
							0, 0, ov50h40_test_pattern_menu);

	if (hdl->error) {
		ret = hdl->error;
		v4l2_ctrl_handler_free(hdl);
		return ret;
	}
	ov->sd.ctrl_handler = hdl;
	return 0;
}

static void ov50h40_fill_fmt(const struct ov50h40_mode *mode,
			     struct v4l2_mbus_framefmt *fmt)
{
	fmt->width = mode->width;
	fmt->height = mode->height;
	fmt->code = MEDIA_BUS_FMT_SBGGR10_1X10;
	fmt->field = V4L2_FIELD_NONE;
	fmt->colorspace = V4L2_COLORSPACE_RAW;
}

static int ov50h40_enum_mbus_code(struct v4l2_subdev *sd,
				  struct v4l2_subdev_state *sd_state,
				  struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index > 0)
		return -EINVAL;
	code->code = MEDIA_BUS_FMT_SBGGR10_1X10;
	return 0;
}

static int ov50h40_enum_frame_size(struct v4l2_subdev *sd,
				   struct v4l2_subdev_state *sd_state,
				   struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->index >= ARRAY_SIZE(ov50h40_modes) ||
	    fse->code != MEDIA_BUS_FMT_SBGGR10_1X10)
		return -EINVAL;
	fse->min_width = ov50h40_modes[fse->index].width;
	fse->max_width = ov50h40_modes[fse->index].width;
	fse->min_height = ov50h40_modes[fse->index].height;
	fse->max_height = ov50h40_modes[fse->index].height;
	return 0;
}

static int ov50h40_get_fmt(struct v4l2_subdev *sd,
			   struct v4l2_subdev_state *sd_state,
			   struct v4l2_subdev_format *fmt)
{
	struct ov50h40 *ov = to_ov50h40(sd);

	mutex_lock(&ov->lock);
	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY)
		fmt->format = *v4l2_subdev_state_get_format(sd_state, fmt->pad);
	else
		ov50h40_fill_fmt(ov->cur_mode, &fmt->format);
	mutex_unlock(&ov->lock);
	return 0;
}

static int ov50h40_set_fmt(struct v4l2_subdev *sd,
			   struct v4l2_subdev_state *sd_state,
			   struct v4l2_subdev_format *fmt)
{
	struct ov50h40 *ov = to_ov50h40(sd);
	const struct ov50h40_mode *mode;

	mode = v4l2_find_nearest_size(ov50h40_modes, ARRAY_SIZE(ov50h40_modes),
				      width, height,
				      fmt->format.width, fmt->format.height);
	mutex_lock(&ov->lock);
	if (fmt->which != V4L2_SUBDEV_FORMAT_TRY && ov->streaming) {
		mutex_unlock(&ov->lock);
		return -EBUSY;
	}
	ov50h40_fill_fmt(mode, &fmt->format);
	if (fmt->which == V4L2_SUBDEV_FORMAT_TRY)
		*v4l2_subdev_state_get_format(sd_state, fmt->pad) = fmt->format;
	else
		ov->cur_mode = mode;
	mutex_unlock(&ov->lock);
	return 0;
}

static int ov50h40_set_stream(struct v4l2_subdev *sd, int enable)
{
	struct ov50h40 *ov = to_ov50h40(sd);
	struct i2c_client *client = ov->client;
	int ret = 0;

	mutex_lock(&ov->lock);
	dev_err(&client->dev, "set_stream enable=%d streaming=%d\n", enable, ov->streaming);
	if (ov->streaming == !!enable)
		goto unlock;

	if (enable) {
		static const struct ov50h40_reg stream_on_regs[] = {
			{ 0x3002, 0x80, 0 }, { 0x3008, 0x00, 0 },
			{ 0x382e, 0x41, 0 }, { 0x368d, 0x10, 0 },
			{ 0x3841, 0x00, 0 }, { 0x381a, 0x00, 0 },
			{ 0x381b, 0x19, 0 }, { 0x381c, 0x00, 0 },
			{ 0x381d, 0x01, 0 }, { 0x381f, 0x04, 0 },
			{ 0x0100, 0x01, 0 },
		};

		ret = pm_runtime_resume_and_get(&client->dev);
		if (ret < 0)
			goto unlock;

		dev_dbg(&client->dev, "starting stream %ux%u (init=%zu + mode=%zu regs)\n",
			ov->cur_mode->width, ov->cur_mode->height,
			ARRAY_SIZE(ov50h40_init_regs), ov->cur_mode->nregs);

		ret = ov50h40_write_table(client, ov50h40_init_regs,
					  ARRAY_SIZE(ov50h40_init_regs));
		if (!ret)
			ret = ov50h40_write_table(client, ov->cur_mode->regs,
						  ov->cur_mode->nregs);
		if (!ret && force_vts) {
			ret = ov50h40_write_reg(client, OV50H40_REG_VTS_H, (force_vts >> 8) & 0xff);
			if (!ret)
				ret = ov50h40_write_reg(client, OV50H40_REG_VTS_L, force_vts & 0xff);
		}
		ov->vts = force_vts ? force_vts : ov->cur_mode->vts;
		if (!ret)
			ret = __v4l2_ctrl_handler_setup(&ov->ctrl_handler);
		if (!ret)
			ret = ov50h40_write_table(client, stream_on_regs,
						  ARRAY_SIZE(stream_on_regs));
		/*
		 * 0x3503 gates the sensor's internal AEC/AGC.  It has to be
		 * written after the stream-on table (which re-enables it) and
		 * before the exposure/gain controls are replayed, otherwise the
		 * sensor drives its own exposure from the statistics of a VFE
		 * nobody configured and pulls the picture down to black.
		 */
		if (!ret && aec_off) {
			ret = ov50h40_write_reg(client, 0x3503, aec_off & 0xff);
			if (!ret)
				ret = __v4l2_ctrl_handler_setup(&ov->ctrl_handler);
			dev_err(&client->dev, "aec_off: 0x3503=0x%02x ret=%d\n",
				aec_off & 0xff, ret);
		}
		if (!ret && wr_addr != 0xffff) {
			ret = ov50h40_write_reg(client, wr_addr, wr_val & 0xff);
			dev_err(&client->dev, "poke 0x%04x=0x%02x ret=%d\n",
				wr_addr, wr_val & 0xff, ret);
		}
		if (!ret && dump_len && dump_base != 0xffff)
			ov50h40_dump_win(client, "on-dump", dump_base, dump_len);
		if (!ret) {
			u8 v0100 = 0, v380e = 0, v380f = 0;
			ov50h40_read_reg(client, 0x0100, &v0100);
			ov50h40_read_reg(client, 0x380e, &v380e);
			ov50h40_read_reg(client, 0x380f, &v380f);
			dev_err(&client->dev, "stream on readback: 0x0100=0x%02x vts=0x%02x%02x\n",
				 v0100, v380e, v380f);
		}
		if (ret) {
			pm_runtime_put(&client->dev);
			goto unlock;
		}
		ov->streaming = true;
	} else {
		/*
		 * Dump on the way out too: if the exposure/gain registers hold
		 * something other than what we wrote, the sensor rewrote them
		 * itself during the take.
		 */
		if (dump_len && dump_base != 0xffff)
			ov50h40_dump_win(client, "off-dump", dump_base, dump_len);
		ret = ov50h40_write_reg(client, OV50H40_REG_STREAM, 0x00);
		pm_runtime_put_sync(&client->dev);
		ov->streaming = false;
	}

unlock:
	mutex_unlock(&ov->lock);
	return ret;
}

static const struct v4l2_subdev_video_ops ov50h40_video_ops = {
	.s_stream = ov50h40_set_stream,
};

static const struct v4l2_subdev_pad_ops ov50h40_pad_ops = {
	.enum_mbus_code = ov50h40_enum_mbus_code,
	.enum_frame_size = ov50h40_enum_frame_size,
	.get_fmt = ov50h40_get_fmt,
	.set_fmt = ov50h40_set_fmt,
};

static const struct v4l2_subdev_ops ov50h40_subdev_ops = {
	.video = &ov50h40_video_ops,
	.pad = &ov50h40_pad_ops,
};

static int ov50h40_identify(struct ov50h40 *ov)
{
	u8 hi = 0, lo = 0;
	u16 id;
	int ret;

	ret = ov50h40_read_reg(ov->client, OV50H40_REG_CHIP_ID_H, &hi);
	if (ret)
		return ret;
	ret = ov50h40_read_reg(ov->client, OV50H40_REG_CHIP_ID_L, &lo);
	if (ret)
		return ret;
	id = ((u16)hi << 8) | lo;
	if (id != OV50H40_CHIP_ID) {
		dev_err(&ov->client->dev, "unexpected chip ID 0x%04x (expected 0x%04x)\n",
			id, OV50H40_CHIP_ID);
		return -ENODEV;
	}
	dev_info(&ov->client->dev, "OmniVision OV50H40 detected (ID=0x%04x)\n", id);
	return 0;
}

static int ov50h40_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct ov50h40 *ov;
	int ret;

	ov = devm_kzalloc(dev, sizeof(*ov), GFP_KERNEL);
	if (!ov)
		return -ENOMEM;

	ov->client = client;
	ov->cur_mode = &ov50h40_modes[0];
	mutex_init(&ov->lock);

	ov->xclk = devm_clk_get(dev, "xclk");
	if (IS_ERR(ov->xclk))
		return dev_err_probe(dev, PTR_ERR(ov->xclk), "failed to get xclk\n");

	ov->reset_gpio = devm_gpiod_get(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(ov->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ov->reset_gpio), "failed to get reset gpio\n");

	ov->pwr_sw_gpio = devm_gpiod_get(dev, "pwr-sw", GPIOD_OUT_LOW);
	if (IS_ERR(ov->pwr_sw_gpio))
		return dev_err_probe(dev, PTR_ERR(ov->pwr_sw_gpio), "failed to get pwr-sw gpio\n");

	ov->pwr_volt_sw_gpio = devm_gpiod_get(dev, "pwr-volt-sw", GPIOD_OUT_LOW);
	if (IS_ERR(ov->pwr_volt_sw_gpio))
		return dev_err_probe(dev, PTR_ERR(ov->pwr_volt_sw_gpio), "failed to get pwr-volt-sw gpio\n");

	v4l2_i2c_subdev_init(&ov->sd, client, &ov50h40_subdev_ops);
	ov->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	ov->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	ov->pad.flags = MEDIA_PAD_FL_SOURCE;

	ret = media_entity_pads_init(&ov->sd.entity, 1, &ov->pad);
	if (ret)
		return ret;

	ret = ov50h40_init_controls(ov);
	if (ret)
		goto err_media;

	pm_runtime_set_suspended(dev);
	pm_runtime_enable(dev);
	ret = pm_runtime_resume_and_get(dev);
	if (ret < 0)
		goto err_pm;

	ret = ov50h40_identify(ov);
	pm_runtime_put_sync(dev);
	if (ret)
		goto err_pm;

	ret = v4l2_async_register_subdev_sensor(&ov->sd);
	if (ret)
		goto err_pm;

	return 0;

err_pm:
	pm_runtime_disable(dev);
	if (!pm_runtime_status_suspended(dev))
		ov50h40_power_off(dev);
	pm_runtime_set_suspended(dev);
	v4l2_ctrl_handler_free(&ov->ctrl_handler);
err_media:
	media_entity_cleanup(&ov->sd.entity);
	mutex_destroy(&ov->lock);
	return ret;
}

static void ov50h40_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct ov50h40 *ov = to_ov50h40(sd);

	v4l2_async_unregister_subdev(sd);
	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev))
		ov50h40_power_off(&client->dev);
	pm_runtime_set_suspended(&client->dev);
	v4l2_ctrl_handler_free(&ov->ctrl_handler);
	media_entity_cleanup(&sd->entity);
	mutex_destroy(&ov->lock);
}

static const struct dev_pm_ops ov50h40_pm_ops = {
	SET_RUNTIME_PM_OPS(ov50h40_power_off, ov50h40_power_on, NULL)
};

static const struct of_device_id ov50h40_of_match[] = {
	{ .compatible = "ovti,ov50h40" },
	{ }
};
MODULE_DEVICE_TABLE(of, ov50h40_of_match);

static struct i2c_driver ov50h40_i2c_driver = {
	.driver = {
		.name = "ov50h40",
		.of_match_table = ov50h40_of_match,
		.pm = &ov50h40_pm_ops,
	},
	.probe = ov50h40_probe,
	.remove = ov50h40_remove,
};
module_i2c_driver(ov50h40_i2c_driver);

MODULE_DESCRIPTION("OmniVision OV50H40 C-PHY sensor driver");
MODULE_LICENSE("GPL");

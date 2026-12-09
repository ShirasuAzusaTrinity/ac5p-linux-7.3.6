// SPDX-License-Identifier: GPL-2.0-only
/*
 * Truly CH13613 342x342 60Hz 1-lane MIPI DSI Command-Mode AMOLED front panel driver
 * for DJI Osmo Action 5 Pro (QCS8550 / SM8550).
 */

#include <linux/backlight.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>

#include <drm/drm_mipi_dsi.h>
#include <drm/drm_modes.h>
#include <drm/drm_panel.h>

#include <video/mipi_display.h>

struct truly_ch13613 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *vci_en_gpio;
	struct regulator_bulk_data *supplies;
	struct mutex lock;
	bool prepared;
};

static const struct regulator_bulk_data ch13613_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vdd" },
	{ .supply = "vci" },
};

static inline struct truly_ch13613 *to_ch13613(struct drm_panel *panel)
{
	return container_of(panel, struct truly_ch13613, panel);
}

static void ch13613_reset(struct truly_ch13613 *ctx)
{
	if (!ctx->reset_gpio)
		return;
	/* Stock reset sequence: 1 (10ms) -> 0 (20ms) -> 1 (120ms); GPIO_ACTIVE_LOW */
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	usleep_range(10000, 11000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	usleep_range(20000, 21000);
	gpiod_set_value_cansleep(ctx->reset_gpio, 0);
	msleep(120);
}

static int ch13613_on(struct truly_ch13613 *ctx)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	/* Exact DJI Action 5 Pro stock qcom,mdss_dsi_truly_CH13613_amoled_60hz_cmd init */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x51);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xba, 0x17, 0x17, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbb, 0x87, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbc, 0x07, 0x07);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xbd, 0x17, 0x17);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xc0, 0x1c);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x50);
	/* CASET: 10..351 (342px width with +10 column offset), RASET: 0..341 (342px) */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_COLUMN_ADDRESS,
				     0x00, 0x0a, 0x01, 0x5f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_PAGE_ADDRESS,
				     0x00, 0x00, 0x01, 0x55);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_DISPLAY_BRIGHTNESS, 0xff);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_TEAR_ON, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_ADDRESS_MODE, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x64, 0x10);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x60, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xf0, 0x5f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xb5, 0x28, 0xf1, 0x32);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xe1, 0x01);

	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 130);

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 50);

	return dsi_ctx.accum_err;
}

static int ch13613_off(struct truly_ch13613 *ctx)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };

	dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;

	mipi_dsi_dcs_set_display_off_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 50);

	mipi_dsi_dcs_enter_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 100);

	return dsi_ctx.accum_err;
}

static int ch13613_prepare(struct drm_panel *panel)
{
	struct truly_ch13613 *ctx = to_ch13613(panel);
	struct device *dev = &ctx->dsi->dev;
	int ret;

	mutex_lock(&ctx->lock);
	if (ctx->prepared) {
		mutex_unlock(&ctx->lock);
		return 0;
	}

	ret = regulator_bulk_enable(ARRAY_SIZE(ch13613_supplies), ctx->supplies);
	if (ret < 0) {
		dev_err(dev, "failed to enable regulators: %d\n", ret);
		mutex_unlock(&ctx->lock);
		return ret;
	}

	if (ctx->vci_en_gpio) {
		gpiod_set_value_cansleep(ctx->vci_en_gpio, 1);
		msleep(20);
	}

	ch13613_reset(ctx);

	ret = ch13613_on(ctx);
	if (ret < 0) {
		dev_err(dev, "failed to initialize CH13613 panel: %d\n", ret);
		gpiod_set_value_cansleep(ctx->reset_gpio, 1);
		if (ctx->vci_en_gpio)
			gpiod_set_value_cansleep(ctx->vci_en_gpio, 0);
		regulator_bulk_disable(ARRAY_SIZE(ch13613_supplies), ctx->supplies);
		mutex_unlock(&ctx->lock);
		return ret;
	}

	ctx->prepared = true;
	mutex_unlock(&ctx->lock);
	return 0;
}

static int ch13613_unprepare(struct drm_panel *panel)
{
	struct truly_ch13613 *ctx = to_ch13613(panel);

	mutex_lock(&ctx->lock);
	if (!ctx->prepared) {
		mutex_unlock(&ctx->lock);
		return 0;
	}

	ch13613_off(ctx);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	if (ctx->vci_en_gpio)
		gpiod_set_value_cansleep(ctx->vci_en_gpio, 0);
	regulator_bulk_disable(ARRAY_SIZE(ch13613_supplies), ctx->supplies);
	ctx->prepared = false;
	mutex_unlock(&ctx->lock);

	return 0;
}

static const struct drm_display_mode ch13613_mode = {
	/* 342x342 @ 60 Hz CMD mode: (342+64+2+64)*(342+60+2+56)*60 = 13027.2 kHz (bitclk 312.6 MHz -> VCO 625.3 MHz > 600 MHz min) */
	.clock = 13028,
	.hdisplay = 342,
	.hsync_start = 342 + 64,
	.hsync_end = 342 + 64 + 2,
	.htotal = 342 + 64 + 2 + 64,
	.vdisplay = 342,
	.vsync_start = 342 + 60,
	.vsync_end = 342 + 60 + 2,
	.vtotal = 342 + 60 + 2 + 56,
	.width_mm = 26,
	.height_mm = 26,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int ch13613_get_modes(struct drm_panel *panel,
			     struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &ch13613_mode);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = mode->width_mm;
	connector->display_info.height_mm = mode->height_mm;
	return 1;
}

static const struct drm_panel_funcs ch13613_panel_funcs = {
	.prepare = ch13613_prepare,
	.unprepare = ch13613_unprepare,
	.get_modes = ch13613_get_modes,
};

static int ch13613_bl_update_status(struct backlight_device *bl)
{
	struct truly_ch13613 *ctx = bl_get_data(bl);
	struct mipi_dsi_device *dsi = ctx->dsi;
	u8 brightness = (u8)backlight_get_brightness(bl);
	int ret;

	mutex_lock(&ctx->lock);
	if (!ctx->prepared) {
		mutex_unlock(&ctx->lock);
		return 0;
	}

	dsi->mode_flags &= ~MIPI_DSI_MODE_LPM;
	ret = mipi_dsi_dcs_write(dsi, MIPI_DCS_SET_DISPLAY_BRIGHTNESS,
				 &brightness, 1);
	mutex_unlock(&ctx->lock);
	if (ret < 0)
		return ret;
	return 0;
}

static const struct backlight_ops ch13613_bl_ops = {
	.update_status = ch13613_bl_update_status,
};

static struct backlight_device *ch13613_create_backlight(struct truly_ch13613 *ctx)
{
	struct device *dev = &ctx->dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 220,
		.max_brightness = 255,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, ctx,
					      &ch13613_bl_ops, &props);
}

static int ch13613_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct truly_ch13613 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct truly_ch13613, panel,
				   &ch13613_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ret = devm_regulator_bulk_get_const(dev,
					    ARRAY_SIZE(ch13613_supplies),
					    ch13613_supplies,
					    &ctx->supplies);
	if (ret < 0)
		return dev_err_probe(dev, ret, "failed to get regulators\n");

	ctx->reset_gpio = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(ctx->reset_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->reset_gpio),
				     "failed to get reset-gpios\n");

	ctx->vci_en_gpio = devm_gpiod_get_optional(dev, "vci-en", GPIOD_OUT_HIGH);
	if (IS_ERR(ctx->vci_en_gpio))
		return dev_err_probe(dev, PTR_ERR(ctx->vci_en_gpio),
				     "failed to get vci-en-gpios\n");

	ctx->dsi = dsi;
	mutex_init(&ctx->lock);
	mipi_dsi_set_drvdata(dsi, ctx);

	dsi->lanes = 1;
	dsi->format = MIPI_DSI_FMT_RGB888;
	dsi->mode_flags = MIPI_DSI_MODE_NO_EOT_PACKET |
			  MIPI_DSI_CLOCK_NON_CONTINUOUS;

	ctx->panel.prepare_prev_first = true;
	ctx->panel.backlight = ch13613_create_backlight(ctx);
	if (IS_ERR(ctx->panel.backlight))
		return dev_err_probe(dev, PTR_ERR(ctx->panel.backlight),
				     "failed to create backlight\n");

	drm_panel_add(&ctx->panel);

	ret = mipi_dsi_attach(dsi);
	if (ret < 0) {
		drm_panel_remove(&ctx->panel);
		return dev_err_probe(dev, ret, "failed to attach to DSI host\n");
	}

	return 0;
}

static void ch13613_remove(struct mipi_dsi_device *dsi)
{
	struct truly_ch13613 *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
	mutex_destroy(&ctx->lock);
}

static const struct of_device_id ch13613_of_match[] = {
	{ .compatible = "truly,ch13613-ac5p" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, ch13613_of_match);

static struct mipi_dsi_driver ch13613_driver = {
	.probe = ch13613_probe,
	.remove = ch13613_remove,
	.driver = {
		.name = "panel-truly-ch13613",
		.of_match_table = ch13613_of_match,
	},
};
module_mipi_dsi_driver(ch13613_driver);

MODULE_DESCRIPTION("Truly CH13613 342x342 60Hz AMOLED front panel driver for DJI Action 5 Pro");
MODULE_LICENSE("GPL");
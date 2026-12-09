// SPDX-License-Identifier: GPL-2.0-only
/*
 * Visionox RM690C0 400x712 60Hz 1-lane MIPI DSI Command-Mode AMOLED panel driver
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

struct visionox_rm690c0 {
	struct drm_panel panel;
	struct mipi_dsi_device *dsi;
	struct gpio_desc *reset_gpio;
	struct gpio_desc *vci_en_gpio;
	struct regulator_bulk_data *supplies;
	struct mutex lock;
	bool prepared;
};

static const struct regulator_bulk_data rm690c0_supplies[] = {
	{ .supply = "vddio" },
	{ .supply = "vdd" },
	{ .supply = "vci" },
};

static inline struct visionox_rm690c0 *to_rm690c0(struct drm_panel *panel)
{
	return container_of(panel, struct visionox_rm690c0, panel);
}

static void rm690c0_reset(struct visionox_rm690c0 *ctx)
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

static int rm690c0_on(struct visionox_rm690c0 *ctx)
{
	struct mipi_dsi_device *dsi = ctx->dsi;
	struct mipi_dsi_multi_context dsi_ctx = { .dsi = dsi };

	dsi->mode_flags |= MIPI_DSI_MODE_LPM;

	/* Exact DJI Action 5 Pro stock qcom,mdss-dsi-on-command sequence */
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0xfe, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_COLUMN_ADDRESS,
				     0x00, 0x00, 0x01, 0x8f);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_PAGE_ADDRESS,
				     0x00, 0x00, 0x02, 0xc7);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x31, 0x00, 0x01, 0x01, 0x8e);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x30, 0x00, 0x01, 0x02, 0xc6);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, 0x12, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_TEAR_ON, 0x00);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_WRITE_CONTROL_DISPLAY, 0x20);
	mipi_dsi_dcs_write_seq_multi(&dsi_ctx, MIPI_DCS_SET_DISPLAY_BRIGHTNESS, 0xff);

	mipi_dsi_dcs_exit_sleep_mode_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 130);

	mipi_dsi_dcs_set_display_on_multi(&dsi_ctx);
	mipi_dsi_msleep(&dsi_ctx, 50);

	return dsi_ctx.accum_err;
}

static int rm690c0_off(struct visionox_rm690c0 *ctx)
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

static int rm690c0_prepare(struct drm_panel *panel)
{
	struct visionox_rm690c0 *ctx = to_rm690c0(panel);
	struct device *dev = &ctx->dsi->dev;
	int ret;

	mutex_lock(&ctx->lock);
	if (ctx->prepared) {
		mutex_unlock(&ctx->lock);
		return 0;
	}

	ret = regulator_bulk_enable(ARRAY_SIZE(rm690c0_supplies), ctx->supplies);
	if (ret < 0) {
		dev_err(dev, "failed to enable regulators: %d\n", ret);
		mutex_unlock(&ctx->lock);
		return ret;
	}

	if (ctx->vci_en_gpio) {
		gpiod_set_value_cansleep(ctx->vci_en_gpio, 1);
		msleep(20);
	}

	rm690c0_reset(ctx);

	ret = rm690c0_on(ctx);
	if (ret < 0) {
		dev_err(dev, "failed to initialize RM690C0 panel: %d\n", ret);
		gpiod_set_value_cansleep(ctx->reset_gpio, 1);
		if (ctx->vci_en_gpio)
			gpiod_set_value_cansleep(ctx->vci_en_gpio, 0);
		regulator_bulk_disable(ARRAY_SIZE(rm690c0_supplies), ctx->supplies);
		mutex_unlock(&ctx->lock);
		return ret;
	}

	ctx->prepared = true;
	mutex_unlock(&ctx->lock);
	return 0;
}

static int rm690c0_unprepare(struct drm_panel *panel)
{
	struct visionox_rm690c0 *ctx = to_rm690c0(panel);

	mutex_lock(&ctx->lock);
	if (!ctx->prepared) {
		mutex_unlock(&ctx->lock);
		return 0;
	}

	rm690c0_off(ctx);
	gpiod_set_value_cansleep(ctx->reset_gpio, 1);
	if (ctx->vci_en_gpio)
		gpiod_set_value_cansleep(ctx->vci_en_gpio, 0);
	regulator_bulk_disable(ARRAY_SIZE(rm690c0_supplies), ctx->supplies);
	ctx->prepared = false;
	mutex_unlock(&ctx->lock);

	return 0;
}

static const struct drm_display_mode rm690c0_mode = {
	/* 400x712 @ 60 Hz: (400+8+2+8)*(712+8+2+8)*60 = 18308.4 kHz */
	.clock = 18309,
	.hdisplay = 400,
	.hsync_start = 400 + 8,
	.hsync_end = 400 + 8 + 2,
	.htotal = 400 + 8 + 2 + 8,
	.vdisplay = 712,
	.vsync_start = 712 + 8,
	.vsync_end = 712 + 8 + 2,
	.vtotal = 712 + 8 + 2 + 8,
	.width_mm = 34,
	.height_mm = 60,
	.type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED,
};

static int rm690c0_get_modes(struct drm_panel *panel,
			     struct drm_connector *connector)
{
	struct drm_display_mode *mode;

	mode = drm_mode_duplicate(connector->dev, &rm690c0_mode);
	if (!mode)
		return -ENOMEM;

	drm_mode_set_name(mode);
	drm_mode_probed_add(connector, mode);

	connector->display_info.width_mm = mode->width_mm;
	connector->display_info.height_mm = mode->height_mm;
	return 1;
}

static const struct drm_panel_funcs rm690c0_panel_funcs = {
	.prepare = rm690c0_prepare,
	.unprepare = rm690c0_unprepare,
	.get_modes = rm690c0_get_modes,
};

static int rm690c0_bl_update_status(struct backlight_device *bl)
{
	struct visionox_rm690c0 *ctx = bl_get_data(bl);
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

static const struct backlight_ops rm690c0_bl_ops = {
	.update_status = rm690c0_bl_update_status,
};

static struct backlight_device *rm690c0_create_backlight(struct visionox_rm690c0 *ctx)
{
	struct device *dev = &ctx->dsi->dev;
	const struct backlight_properties props = {
		.type = BACKLIGHT_RAW,
		.brightness = 255,
		.max_brightness = 255,
	};

	return devm_backlight_device_register(dev, dev_name(dev), dev, ctx,
					      &rm690c0_bl_ops, &props);
}

static int rm690c0_probe(struct mipi_dsi_device *dsi)
{
	struct device *dev = &dsi->dev;
	struct visionox_rm690c0 *ctx;
	int ret;

	ctx = devm_drm_panel_alloc(dev, struct visionox_rm690c0, panel,
				   &rm690c0_panel_funcs,
				   DRM_MODE_CONNECTOR_DSI);
	if (IS_ERR(ctx))
		return PTR_ERR(ctx);

	ret = devm_regulator_bulk_get_const(dev,
					    ARRAY_SIZE(rm690c0_supplies),
					    rm690c0_supplies,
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
	ctx->panel.backlight = rm690c0_create_backlight(ctx);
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

static void rm690c0_remove(struct mipi_dsi_device *dsi)
{
	struct visionox_rm690c0 *ctx = mipi_dsi_get_drvdata(dsi);

	mipi_dsi_detach(dsi);
	drm_panel_remove(&ctx->panel);
	mutex_destroy(&ctx->lock);
}

static const struct of_device_id rm690c0_of_match[] = {
	{ .compatible = "visionox,rm690c0-ac5p" },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, rm690c0_of_match);

static struct mipi_dsi_driver rm690c0_driver = {
	.probe = rm690c0_probe,
	.remove = rm690c0_remove,
	.driver = {
		.name = "panel-visionox-rm690c0",
		.of_match_table = rm690c0_of_match,
	},
};
module_mipi_dsi_driver(rm690c0_driver);

MODULE_DESCRIPTION("Visionox RM690C0 400x712 60Hz AMOLED panel driver for DJI Action 5 Pro");
MODULE_LICENSE("GPL");

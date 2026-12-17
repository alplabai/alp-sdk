/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Camera supply enable, driven once at boot.
 *
 * board.yaml `camera_connectors.<CAMn>.enable` reaches the build as an
 * `alp,camera-enable` node whose `enable-gpios` names the SoC gpio behind the
 * route's E1M pad (see zephyr/dts/bindings/alp,camera-enable.yaml).  A sensor
 * on an external regulator must be powered BEFORE its video driver's init
 * probes it, so the pad is driven here, at a POST_KERNEL SYS_INIT priority
 * below the video drivers' -- not in alp_camera_open().  The pad is never
 * switched off again: the sensor driver does not re-probe after a power cut,
 * and the carrier keeps the supply off while the module is off or in reset.
 *
 * The route's active_low is the GPIO_ACTIVE_LOW flag of `enable-gpios`, so
 * GPIO_OUTPUT_ACTIVE always means "camera on".  The Alif DesignWare GPIO has
 * no pinctrl of its own, so the node carries `pinctrl-0` (pad -> GPIO) and it
 * is applied before the pin is configured.
 */

#define DT_DRV_COMPAT alp_camera_enable

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#ifdef CONFIG_PINCTRL
#include <zephyr/drivers/pinctrl.h>
#endif
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(alp_camera_enable, CONFIG_LOG_DEFAULT_LEVEL);

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

/* Before the video drivers' init (a sensor probes its chip there).  The GPIO
 * ports initialise at a PRE_KERNEL level, so they are ready by POST_KERNEL. */
#define ALP_CAMERA_ENABLE_INIT_PRIORITY 45
BUILD_ASSERT(ALP_CAMERA_ENABLE_INIT_PRIORITY < CONFIG_VIDEO_INIT_PRIORITY,
             "camera enable must run before the video sensor drivers' init");

struct alp_cam_enable {
	struct gpio_dt_spec              pad;
	const struct pinctrl_dev_config *pcfg; /* NULL: the pad is already a GPIO */
	const char                      *name;
	uint16_t                         delay_ms;
};

struct pinctrl_dev_config;

/* A node's pinctrl-0 is only honoured when the pinctrl subsystem is built. */
#ifdef CONFIG_PINCTRL
#define ALP_CAM_EN_PINCTRL(i) DT_INST_NODE_HAS_PROP(i, pinctrl_0)
#else
#define ALP_CAM_EN_PINCTRL(i) 0
#endif

#define ALP_CAM_EN_DEFINE(i) IF_ENABLED(ALP_CAM_EN_PINCTRL(i), (PINCTRL_DT_INST_DEFINE(i);))
DT_INST_FOREACH_STATUS_OKAY(ALP_CAM_EN_DEFINE)

#define ALP_CAM_EN_ENTRY(i) \
	{ .pad      = GPIO_DT_SPEC_INST_GET(i, enable_gpios), \
	  .pcfg     = COND_CODE_1(ALP_CAM_EN_PINCTRL(i), (PINCTRL_DT_INST_DEV_CONFIG_GET(i)), (NULL)), \
	  .name     = DT_NODE_FULL_NAME(DT_DRV_INST(i)), \
	  .delay_ms = DT_INST_PROP(i, delay_ms) },

static const struct alp_cam_enable _enables[] = { DT_INST_FOREACH_STATUS_OKAY(ALP_CAM_EN_ENTRY) };

static int alp_camera_enable_init(void)
{
	uint32_t settle_ms = 0;
	int      first_err = 0;

	for (size_t i = 0; i < ARRAY_SIZE(_enables); ++i) {
		const struct alp_cam_enable *e  = &_enables[i];
		int                          rc = 0;

		if (!gpio_is_ready_dt(&e->pad)) {
			rc = -ENODEV;
		}
#ifdef CONFIG_PINCTRL
		if (rc == 0 && e->pcfg != NULL) {
			rc = pinctrl_apply_state(e->pcfg, PINCTRL_STATE_DEFAULT);
		}
#endif
		if (rc == 0) {
			rc = gpio_pin_configure_dt(&e->pad, GPIO_OUTPUT_ACTIVE);
		}
		if (rc != 0) {
			LOG_ERR("%s: camera enable failed: %d", e->name, rc);
			first_err = (first_err != 0) ? first_err : rc;
			continue;
		}
		settle_ms = MAX(settle_ms, e->delay_ms);
	}
	/* One wait covers every enable driven above.  POST_KERNEL: the scheduler
	 * and system timer are up, so sleeping is legal here. */
	if (settle_ms != 0) {
		k_msleep(settle_ms);
	}
	return first_err;
}

SYS_INIT(alp_camera_enable_init, POST_KERNEL, ALP_CAMERA_ENABLE_INIT_PRIORITY);

#endif /* DT_HAS_COMPAT_STATUS_OKAY */

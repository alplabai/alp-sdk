/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Camera supply enable, driven once at boot.
 *
 * board.yaml `camera_connectors.<CAMn>.enable` reaches the build as an
 * `alp,camera-enable` node aliased `alp-camera-enable<n>` whose `enable-gpios`
 * names the SoC gpio behind the route's E1M pad (see
 * zephyr/dts/bindings/alp,camera-enable.yaml).  A sensor on an external
 * regulator must be powered BEFORE its video driver's init probes it, so the
 * pad is driven here, at a SYS_INIT level strictly between the GPIO
 * controllers and the video drivers -- not in alp_camera_open().  The pad is
 * never switched off again: the sensor driver does not re-probe after a power
 * cut, and the carrier keeps the supply off while the module is off or in
 * reset.
 *
 * The route's active_low is the GPIO_ACTIVE_LOW flag of `enable-gpios`, so
 * GPIO_OUTPUT_ACTIVE always means "camera on".
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(alp_camera_enable, CONFIG_LOG_DEFAULT_LEVEL);

#define ALP_CAM_EN(n)     DT_ALIAS(_CONCAT(alp_camera_enable, n))
#define ALP_CAM_EN_HAS(n) DT_NODE_EXISTS(ALP_CAM_EN(n))
#define ALP_CAM_ENABLE_ANY \
	(ALP_CAM_EN_HAS(0) || ALP_CAM_EN_HAS(1) || ALP_CAM_EN_HAS(2) || ALP_CAM_EN_HAS(3))

#if ALP_CAM_ENABLE_ANY

/* Strictly after the GPIO controllers, strictly before the video drivers
 * (a sensor probes its chip in its own init). */
#define ALP_CAMERA_ENABLE_INIT_PRIORITY 45
BUILD_ASSERT(CONFIG_GPIO_INIT_PRIORITY < ALP_CAMERA_ENABLE_INIT_PRIORITY,
             "camera enable must run after the GPIO controller init");
BUILD_ASSERT(ALP_CAMERA_ENABLE_INIT_PRIORITY < CONFIG_VIDEO_INIT_PRIORITY,
             "camera enable must run before the video sensor drivers' init");

struct alp_cam_enable {
	struct gpio_dt_spec pad;
	uint16_t            delay_ms;
};

#define ALP_CAM_ENABLE_ENTRY(n) \
	COND_CODE_1(ALP_CAM_EN_HAS(n), \
	            ({ .pad      = GPIO_DT_SPEC_GET(ALP_CAM_EN(n), enable_gpios), \
	               .delay_ms = DT_PROP(ALP_CAM_EN(n), delay_ms) }, ), \
	            ())

static const struct alp_cam_enable _enables[] = { ALP_CAM_ENABLE_ENTRY(0) ALP_CAM_ENABLE_ENTRY(
	1) ALP_CAM_ENABLE_ENTRY(2) ALP_CAM_ENABLE_ENTRY(3) };

static int alp_camera_enable_init(void)
{
	uint32_t settle_ms = 0;

	for (size_t i = 0; i < ARRAY_SIZE(_enables); ++i) {
		const struct alp_cam_enable *e = &_enables[i];

		if (!gpio_is_ready_dt(&e->pad)) {
			LOG_ERR("camera enable pad not ready");
			continue;
		}
		int rc = gpio_pin_configure_dt(&e->pad, GPIO_OUTPUT_ACTIVE);
		if (rc != 0) {
			LOG_ERR("camera enable pin %u: %d", e->pad.pin, rc);
			continue;
		}
		settle_ms = MAX(settle_ms, e->delay_ms);
	}
	/* One wait covers every enable driven above.  POST_KERNEL: the scheduler
	 * and system timer are up, so sleeping is legal here. */
	if (settle_ms != 0) {
		k_msleep(settle_ms);
	}
	return 0;
}

SYS_INIT(alp_camera_enable_init, POST_KERNEL, ALP_CAMERA_ENABLE_INIT_PRIORITY);

#endif /* ALP_CAM_ENABLE_ANY */

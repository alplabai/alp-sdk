/* SPDX-License-Identifier: Apache-2.0 */
/*
 * alp-sdk issue #3247: which alp_status_t a failed adc_read() becomes.  Only
 * -ETIMEDOUT has its own code; a backend must not report it as a bus error.
 */

#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/ztest.h>

#include <alp/adc.h>

static int read_result;

static int fake_channel_setup(const struct device *dev, const struct adc_channel_cfg *cfg)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cfg);
	return 0;
}

static int fake_read(const struct device *dev, const struct adc_sequence *seq)
{
	ARG_UNUSED(dev);
	*(uint16_t *)seq->buffer = 0x123;
	return read_result;
}

static DEVICE_API(adc, fake_api) = {
	.channel_setup = fake_channel_setup,
	.read          = fake_read,
};

DEVICE_DT_DEFINE(DT_NODELABEL(test_adc),
                 NULL,
                 NULL,
                 NULL,
                 NULL,
                 POST_KERNEL,
                 CONFIG_ADC_INIT_PRIORITY,
                 &fake_api);

ZTEST(adc_read_error_map, test_read_errors)
{
	static const struct {
		int          err;
		alp_status_t status;
	} cases[] = {
		{ 0, ALP_OK },           { -ETIMEDOUT, ALP_ERR_TIMEOUT }, { -EIO, ALP_ERR_IO },
		{ -EINVAL, ALP_ERR_IO }, { -ENOTSUP, ALP_ERR_IO },        { -EBUSY, ALP_ERR_IO },
	};
	const alp_adc_config_t cfg = { .channel_id = 0 };
	alp_adc_t             *adc = alp_adc_open(&cfg);
	int32_t                value;

	zassert_not_null(adc, "last error %d", (int)alp_last_error());
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		read_result = cases[i].err;
		zassert_equal(alp_adc_read_raw(adc, &value), cases[i].status, "case %zu", i);
		zassert_equal(alp_adc_read_uv(adc, &value), cases[i].status, "case %zu", i);
		zassert_equal(alp_adc_read_raw_n(adc, &value, 1), cases[i].status, "case %zu", i);
	}
	alp_adc_close(adc);
}

ZTEST_SUITE(adc_read_error_map, NULL, NULL, NULL, NULL, NULL);

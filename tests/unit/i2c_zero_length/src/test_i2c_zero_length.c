/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Empty I2C transfers and bus errors through the Zephyr backend (#3247).
 *
 * The fake controller below does with an empty message what Zephyr's
 * drivers/i2c/i2c_dw.c does: with a buffer it moves ONE byte.  So a zero length
 * that reaches the driver damages the guard byte behind the caller's buffer.
 */

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/ztest.h>

#include <alp/peripheral.h>

#define DT_DRV_COMPAT alp_test_i2c

#define TARGET 0x48u
#define GUARD  0xA5u
#define FILL   0x3Cu

static struct {
	int      result; /* what the next transfers return */
	unsigned transfers;
	unsigned msgs;
	uint8_t  flags[2];
	uint32_t len[2];
	uint8_t  sent[4];
	unsigned n_sent;
} fake;

static int fake_configure(const struct device *dev, uint32_t cfg)
{
	ARG_UNUSED(dev);
	ARG_UNUSED(cfg);
	return 0;
}

static int fake_transfer(const struct device *dev, struct i2c_msg *msgs, uint8_t n, uint16_t addr)
{
	ARG_UNUSED(dev);
	zassert_equal(addr, TARGET);
	fake.transfers++;
	if (fake.result != 0) return fake.result;

	for (uint8_t i = 0; i < n; i++) {
		struct i2c_msg *m = &msgs[i];

		/* i2c_dw.c, "Workaround for I2C scanner" */
		if (m->len == 0u && m->buf != NULL) m->len = 1u;

		if (fake.msgs < ARRAY_SIZE(fake.len)) {
			fake.flags[fake.msgs] = m->flags & I2C_MSG_RW_MASK;
			fake.len[fake.msgs]   = m->len;
		}
		fake.msgs++;
		for (uint32_t b = 0; b < m->len; b++) {
			if ((m->flags & I2C_MSG_RW_MASK) == I2C_MSG_READ) {
				m->buf[b] = FILL;
			} else if (fake.n_sent < ARRAY_SIZE(fake.sent)) {
				fake.sent[fake.n_sent++] = m->buf[b];
			}
		}
	}
	return 0;
}

static DEVICE_API(i2c, fake_api) = {
	.configure = fake_configure,
	.transfer  = fake_transfer,
};

DEVICE_DT_INST_DEFINE(0,
                      NULL,
                      NULL,
                      NULL,
                      NULL,
                      POST_KERNEL,
                      CONFIG_KERNEL_INIT_PRIORITY_DEVICE,
                      &fake_api);

static alp_i2c_t *bus;

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(&fake, 0, sizeof(fake));
	bus = alp_i2c_open(&(alp_i2c_config_t){ .bus_id = 0u, .bitrate_hz = 100000u });
	zassert_not_null(bus);
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	alp_i2c_close(bus);
}

ZTEST(i2c_zero_length, test_empty_read_leaves_the_guard_alone)
{
	uint8_t guard = GUARD;

	zassert_equal(alp_i2c_read(bus, TARGET, &guard, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(guard, GUARD, "one byte was written behind an empty buffer");
	zassert_equal(alp_i2c_read(bus, TARGET, NULL, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(fake.transfers, 0u, "something went to the bus");
}

ZTEST(i2c_zero_length, test_empty_write_sends_nothing)
{
	const uint8_t guard = GUARD;

	zassert_equal(alp_i2c_write(bus, TARGET, &guard, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(alp_i2c_write(bus, TARGET, NULL, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(fake.transfers, 0u, "something went to the bus");
}

ZTEST(i2c_zero_length, test_empty_write_read_is_refused)
{
	const uint8_t wguard = GUARD;
	uint8_t       rguard = GUARD;

	zassert_equal(alp_i2c_write_read(bus, TARGET, &wguard, 0u, &rguard, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(alp_i2c_write_read(bus, TARGET, NULL, 0u, NULL, 0u), ALP_ERR_NOSUPPORT);
	zassert_equal(rguard, GUARD);
	zassert_equal(fake.transfers, 0u, "something went to the bus");
}

ZTEST(i2c_zero_length, test_write_read_without_a_read_is_a_write)
{
	const uint8_t reg    = 0x11u;
	uint8_t       rguard = GUARD;

	zassert_equal(alp_i2c_write_read(bus, TARGET, &reg, 1u, &rguard, 0u), ALP_OK);
	zassert_equal(rguard, GUARD, "one byte was written behind an empty buffer");
	zassert_equal(fake.msgs, 1u);
	zassert_equal(fake.flags[0], I2C_MSG_WRITE);
	zassert_equal(fake.n_sent, 1u);
	zassert_equal(fake.sent[0], reg);
}

ZTEST(i2c_zero_length, test_write_read_without_a_write_is_a_read)
{
	const uint8_t wguard = GUARD;
	uint8_t       in[3]  = { 0u, 0u, GUARD };

	zassert_equal(alp_i2c_write_read(bus, TARGET, &wguard, 0u, in, 2u), ALP_OK);
	zassert_equal(fake.msgs, 1u);
	zassert_equal(fake.flags[0], I2C_MSG_READ);
	zassert_equal(fake.len[0], 2u);
	zassert_equal(fake.n_sent, 0u, "a byte was sent that nobody asked for");
	zassert_equal(in[1], FILL);
	zassert_equal(in[2], GUARD);
}

ZTEST(i2c_zero_length, test_normal_transfers_are_unchanged)
{
	const uint8_t out[2] = { 1u, 2u };
	uint8_t       in[2]  = { 0u, GUARD };

	zassert_equal(alp_i2c_write(bus, TARGET, out, 2u), ALP_OK);
	zassert_equal(fake.n_sent, 2u);
	zassert_equal(alp_i2c_read(bus, TARGET, in, 1u), ALP_OK);
	zassert_equal(in[0], FILL);
	zassert_equal(in[1], GUARD);

	memset(&fake, 0, sizeof(fake));
	zassert_equal(alp_i2c_write_read(bus, TARGET, out, 1u, in, 1u), ALP_OK);
	zassert_equal(fake.transfers, 1u, "write and read must be one transfer");
	zassert_equal(fake.msgs, 2u);
	zassert_equal(fake.flags[0], I2C_MSG_WRITE);
	zassert_equal(fake.flags[1], I2C_MSG_READ);
}

static void check_errno(int err, alp_status_t want)
{
	uint8_t b = 0u;

	fake.result = err;
	zassert_equal(alp_i2c_write(bus, TARGET, &b, 1u), want, "write, errno %d", err);
	zassert_equal(alp_i2c_read(bus, TARGET, &b, 1u), want, "read, errno %d", err);
	zassert_equal(alp_i2c_write_read(bus, TARGET, &b, 1u, &b, 1u), want, "both, errno %d", err);
}

ZTEST(i2c_zero_length, test_timeout_and_busy_have_their_own_status)
{
	check_errno(-ETIMEDOUT, ALP_ERR_TIMEOUT);
	check_errno(-EBUSY, ALP_ERR_BUSY);
	check_errno(-EIO, ALP_ERR_IO);
}

ZTEST_SUITE(i2c_zero_length, NULL, NULL, before, after, NULL);

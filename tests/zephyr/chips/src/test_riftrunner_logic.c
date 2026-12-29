/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * #3241: the hardware-free rules of examples/aen/aen-tilt-arcade (see
 * riftrunner_logic.h): tilt to steering, Q8 movement, screen limits, overlap,
 * the drawable area of a falling sprite and the score-bar pieces.
 */

#include <zephyr/ztest.h>

#include "riftrunner_logic.h"

ZTEST(alp_chips, test_riftrunner_tilt_sign_scale_and_limits)
{
	/* 16384 counts are 1 g; a positive x reading is a tilt to the left. */
	zassert_equal(rr_tilt_steer_q8(16384), -256);
	zassert_equal(rr_tilt_steer_q8(-8192), 128);
	zassert_equal(rr_tilt_steer_q8(30000), -256, "clamped");
	zassert_equal(rr_tilt_steer_q8(-30000), 256, "clamped");
	zassert_equal(rr_tilt_steer_q8(-18 * RR_RAW_PER_Q8), 0, "recorded rest noise");
	zassert_equal(rr_tilt_steer_q8(19 * RR_RAW_PER_Q8), 0, "inside the dead zone");
	zassert_equal(rr_tilt_steer_q8(-20 * RR_RAW_PER_Q8), 20, "first value outside it");
}

ZTEST(alp_chips, test_riftrunner_tilt_rejects_no_sample_values)
{
	zassert_false(rr_tilt_sample_valid(INT16_MIN), "0x8000 is the no-sample value");
	zassert_false(rr_tilt_sample_valid(INT16_MAX));
	zassert_true(rr_tilt_sample_valid(0));
	zassert_true(rr_tilt_sample_valid(-16384));
}

ZTEST(alp_chips, test_riftrunner_filter_reaches_level_from_both_sides)
{
	int32_t from_left  = -256;
	int32_t from_right = 256;

	for (int i = 0; i < 100; i++) {
		from_left  = rr_smooth_q8(from_left, 0);
		from_right = rr_smooth_q8(from_right, 0);
	}
	zassert_equal(from_left, 0, "a left-over value keeps the skiff creeping");
	zassert_equal(from_right, 0);
}

ZTEST(alp_chips, test_riftrunner_ship_moves_sub_pixel_and_stops_at_walls)
{
	int32_t pos = 100 * 256;

	/* 0.25 px per tick must add up to 1 px after four ticks. */
	for (int i = 0; i < 4; i++) {
		(void)rr_ship_step(&pos, 64, 692);
	}
	zassert_equal(rr_q8_round_to_px(pos), 101);

	zassert_equal(rr_ship_step(&pos, -1000 * 256, 692), 0);
	zassert_equal(pos, 0, "no stored-up movement at the left wall");
	zassert_equal(rr_ship_step(&pos, 1000 * 256, 692), 692);
	zassert_equal(pos, 692 * 256, "no stored-up movement at the right wall");
	zassert_equal(rr_q8_round_to_px(-384), -2, "rounds the same way below zero");
}

ZTEST(alp_chips, test_riftrunner_overlap_and_drawable_area)
{
	zassert_true(rr_aabb_overlap(0, 0, 10, 10, 9, 9, 10, 10));
	zassert_false(rr_aabb_overlap(0, 0, 10, 10, 10, 0, 10, 10), "touching is not a hit");

	zassert_false(rr_falling_visible(RR_SCORE_BAR_H - 1, 22, 1280), "score-bar rows");
	zassert_true(rr_falling_visible(RR_SCORE_BAR_H, 22, 1280));
	zassert_true(rr_falling_visible(1258, 22, 1280), "last row that fits");
	zassert_false(rr_falling_visible(1259, 22, 1280), "would leave the screen");
}

ZTEST(alp_chips, test_riftrunner_score_bar_pieces_fit_the_source_buffer)
{
	/* Two motes in one tick: two pieces of 10, never one of 20. */
	zassert_equal(rr_score_bar_next_w(20U, 0U, 720U, 10U), 10U);
	zassert_equal(rr_score_bar_next_w(20U, 10U, 720U, 10U), 10U);
	zassert_equal(rr_score_bar_next_w(20U, 20U, 720U, 10U), 0U);
	zassert_equal(rr_score_bar_next_w(5000U, 715U, 720U, 10U), 5U, "capped at the screen");
}

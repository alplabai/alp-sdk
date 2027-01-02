/*
 * Copyright (c) 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * The game rules of aen-tilt-arcade that need no hardware: tilt to steering,
 * fixed-point movement, screen limits, overlap and the score bar.
 *
 * WHY A SEPARATE HEADER
 * ---------------------
 * main.c needs a panel and a sensor to run; the arithmetic below needs
 * neither.  Keeping it here, as pure functions with no SDK or Zephyr include,
 * lets a native_sim test check it on any PC
 * (tests/zephyr/chips/src/test_riftrunner_logic.c).
 *
 * Q8 FIXED POINT
 * --------------
 * "Q8" means an integer that counts in 1/256ths: 256 is 1.0, 128 is one half.
 * The game uses it for the tilt (256 = 1 g) and for the skiff position
 * (256 = 1 pixel), so it needs no floating point.
 */

#ifndef RIFTRUNNER_LOGIC_H
#define RIFTRUNNER_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

#define RR_SCORE_BAR_H 8U /* rows at the top of the screen reserved for the score bar */

/* --- Tilt ------------------------------------------------------------------ */

/* Raw accelerometer counts per Q8 step.  At the +/-2 g range a 16-bit sample
 * spans 4 g, so 1 g is 16384 counts and 16384 / 256 = 64. */
#define RR_RAW_PER_Q8 64

/* Which way is "right".  On an E1M-AEN803 on the E1M-EVK the BMI323 x axis
 * reads POSITIVE for a tilt to the LEFT (recorded in
 * examples/aen/aen-trace-runner/src/game/tilt.h), so the sample is negated.
 * If the skiff runs the wrong way on your board, build with +1. */
#ifndef RR_TILT_STEER_SIGN
#define RR_TILT_STEER_SIGN (-1)
#endif

/* ~0.08 g.  A board lying still must not steer, and the rest noise recorded on
 * this axis spikes up to 18 (aen-trace-runner's tilt.h), so stay above that. */
#define RR_STEER_DEAD_ZONE_Q8    20
#define RR_STEER_SMOOTH_ALPHA_Q8 38 /* ~0.15: share of each new sample the filter takes */

/* Margin below full scale that still counts as "pinned to the rail". */
#define RR_RAW_RAIL_MARGIN 8

/**
 * Is this raw sample a real measurement?  The BMI323 answers 0x8000
 * (INT16_MIN) when it has no valid sample, and the bus transfer still
 * succeeds.  Without this check that value would steer hard to one side.
 */
static inline bool rr_tilt_sample_valid(int16_t raw)
{
	return (raw > INT16_MIN + RR_RAW_RAIL_MARGIN) && (raw < INT16_MAX - RR_RAW_RAIL_MARGIN);
}

/** Raw accelerometer x to a steering value in [-256, 256]; positive steers right. */
static inline int32_t rr_tilt_steer_q8(int16_t raw_x)
{
	int32_t q8 = RR_TILT_STEER_SIGN * ((int32_t)raw_x / RR_RAW_PER_Q8);

	if (q8 > 256) {
		q8 = 256; /* 1 g (board on its side) is already full deflection */
	} else if (q8 < -256) {
		q8 = -256;
	}
	if ((q8 > -RR_STEER_DEAD_ZONE_Q8) && (q8 < RR_STEER_DEAD_ZONE_Q8)) {
		q8 = 0;
	}
	return q8;
}

/**
 * One step of a one-pole low-pass filter: move `prev` a fraction of the way to
 * `target`, so the skiff does not jitter with every noisy sample.
 *
 * Integer maths needs care at the end: once the gap is small, gap * alpha / 256
 * is 0 and the filter would stop short of the target for ever (the skiff would
 * keep creeping after the board is level again).  Jump the last bit instead.
 */
static inline int32_t rr_smooth_q8(int32_t prev, int32_t target)
{
	int32_t step = ((target - prev) * RR_STEER_SMOOTH_ALPHA_Q8) / 256;

	return (step == 0) ? target : prev + step;
}

/* --- Movement and limits --------------------------------------------------- */

/** Q8 position to the nearest whole pixel, the same on both sides of zero
 *  (right-shifting a negative number is implementation-defined in C). */
static inline int16_t rr_q8_round_to_px(int32_t q8)
{
	if (q8 >= 0) {
		return (int16_t)((q8 + 128) / 256);
	}
	return (int16_t)(-((-q8 + 128) / 256));
}

/**
 * Move the skiff by `delta_q8` and keep it on the screen.
 *
 * @param pos_q8  Skiff left edge in Q8, updated in place.  Keeping the
 *                fraction is what lets a small tilt move the skiff at all.
 * @param max_x   Largest allowed left edge (screen width minus skiff width).
 * @return        The left edge in whole pixels, in [0, max_x].
 */
static inline int16_t rr_ship_step(int32_t *pos_q8, int32_t delta_q8, int16_t max_x)
{
	*pos_q8 += delta_q8;

	int16_t x = rr_q8_round_to_px(*pos_q8);

	/* Reset the fraction at a wall too, or the skiff would "store up" movement
	 * there and stick when the player tilts back. */
	if (x < 0) {
		x       = 0;
		*pos_q8 = 0;
	} else if (x > max_x) {
		x       = max_x;
		*pos_q8 = (int32_t)max_x * 256;
	}
	return x;
}

/** Bounding-box overlap.  Sprites are compared as rectangles, not by their
 *  outline: the usual arcade shortcut, and unnoticeable at these sizes. */
static inline bool rr_aabb_overlap(int16_t  ax,
                                   int16_t  ay,
                                   uint16_t aw,
                                   uint16_t ah,
                                   int16_t  bx,
                                   int16_t  by,
                                   uint16_t bw,
                                   uint16_t bh)
{
	return (ax < bx + (int16_t)bw) && (ax + (int16_t)aw > bx) && (ay < by + (int16_t)bh) &&
	       (ay + (int16_t)ah > by);
}

/** May a falling sprite be drawn (and therefore erased) at row `y`?  Only when
 *  all of it is inside [RR_SCORE_BAR_H, game_h): the display refuses a rect
 *  that leaves the screen, and the top rows belong to the score bar alone. */
static inline bool rr_falling_visible(int16_t y, uint16_t h, uint16_t game_h)
{
	return (y >= (int16_t)RR_SCORE_BAR_H) && ((y + (int16_t)h) <= (int16_t)game_h);
}

/**
 * Width of the next piece of score bar to paint: the part of `score` (one
 * pixel per point, capped at the screen width) not yet on the glass, but never
 * more than `max_w`, the width of the green source buffer.  0 = nothing to do.
 */
static inline uint16_t
rr_score_bar_next_w(uint32_t score, uint16_t painted_px, uint16_t game_w, uint16_t max_w)
{
	uint16_t target = (score < game_w) ? (uint16_t)score : game_w;

	if (target <= painted_px) {
		return 0U;
	}

	uint16_t w = (uint16_t)(target - painted_px);

	return (w < max_w) ? w : max_w;
}

#endif /* RIFTRUNNER_LOGIC_H */

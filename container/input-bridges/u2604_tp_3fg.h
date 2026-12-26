/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_tp_3fg.h - low-latency 3-finger swipe recognizer for raw MT frames.
 *
 * The bridge feeds it the host's raw centroid frames (u2604_tp_frame). The
 * engine:
 *
 *  - promotes 2 -> 3 fingers immediately: as soon as a 3-finger baseline is
 *    present, motion beyond a tiny activation deadzone starts a SWIPE; there
 *    is no libinput 100ms finger-switch debounce, no hold timer and no 2mm
 *    slop eating the first frames of the gesture;
 *  - never emits a zero-delta UPDATE frame, so lift-off / trailing release
 *    ticks cannot dilute SwipeTracker's velocity history;
 *  - anchors END to the last real motion frame (clamped tail) so a late
 *    libinput-style finger-switch timeout cannot push END outside the 150ms
 *    velocity window; END itself carries dx=dy=0 as Clutter expects;
 *  - converts raw centroid units to GNOME touchpad gesture units derived
 *    from the logical 1600x1068 desktop (3200x2136 @ 2x) and the raw
 *    3683x2175 MT range:
 *
 *      horizontal: 400 GNOME units == 1.0 workspace progress (baseDistance
 *                  1800 logical px = 1600 + 100*2 spacing)
 *      vertical:   300 GNOME units == 1.0 overview progress
 *                  (screen_height 1068 logical px)
 *
 *    A deadzone-compression gain (default 2.5) is applied before GNOME's
 *    fixed 16-unit TouchpadSwipeGesture PENDING threshold, and the shell
 *    extension multiplies by touchpadSpeed=0.4 so net full-travel is 1:1.
 */

#ifndef U2604_TP_3FG_H
#define U2604_TP_3FG_H

#include <math.h>
#include <stdint.h>
#include <string.h>

#include "u2604_tp_proto.h"

#define U2604_TP_GNOME_BASE_W 400.0
#define U2604_TP_GNOME_BASE_H 300.0
#define U2604_TP_DEFAULT_GAIN 2.5
#define U2604_TP_DEFAULT_ACT_RAW 4.0
#define U2604_TP_DEFAULT_END_TAIL_US 12000ull

struct u2604_tp_3fg_config {
	double raw_max_x;
	double raw_max_y;
	double gain;
	double sensitivity_x;
	double sensitivity_y;
	double activation_raw;
	uint64_t end_tail_clamp_us;
};

struct u2604_tp_3fg_state {
	int active;
	int have_baseline;
	uint32_t fingers;
	uint32_t gesture_fingers;
	double accum_x;
	double accum_y;
	uint64_t last_motion_us;
	uint64_t last_frame_us;
};

struct u2604_tp_3fg_batch {
	uint32_t count;
	struct u2604_tp_event ev[2];
};

static inline void
u2604_tp_3fg_default_config(struct u2604_tp_3fg_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->raw_max_x = (double)U2604_TP_RAW_DEFAULT_MAX_X;
	cfg->raw_max_y = (double)U2604_TP_RAW_DEFAULT_MAX_Y;
	cfg->gain = U2604_TP_DEFAULT_GAIN;
	cfg->sensitivity_x = 1.0;
	cfg->sensitivity_y = 1.0;
	cfg->activation_raw = U2604_TP_DEFAULT_ACT_RAW;
	cfg->end_tail_clamp_us = U2604_TP_DEFAULT_END_TAIL_US;
}

static inline void
u2604_tp_3fg_init(struct u2604_tp_3fg_state *st)
{
	memset(st, 0, sizeof(*st));
}

static inline void
u2604_tp_3fg_clear(struct u2604_tp_3fg_state *st)
{
	memset(st, 0, sizeof(*st));
}

static inline double
u2604_tp_3fg_unit_per_raw_x(const struct u2604_tp_3fg_config *cfg)
{
	double max_x = cfg->raw_max_x > 1.0 ? cfg->raw_max_x
					    : (double)U2604_TP_RAW_DEFAULT_MAX_X;

	return U2604_TP_GNOME_BASE_W * cfg->gain * cfg->sensitivity_x /
	       max_x;
}

static inline double
u2604_tp_3fg_unit_per_raw_y(const struct u2604_tp_3fg_config *cfg)
{
	double max_y = cfg->raw_max_y > 1.0 ? cfg->raw_max_y
					    : (double)U2604_TP_RAW_DEFAULT_MAX_Y;

	return U2604_TP_GNOME_BASE_H * cfg->gain * cfg->sensitivity_y /
	       max_y;
}

static inline void
u2604_tp_3fg_emit(struct u2604_tp_3fg_batch *b, uint32_t phase,
		  uint32_t fingers, uint64_t time_us,
		  double dx, double dy)
{
	struct u2604_tp_event *ev;

	if (b->count >= 2)
		return;
	ev = &b->ev[b->count++];
	memset(ev, 0, sizeof(*ev));
	ev->magic = U2604_TP_MAGIC;
	ev->type = TP_EV_SWIPE;
	ev->time_us = time_us;
	ev->code = phase;
	ev->value = fingers;
	ev->dx = dx;
	ev->dy = dy;
	ev->dx_unaccel = dx;
	ev->dy_unaccel = dy;
}

/*
 * Feed one host raw frame. Returns the number of TP_EV_SWIPE events placed in
 * batch (0, 1 or 2).
 */
static inline uint32_t
u2604_tp_3fg_feed(struct u2604_tp_3fg_state *st,
		  const struct u2604_tp_3fg_config *cfg,
		  const struct u2604_tp_frame *frame,
		  struct u2604_tp_3fg_batch *batch)
{
	uint32_t fingers = frame->fingers;
	uint64_t t = frame->time_us;

	batch->count = 0;

	if (t == 0)
		t = st->last_frame_us;
	st->last_frame_us = t;

	if (fingers < 3) {
		if (st->active) {
			uint64_t end_t = t;
			uint32_t phase = (frame->flags & U2604_TP_FRAME_SYN_DROPPED)
						 ? TP_PHASE_CANCEL
						 : TP_PHASE_END;

			if (st->last_motion_us != 0 && end_t > st->last_motion_us) {
				uint64_t tail_max = cfg->end_tail_clamp_us;
				if (tail_max == 0)
					tail_max = U2604_TP_DEFAULT_END_TAIL_US;
				/*
				 * A late finger-switch timeout must not push END
				 * out of SwipeTracker's 150ms velocity window.
				 */
				if (end_t > st->last_motion_us + tail_max)
					end_t = st->last_motion_us + tail_max;
			}
			if (st->last_motion_us != 0 && end_t < st->last_motion_us)
				end_t = st->last_motion_us;
			u2604_tp_3fg_emit(batch, phase, st->gesture_fingers,
					  end_t, 0.0, 0.0);
			st->active = 0;
		}
		st->fingers = fingers;
		st->have_baseline = 0;
		st->accum_x = 0.0;
		st->accum_y = 0.0;
		return batch->count;
	}

	if ((frame->flags & U2604_TP_FRAME_COUNT_CHANGED) ||
	    !st->have_baseline || fingers != st->fingers) {
		if (st->active && (frame->flags & U2604_TP_FRAME_SYN_DROPPED)) {
			u2604_tp_3fg_emit(batch, TP_PHASE_CANCEL,
					  st->gesture_fingers, t, 0.0, 0.0);
			st->active = 0;
		}
		/*
		 * Baseline reset without a jump: ignore any delta carried by
		 * the transition frame and start accumulating after it.
		 */
		st->fingers = fingers;
		st->have_baseline = 1;
		st->accum_x = 0.0;
		st->accum_y = 0.0;
		return batch->count;
	}

	st->fingers = fingers;

	if (!st->active) {
		double mag;

		st->accum_x += frame->dx;
		st->accum_y += frame->dy;
		mag = hypot(st->accum_x, st->accum_y);
		if (mag < cfg->activation_raw || (frame->dx == 0.0 &&
						   frame->dy == 0.0))
			return 0;

		st->active = 1;
		st->gesture_fingers = 3;
		st->last_motion_us = t;

		u2604_tp_3fg_emit(batch, TP_PHASE_BEGIN, 3, t, 0.0, 0.0);
		u2604_tp_3fg_emit(batch, TP_PHASE_UPDATE, 3, t,
				  st->accum_x * u2604_tp_3fg_unit_per_raw_x(cfg),
				  st->accum_y * u2604_tp_3fg_unit_per_raw_y(cfg));
		st->accum_x = 0.0;
		st->accum_y = 0.0;
		return batch->count;
	}

	/* Never emit a zero-delta UPDATE (lift tail / stationary tick). */
	if (frame->dx == 0.0 && frame->dy == 0.0)
		return 0;

	st->last_motion_us = t;
	u2604_tp_3fg_emit(batch, TP_PHASE_UPDATE, 3, t,
			  frame->dx * u2604_tp_3fg_unit_per_raw_x(cfg),
			  frame->dy * u2604_tp_3fg_unit_per_raw_y(cfg));
	return batch->count;
}

#endif /* U2604_TP_3FG_H */

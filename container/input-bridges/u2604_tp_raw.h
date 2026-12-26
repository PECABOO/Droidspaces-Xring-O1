/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_tp_raw.h - raw evdev MT touchpad parser shared by the host grab
 * daemon and the offline synthetic-gesture tests.
 *
 * Design goals (3-finger audit):
 *  - Track every ABS_MT_SLOT via ABS_MT_TRACKING_ID instead of assuming slot 0.
 *  - Emit the centroid (average of all active slots) delta, not a single slot
 *    delta: staggered 2->3 finger landing and unequal finger speeds then move
 *    the gesture by the logical hand centre.
 *  - Whenever the active finger set changes (count change, a slot begins or
 *    ends, SYN_DROPPED), reset the baseline: the transition frame carries
 *    dx=dy=0 and U2604_TP_FRAME_COUNT_CHANGED, so the new centroid never
 *    produces a jump.
 *  - Preserve the evdev event timestamp (CLOCK_MONOTONIC) per SYN_REPORT so
 *    coalesced reads still carry distinct frame times to the bridge.
 */

#ifndef U2604_TP_RAW_H
#define U2604_TP_RAW_H

#include <linux/input.h>
#include <stdint.h>
#include <string.h>

#include "u2604_tp_proto.h"

#define U2604_TP_RAW_MAX_SLOTS 10

struct u2604_tp_raw_slot {
	int active;
	int x;
	int y;
	int tracking_id;
};

struct u2604_tp_raw_state {
	struct u2604_tp_raw_slot slots[U2604_TP_RAW_MAX_SLOTS];
	int cur_slot;
	int have_prev;
	int prev_fingers;
	double prev_cx;
	double prev_cy;
	int set_dirty;
	int syn_dropped;
	uint32_t seq;
	uint64_t pending_time_us;
	int have_pending_time;
};

static inline void
u2604_tp_raw_init(struct u2604_tp_raw_state *st)
{
	memset(st, 0, sizeof(*st));
}

static inline uint64_t
u2604_tp_raw_event_time_us(const struct input_event *ev)
{
	int64_t sec = (int64_t)ev->time.tv_sec;
	int64_t usec = (int64_t)ev->time.tv_usec;

	if (sec <= 0 && usec <= 0)
		return 0;
	if (usec < 0 || usec >= 1000000)
		return 0;
	return (uint64_t)sec * 1000000ull + (uint64_t)usec;
}

static inline int
u2604_tp_raw_fingers(const struct u2604_tp_raw_state *st)
{
	int i, n = 0;

	for (i = 0; i < U2604_TP_RAW_MAX_SLOTS; i++) {
		if (st->slots[i].active)
			n++;
	}
	return n;
}

static inline void
u2604_tp_raw_centroid(const struct u2604_tp_raw_state *st, int *fingers_out,
		      double *cx_out, double *cy_out)
{
	int i, n = 0;
	double sx = 0.0, sy = 0.0;

	for (i = 0; i < U2604_TP_RAW_MAX_SLOTS; i++) {
		if (!st->slots[i].active)
			continue;
		n++;
		sx += (double)st->slots[i].x;
		sy += (double)st->slots[i].y;
	}
	*fingers_out = n;
	if (n > 0) {
		*cx_out = sx / (double)n;
		*cy_out = sy / (double)n;
	} else {
		*cx_out = 0.0;
		*cy_out = 0.0;
	}
}

/*
 * Feed one evdev event. Returns 1 and fills *out when a SYN_REPORT frame is
 * complete, 0 otherwise.
 */
static inline int
u2604_tp_raw_feed(struct u2604_tp_raw_state *st, const struct input_event *ev,
		  struct u2604_tp_frame *out)
{
	uint64_t t = u2604_tp_raw_event_time_us(ev);
	int slot;

	if (t != 0) {
		st->pending_time_us = t;
		st->have_pending_time = 1;
	}

	if (ev->type == EV_SYN && ev->code == SYN_DROPPED) {
		int i;

		for (i = 0; i < U2604_TP_RAW_MAX_SLOTS; i++)
			st->slots[i].active = 0;
		st->have_prev = 0;
		st->prev_fingers = 0;
		st->set_dirty = 1;
		st->syn_dropped = 1;
		return 0;
	}

	if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
		int fingers;
		double cx, cy;
		uint32_t flags = 0;

		u2604_tp_raw_centroid(st, &fingers, &cx, &cy);
		memset(out, 0, sizeof(*out));
		out->type = U2604_GRAB_MSG_TP_FRAME;
		out->fingers = (uint32_t)fingers;
		out->seq = ++st->seq;
		out->time_us = st->have_pending_time
				       ? st->pending_time_us
				       : 0;
		/* Do not carry the previous frame's timestamp forward. */
		st->have_pending_time = 0;
		st->pending_time_us = 0;

		if (fingers == 0) {
			if (st->prev_fingers > 0 || st->set_dirty)
				flags |= U2604_TP_FRAME_COUNT_CHANGED;
			if (st->prev_fingers >= 3)
				flags |= U2604_TP_FRAME_LIFT_TAIL;
			st->have_prev = 0;
			st->prev_fingers = 0;
			st->set_dirty = 0;
			st->syn_dropped = 0;
			out->flags = flags;
			return 1;
		}

		if (!st->have_prev || fingers != st->prev_fingers ||
		    st->set_dirty) {
			flags |= U2604_TP_FRAME_COUNT_CHANGED;
			if (st->syn_dropped)
				flags |= U2604_TP_FRAME_SYN_DROPPED;
			if (st->prev_fingers >= 3 && fingers < 3)
				flags |= U2604_TP_FRAME_LIFT_TAIL;
			/* Baseline reset: transition frame has zero delta. */
			out->dx = 0.0;
			out->dy = 0.0;
			st->have_prev = 1;
			st->prev_fingers = fingers;
			st->prev_cx = cx;
			st->prev_cy = cy;
			st->set_dirty = 0;
			st->syn_dropped = 0;
		} else {
			out->dx = cx - st->prev_cx;
			out->dy = cy - st->prev_cy;
			st->prev_cx = cx;
			st->prev_cy = cy;
		}

		out->flags |= flags;
		out->centroid_x = cx;
		out->centroid_y = cy;
		/* Advance prev_fingers even on the reset branch already set. */
		st->prev_fingers = fingers;
		return 1;
	}

	slot = st->cur_slot;
	if (slot < 0 || slot >= U2604_TP_RAW_MAX_SLOTS)
		slot = 0;

	if (ev->type == EV_ABS) {
		switch (ev->code) {
		case ABS_MT_SLOT:
			if (ev->value >= 0 &&
			    ev->value < U2604_TP_RAW_MAX_SLOTS)
				st->cur_slot = ev->value;
			break;
		case ABS_MT_TRACKING_ID: {
			int was = st->slots[slot].active;

			if (ev->value < 0) {
				st->slots[slot].active = 0;
				st->slots[slot].tracking_id = -1;
			} else {
				st->slots[slot].active = 1;
				st->slots[slot].tracking_id = ev->value;
			}
			if (was != st->slots[slot].active)
				st->set_dirty = 1;
			break;
		}
		case ABS_MT_POSITION_X:
			st->slots[slot].x = ev->value;
			break;
		case ABS_MT_POSITION_Y:
			st->slots[slot].y = ev->value;
			break;
		default:
			break;
		}
	}
	return 0;
}

#endif /* U2604_TP_RAW_H */

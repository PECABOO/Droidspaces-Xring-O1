/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_tp_xlate.h - pure libinput -> mutter protocol translation helpers.
 *
 * Shared by the container bridge and the offline synthetic-evdev tests so
 * the exact wire packets produced for 1-finger pointer motion, clicks/taps,
 * 2-finger scroll and gesture suppression are covered without needing a
 * physical touchpad or a privileged uinput device.
 */

#ifndef U2604_TP_XLATE_H
#define U2604_TP_XLATE_H

#include <stdint.h>
#include <string.h>

#include "u2604_tp_proto.h"

static inline void
u2604_tp_event_base(struct u2604_tp_event *out, uint32_t type,
		    uint64_t time_us)
{
	memset(out, 0, sizeof(*out));
	out->magic = U2604_TP_MAGIC;
	out->type = type;
	out->time_us = time_us;
}

static inline void
u2604_tp_xlate_motion(struct u2604_tp_event *out, uint64_t time_us,
		      double dx, double dy, double dx_unaccel,
		      double dy_unaccel)
{
	u2604_tp_event_base(out, TP_EV_MOTION, time_us);
	out->dx = dx;
	out->dy = dy;
	out->dx_unaccel = dx_unaccel;
	out->dy_unaccel = dy_unaccel;
}

static inline void
u2604_tp_xlate_button(struct u2604_tp_event *out, uint64_t time_us,
		      uint32_t code, int pressed)
{
	u2604_tp_event_base(out, TP_EV_BUTTON, time_us);
	out->code = code;
	out->value = pressed ? 1u : 0u;
}

/*
 * Drop stale libinput finger-scroll frames while the raw MT path owns a
 * 3+ finger gesture (libinput's 100ms finger-switch debounce can still emit
 * them during a 3-finger workspace swipe).
 */
static inline int
u2604_tp_scroll_suppressed(int raw_ok, int prev_fingers, int gesture_active)
{
	return raw_ok && (prev_fingers >= 3 || gesture_active);
}

static inline void
u2604_tp_xlate_scroll_finger(struct u2604_tp_event *out, uint64_t time_us,
			     int has_h, double h, int has_v, double v)
{
	u2604_tp_event_base(out, TP_EV_SCROLL_FINGER, time_us);
	if (has_h) {
		out->dx = h;
		if (h == 0.0)
			out->value |= U2604_TP_SCROLL_HORIZ_FINISH;
	}
	if (has_v) {
		out->dy = v;
		if (v == 0.0)
			out->value |= U2604_TP_SCROLL_VERT_FINISH;
	}
}

static inline uint32_t
u2604_tp_gesture_phase(uint32_t phase, int cancelled)
{
	if (phase == TP_PHASE_END && cancelled)
		return TP_PHASE_CANCEL;
	return phase;
}

#endif /* U2604_TP_XLATE_H */

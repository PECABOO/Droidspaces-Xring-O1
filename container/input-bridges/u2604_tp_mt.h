/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * u2604_tp_mt.h - non-destructive MT slot sampler for the container bridge.
 *
 * Why EVIOCGMTSLOTS instead of reading the grabbed evdev fd:
 * the host passes the EVIOCGRAB'd fd to the container via SCM_RIGHTS. That is
 * the SAME open file description (struct file / evdev_client) libinput reads.
 * Reading it from another thread/fd would split and steal events from
 * libinput; polling it without reading overflows the client queue. The
 * EVIOCGMTSLOTS ioctl, however, reads the kernel's current ABS_MT slot table
 * without touching the evdev event queue. The bridge therefore samples all
 * slots when libinput's fd wakes for a raw input frame (event-driven, zero
 * extra wakeups at idle), builds a proper all-slot centroid delta, and resets
 * the baseline on every finger-set change so staggered 2->3 landing or
 * lift-off never produces a jump.
 */

#ifndef U2604_TP_MT_H
#define U2604_TP_MT_H

#include <linux/input.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>

#include "u2604_tp_proto.h"

#define U2604_TP_MT_MAX_SLOTS 64

struct u2604_tp_mt_snapshot {
	int num_slots;
	int ids[U2604_TP_MT_MAX_SLOTS];
	int xs[U2604_TP_MT_MAX_SLOTS];
	int ys[U2604_TP_MT_MAX_SLOTS];
};

struct u2604_tp_mt_state {
	int num_slots;
	int have_prev;
	int prev_fingers;
	int prev_ids[U2604_TP_MT_MAX_SLOTS];
	double prev_cx;
	double prev_cy;
	uint32_t seq;
};

static inline void
u2604_tp_mt_init(struct u2604_tp_mt_state *st, int num_slots)
{
	memset(st, 0, sizeof(*st));
	if (num_slots < 1)
		num_slots = 1;
	if (num_slots > U2604_TP_MT_MAX_SLOTS)
		num_slots = U2604_TP_MT_MAX_SLOTS;
	st->num_slots = num_slots;
}

/*
 * Query one ABS_MT code for all slots through EVIOCGMTSLOTS. Returns 0 on
 * success, -1 on error.
 */
static inline int
u2604_tp_mt_query_slots(int fd, uint32_t code, int *values, int num_slots)
{
	struct {
		uint32_t code;
		int32_t values[U2604_TP_MT_MAX_SLOTS];
	} req;
	int n = num_slots;
	int i;

	if (n < 1)
		return -1;
	if (n > U2604_TP_MT_MAX_SLOTS)
		n = U2604_TP_MT_MAX_SLOTS;
	memset(&req, 0, sizeof(req));
	req.code = code;
	if (ioctl(fd, EVIOCGMTSLOTS((unsigned int)((n + 1) * sizeof(int32_t))),
		  &req) < 0)
		return -1;
	for (i = 0; i < n; i++)
		values[i] = req.values[i];
	return 0;
}

/*
 * Non-destructive finger count from the kernel key bitmap
 * (BTN_TOOL_FINGER/DOUBLETAP/TRIPLETAP/QUADTAP/QUINTTAP). Returns -1 if the
 * ioctl is unavailable, 0 if no touch is active.
 */
static inline int
u2604_tp_mt_key_fingers(int fd)
{
	unsigned long keys[(KEY_MAX / (8 * sizeof(unsigned long))) + 2];
	int any_touch, tool = 0;

#define MT_KEY_BIT(code) \
	(((keys[(code) / (8 * sizeof(unsigned long))] >> \
	   ((code) % (8 * sizeof(unsigned long)))) & 1UL) != 0)
	memset(keys, 0, sizeof(keys));
	if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0)
		return -1;
	any_touch = MT_KEY_BIT(BTN_TOUCH);
	if (MT_KEY_BIT(BTN_TOOL_QUINTTAP))
		tool = 5;
	else if (MT_KEY_BIT(BTN_TOOL_QUADTAP))
		tool = 4;
	else if (MT_KEY_BIT(BTN_TOOL_TRIPLETAP))
		tool = 3;
	else if (MT_KEY_BIT(BTN_TOOL_DOUBLETAP))
		tool = 2;
	else if (MT_KEY_BIT(BTN_TOOL_FINGER))
		tool = 1;
#undef MT_KEY_BIT
	if (!any_touch && tool == 0)
		return 0;
	return tool > 0 ? tool : 1;
}

/* Sample the kernel slot table into a snapshot. Returns 0 on success. */
static inline int
u2604_tp_mt_read_ioctl(int fd, struct u2604_tp_mt_snapshot *snap, int num_slots)
{
	int i, key_count;

	if (num_slots < 1)
		return -1;
	if (num_slots > U2604_TP_MT_MAX_SLOTS)
		num_slots = U2604_TP_MT_MAX_SLOTS;
	memset(snap, 0, sizeof(*snap));
	snap->num_slots = num_slots;
	if (u2604_tp_mt_query_slots(fd, ABS_MT_TRACKING_ID, snap->ids,
				    num_slots) < 0)
		return -1;
	if (u2604_tp_mt_query_slots(fd, ABS_MT_POSITION_X, snap->xs,
				    num_slots) < 0)
		return -1;
	if (u2604_tp_mt_query_slots(fd, ABS_MT_POSITION_Y, snap->ys,
				    num_slots) < 0)
		return -1;
	/*
	 * Guard against zero-initialised unused slots on devices whose driver
	 * has not yet written ABS_MT_TRACKING_ID=-1 into them: when the key
	 * bitmap says no touch is active, ignore the slot table completely.
	 * Also drop id==0 / x==0 / y==0 ghost slots while a touch is active.
	 */
	key_count = u2604_tp_mt_key_fingers(fd);
	if (key_count == 0) {
		for (i = 0; i < num_slots; i++) {
			snap->ids[i] = -1;
			snap->xs[i] = 0;
			snap->ys[i] = 0;
		}
		return 0;
	}
	for (i = 0; i < num_slots; i++) {
		if (snap->ids[i] < 0 ||
		    (snap->ids[i] == 0 && snap->xs[i] == 0 &&
		     snap->ys[i] == 0)) {
			snap->ids[i] = -1;
			snap->xs[i] = 0;
			snap->ys[i] = 0;
		}
	}
	return 0;
}

/*
 * Convert a slot snapshot to a raw centroid frame. `time_us` is the
 * CLOCK_MONOTONIC observation time of this sample.
 */
static inline void
u2604_tp_mt_sample(struct u2604_tp_mt_state *st,
		   const struct u2604_tp_mt_snapshot *snap,
		   uint64_t time_us, struct u2604_tp_frame *out)
{
	int i;
	int n = snap->num_slots;
	int fingers = 0;
	int changed = 0;
	double sx = 0.0, sy = 0.0;
	double cx, cy;

	if (n < 1)
		n = 1;
	if (n > U2604_TP_MT_MAX_SLOTS)
		n = U2604_TP_MT_MAX_SLOTS;
	if (st->num_slots != n) {
		u2604_tp_mt_init(st, n);
		changed = 1;
	}

	for (i = 0; i < n; i++) {
		int active = snap->ids[i] >= 0;

		if (active) {
			fingers++;
			sx += (double)snap->xs[i];
			sy += (double)snap->ys[i];
		}
		if (!st->have_prev || st->prev_ids[i] != snap->ids[i])
			changed = 1;
	}
	if (fingers > 0) {
		cx = sx / (double)fingers;
		cy = sy / (double)fingers;
	} else {
		cx = 0.0;
		cy = 0.0;
	}

	memset(out, 0, sizeof(*out));
	out->type = U2604_GRAB_MSG_TP_FRAME;
	out->fingers = (uint32_t)fingers;
	out->seq = ++st->seq;
	out->time_us = time_us;

	if (!st->have_prev || changed || fingers != st->prev_fingers) {
		out->flags |= U2604_TP_FRAME_COUNT_CHANGED;
		if (st->prev_fingers >= 3 && fingers < 3)
			out->flags |= U2604_TP_FRAME_LIFT_TAIL;
		out->dx = 0.0;
		out->dy = 0.0;
		st->have_prev = 1;
		st->prev_fingers = fingers;
		st->prev_cx = cx;
		st->prev_cy = cy;
		for (i = 0; i < n; i++)
			st->prev_ids[i] = snap->ids[i];
	} else {
		out->dx = cx - st->prev_cx;
		out->dy = cy - st->prev_cy;
		st->prev_cx = cx;
		st->prev_cy = cy;
	}
	out->centroid_x = cx;
	out->centroid_y = cy;
	/* Keep prev_ids in sync even when there was no change. */
	for (i = 0; i < n; i++)
		st->prev_ids[i] = snap->ids[i];
	st->prev_fingers = fingers;
}

#endif /* U2604_TP_MT_H */

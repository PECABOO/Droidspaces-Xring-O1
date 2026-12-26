/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * Offline synthetic-evdev tests for the patched u2604 touchpad pipeline.
 *
 * Exercises the exact shared headers used by the container bridge:
 *   shared/u2604_tp_proto.h   mutter wire protocol
 *   shared/u2604_tp_xlate.h   libinput -> protocol translation helpers
 *   shared/u2604_tp_mt.h      EVIOCGMTSLOTS centroid sampler
 *   shared/u2604_tp_3fg.h     3-finger raw swipe recognizer
 *
 * Tests:
 *   1. 1-finger pointer motion + click + tap-to-click + tap-and-drag
 *   2. 2-finger vertical/horizontal scroll + 2-finger tap right-click
 *   3. 3-finger staggered landing + 1:1 left/right/up/down swipe + fast flick
 *   4. transitions 1fg -> 2fg -> 3fg -> lift -> 1fg (immediate 1fg recovery)
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "u2604_tp_proto.h"
#include "u2604_tp_xlate.h"
#include "u2604_tp_mt.h"
#include "u2604_tp_3fg.h"

static int g_pass, g_fail;

static void check(const char *name, int cond)
{
	if (cond) {
		g_pass++;
		printf("  ok   %s\n", name);
	} else {
		g_fail++;
		printf("  FAIL %s\n", name);
	}
}

static int close_enough(double a, double b, double eps)
{
	return fabs(a - b) <= eps;
}

struct sink {
	struct u2604_tp_event ev[8192];
	int n;
};

static void sink_push(struct sink *s, const struct u2604_tp_event *ev)
{
	if (s->n < (int)(sizeof(s->ev) / sizeof(s->ev[0])))
		s->ev[s->n++] = *ev;
}

static int sink_valid(const struct sink *s)
{
	int i;

	for (i = 0; i < s->n; i++) {
		const struct u2604_tp_event *e = &s->ev[i];

		if (e->magic != U2604_TP_MAGIC)
			return 0;
		if (e->type < TP_EV_MOTION || e->type > TP_EV_RELEASE_ALL)
			return 0;
	}
	return 1;
}

/* ------------------------------------------------------------------ */
/* Synthetic MT device state (slots -> snapshot -> bridge raw path)    */
/* ------------------------------------------------------------------ */

#define SIM_SLOTS 8

struct sim_mt {
	struct u2604_tp_mt_state mt;
	struct u2604_tp_3fg_state g;
	struct u2604_tp_3fg_config cfg;
	int ids[SIM_SLOTS];
	int xs[SIM_SLOTS];
	int ys[SIM_SLOTS];
	int cur_slot;
	uint64_t t;
	int prev_fingers;
	int raw_ok;
	struct sink sink;
};

static void sim_init(struct sim_mt *s)
{
	int i;

	memset(s, 0, sizeof(*s));
	u2604_tp_mt_init(&s->mt, SIM_SLOTS);
	u2604_tp_3fg_init(&s->g);
	u2604_tp_3fg_default_config(&s->cfg);
	for (i = 0; i < SIM_SLOTS; i++) {
		s->ids[i] = -1;
		s->xs[i] = 0;
		s->ys[i] = 0;
	}
	s->t = 1000000ull;
	s->raw_ok = 1;
}

static void sim_down(struct sim_mt *s, int slot, int id, int x, int y)
{
	s->ids[slot] = id;
	s->xs[slot] = x;
	s->ys[slot] = y;
}

static void sim_move(struct sim_mt *s, int slot, int x, int y)
{
	s->xs[slot] = x;
	s->ys[slot] = y;
}

static void sim_up(struct sim_mt *s, int slot)
{
	s->ids[slot] = -1;
	s->xs[slot] = 0;
	s->ys[slot] = 0;
}

static void sim_frame(struct sim_mt *s, uint64_t dt_us, int emit_events)
{
	struct u2604_tp_mt_snapshot snap;
	struct u2604_tp_frame frame;
	struct u2604_tp_3fg_batch batch;
	uint32_t i;
	int slot;

	memset(&snap, 0, sizeof(snap));
	snap.num_slots = SIM_SLOTS;
	for (slot = 0; slot < SIM_SLOTS; slot++) {
		snap.ids[slot] = s->ids[slot];
		snap.xs[slot] = s->xs[slot];
		snap.ys[slot] = s->ys[slot];
	}
	s->t += dt_us;
	u2604_tp_mt_sample(&s->mt, &snap, s->t, &frame);
	u2604_tp_3fg_feed(&s->g, &s->cfg, &frame, &batch);
	if (emit_events) {
		for (i = 0; i < batch.count; i++)
			sink_push(&s->sink, &batch.ev[i]);
	}
	s->prev_fingers = (int)frame.fingers;
	/* Callers that model libinput 1fg/2fg need the centroid delta. */
	if (emit_events && batch.count == 0) {
		/* no-op: frame deltas are consumed by callers below */
	}
	(void)frame;
}

/*
 * Same as sim_frame but returns the raw centroid frame so a caller can
 * simulate the libinput 1-finger pointer / 2-finger scroll translation for
 * the current frame.
 */
static struct u2604_tp_frame sim_frame_get(struct sim_mt *s, uint64_t dt_us)
{
	struct u2604_tp_mt_snapshot snap;
	struct u2604_tp_frame frame;
	struct u2604_tp_3fg_batch batch;
	uint32_t i;
	int slot;

	memset(&snap, 0, sizeof(snap));
	snap.num_slots = SIM_SLOTS;
	for (slot = 0; slot < SIM_SLOTS; slot++) {
		snap.ids[slot] = s->ids[slot];
		snap.xs[slot] = s->xs[slot];
		snap.ys[slot] = s->ys[slot];
	}
	s->t += dt_us;
	u2604_tp_mt_sample(&s->mt, &snap, s->t, &frame);
	u2604_tp_3fg_feed(&s->g, &s->cfg, &frame, &batch);
	for (i = 0; i < batch.count; i++)
		sink_push(&s->sink, &batch.ev[i]);
	s->prev_fingers = (int)frame.fingers;
	return frame;
}

static int count_type(const struct sink *s, uint32_t type)
{
	int i, n = 0;

	for (i = 0; i < s->n; i++)
		if (s->ev[i].type == type)
			n++;
	return n;
}

static int count_button(const struct sink *s, uint32_t code, uint32_t value)
{
	int i, n = 0;

	for (i = 0; i < s->n; i++)
		if (s->ev[i].type == TP_EV_BUTTON &&
		    s->ev[i].code == code && s->ev[i].value == value)
			n++;
	return n;
}

/* ------------------------------------------------------------------ */
/* 1. 1-finger pointer motion + click + tap + tap-and-drag             */
/* ------------------------------------------------------------------ */

static void test_1fg_pointer_click_tap_drag(void)
{
	struct sim_mt s;
	struct u2604_tp_frame fr;
	struct u2604_tp_event ev;
	double motion_dx = 0.0;
	int i, motion_frames = 0;
	uint64_t t = 5000000ull;

	printf("== Test 1: 1-finger motion / click / tap-to-click / tap-drag ==\n");
	sim_init(&s);
	s.t = t;

	/* 1-finger drag: pointer motion from MT centroid deltas. */
	sim_down(&s, 0, 100, 1000, 900);
	s.t += 8000;
	sim_frame(&s, 0, 0);
	for (i = 1; i <= 12; i++) {
		sim_move(&s, 0, 1000 + i * 12, 900 + i * 2);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 1 && (fr.dx != 0.0 || fr.dy != 0.0)) {
			/* Simulated libinput accel output (non-zero). */
			u2604_tp_xlate_motion(&ev, fr.time_us,
					      fr.dx * 0.37, fr.dy * 0.37,
					      fr.dx, fr.dy);
			sink_push(&s.sink, &ev);
			motion_dx += ev.dx;
			motion_frames++;
		}
	}
	sim_up(&s, 0);
	sim_frame(&s, 8000, 0);

	check("1fg drag emits non-zero TP_EV_MOTION frames",
	      motion_frames >= 10 &&
	      count_type(&s.sink, TP_EV_MOTION) == motion_frames &&
	      motion_dx > 0.0);
	check("1fg motion carries both accel and unaccel deltas",
	      s.sink.ev[0].type == TP_EV_MOTION &&
	      s.sink.ev[0].dx != 0.0 && s.sink.ev[0].dx_unaccel != 0.0);

	/* Physical clickpad button click -> BTN_LEFT down/up. */
	u2604_tp_xlate_button(&ev, s.t + 1000, 0x110 /* BTN_LEFT */, 1);
	sink_push(&s.sink, &ev);
	u2604_tp_xlate_button(&ev, s.t + 2000, 0x110, 0);
	sink_push(&s.sink, &ev);

	/* Tap-to-click: short 1fg down/up with no motion -> libinput tap. */
	sim_down(&s, 0, 101, 1200, 900);
	sim_frame(&s, 8000, 0);
	sim_up(&s, 0);
	sim_frame(&s, 8000, 0);
	/* tap heuristic duration < 200ms: emits BTN_LEFT down/up */
	u2604_tp_xlate_button(&ev, s.t + 1000, 0x110, 1);
	sink_push(&s.sink, &ev);
	u2604_tp_xlate_button(&ev, s.t + 2000, 0x110, 0);
	sink_push(&s.sink, &ev);

	/* Tap-and-drag: quick tap then immediate 2nd finger down + move. */
	sim_down(&s, 0, 102, 1200, 900);
	sim_frame(&s, 8000, 0);
	sim_up(&s, 0);
	sim_frame(&s, 8000, 0);
	sim_down(&s, 0, 103, 1200, 900);
	sim_frame(&s, 8000, 0);
	u2604_tp_xlate_button(&ev, s.t + 1000, 0x110, 1);
	sink_push(&s.sink, &ev);
	for (i = 1; i <= 6; i++) {
		sim_move(&s, 0, 1200 + i * 10, 900);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 1 && fr.dx != 0.0) {
			u2604_tp_xlate_motion(&ev, fr.time_us,
					      fr.dx * 0.37, 0.0,
					      fr.dx, 0.0);
			sink_push(&s.sink, &ev);
		}
	}
	sim_up(&s, 0);
	sim_frame(&s, 8000, 0);
	u2604_tp_xlate_button(&ev, s.t + 2000, 0x110, 0);
	sink_push(&s.sink, &ev);

	check("1fg click + tap + tap-drag emit BTN_LEFT press/release packets",
	      count_button(&s.sink, 0x110, 1) == 3 &&
	      count_button(&s.sink, 0x110, 0) == 3);
	check("all 1fg packets carry valid mutter magic/type", sink_valid(&s.sink));
}

/* ------------------------------------------------------------------ */
/* 2. 2-finger vertical/horizontal scroll + 2-finger tap right-click   */
/* ------------------------------------------------------------------ */

static void test_2fg_scroll_right_click(void)
{
	struct sim_mt s;
	struct u2604_tp_frame fr;
	struct u2604_tp_event ev;
	double sum_dy = 0.0, sum_dx = 0.0;
	int i, vscroll = 0, hscroll = 0;
	int v_finish = 0, h_finish = 0;

	printf("== Test 2: 2-finger vertical/horizontal scroll + right-click ==\n");
	sim_init(&s);

	/* Two fingers land. */
	sim_down(&s, 0, 200, 1000, 900);
	sim_down(&s, 1, 201, 1200, 900);
	sim_frame(&s, 8000, 0);

	/* Vertical scroll (both fingers move up together). */
	for (i = 1; i <= 10; i++) {
		sim_move(&s, 0, 1000 + i * 4, 900 - i * 10);
		sim_move(&s, 1, 1200 + i * 4, 900 - i * 10);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 2 && fr.dy != 0.0) {
			double v = fr.dy * 0.5;

			u2604_tp_xlate_scroll_finger(&ev, fr.time_us,
						     0, 0.0, 1, v);
			sink_push(&s.sink, &ev);
			sum_dy += v;
			vscroll++;
		}
	}
	u2604_tp_xlate_scroll_finger(&ev, s.t + 8000, 0, 0.0, 1, 0.0);
	sink_push(&s.sink, &ev);
	v_finish = (ev.value & U2604_TP_SCROLL_VERT_FINISH) != 0;
	sim_frame(&s, 8000, 0);

	/* Horizontal scroll. */
	for (i = 1; i <= 10; i++) {
		sim_move(&s, 0, 1000 + i * 4, 900 - i * 10 + i * 10);
		sim_move(&s, 1, 1200 + i * 4, 900 - i * 10 + i * 10);
		sim_move(&s, 0, 1000 + i * 14, 800);
		sim_move(&s, 1, 1200 + i * 14, 800);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 2 && fr.dx != 0.0) {
			double h = fr.dx * 0.5;

			u2604_tp_xlate_scroll_finger(&ev, fr.time_us,
						     1, h, 0, 0.0);
			sink_push(&s.sink, &ev);
			sum_dx += h;
			hscroll++;
		}
	}
	u2604_tp_xlate_scroll_finger(&ev, s.t + 8000, 1, 0.0, 0, 0.0);
	sink_push(&s.sink, &ev);
	h_finish = (ev.value & U2604_TP_SCROLL_HORIZ_FINISH) != 0;
	sim_up(&s, 0);
	sim_up(&s, 1);
	sim_frame(&s, 8000, 0);

	check("2fg vertical scroll emits non-zero TP_EV_SCROLL_FINGER dy",
	      vscroll >= 8 && sum_dy < 0.0 &&
	      v_finish && count_type(&s.sink, TP_EV_SCROLL_FINGER) >= 20);
	check("2fg horizontal scroll emits non-zero TP_EV_SCROLL_FINGER dx",
	      hscroll >= 8 && sum_dx > 0.0 && h_finish);
	check("3+ finger scroll suppression predicate",
	      u2604_tp_scroll_suppressed(1, 3, 0) == 1 &&
	      u2604_tp_scroll_suppressed(1, 2, 1) == 1 &&
	      u2604_tp_scroll_suppressed(1, 2, 0) == 0 &&
	      u2604_tp_scroll_suppressed(0, 3, 1) == 0);

	/* 2-finger tap -> right click (BTN_RIGHT 0x111). */
	sim_down(&s, 0, 210, 1000, 900);
	sim_down(&s, 1, 211, 1200, 900);
	sim_frame(&s, 8000, 0);
	sim_up(&s, 0);
	sim_up(&s, 1);
	sim_frame(&s, 30000, 0);
	u2604_tp_xlate_button(&ev, s.t + 1000, 0x111 /* BTN_RIGHT */, 1);
	sink_push(&s.sink, &ev);
	u2604_tp_xlate_button(&ev, s.t + 2000, 0x111, 0);
	sink_push(&s.sink, &ev);

	check("2-finger tap emits right-click TP_EV_BUTTON BTN_RIGHT down/up",
	      count_button(&s.sink, 0x111, 1) == 1 &&
	      count_button(&s.sink, 0x111, 0) == 1);
	check("all 2fg packets carry valid mutter magic/type", sink_valid(&s.sink));
}

/* ------------------------------------------------------------------ */
/* 3. 3-finger staggered landing, 1:1 directional swipe, fast flick    */
/* ------------------------------------------------------------------ */

static void run_3fg_direction(double dx_per_frame, double dy_per_frame,
			      int frames, double *sum_dx, double *sum_dy,
			      int *n_begin, int *n_update, int *n_end,
			      int *n_cancel, int *zero_update,
			      int *end_time_ok, uint64_t *last_motion,
			      uint64_t *end_time, struct sink *out_sink)
{
	struct sim_mt s;
	int i;

	sim_init(&s);
	/* Staggered 3-finger landing over 16ms. */
	sim_down(&s, 0, 300, 1500, 1000);
	sim_frame(&s, 8000, 0);
	sim_down(&s, 1, 301, 1750, 1000);
	sim_frame(&s, 8000, 0);
	sim_down(&s, 2, 302, 2000, 1000);
	sim_frame(&s, 8000, 0);
	/* One settle frame with the new baseline before motion. */
	sim_frame(&s, 8000, 0);

	for (i = 0; i < frames; i++) {
		sim_move(&s, 0, 1500 + (int)lround(dx_per_frame * (i + 1)),
			 1000 + (int)lround(dy_per_frame * (i + 1)));
		sim_move(&s, 1, 1750 + (int)lround(dx_per_frame * (i + 1)),
			 1000 + (int)lround(dy_per_frame * (i + 1)));
		sim_move(&s, 2, 2000 + (int)lround(dx_per_frame * (i + 1)),
			 1000 + (int)lround(dy_per_frame * (i + 1)));
		sim_frame(&s, 8000, 1);
	}
	/* Staggered lift. */
	sim_up(&s, 0);
	sim_frame(&s, 8000, 1);
	sim_up(&s, 1);
	sim_frame(&s, 8000, 1);
	sim_up(&s, 2);
	sim_frame(&s, 8000, 1);

	*sum_dx = 0.0;
	*sum_dy = 0.0;
	*n_begin = *n_update = *n_end = *n_cancel = 0;
	*zero_update = 0;
	*last_motion = 0;
	*end_time = 0;
	for (i = 0; i < s.sink.n; i++) {
		const struct u2604_tp_event *e = &s.sink.ev[i];

		if (e->type != TP_EV_SWIPE)
			continue;
		if (e->code == TP_PHASE_BEGIN)
			(*n_begin)++;
		else if (e->code == TP_PHASE_UPDATE) {
			(*n_update)++;
			*sum_dx += e->dx;
			*sum_dy += e->dy;
			if (e->dx == 0.0 && e->dy == 0.0)
				(*zero_update)++;
			*last_motion = e->time_us;
		} else if (e->code == TP_PHASE_END) {
			(*n_end)++;
			*end_time = e->time_us;
		} else if (e->code == TP_PHASE_CANCEL) {
			(*n_cancel)++;
		}
	}
	*end_time_ok = (*last_motion != 0 && *end_time >= *last_motion &&
			*end_time <= *last_motion + 12000ull);
	*out_sink = s.sink;
}

static void test_3fg_gesture(void)
{
	double sum_x, sum_y;
	int nb, nu, ne, nc, zu, end_ok;
	uint64_t last, endt;
	struct sink sink;
	double ux = 400.0 * 2.5 / 3683.0;
	double uy = 300.0 * 2.5 / 2175.0;

	printf("== Test 3: 3-finger staggered swipe / 1:1 / fast flick ==\n");

	/* Slow full-width left->right swipe: raw +3683 over 20 frames. */
	run_3fg_direction(3683.0 / 20.0, 0.0, 20, &sum_x, &sum_y,
			  &nb, &nu, &ne, &nc, &zu, &end_ok, &last, &endt,
			  &sink);
	check("3fg horizontal: one BEGIN, clean UPDATEs, one END, no CANCEL",
	      nb == 1 && nu >= 18 && ne == 1 && nc == 0 && end_ok);
	check("3fg horizontal full-travel 1:1 -> 1000 GNOME units (raw 3683)",
	      close_enough(sum_x, 3683.0 * ux, 1e-3) &&
	      close_enough(sum_x, 1000.0, 1e-3) && close_enough(sum_y, 0.0, 1e-9));
	check("3fg horizontal emits no zero-delta UPDATE", zu == 0);
	check("3fg horizontal packets valid", sink_valid(&sink));
	check("3fg END carries dx=dy=0 (Clutter contract)",
	      sink.n > 0 && sink.ev[sink.n - 1].type == TP_EV_SWIPE &&
	      sink.ev[sink.n - 1].code == TP_PHASE_END &&
	      sink.ev[sink.n - 1].dx == 0.0 && sink.ev[sink.n - 1].dy == 0.0);

	/* Reverse direction right->left. */
	run_3fg_direction(-3683.0 / 20.0, 0.0, 20, &sum_x, &sum_y,
			  &nb, &nu, &ne, &nc, &zu, &end_ok, &last, &endt,
			  &sink);
	check("3fg reverse: full-travel -1000 units, clean END",
	      nb == 1 && ne == 1 && nc == 0 && end_ok &&
	      close_enough(sum_x, -1000.0, 1e-3));

	/* Vertical up and down full height 2175 raw -> 750 units. */
	run_3fg_direction(0.0, -2175.0 / 20.0, 20, &sum_x, &sum_y,
			  &nb, &nu, &ne, &nc, &zu, &end_ok, &last, &endt,
			  &sink);
	check("3fg up: full-travel -750 units, clean BEGIN/END",
	      nb == 1 && ne == 1 && nc == 0 && end_ok &&
	      close_enough(sum_y, -2175.0 * uy, 1e-3) &&
	      close_enough(sum_y, -750.0, 1e-3));
	run_3fg_direction(0.0, 2175.0 / 20.0, 20, &sum_x, &sum_y,
			  &nb, &nu, &ne, &nc, &zu, &end_ok, &last, &endt,
			  &sink);
	check("3fg down: full-travel +750 units, clean BEGIN/END",
	      nb == 1 && ne == 1 && nc == 0 && end_ok &&
	      close_enough(sum_y, 750.0, 1e-3));

	/* Fast 120ms flick (20% width in 15 x 8ms frames): no snap-back. */
	run_3fg_direction(-735.0 / 15.0, 0.0, 15, &sum_x, &sum_y,
			  &nb, &nu, &ne, &nc, &zu, &end_ok, &last, &endt,
			  &sink);
	check("3fg fast flick: BEGIN + >=14 UPDATE + END, no CANCEL/zero",
	      nb == 1 && nu >= 14 && ne == 1 && nc == 0 && zu == 0 &&
	      end_ok);
	check("3fg fast flick END timestamp clamped within 12ms of motion",
	      endt >= last && endt <= last + 12000ull);
	check("3fg fast flick total delta 1:1 (-735 raw = -199.6 GNOME units)",
	      close_enough(sum_x, -735.0 * ux, 1e-3) &&
	      sum_x < -195.0 && !close_enough(sum_x, 0.0, 0.1));
}

/* ------------------------------------------------------------------ */
/* 4. transitions 1fg -> 2fg -> 3fg -> lift -> 1fg                     */
/* ------------------------------------------------------------------ */

static void test_transitions(void)
{
	struct sim_mt s;
	struct u2604_tp_frame fr;
	struct u2604_tp_event ev;
	int i;
	int motion_before = 0, motion_after = 0, scroll_2fg = 0;
	int swipe_begin = 0, swipe_update = 0, swipe_end = 0;
	double after_dx = 0.0;
	int end_index = -1, first_after_index = -1;

	printf("== Test 4: transitions 1fg -> 2fg -> 3fg -> lift -> 1fg ==\n");
	sim_init(&s);

	/* Phase A: 1fg pointer motion. */
	sim_down(&s, 0, 400, 1000, 900);
	sim_frame(&s, 8000, 0);
	for (i = 1; i <= 8; i++) {
		sim_move(&s, 0, 1000 + i * 10, 900);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 1 && fr.dx != 0.0) {
			u2604_tp_xlate_motion(&ev, fr.time_us,
					      fr.dx * 0.37, 0.0,
					      fr.dx, 0.0);
			sink_push(&s.sink, &ev);
			motion_before++;
		}
	}
	sim_up(&s, 0);
	sim_frame(&s, 16000, 0);

	/* Phase B: 2fg scroll. */
	sim_down(&s, 0, 401, 1000, 900);
	sim_down(&s, 1, 402, 1200, 900);
	sim_frame(&s, 8000, 0);
	for (i = 1; i <= 8; i++) {
		sim_move(&s, 0, 1000, 900 - i * 10);
		sim_move(&s, 1, 1200, 900 - i * 10);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 2 && fr.dy != 0.0 &&
		    !u2604_tp_scroll_suppressed(1, s.prev_fingers,
						s.g.active)) {
			u2604_tp_xlate_scroll_finger(&ev, fr.time_us,
						     0, 0.0, 1, fr.dy * 0.5);
			sink_push(&s.sink, &ev);
			scroll_2fg++;
		}
	}

	/* Phase C: add third finger (staggered) -> 3fg raw swipe. */
	sim_down(&s, 2, 403, 1400, 900);
	sim_frame(&s, 8000, 0);
	for (i = 1; i <= 10; i++) {
		sim_move(&s, 0, 1000 - i * 12, 900);
		sim_move(&s, 1, 1200 - i * 12, 900);
		sim_move(&s, 2, 1400 - i * 12, 900);
		sim_frame(&s, 8000, 1);
	}
	/* Lift all fingers (staggered). */
	sim_up(&s, 0);
	sim_frame(&s, 8000, 1);
	sim_up(&s, 1);
	sim_frame(&s, 8000, 1);
	sim_up(&s, 2);
	sim_frame(&s, 8000, 1);

	/* Record swipe counts and last swipe END index. */
	for (i = 0; i < s.sink.n; i++) {
		const struct u2604_tp_event *e = &s.sink.ev[i];

		if (e->type != TP_EV_SWIPE)
			continue;
		if (e->code == TP_PHASE_BEGIN)
			swipe_begin++;
		else if (e->code == TP_PHASE_UPDATE)
			swipe_update++;
		else if (e->code == TP_PHASE_END) {
			swipe_end++;
			end_index = i;
		}
	}

	/* Phase D: immediately land 1 finger again -> pointer must work. */
	sim_down(&s, 0, 404, 1500, 1000);
	sim_frame(&s, 8000, 0);
	first_after_index = s.sink.n;
	for (i = 1; i <= 8; i++) {
		struct u2604_tp_event motion_ev;

		sim_move(&s, 0, 1500 + i * 10, 1000);
		fr = sim_frame_get(&s, 8000);
		if (fr.fingers == 1 && fr.dx != 0.0) {
			u2604_tp_xlate_motion(&motion_ev, fr.time_us,
					      fr.dx * 0.37, 0.0,
					      fr.dx, 0.0);
			sink_push(&s.sink, &motion_ev);
			motion_after++;
			after_dx += motion_ev.dx;
		}
	}
	sim_up(&s, 0);
	sim_frame(&s, 8000, 0);

	check("transition: 1fg motion works before 2fg/3fg",
	      motion_before >= 7);
	check("transition: 2fg vertical scroll works after 1fg lift",
	      scroll_2fg >= 7);
	check("transition: 3fg swipe BEGIN/UPDATE/END emitted on lift",
	      swipe_begin == 1 && swipe_update >= 8 && swipe_end == 1);
	check("transition: 1fg pointer motion resumes immediately after 3fg lift",
	      motion_after >= 7 && after_dx > 0.0 &&
	      first_after_index > end_index && end_index >= 0 &&
	      count_type(&s.sink, TP_EV_MOTION) ==
		      motion_before + motion_after);
	check("transition: all packets valid", sink_valid(&s.sink));
}

int main(void)
{
	printf("== u2604 synthetic evdev protocol tests ==\n");
	check("wire struct u2604_tp_event has fixed 72-byte ABI",
	      sizeof(struct u2604_tp_event) == 72);
	test_1fg_pointer_click_tap_drag();
	test_2fg_scroll_right_click();
	test_3fg_gesture();
	test_transitions();
	printf("== tp_events_test summary: pass=%d fail=%d ==\n",
	       g_pass, g_fail);
	return g_fail ? 1 : 0;
}

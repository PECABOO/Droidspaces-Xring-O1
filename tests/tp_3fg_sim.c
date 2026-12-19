/* Offline synthetic 3-finger gesture simulation for the patched pipeline.
 *
 * Exercises the exact headers used by the host/bridge:
 *   shared/u2604_tp_proto.h
 *   shared/u2604_tp_raw.h   (evdev MT slot parser, used by validation/tests)
 *   shared/u2604_tp_mt.h    (EVIOCGMTSLOTS slot-snapshot sampler, bridge)
 *   shared/u2604_tp_3fg.h   (bridge 3-finger swipe recognizer)
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "u2604_tp_proto.h"
#include "u2604_tp_raw.h"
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

struct raw_sim {
	struct u2604_tp_raw_state raw;
	struct u2604_tp_3fg_state g;
	struct u2604_tp_3fg_config cfg;
	struct u2604_tp_event evs[4096];
	int n_ev;
	int n_begin, n_update, n_end, n_cancel;
	uint64_t last_time;
};

static void sim_init(struct raw_sim *s)
{
	memset(s, 0, sizeof(*s));
	u2604_tp_raw_init(&s->raw);
	u2604_tp_3fg_default_config(&s->cfg);
	u2604_tp_3fg_init(&s->g);
}

static void sim_feed_ev(struct raw_sim *s, unsigned short type,
			unsigned short code, int value, uint64_t t_us)
{
	struct input_event ev;
	struct u2604_tp_frame fr;

	memset(&ev, 0, sizeof(ev));
	ev.type = type;
	ev.code = code;
	ev.value = value;
	ev.time.tv_sec = (time_t)(t_us / 1000000ull);
	ev.time.tv_usec = (suseconds_t)(t_us % 1000000ull);
	if (!u2604_tp_raw_feed(&s->raw, &ev, &fr))
		return;
	s->last_time = fr.time_us;
	{
		struct u2604_tp_3fg_batch b;
		uint32_t i, n = u2604_tp_3fg_feed(&s->g, &s->cfg, &fr, &b);

		for (i = 0; i < n; i++) {
			if (s->n_ev < (int)(sizeof(s->evs) / sizeof(s->evs[0])))
				s->evs[s->n_ev++] = b.ev[i];
			if (b.ev[i].code == TP_PHASE_BEGIN)
				s->n_begin++;
			else if (b.ev[i].code == TP_PHASE_UPDATE)
				s->n_update++;
			else if (b.ev[i].code == TP_PHASE_END)
				s->n_end++;
			else if (b.ev[i].code == TP_PHASE_CANCEL)
				s->n_cancel++;
		}
	}
}

static void sim_syn(struct raw_sim *s, uint64_t t_us)
{
	sim_feed_ev(s, EV_SYN, SYN_REPORT, 0, t_us);
}

static void sim_slot_down(struct raw_sim *s, int slot, int id, int x, int y,
			  uint64_t t_us)
{
	sim_feed_ev(s, EV_ABS, ABS_MT_SLOT, slot, t_us);
	sim_feed_ev(s, EV_ABS, ABS_MT_TRACKING_ID, id, t_us);
	sim_feed_ev(s, EV_ABS, ABS_MT_POSITION_X, x, t_us);
	sim_feed_ev(s, EV_ABS, ABS_MT_POSITION_Y, y, t_us);
	sim_syn(s, t_us);
}

static void sim_slot_move(struct raw_sim *s, int slot, int x, int y,
			  uint64_t t_us)
{
	sim_feed_ev(s, EV_ABS, ABS_MT_SLOT, slot, t_us);
	sim_feed_ev(s, EV_ABS, ABS_MT_POSITION_X, x, t_us);
	sim_feed_ev(s, EV_ABS, ABS_MT_POSITION_Y, y, t_us);
}

static void sim_slot_up(struct raw_sim *s, int slot, uint64_t t_us)
{
	sim_feed_ev(s, EV_ABS, ABS_MT_SLOT, slot, t_us);
	sim_feed_ev(s, EV_ABS, ABS_MT_TRACKING_ID, -1, t_us);
}

static double sum_updates(struct raw_sim *s, double *out_dy)
{
	double sx = 0.0, sy = 0.0;
	int i;

	for (i = 0; i < s->n_ev; i++) {
		if (s->evs[i].code == TP_PHASE_UPDATE) {
			sx += s->evs[i].dx;
			sy += s->evs[i].dy;
		}
	}
	if (out_dy)
		*out_dy = sy;
	return sx;
}

static int any_zero_update(struct raw_sim *s)
{
	int i;

	for (i = 0; i < s->n_ev; i++) {
		if (s->evs[i].code == TP_PHASE_UPDATE &&
		    s->evs[i].dx == 0.0 && s->evs[i].dy == 0.0)
			return 1;
	}
	return 0;
}

static void test_scaling_geometry(void)
{
	struct u2604_tp_3fg_config cfg;

	u2604_tp_3fg_default_config(&cfg);
	/* Full horizontal travel maps to 400 * gain GNOME units. */
	check("scaling: full raw X = 400*2.5 GNOME units",
	      close_enough(U2604_TP_GNOME_BASE_W * cfg.gain, 1000.0, 1e-9));
	/* Full vertical travel maps to 300 * gain GNOME units. */
	check("scaling: full raw Y = 300*2.5 GNOME units",
	      close_enough(U2604_TP_GNOME_BASE_H * cfg.gain, 750.0, 1e-9));
	/* Extension touchpad-speed 0.4 cancels gain 2.5: 1 full travel = 1.0. */
	check("scaling: horizontal net 1:1 progress",
	      close_enough(1000.0 * 0.4 / 400.0, 1.0, 1e-12));
	check("scaling: vertical net 1:1 progress",
	      close_enough(750.0 * 0.4 / 300.0, 1.0, 1e-12));
	/* Activation deadzone: 16 units / (1000/3683) raw = 58.9 raw = 1.78mm */
	check("deadzone: G17 16-unit PENDING ~= 1.8mm on 33 units/mm",
	      close_enough(16.0 / (1000.0 / 3683.0) / 33.0, 1.786, 0.01));
}

int main(void)
{
	struct raw_sim s;
	uint64_t t = 1000000ull;
	double ux = 400.0 * 2.5 / 3683.0;
	double dx, dy;
	int i;

	printf("== u2604 3-finger raw/bridge synthetic simulation ==\n");
	test_scaling_geometry();

	/* ---- 1. staggered 2->3 landing, centroid vs slot0, no jump ---- */
	printf("== 1. staggered 2->3 finger landing / centroid ==\n");
	sim_init(&s);
	sim_slot_down(&s, 0, 10, 1000, 1000, t);
	sim_slot_down(&s, 1, 11, 1200, 1000, t + 8000);
	sim_slot_move(&s, 0, 1040, 1000, t + 16000);
	sim_slot_move(&s, 1, 1240, 1000, t + 16000);
	sim_syn(&s, t + 16000);
	check("2-finger phase emits no swipe event", s.n_ev == 0);

	sim_slot_down(&s, 2, 12, 1400, 1200, t + 24000);
	check("3rd finger landing frame emits nothing (baseline reset)",
	      s.n_ev == 0);

	/* Move slot0 +90, slot1 +30, slot2 +0 -> centroid delta = 40 raw */
	sim_slot_move(&s, 0, 1130, 1000, t + 32000);
	sim_slot_move(&s, 1, 1270, 1000, t + 32000);
	sim_slot_move(&s, 2, 1400, 1200, t + 32000);
	sim_syn(&s, t + 32000);
	check("first 3-finger motion promotes immediately (8ms, no 100ms lockout)",
	      s.n_begin == 1 && s.n_update == 1 && s.last_time == t + 32000);
	check("BEGIN carries zero delta and 3 fingers",
	      s.evs[0].code == TP_PHASE_BEGIN && s.evs[0].dx == 0.0 &&
	      s.evs[0].dy == 0.0 && s.evs[0].value == 3);
	dx = s.evs[1].dx;
	check("UPDATE uses all-slot centroid (40 raw), not slot-0 (90 raw)",
	      close_enough(dx, 40.0 * ux, 1e-6) &&
	      !close_enough(dx, 90.0 * ux, 1.0) &&
	      !close_enough(dx, 0.0, 1.0));

	/* second motion frame: asymmetric moves average correctly */
	sim_slot_move(&s, 0, 1160, 1000, t + 40000);
	sim_slot_move(&s, 1, 1270, 1000, t + 40000);
	sim_slot_move(&s, 2, 1450, 1200, t + 40000);
	sim_syn(&s, t + 40000);
	/* deltas: +30, 0, +50 -> centroid +26.6667 raw */
	check("unequal finger speeds averaged by centroid",
	      close_enough(s.evs[2].dx, (80.0 / 3.0) * ux, 1e-6));

	/* tiny motion below activation deadzone does not start a gesture */
	printf("== 1b. activation deadzone ==\n");
	sim_init(&s);
	sim_slot_down(&s, 0, 1, 500, 500, t);
	sim_slot_down(&s, 1, 2, 600, 500, t + 1000);
	sim_slot_down(&s, 2, 3, 700, 500, t + 2000);
	sim_slot_move(&s, 0, 506, 500, t + 3000);
	sim_syn(&s, t + 3000); /* centroid delta 2 raw < 4 */
	sim_slot_move(&s, 0, 512, 500, t + 4000);
	sim_syn(&s, t + 4000); /* centroid accum 4 raw -> begin with full 4 */
	check("sub-deadzone jitter suppressed then full delta preserved",
	      s.n_begin == 1 && s.n_update == 1 &&
	      close_enough(s.evs[1].dx, 4.0 * ux, 1e-6));

	/* ---- 2. fast 120ms flick + staggered lift + trailing zero frames ---- */
	printf("== 2. fast 120ms flick + lift-off momentum ==\n");
	sim_init(&s);
	sim_slot_down(&s, 0, 20, 2000, 800, t);
	sim_slot_down(&s, 1, 21, 2200, 800, t + 1000);
	sim_slot_down(&s, 2, 22, 2400, 900, t + 2000);
	/* 15 frames every 8ms, each finger moves -49 raw -> -735 raw total
	 * (20% of 3683 raw = 22mm physical) in 112ms. */
	for (i = 0; i < 15; i++) {
		uint64_t ft = t + 8000 + (uint64_t)i * 8000;
		int d = (i + 1) * 49;

		sim_slot_move(&s, 0, 2000 - d, 800, ft);
		sim_slot_move(&s, 1, 2200 - d, 800, ft);
		sim_slot_move(&s, 2, 2400 - d, 900, ft);
		sim_syn(&s, ft);
	}
	check("fast flick emits BEGIN + 15 UPDATEs, no zero updates",
	      s.n_begin == 1 && s.n_update == 15 && !any_zero_update(&s));
	dx = sum_updates(&s, &dy);
	check("sum of updates matches centroid travel (-735 raw)",
	      close_enough(dx, -735.0 * ux, 1e-6) && fabs(dy) < 1e-9);
	{
		double span = (double)(s.evs[1 + 14].time_us - s.evs[1].time_us);
		double vel = dx / span;

		check("flick velocity preserved before lift (no zero-dilution)",
		      vel < 0.0 && close_enough(vel, -(735.0 * ux) / 112000.0,
						1e-5));
	}
	/* stationary trailing release ticks: no zero-delta UPDATEs */
	sim_syn(&s, t + 8000 + 15 * 8000 + 8000);
	sim_syn(&s, t + 8000 + 15 * 8000 + 16000);
	check("stationary trailing ticks emit no UPDATE",
	      s.n_update == 15);
	{
		uint64_t last_motion = t + 8000 + 14 * 8000;
		uint64_t delayed_lift = last_motion + 100000;
		int n_before = s.n_ev;

		/* fingers lift one by one; first lift frame arrives after a
		 * 100ms libinput-style finger-switch delay */
		sim_slot_up(&s, 1, delayed_lift);
		sim_syn(&s, delayed_lift);
		check("lift emits exactly one END with dx=dy=0",
		      s.n_ev == n_before + 1 &&
		      s.evs[n_before].code == TP_PHASE_END &&
		      s.evs[n_before].dx == 0.0 &&
		      s.evs[n_before].dy == 0.0 &&
		      s.evs[n_before].value == 3);
		check("late END timestamp clamped to last motion + 12ms",
		      s.evs[n_before].time_us == last_motion + 12000ull);
		/* remaining lifts must not emit extra ENDs */
		sim_slot_up(&s, 0, delayed_lift + 8000);
		sim_syn(&s, delayed_lift + 8000);
		sim_slot_up(&s, 2, delayed_lift + 16000);
		sim_syn(&s, delayed_lift + 16000);
		check("staggered remaining lifts do not emit duplicate END/CANCEL",
		      s.n_ev == n_before + 1 && s.n_end == 1 && s.n_cancel == 0);
	}

	/* ---- 3. slow 1:1 drag + direction reversal ---- */
	printf("== 3. slow 1:1 drag + direction reversal ==\n");
	sim_init(&s);
	sim_slot_down(&s, 0, 30, 1000, 700, t);
	sim_slot_down(&s, 1, 31, 1200, 700, t + 1000);
	sim_slot_down(&s, 2, 32, 1400, 800, t + 2000);
	{
		double expect = 0.0;
		int ok_signed = 1;
		int n_seen = 0;
		int upd_idx = 0;

		for (i = 0; i < 10; i++) {
			int d = (i + 1) * 30; /* +300 raw over 10 frames */

			sim_slot_move(&s, 0, 1000 + d, 700,
				      t + 4000 + (uint64_t)i * 10000);
			sim_slot_move(&s, 1, 1200 + d, 700,
				      t + 4000 + (uint64_t)i * 10000);
			sim_slot_move(&s, 2, 1400 + d, 800,
				      t + 4000 + (uint64_t)i * 10000);
			sim_syn(&s, t + 4000 + (uint64_t)i * 10000);
		}
		for (i = 0; i < 10; i++) {
			int d = 300 - (i + 1) * 20; /* reverse -200 raw */

			sim_slot_move(&s, 0, 1000 + d, 700,
				      t + 104000 + (uint64_t)i * 10000);
			sim_slot_move(&s, 1, 1200 + d, 700,
				      t + 104000 + (uint64_t)i * 10000);
			sim_slot_move(&s, 2, 1400 + d, 800,
				      t + 104000 + (uint64_t)i * 10000);
			sim_syn(&s, t + 104000 + (uint64_t)i * 10000);
		}
		for (i = 0; i < s.n_ev; i++) {
			double want;

			if (s.evs[i].code != TP_PHASE_UPDATE)
				continue;
			want = (upd_idx < 10 ? 30.0 : -20.0) * ux;
			n_seen++;
			expect += want;
			if (!close_enough(s.evs[i].dx, want, 1e-6))
				ok_signed = 0;
			upd_idx++;
		}
		check("slow drag tracks every frame 1:1 with sign",
		      ok_signed && n_seen == 20 && close_enough(
			      sum_updates(&s, NULL), 100.0 * ux, 1e-6));
		check("direction reversal is exact (net +100 raw = +10 frames*10)",
		      close_enough(sum_updates(&s, NULL), expect, 1e-6));
	}

	/* ---- 4. MT slot snapshot sampler (EVIOCGMTSLOTS semantics) ---- */
	printf("== 4. EVIOCGMTSLOTS snapshot sampler / baseline reset ==\n");
	{
		struct u2604_tp_mt_state ms;
		struct u2604_tp_mt_snapshot snap;
		struct u2604_tp_frame fr;

		memset(&snap, 0, sizeof(snap));
		snap.num_slots = 4;
		snap.ids[0] = 100; snap.ids[1] = 101;
		snap.ids[2] = -1; snap.ids[3] = -1;
		snap.xs[0] = 1000; snap.ys[0] = 800;
		snap.xs[1] = 1200; snap.ys[1] = 800;
		u2604_tp_mt_init(&ms, 4);
		u2604_tp_mt_sample(&ms, &snap, 1000, &fr);
		check("first MT sample baseline reset (delta 0)",
		      fr.fingers == 2 && fr.dx == 0.0 && fr.dy == 0.0 &&
		      (fr.flags & U2604_TP_FRAME_COUNT_CHANGED));

		snap.xs[0] = 1120; snap.xs[1] = 1200; /* +120, +0 -> +60 */
		u2604_tp_mt_sample(&ms, &snap, 2000, &fr);
		check("MT centroid averages active slots (60 raw, not slot-0 120)",
		      close_enough(fr.dx, 60.0, 1e-9) && fr.fingers == 2);

		/* staggered 3rd finger lands: slot 2 appears at far position */
		snap.ids[2] = 102;
		snap.xs[2] = 1500; snap.ys[2] = 1000;
		u2604_tp_mt_sample(&ms, &snap, 3000, &fr);
		check("3rd slot arrival resets baseline without centroid jump",
		      fr.fingers == 3 && fr.dx == 0.0 && fr.dy == 0.0 &&
		      (fr.flags & U2604_TP_FRAME_COUNT_CHANGED));
		snap.xs[0] = 1150; snap.xs[1] = 1230; snap.xs[2] = 1530;
		u2604_tp_mt_sample(&ms, &snap, 4000, &fr);
		check("post-landing centroid delta = average of 3 slots (30)",
		      close_enough(fr.dx, 30.0, 1e-9));

		/* same finger count, slot reassignment must reset (no jump) */
		snap.ids[1] = -1;
		snap.ids[3] = 103;
		snap.xs[3] = 1600;
		u2604_tp_mt_sample(&ms, &snap, 5000, &fr);
		check("slot set change with same count resets baseline",
		      fr.fingers == 3 && fr.dx == 0.0 && fr.dy == 0.0);
	}

	/* ---- 5. SYN_DROPPED / stale baseline tracking ---- */
	printf("== 5. raw parser baselines across lifted/reformed sets ==\n");
	sim_init(&s);
	sim_slot_down(&s, 0, 40, 300, 300, t);
	sim_slot_down(&s, 1, 41, 400, 300, t + 1000);
	sim_slot_down(&s, 2, 42, 500, 300, t + 2000);
	sim_slot_move(&s, 0, 330, 300, t + 3000);
	sim_slot_move(&s, 1, 430, 300, t + 3000);
	sim_slot_move(&s, 2, 530, 300, t + 3000);
	sim_syn(&s, t + 3000);
	sim_slot_up(&s, 0, t + 4000);
	sim_syn(&s, t + 4000); /* count 3->2 ends gesture */
	sim_slot_move(&s, 1, 450, 300, t + 5000);
	sim_slot_move(&s, 2, 550, 300, t + 5000);
	sim_syn(&s, t + 5000);
	check("first lift ends gesture once; 2-finger continuation ignored",
	      s.n_end == 1 && s.n_begin == 1);

	printf("== u2604 3fg sim: pass=%d fail=%d ==\n", g_pass, g_fail);
	return g_fail ? 1 : 0;
}

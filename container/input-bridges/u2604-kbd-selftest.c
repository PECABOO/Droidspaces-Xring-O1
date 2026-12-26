/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-kbd-selftest - unit test for the u2604 keyboard routing.
 *
 * Links u2604_kbd_state.h / u2604_kbd_map.h directly - the same headers
 * u2604-kbd-bridge.c compiles - so a pass is evidence about the shipping code
 * rather than about a test-local re-implementation.
 *
 * T15 semantics under test (the Fn layers are inverted):
 *
 *   A. bare F1..F12 (Fn NOT held): the firmware reports system shortcut codes.
 *      Five of them are functions only HyperOS can perform (brightness -/+,
 *      mic mute, XiaoAi, DND) and must go back to HyperOS; the screenshot key
 *      (F4, KEY_SYSRQ) and the media/volume block (F7..F12) must go to Ubuntu.
 *      Every code is identity: nothing is rewritten.
 *   B. Fn+F1..F12 (Fn held): the firmware reports plain KEY_F1..KEY_F12 and all
 *      twelve are passed through to Ubuntu untouched - no F-key is intercepted.
 *   C. table shape: 24 rules, unique on both sides, both halves code identity,
 *      the two halves pair up by physical key (phys), and the HyperOS set is
 *      exactly the five expected codes.
 *   D. cross-layer release: Fn released (or pressed) between the press and the
 *      release of an F key must still release the key that was pressed.
 *   E. autorepeat neither double-presses nor re-fires a HyperOS tap.
 *   F. RELEASE_ALL clears every held key on both sides.
 *   G. passthrough of everything else (letters, digits, modifiers, WIN, ...).
 *   H. combination integrity: Super+Space, Alt+F4, Ctrl+F5 stay ordered.
 *   I. no phantom release for a key that was never pressed.
 *   J. convergence: the uinput capability set, the HOST_KEY whitelist and the
 *      table's KBD_ROUTE_HYPEROS rules are the same set, and no Ubuntu-routed
 *      code (in particular KEY_SYSRQ and the F-keys) is injectable.
 *   K. exhaustive edge symmetry over all 24 table codes: press/release/repeat,
 *      double press, orphan release - nothing may stay stuck.
 *
 * Exit code 0 = all checks passed, 1 = at least one failure.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "u2604_kbd_state.h"

static int g_fail;
static int g_checks;

#define CHECK(cond, ...)                                                    \
	do {                                                                \
		g_checks++;                                                 \
		if (!(cond)) {                                              \
			g_fail++;                                           \
			printf("  FAIL %s:%d: ", __FILE__, __LINE__);       \
			printf(__VA_ARGS__);                                \
			printf("\n");                                       \
		}                                                           \
	} while (0)

/* ---- recording sinks ---------------------------------------------- */

#define MAX_LOG 512

struct edge {
	uint16_t code;
	uint32_t value;
};

struct recorder {
	struct edge ubuntu[MAX_LOG];
	int n_ubuntu;
	struct edge hyperos[MAX_LOG];
	int n_hyperos;
	int release_all_count;
};

static void rec_ubuntu(void *user, uint16_t code, uint32_t value)
{
	struct recorder *r = user;

	if (code == 0xFFFFu) {
		r->release_all_count++;
		return;
	}
	if (r->n_ubuntu < MAX_LOG) {
		r->ubuntu[r->n_ubuntu].code = code;
		r->ubuntu[r->n_ubuntu].value = value;
		r->n_ubuntu++;
	}
}

static void rec_hyperos(void *user, uint16_t code, uint32_t value)
{
	struct recorder *r = user;

	if (r->n_hyperos < MAX_LOG) {
		r->hyperos[r->n_hyperos].code = code;
		r->hyperos[r->n_hyperos].value = value;
		r->n_hyperos++;
	}
}

static void rec_reset(struct recorder *r)
{
	memset(r, 0, sizeof(*r));
}

/* ---- helpers ------------------------------------------------------ */

static const char *keyname(uint16_t code)
{
	static char buf[32];

	switch (code) {
	case KEY_F1: return "F1";
	case KEY_F2: return "F2";
	case KEY_F3: return "F3";
	case KEY_F4: return "F4";
	case KEY_F5: return "F5";
	case KEY_F6: return "F6";
	case KEY_F7: return "F7";
	case KEY_F8: return "F8";
	case KEY_F9: return "F9";
	case KEY_F10: return "F10";
	case KEY_F11: return "F11";
	case KEY_F12: return "F12";
	case KEY_BRIGHTNESSDOWN: return "BRIGHTNESSDOWN";
	case KEY_BRIGHTNESSUP: return "BRIGHTNESSUP";
	case KEY_F20: return "F20";
	case KEY_SYSRQ: return "SYSRQ";
	case KEY_F23: return "F23";
	case KEY_F24: return "F24";
	case KEY_PREVIOUSSONG: return "PREVIOUSSONG";
	case KEY_PLAYPAUSE: return "PLAYPAUSE";
	case KEY_NEXTSONG: return "NEXTSONG";
	case KEY_MUTE: return "MUTE";
	case KEY_VOLUMEDOWN: return "VOLUMEDOWN";
	case KEY_VOLUMEUP: return "VOLUMEUP";
	case KEY_LEFTMETA: return "LEFTMETA";
	case KEY_LEFTCTRL: return "LEFTCTRL";
	case KEY_LEFTALT: return "LEFTALT";
	case KEY_SPACE: return "SPACE";
	case KEY_A: return "A";
	case KEY_B: return "B";
	case KEY_1: return "1";
	case KEY_ESC: return "ESC";
	case KEY_TAB: return "TAB";
	case KEY_ENTER: return "ENTER";
	case KEY_LEFT: return "LEFT";
	default:
		snprintf(buf, sizeof(buf), "code%u", code);
		return buf;
	}
}

/* How many keys does the state machine still believe are held? */
static int count_stuck(const u2604_kbd_state *st)
{
	uint32_t c;
	int stuck = 0;

	for (c = 0; c < KEY_CNT; c++) {
		if (st->sent_down[c] || st->hyperos_down[c] ||
		    st->press[c].active)
			stuck++;
	}
	return stuck;
}

/* ---- tests -------------------------------------------------------- */

/*
 * Group A: bare F-row (Fn NOT held). The hardware reports the shortcut code;
 * the route decides whether HyperOS or Ubuntu performs it. The code itself must
 * never change - that is the whole point of the T15 inversion.
 */
static void test_bare_frow(struct recorder *rec, u2604_kbd_state *st)
{
	static const uint16_t hw[12] = {
		KEY_BRIGHTNESSDOWN, KEY_BRIGHTNESSUP, KEY_F20, KEY_SYSRQ,
		KEY_F24, KEY_F23, KEY_PREVIOUSSONG, KEY_PLAYPAUSE,
		KEY_NEXTSONG, KEY_MUTE, KEY_VOLUMEDOWN, KEY_VOLUMEUP,
	};
	/* The five keys only HyperOS can perform. Everything else - including
	 * the screenshot key - belongs to Ubuntu. */
	static const int want_hyperos[12] = {
		1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0,
	};
	int i;

	printf("[A] bare F1..F12 (hardware shortcut code, route decides)\n");
	for (i = 0; i < 12; i++) {
		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
		u2604_kbd_state_feed(st, hw[i], 1);
		u2604_kbd_state_feed(st, hw[i], 0);

		if (want_hyperos[i]) {
			CHECK(rec->n_ubuntu == 0,
			      "bare F%d (%s): must NOT reach Ubuntu, got %d edges",
			      i + 1, keyname(hw[i]), rec->n_ubuntu);
			CHECK(rec->n_hyperos == 2,
			      "bare F%d (%s): expected 2 HyperOS edges, got %d",
			      i + 1, keyname(hw[i]), rec->n_hyperos);
			if (rec->n_hyperos == 2) {
				CHECK(rec->hyperos[0].code == hw[i] &&
				      rec->hyperos[0].value == 1,
				      "bare F%d: down should be %s, got %s",
				      i + 1, keyname(hw[i]),
				      keyname(rec->hyperos[0].code));
				CHECK(rec->hyperos[1].code == hw[i] &&
				      rec->hyperos[1].value == 0,
				      "bare F%d: up should be %s, got %s/%u",
				      i + 1, keyname(hw[i]),
				      keyname(rec->hyperos[1].code),
				      rec->hyperos[1].value);
			}
		} else {
			CHECK(rec->n_hyperos == 0,
			      "bare F%d (%s): must NOT touch HyperOS, got %d edges",
			      i + 1, keyname(hw[i]), rec->n_hyperos);
			CHECK(rec->n_ubuntu == 2,
			      "bare F%d (%s): expected 2 Ubuntu edges, got %d",
			      i + 1, keyname(hw[i]), rec->n_ubuntu);
			if (rec->n_ubuntu == 2) {
				CHECK(rec->ubuntu[0].code == hw[i] &&
				      rec->ubuntu[0].value == 1,
				      "bare F%d: Ubuntu down should be %s, got %s",
				      i + 1, keyname(hw[i]),
				      keyname(rec->ubuntu[0].code));
				CHECK(rec->ubuntu[1].code == hw[i] &&
				      rec->ubuntu[1].value == 0,
				      "bare F%d: Ubuntu up should be %s, got %s",
				      i + 1, keyname(hw[i]),
				      keyname(rec->ubuntu[1].code));
			}
		}

		/* Symmetry: whatever the route, nothing may stay held. */
		CHECK(count_stuck(st) == 0,
		      "bare F%d left %d key(s) stuck", i + 1, count_stuck(st));
	}

	/* The screenshot key specifically: it is the one bare key that used to
	 * be translated to F4 and now must reach Ubuntu as KEY_SYSRQ. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_SYSRQ, 1);
	u2604_kbd_state_feed(st, KEY_SYSRQ, 0);
	CHECK(rec->n_ubuntu == 2 && rec->ubuntu[0].code == KEY_SYSRQ &&
	      rec->ubuntu[0].value == 1 && rec->ubuntu[1].code == KEY_SYSRQ &&
	      rec->ubuntu[1].value == 0,
	      "bare F4 must reach Ubuntu as KEY_SYSRQ (screenshot), not F4");
	CHECK(rec->n_hyperos == 0,
	      "bare F4 must not be a HyperOS tap (HyperOS screenshot is gone)");
}

/*
 * Group B: Fn+F1..F12 (Fn held). The hardware reports plain KEY_F1..F12 and
 * every one of them must reach Ubuntu as itself. No F-key may be intercepted,
 * and none may be routed to HyperOS.
 */
static void test_fn_frow(struct recorder *rec, u2604_kbd_state *st)
{
	static const uint16_t in[12] = {
		KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
		KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
	};
	int i;

	printf("[B] Fn+F1..F12 (plain F-key passed through to Ubuntu)\n");
	for (i = 0; i < 12; i++) {
		/* Derived from the table, not hard-coded: a rule that changes
		 * route must change this expectation with it. */
		int to_hyperos = u2604_kbd_rules_fn[i].route == KBD_ROUTE_HYPEROS;

		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
		u2604_kbd_state_feed(st, in[i], 1);
		u2604_kbd_state_feed(st, in[i], 0);

		CHECK(!to_hyperos,
		      "Fn+%s is routed to HyperOS - with Fn held the key must "
		      "perform its F-key function in Ubuntu", keyname(in[i]));
		CHECK(rec->n_hyperos == 0,
		      "Fn+%s must not touch HyperOS, got %d edges",
		      keyname(in[i]), rec->n_hyperos);
		CHECK(rec->n_ubuntu == 2,
		      "Fn+%s: expected 2 Ubuntu edges, got %d",
		      keyname(in[i]), rec->n_ubuntu);
		if (rec->n_ubuntu == 2) {
			CHECK(rec->ubuntu[0].code == in[i] &&
			      rec->ubuntu[0].value == 1,
			      "Fn+%s press -> expected %s down, got %s",
			      keyname(in[i]), keyname(in[i]),
			      keyname(rec->ubuntu[0].code));
			CHECK(rec->ubuntu[1].code == in[i] &&
			      rec->ubuntu[1].value == 0,
			      "Fn+%s release -> expected %s up, got %s/%u",
			      keyname(in[i]), keyname(in[i]),
			      keyname(rec->ubuntu[1].code),
			      rec->ubuntu[1].value);
		}
		CHECK(count_stuck(st) == 0,
		      "Fn+%s left %d key(s) stuck", keyname(in[i]),
		      count_stuck(st));
	}
}

/*
 * Group C: table shape. 24 rules, unique inputs and outputs in each half, both
 * halves code identity, the halves pair by physical key, and the HyperOS set is
 * exactly the five expected codes.
 */
static void test_table_shape(void)
{
	static const uint16_t want_hyperos[5] = {
		KEY_BRIGHTNESSDOWN, KEY_BRIGHTNESSUP, KEY_F20, KEY_F24, KEY_F23,
	};
	unsigned i, j;
	uint16_t codes[U2604_KBD_MAX_HYPEROS];
	unsigned n;

	printf("[C] table shape (24 identity rules, phys-paired, 5 HyperOS)\n");
	CHECK(U2604_KBD_N_BARE == 12, "expected 12 bare rules, got %zu",
	      U2604_KBD_N_BARE);
	CHECK(U2604_KBD_N_FN == 12, "expected 12 Fn rules, got %zu",
	      U2604_KBD_N_FN);
	CHECK(U2604_KBD_N_TOTAL == 24, "expected 24 rules in total, got %zu",
	      U2604_KBD_N_TOTAL);

	/* Both halves are code identity: T15 removed every rewrite. */
	for (i = 0; i < U2604_KBD_N_BARE; i++)
		CHECK(u2604_kbd_rules_bare[i].in_code ==
		      u2604_kbd_rules_bare[i].out_code,
		      "bare rule %u rewrites %s - the table must be identity",
		      i, keyname(u2604_kbd_rules_bare[i].in_code));
	for (i = 0; i < U2604_KBD_N_FN; i++)
		CHECK(u2604_kbd_rules_fn[i].in_code ==
		      u2604_kbd_rules_fn[i].out_code,
		      "Fn rule %u rewrites %s - the table must be identity",
		      i, keyname(u2604_kbd_rules_fn[i].in_code));

	/* Uniqueness within each half, on both sides. */
	for (i = 0; i < U2604_KBD_N_BARE; i++) {
		for (j = i + 1; j < U2604_KBD_N_BARE; j++) {
			CHECK(u2604_kbd_rules_bare[i].in_code !=
			      u2604_kbd_rules_bare[j].in_code,
			      "bare rules %u/%u share input %s", i, j,
			      keyname(u2604_kbd_rules_bare[i].in_code));
			CHECK(u2604_kbd_rules_bare[i].out_code !=
			      u2604_kbd_rules_bare[j].out_code,
			      "bare rules %u/%u share output %s", i, j,
			      keyname(u2604_kbd_rules_bare[i].out_code));
		}
	}
	for (i = 0; i < U2604_KBD_N_FN; i++) {
		for (j = i + 1; j < U2604_KBD_N_FN; j++) {
			CHECK(u2604_kbd_rules_fn[i].in_code !=
			      u2604_kbd_rules_fn[j].in_code,
			      "Fn rules %u/%u share input %s", i, j,
			      keyname(u2604_kbd_rules_fn[i].in_code));
			CHECK(u2604_kbd_rules_fn[i].out_code !=
			      u2604_kbd_rules_fn[j].out_code,
			      "Fn rules %u/%u share output %s", i, j,
			      keyname(u2604_kbd_rules_fn[i].out_code));
		}
	}

	/* The two halves must be disjoint: the code alone identifies the layer,
	 * which is what makes the mapping stateless and Fn-drop immune. */
	for (i = 0; i < U2604_KBD_N_BARE; i++) {
		for (j = 0; j < U2604_KBD_N_FN; j++)
			CHECK(u2604_kbd_rules_bare[i].in_code !=
			      u2604_kbd_rules_fn[j].in_code,
			      "bare and Fn halves both contain %s - the layer "
			      "could no longer be resolved from the code",
			      keyname(u2604_kbd_rules_bare[i].in_code));
	}

	/* Physical pairing: every phys value appears exactly once per half, and
	 * u2604_kbd_peer() resolves each code to the other half's code. */
	for (i = 0; i < U2604_KBD_N_PHYS; i++) {
		int n_bare = 0, n_fn = 0;
		uint16_t bare_code = 0, fn_code = 0, peer = 0;

		for (j = 0; j < U2604_KBD_N_BARE; j++)
			if (u2604_kbd_rules_bare[j].phys == i) {
				n_bare++;
				bare_code = u2604_kbd_rules_bare[j].in_code;
			}
		for (j = 0; j < U2604_KBD_N_FN; j++)
			if (u2604_kbd_rules_fn[j].phys == i) {
				n_fn++;
				fn_code = u2604_kbd_rules_fn[j].in_code;
			}
		CHECK(n_bare == 1 && n_fn == 1,
		      "phys F%u appears %d time(s) in the bare half and %d in "
		      "the Fn half - expected exactly once in each",
		      i + 1, n_bare, n_fn);
		if (n_bare == 1 && n_fn == 1) {
			CHECK(u2604_kbd_peer(bare_code, &peer) && peer == fn_code,
			      "peer of bare %s should be %s",
			      keyname(bare_code), keyname(fn_code));
			CHECK(u2604_kbd_peer(fn_code, &peer) && peer == bare_code,
			      "peer of Fn %s should be %s",
			      keyname(fn_code), keyname(bare_code));
		}
	}

	/* Exactly the five HyperOS codes, no more and no fewer. */
	n = u2604_kbd_hyperos_codes(codes, U2604_KBD_MAX_HYPEROS);
	CHECK(n == 5, "expected 5 HyperOS-routed codes, got %u", n);
	for (i = 0; i < 5 && n == 5; i++) {
		int found = 0;

		for (j = 0; j < n; j++)
			if (codes[j] == want_hyperos[i])
				found = 1;
		CHECK(found, "%s should be HyperOS-routed but is not",
		      keyname(want_hyperos[i]));
	}
}

/*
 * Group D: Fn changes layer between the press and the release of an F key.
 * The release edge then carries the other layer's code and must still undo the
 * key that was actually pressed - in both directions.
 */
static void test_cross_layer_release(struct recorder *rec, u2604_kbd_state *st)
{
	unsigned i;

	printf("[D] Fn changes layer mid-hold (release still lands correctly)\n");
	for (i = 0; i < U2604_KBD_N_BARE; i++) {
		uint16_t bare_in = u2604_kbd_rules_bare[i].in_code;
		uint16_t fn_in = u2604_kbd_rules_fn[i].in_code;
		int hyperos = u2604_kbd_rules_bare[i].route == KBD_ROUTE_HYPEROS;

		/* D1: press bare (Fn up), release with Fn down (plain F-key). */
		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
		u2604_kbd_state_feed(st, bare_in, 1);
		u2604_kbd_state_feed(st, fn_in, 0);

		if (hyperos) {
			CHECK(rec->n_hyperos == 2,
			      "D1 %s: expected 2 HyperOS edges, got %d",
			      keyname(bare_in), rec->n_hyperos);
			if (rec->n_hyperos == 2)
				CHECK(rec->hyperos[1].code == bare_in &&
				      rec->hyperos[1].value == 0,
				      "D1 %s: release should undo %s, got %s",
				      keyname(bare_in), keyname(bare_in),
				      keyname(rec->hyperos[1].code));
			CHECK(rec->n_ubuntu == 0,
			      "D1 %s leaked %d edge(s) to Ubuntu",
			      keyname(bare_in), rec->n_ubuntu);
		} else {
			CHECK(rec->n_ubuntu == 2,
			      "D1 %s: expected 2 Ubuntu edges, got %d",
			      keyname(bare_in), rec->n_ubuntu);
			if (rec->n_ubuntu == 2)
				CHECK(rec->ubuntu[1].code == bare_in &&
				      rec->ubuntu[1].value == 0,
				      "D1 %s: release should undo %s, got %s",
				      keyname(bare_in), keyname(bare_in),
				      keyname(rec->ubuntu[1].code));
		}
		CHECK(count_stuck(st) == 0,
		      "D1 %s left %d key(s) stuck", keyname(bare_in),
		      count_stuck(st));

		/* D2: press with Fn held (plain F-key), release with Fn up. */
		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
		u2604_kbd_state_feed(st, fn_in, 1);
		u2604_kbd_state_feed(st, bare_in, 0);

		CHECK(rec->n_ubuntu == 2,
		      "D2 %s: expected 2 Ubuntu edges, got %d",
		      keyname(fn_in), rec->n_ubuntu);
		CHECK(rec->n_hyperos == 0,
		      "D2 %s: a key pressed on the Ubuntu route must be "
		      "released there, got %d HyperOS edge(s)",
		      keyname(fn_in), rec->n_hyperos);
		if (rec->n_ubuntu == 2)
			CHECK(rec->ubuntu[1].code == fn_in &&
			      rec->ubuntu[1].value == 0,
			      "D2 %s: release should undo %s, got %s",
			      keyname(fn_in), keyname(fn_in),
			      keyname(rec->ubuntu[1].code));
		CHECK(count_stuck(st) == 0,
		      "D2 %s left %d key(s) stuck", keyname(fn_in),
		      count_stuck(st));
		CHECK(st->n_counterpart_adopts == 1,
		      "D2 %s: expected the cross-layer release to adopt the "
		      "peer press record, saw %lu adopt(s)",
		      keyname(fn_in), st->n_counterpart_adopts);
	}
}

/* Autorepeat must not double-press nor re-fire a HyperOS tap. */
static void test_autorepeat(struct recorder *rec, u2604_kbd_state *st)
{
	int k;

	printf("[E] autorepeat (no double press, no HyperOS retrigger)\n");

	/* A plain letter: press + 5 repeats + release = 1 down, 1 up. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_A, 1);
	for (k = 0; k < 5; k++)
		u2604_kbd_state_feed(st, KEY_A, 2);
	u2604_kbd_state_feed(st, KEY_A, 0);

	CHECK(rec->n_ubuntu == 2,
	      "KEY_A with 5 repeats: expected 2 edges, got %d", rec->n_ubuntu);
	CHECK(st->n_ignored_autorepeat == 5,
	      "expected 5 ignored repeats, got %lu", st->n_ignored_autorepeat);

	/* A HyperOS tap (bare F5 = XiaoAi): repeats must not fire it again. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_F24, 1);      /* bare F5 -> HyperOS F24 */
	for (k = 0; k < 5; k++)
		u2604_kbd_state_feed(st, KEY_F24, 2);
	u2604_kbd_state_feed(st, KEY_F24, 0);

	CHECK(rec->n_hyperos == 2,
	      "bare F5 with 5 repeats: expected 2 HyperOS edges, got %d",
	      rec->n_hyperos);
	CHECK(st->n_hyperos_taps == 1,
	      "bare F5 with 5 repeats: expected 1 tap, got %lu",
	      st->n_hyperos_taps);
	CHECK(count_stuck(st) == 0, "bare F5 with repeats left %d key(s) stuck",
	      count_stuck(st));

	/* A repeat with no press record (joined mid-hold) becomes a press. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_B, 2);
	CHECK(rec->n_ubuntu == 1 && rec->ubuntu[0].code == KEY_B &&
	      rec->ubuntu[0].value == 1,
	      "orphan repeat should be promoted to a press");

	/* Same for a HyperOS-routed code joined mid-hold: exactly one tap. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_BRIGHTNESSUP, 2);
	u2604_kbd_state_feed(st, KEY_BRIGHTNESSUP, 2);
	u2604_kbd_state_feed(st, KEY_BRIGHTNESSUP, 0);
	CHECK(rec->n_hyperos == 2 && st->n_hyperos_taps == 1,
	      "orphan HyperOS repeat should produce exactly one tap "
	      "(edges=%d taps=%lu)", rec->n_hyperos, st->n_hyperos_taps);
	CHECK(count_stuck(st) == 0,
	      "orphan HyperOS repeat left %d key(s) stuck", count_stuck(st));
}

/* RELEASE_ALL must clear everything held, on both sides. */
static void test_release_all(struct recorder *rec, u2604_kbd_state *st)
{
	uint32_t c;
	int stuck = 0;

	printf("[F] RELEASE_ALL (nothing stays stuck on either side)\n");

	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);

	/* Hold a realistic chord across both HID collections and both routes. */
	u2604_kbd_state_feed(st, KEY_LEFTCTRL, 1);
	u2604_kbd_state_feed(st, KEY_LEFTALT, 1);
	u2604_kbd_state_feed(st, KEY_LEFTSHIFT, 1);
	u2604_kbd_state_feed(st, KEY_LEFTMETA, 1);
	u2604_kbd_state_feed(st, KEY_A, 1);
	u2604_kbd_state_feed(st, KEY_F24, 1);      /* bare F5 -> HyperOS F24 */

	CHECK(st->sent_down[KEY_LEFTCTRL] == 1, "CTRL should be held");
	CHECK(st->sent_down[KEY_LEFTMETA] == 1, "META should be held");
	CHECK(st->hyperos_down[KEY_F24] == 1, "F24 should be held on HyperOS");

	rec_reset(rec);
	u2604_kbd_state_release_all(st, "selftest");

	/* 4 modifiers + A released into Ubuntu, plus the RELEASE_ALL record. */
	CHECK(rec->n_ubuntu == 5,
	      "expected 5 Ubuntu releases, got %d", rec->n_ubuntu);
	CHECK(rec->release_all_count == 1,
	      "expected exactly 1 RELEASE_ALL record, got %d",
	      rec->release_all_count);
	CHECK(rec->n_hyperos == 1,
	      "expected 1 HyperOS release, got %d", rec->n_hyperos);
	if (rec->n_hyperos == 1)
		CHECK(rec->hyperos[0].code == KEY_F24 &&
		      rec->hyperos[0].value == 0,
		      "HyperOS release should be F24 up");

	for (c = 0; c < KEY_CNT; c++) {
		if (st->sent_down[c] || st->hyperos_down[c] ||
		    st->press[c].active)
			stuck++;
	}
	CHECK(stuck == 0, "RELEASE_ALL left %d key(s) stuck", stuck);

	/* A second RELEASE_ALL is a no-op apart from the record itself. */
	rec_reset(rec);
	u2604_kbd_state_release_all(st, "selftest again");
	CHECK(rec->n_ubuntu == 0 && rec->n_hyperos == 0,
	      "idempotent RELEASE_ALL emitted %d/%d edges",
	      rec->n_ubuntu, rec->n_hyperos);
	CHECK(rec->release_all_count == 1,
	      "idempotent RELEASE_ALL should still emit the record");
}

/* Everything outside the table must pass through untouched and in order. */
static void test_passthrough(struct recorder *rec, u2604_kbd_state *st)
{
	static const uint16_t keys[] = {
		KEY_A, KEY_Z, KEY_1, KEY_0, KEY_ESC, KEY_TAB, KEY_ENTER,
		KEY_SPACE, KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN,
		KEY_LEFTCTRL, KEY_LEFTALT, KEY_LEFTSHIFT, KEY_LEFTMETA,
		KEY_RIGHTCTRL, KEY_RIGHTALT, KEY_RIGHTSHIFT, KEY_RIGHTMETA,
		KEY_BACKSPACE, KEY_DELETE, KEY_HOME, KEY_END, KEY_CAPSLOCK,
		KEY_BACKSLASH, KEY_SEMICOLON, KEY_APOSTROPHE, KEY_GRAVE,
		KEY_COMMA, KEY_DOT, KEY_SLASH, KEY_MINUS, KEY_EQUAL,
	};
	unsigned i;

	printf("[G] passthrough of everything else (identity, ordered)\n");
	for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
		u2604_kbd_state_feed(st, keys[i], 1);
		u2604_kbd_state_feed(st, keys[i], 0);

		CHECK(rec->n_hyperos == 0,
		      "passthrough %s must not touch HyperOS",
		      keyname(keys[i]));
		CHECK(rec->n_ubuntu == 2,
		      "passthrough %s: expected 2 edges, got %d",
		      keyname(keys[i]), rec->n_ubuntu);
		if (rec->n_ubuntu == 2) {
			CHECK(rec->ubuntu[0].code == keys[i] &&
			      rec->ubuntu[0].value == 1,
			      "passthrough %s press altered to %s",
			      keyname(keys[i]), keyname(rec->ubuntu[0].code));
			CHECK(rec->ubuntu[1].code == keys[i] &&
			      rec->ubuntu[1].value == 0,
			      "passthrough %s release altered to %s",
			      keyname(keys[i]), keyname(rec->ubuntu[1].code));
		}
	}
}

/*
 * WIN must reach Ubuntu as KEY_LEFTMETA so HyperOS cannot intercept it, and the
 * combinations the task calls out must survive remapping intact. Note that with
 * the T15 inversion Alt+F4 now arrives from the Fn layer as a plain F4, and the
 * bare screenshot key is KEY_SYSRQ.
 */
static void test_combinations(struct recorder *rec, u2604_kbd_state *st)
{
	int i;

	printf("[H] combinations (Super+Space, Alt+F4, Ctrl+F5, WIN alone)\n");

	/* Super+Space: WIN press, Space press/release, WIN release. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_LEFTMETA, 1);
	u2604_kbd_state_feed(st, KEY_SPACE, 1);
	u2604_kbd_state_feed(st, KEY_SPACE, 0);
	u2604_kbd_state_feed(st, KEY_LEFTMETA, 0);
	CHECK(rec->n_ubuntu == 4, "Super+Space: expected 4 edges, got %d",
	      rec->n_ubuntu);
	if (rec->n_ubuntu == 4) {
		CHECK(rec->ubuntu[0].code == KEY_LEFTMETA &&
		      rec->ubuntu[0].value == 1, "Super+Space: META down first");
		CHECK(rec->ubuntu[1].code == KEY_SPACE &&
		      rec->ubuntu[1].value == 1, "Super+Space: SPACE down second");
		CHECK(rec->ubuntu[2].code == KEY_SPACE &&
		      rec->ubuntu[2].value == 0, "Super+Space: SPACE up third");
		CHECK(rec->ubuntu[3].code == KEY_LEFTMETA &&
		      rec->ubuntu[3].value == 0, "Super+Space: META up last");
	}

	/* Alt+F4 with Fn held: the firmware reports plain KEY_F4. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_LEFTALT, 1);
	u2604_kbd_state_feed(st, KEY_F4, 1);
	u2604_kbd_state_feed(st, KEY_F4, 0);
	u2604_kbd_state_feed(st, KEY_LEFTALT, 0);
	CHECK(rec->n_ubuntu == 4, "Alt+F4: expected 4 edges, got %d",
	      rec->n_ubuntu);
	if (rec->n_ubuntu == 4) {
		CHECK(rec->ubuntu[0].code == KEY_LEFTALT, "Alt+F4: ALT down first");
		CHECK(rec->ubuntu[1].code == KEY_F4 && rec->ubuntu[1].value == 1,
		      "Alt+F4: F4 down, got %s",
		      keyname(rec->ubuntu[1].code));
		CHECK(rec->ubuntu[2].code == KEY_F4 && rec->ubuntu[2].value == 0,
		      "Alt+F4: F4 up, got %s",
		      keyname(rec->ubuntu[2].code));
		CHECK(rec->ubuntu[3].code == KEY_LEFTALT, "Alt+F4: ALT up last");
	}
	CHECK(rec->n_hyperos == 0, "Alt+F4 must not touch HyperOS");

	/* Ctrl+F5 with Fn held: plain KEY_F5, and it must NOT become a
	 * HyperOS XiaoAi tap even though bare F5 does. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_LEFTCTRL, 1);
	u2604_kbd_state_feed(st, KEY_F5, 1);
	u2604_kbd_state_feed(st, KEY_F5, 0);
	u2604_kbd_state_feed(st, KEY_LEFTCTRL, 0);
	CHECK(rec->n_ubuntu == 4, "Ctrl+F5: expected 4 edges, got %d",
	      rec->n_ubuntu);
	CHECK(rec->n_hyperos == 0,
	      "Ctrl+F5: Fn-held F5 must stay in Ubuntu, not become a HyperOS tap");
	if (rec->n_ubuntu == 4) {
		CHECK(rec->ubuntu[0].code == KEY_LEFTCTRL, "Ctrl+F5: CTRL first");
		CHECK(rec->ubuntu[1].code == KEY_F5 && rec->ubuntu[1].value == 1,
		      "Ctrl+F5: F5 down, got %s",
		      keyname(rec->ubuntu[1].code));
		CHECK(rec->ubuntu[3].code == KEY_LEFTCTRL, "Ctrl+F5: CTRL last");
	}

	/* WIN alone. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_LEFTMETA, 1);
	u2604_kbd_state_feed(st, KEY_LEFTMETA, 0);
	CHECK(rec->n_ubuntu == 2 && rec->ubuntu[0].code == KEY_LEFTMETA &&
	      rec->ubuntu[1].code == KEY_LEFTMETA,
	      "WIN alone must pass through as KEY_LEFTMETA");

	/* A long ordered burst must not reorder or drop anything. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	for (i = 0; i < 40; i++) {
		uint16_t c = (uint16_t)(KEY_A + (i % 26));

		u2604_kbd_state_feed(st, c, 1);
		u2604_kbd_state_feed(st, c, 0);
	}
	CHECK(rec->n_ubuntu == 80, "burst: expected 80 edges, got %d",
	      rec->n_ubuntu);
	for (i = 0; i < 40 && rec->n_ubuntu == 80; i++) {
		uint16_t c = (uint16_t)(KEY_A + (i % 26));

		CHECK(rec->ubuntu[i * 2].code == c &&
		      rec->ubuntu[i * 2].value == 1,
		      "burst %d: expected %s down", i, keyname(c));
		CHECK(rec->ubuntu[i * 2 + 1].code == c &&
		      rec->ubuntu[i * 2 + 1].value == 0,
		      "burst %d: expected %s up", i, keyname(c));
	}
}

/*
 * A release for a key that was never pressed must not be fabricated into a
 * release edge (that is how a real keyboard ends up with a stuck modifier when
 * two devices are merged: a bogus release decrements the count for a key
 * another device still holds).
 */
static void test_no_phantom_release(struct recorder *rec, u2604_kbd_state *st)
{
	printf("[I] no phantom release for a never-pressed key\n");

	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_LEFTMETA, 0);
	CHECK(rec->n_ubuntu == 0,
	      "release of an unpressed key emitted %d edge(s)", rec->n_ubuntu);

	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_F24, 0);   /* HyperOS route, never pressed */
	CHECK(rec->n_hyperos == 0,
	      "release of an unpressed HyperOS key emitted %d edge(s)",
	      rec->n_hyperos);

	/* And the peer path must not fabricate one either: releasing the Fn-layer
	 * code of a key that was never pressed must stay silent. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_F5, 0);    /* peer of bare F5 (KEY_F24) */
	CHECK(rec->n_hyperos == 0 && rec->n_ubuntu == 0,
	      "release of an unpressed Fn-layer peer emitted %d/%d edge(s)",
	      rec->n_ubuntu, rec->n_hyperos);
}

/*
 * Group J: the three views of "which codes may go to HyperOS" must be one set.
 *
 *   * the table's KBD_ROUTE_HYPEROS rules,
 *   * u2604_kbd_hyperos_codes() - what the daemon advertises on uinput,
 *   * u2604_kbd_hyperos_code_allowed() - what the daemon accepts as HOST_KEY.
 *
 * This is the assertion that stops a future route change from leaving a code
 * advertised but unaccepted (or accepted but unadvertisable). It also pins the
 * T15 inversion: the F-keys, the media/volume block and KEY_SYSRQ must all be
 * refused, because all of them now belong to Ubuntu.
 */
static void test_hyperos_convergence(void)
{
	static const uint16_t must_be_refused[] = {
		KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
		KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
		KEY_SYSRQ,
		KEY_A, KEY_LEFTMETA, KEY_SPACE, KEY_ESC,
	};
	uint16_t codes[U2604_KBD_MAX_HYPEROS];
	unsigned n, i, j;

	printf("[J] HyperOS capability / whitelist / table convergence\n");

	n = u2604_kbd_hyperos_codes(codes, U2604_KBD_MAX_HYPEROS);

	/* Every advertised code must be accepted... */
	for (i = 0; i < n; i++)
		CHECK(u2604_kbd_hyperos_code_allowed(codes[i]),
		      "code %u is advertised on uinput but rejected by the "
		      "HOST_KEY whitelist", codes[i]);

	/* ...and every HyperOS-routed rule must be advertised. */
	for (i = 0; i < U2604_KBD_N_TOTAL; i++) {
		const u2604_kbd_rule *r = u2604_kbd_rule_at(i);
		int found = 0;

		if (r->route != KBD_ROUTE_HYPEROS)
			continue;
		for (j = 0; j < n; j++)
			if (codes[j] == r->out_code)
				found = 1;
		CHECK(found, "rule '%s' routes %s to HyperOS but it is not in "
		      "the capability set", r->label, keyname(r->out_code));
	}

	/* The capability set must have no duplicates. */
	for (i = 0; i < n; i++)
		for (j = i + 1; j < n; j++)
			CHECK(codes[i] != codes[j],
			      "code %u appears twice in the capability set",
			      codes[i]);

	/* Everything routed to Ubuntu must be refused, including the bare
	 * screenshot key and the whole Fn-held F-row. */
	for (i = 0; i < sizeof(must_be_refused) / sizeof(must_be_refused[0]);
	     i++)
		CHECK(!u2604_kbd_hyperos_code_allowed(must_be_refused[i]),
		      "%s must NOT be injectable into HyperOS",
		      keyname(must_be_refused[i]));

	/* A code outside the table at all must be refused. */
	CHECK(!u2604_kbd_hyperos_code_allowed(KEY_F13),
	      "KEY_F13 is not in the table and must be refused");
	CHECK(!u2604_kbd_hyperos_code_allowed(0),
	      "code 0 (KEY_RESERVED) must be refused");

	/* A buffer smaller than the set must truncate, not overflow. */
	{
		uint16_t small[2];
		unsigned m = u2604_kbd_hyperos_codes(small, 2);

		CHECK(m == 2, "u2604_kbd_hyperos_codes must respect cap=2, "
		      "returned %u", m);
		CHECK(u2604_kbd_hyperos_code_allowed(small[0]) &&
		      u2604_kbd_hyperos_code_allowed(small[1]),
		      "truncated capability set returned a non-HyperOS code");
	}
}

/*
 * Group K: exhaustive edge symmetry over every code in the table.
 *
 * For each of the 24 codes: press, repeat, repeat, release must produce exactly
 * one down and one up, on the route the table dictates, with the code unchanged,
 * and must leave nothing held. Then a second press while already held and an
 * orphan release must both be harmless.
 */
static void test_edge_symmetry(struct recorder *rec, u2604_kbd_state *st)
{
	unsigned i;

	printf("[K] exhaustive edge symmetry over all %zu table codes\n",
	       U2604_KBD_N_TOTAL);
	for (i = 0; i < U2604_KBD_N_TOTAL; i++) {
		const u2604_kbd_rule *r = u2604_kbd_rule_at(i);
		int hyperos = r->route == KBD_ROUTE_HYPEROS;

		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);

		u2604_kbd_state_feed(st, r->in_code, 1);
		u2604_kbd_state_feed(st, r->in_code, 2);
		u2604_kbd_state_feed(st, r->in_code, 2);
		CHECK(count_stuck(st) == 1,
		      "'%s': exactly one key should be held after the press, "
		      "%d held", r->label, count_stuck(st));
		u2604_kbd_state_feed(st, r->in_code, 0);

		CHECK(count_stuck(st) == 0,
		      "'%s' left %d key(s) stuck after press/release",
		      r->label, count_stuck(st));
		CHECK(st->n_ignored_autorepeat == 2,
		      "'%s': expected 2 ignored repeats, got %lu",
		      r->label, st->n_ignored_autorepeat);

		if (hyperos) {
			CHECK(rec->n_hyperos == 2 && rec->n_ubuntu == 0,
			      "'%s': expected 2 HyperOS / 0 Ubuntu edges, got "
			      "%d/%d", r->label, rec->n_hyperos,
			      rec->n_ubuntu);
			if (rec->n_hyperos == 2)
				CHECK(rec->hyperos[0].code == r->out_code &&
				      rec->hyperos[0].value == 1 &&
				      rec->hyperos[1].code == r->out_code &&
				      rec->hyperos[1].value == 0,
				      "'%s': HyperOS edges are not a clean "
				      "%s down/up pair", r->label,
				      keyname(r->out_code));
		} else {
			CHECK(rec->n_ubuntu == 2 && rec->n_hyperos == 0,
			      "'%s': expected 2 Ubuntu / 0 HyperOS edges, got "
			      "%d/%d", r->label, rec->n_ubuntu,
			      rec->n_hyperos);
			if (rec->n_ubuntu == 2)
				CHECK(rec->ubuntu[0].code == r->out_code &&
				      rec->ubuntu[0].value == 1 &&
				      rec->ubuntu[1].code == r->out_code &&
				      rec->ubuntu[1].value == 0,
				      "'%s': Ubuntu edges are not a clean "
				      "%s down/up pair", r->label,
				      keyname(r->out_code));
		}

		/* A double press must not emit a second down, and the single
		 * release must still clear it. */
		rec_reset(rec);
		u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
		u2604_kbd_state_feed(st, r->in_code, 1);
		u2604_kbd_state_feed(st, r->in_code, 1);
		u2604_kbd_state_feed(st, r->in_code, 0);
		CHECK(count_stuck(st) == 0,
		      "'%s': double press then one release left %d key(s) "
		      "stuck", r->label, count_stuck(st));
		if (hyperos)
			CHECK(rec->n_hyperos == 2,
			      "'%s': double press should still be one tap "
			      "(got %d edges)", r->label, rec->n_hyperos);
		else
			CHECK(rec->n_ubuntu == 2,
			      "'%s': double press should be one down/up pair "
			      "(got %d edges)", r->label, rec->n_ubuntu);
	}
}

/*
 * Group L: one HID collection detaches while the other keeps the grab.
 *
 * The keyboard is two collections. If the collection that produced a press goes
 * away, no release edge can ever arrive for that key - so the teardown must
 * release exactly that collection's keys itself. A key the *surviving*
 * collection is still holding must NOT be released, or a genuinely held
 * modifier would be dropped.
 */
static void test_single_slot_teardown(struct recorder *rec, u2604_kbd_state *st)
{
	printf("[L] single-collection teardown releases only its own keys\n");

	/* Slot 0 (Xiaomi Keyboard) holds META; slot 1 (Xiaomi Consumer) holds
	 * the bare volume key. Slot 0 then goes away. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed_slot(st, KEY_LEFTMETA, 1, 0);
	u2604_kbd_state_feed_slot(st, KEY_VOLUMEUP, 1, 1);
	CHECK(st->sent_down[KEY_LEFTMETA] && st->sent_down[KEY_VOLUMEUP],
	      "both collections should have a key held before the teardown");

	rec_reset(rec);
	u2604_kbd_state_release_slot(st, 0, "selftest detach");

	CHECK(rec->n_ubuntu == 1 && rec->ubuntu[0].code == KEY_LEFTMETA &&
	      rec->ubuntu[0].value == 0,
	      "slot0 teardown should release exactly META (got %d edge(s))",
	      rec->n_ubuntu);
	CHECK(!st->sent_down[KEY_LEFTMETA], "META should be released");
	CHECK(st->sent_down[KEY_VOLUMEUP],
	      "VOLUMEUP belongs to the surviving collection and must stay held");
	CHECK(!st->press[KEY_LEFTMETA].active,
	      "slot0's press record should be cleared");
	CHECK(st->press[KEY_VOLUMEUP].active,
	      "slot1's press record must survive");

	/* The surviving collection's own release must still work afterwards. */
	rec_reset(rec);
	u2604_kbd_state_feed_slot(st, KEY_VOLUMEUP, 0, 1);
	CHECK(rec->n_ubuntu == 1 && rec->ubuntu[0].code == KEY_VOLUMEUP &&
	      rec->ubuntu[0].value == 0,
	      "the surviving collection's release should still land");
	CHECK(count_stuck(st) == 0,
	      "after both releases %d key(s) are still stuck", count_stuck(st));

	/* A HyperOS-routed key from the departing slot must be released on the
	 * HyperOS side, not the Ubuntu side. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed_slot(st, KEY_F24, 1, 1);   /* bare F5 -> HyperOS */
	CHECK(st->hyperos_down[KEY_F24], "F24 should be held on HyperOS");
	rec_reset(rec);
	u2604_kbd_state_release_slot(st, 1, "selftest detach 2");
	CHECK(rec->n_hyperos == 1 && rec->hyperos[0].code == KEY_F24 &&
	      rec->hyperos[0].value == 0,
	      "a departing slot's HyperOS key must be released on HyperOS "
	      "(got %d edge(s))", rec->n_hyperos);
	CHECK(rec->n_ubuntu == 0,
	      "a departing slot's HyperOS key must not leak to Ubuntu");
	CHECK(count_stuck(st) == 0,
	      "HyperOS slot teardown left %d key(s) stuck", count_stuck(st));

	/* Releasing a slot that holds nothing must be a silent no-op. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed_slot(st, KEY_LEFTCTRL, 1, 1);
	rec_reset(rec);
	u2604_kbd_state_release_slot(st, 0, "empty slot");
	CHECK(rec->n_ubuntu == 0 && rec->n_hyperos == 0,
	      "tearing down an idle slot emitted %d/%d edge(s)",
	      rec->n_ubuntu, rec->n_hyperos);
	CHECK(st->sent_down[KEY_LEFTCTRL],
	      "an idle slot's teardown must not touch another slot's keys");

	/* U2604_KBD_SLOT_NONE (unattributed feed) must be a no-op too, so the
	 * convenience wrapper can never be broken by a slot teardown. */
	rec_reset(rec);
	u2604_kbd_state_init(st, rec_ubuntu, rec_hyperos, rec);
	u2604_kbd_state_feed(st, KEY_LEFTALT, 1);       /* slot NONE */
	rec_reset(rec);
	u2604_kbd_state_release_slot(st, U2604_KBD_SLOT_NONE, "none");
	CHECK(rec->n_ubuntu == 0 && st->sent_down[KEY_LEFTALT],
	      "SLOT_NONE teardown must be a no-op");
}

int main(void)
{
	struct recorder rec;
	u2604_kbd_state st;

	memset(&rec, 0, sizeof(rec));

	printf("u2604-kbd-selftest: %zu bare + %zu Fn rules (%zu total)\n\n",
	       U2604_KBD_N_BARE, U2604_KBD_N_FN, U2604_KBD_N_TOTAL);

	test_table_shape();
	test_bare_frow(&rec, &st);
	test_fn_frow(&rec, &st);
	test_cross_layer_release(&rec, &st);
	test_autorepeat(&rec, &st);
	test_release_all(&rec, &st);
	test_passthrough(&rec, &st);
	test_combinations(&rec, &st);
	test_no_phantom_release(&rec, &st);
	test_hyperos_convergence();
	test_edge_symmetry(&rec, &st);
	test_single_slot_teardown(&rec, &st);

	printf("\n%d checks, %d failure(s)\n", g_checks, g_fail);
	if (g_fail == 0)
		printf("RESULT: PASS\n");
	else
		printf("RESULT: FAIL\n");
	return g_fail == 0 ? 0 : 1;
}

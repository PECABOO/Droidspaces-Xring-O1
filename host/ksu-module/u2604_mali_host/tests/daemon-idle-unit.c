/*
 * Pure-policy unit test for the idle-cost changes in u2604-kbd-grabd.c and
 * u2604-touchpad-grabd.c.  Compile twice:
 *
 *   gcc -O2 -Wall -Wextra -Werror -o /tmp/kbd-idle-unit daemon-idle-unit.c
 *   gcc -O2 -Wall -Wextra -Werror -DTEST_TP -o /tmp/tp-idle-unit daemon-idle-unit.c
 *
 * It includes the real daemon source with main renamed so the exact static
 * helper functions used by the main loop are exercised, not a copy.
 */
#define _GNU_SOURCE
#include <stdio.h>

#ifdef TEST_TP
#define main u2604_tp_daemon_main
#include "../persist/u2604-touchpad-grabd.c"
#undef main
#define DAEMON_NAME "touchpad"
#else
#define main u2604_kbd_daemon_main
#include "../persist/u2604-kbd-grabd.c"
#undef main
#define DAEMON_NAME "kbd"
#endif

static int pass;
static int fail;

static void check(const char *name, int cond)
{
	if (cond) {
		pass++;
		printf("  ok   %s\n", name);
	} else {
		fail++;
		printf("  FAIL %s\n", name);
	}
}

int main(void)
{
	printf("== %s idle-policy unit ==\n", DAEMON_NAME);

	check("scan: never scanned -> scan now",
	      should_scan_anland(0, 0, 0) == 1);
	check("scan: force overrides recent scan",
	      should_scan_anland(100, 100, 1) == 1);
	check("scan: 1999 ms is throttled",
	      should_scan_anland(2999, 1000, 0) == 0);
	check("scan: exactly 2000 ms is allowed",
	      should_scan_anland(3000, 1000, 0) == 1);
	check("scan: later is allowed",
	      should_scan_anland(5000, 1000, 0) == 1);

	check("discover: no missing device -> never",
	      should_discover(100000, 0, 0, 1) == 0);
	check("discover: first retry immediate",
	      should_discover(100, 0, 1, 0) == 1);
	check("discover: force overrides recent retry",
	      should_discover(100, 100, 1, 1) == 1);
	check("discover: 1999 ms is throttled",
	      should_discover(2999, 1000, 1, 0) == 0);
	check("discover: exactly 2000 ms is allowed",
	      should_discover(3000, 1000, 1, 0) == 1);

	check("poll: no client, no ctl -> block forever (-1)",
	      compute_poll_timeout(0, 0, 1, 0, -1, 1, 0) == -1);
	check("poll: no client, ctl open -> 1000 ms",
	      compute_poll_timeout(0, 1, 1, 0, -1, 1, 0) == 1000);
	check("poll: client + screen off -> 1000 ms",
	      compute_poll_timeout(1, 0, 0, 1234, 0, 0, 0) == 1000);
	check("poll: client + anland absent -> 500 ms",
	      compute_poll_timeout(1, 0, 1, 0, -1, 0, 0) == 500);
	check("poll: client + background oom 900 -> 250 ms",
	      compute_poll_timeout(1, 0, 1, 1234, 900, 0, 0) == 250);
	check("poll: client + unreadable oom -> 250 ms",
	      compute_poll_timeout(1, 0, 1, 1234, -1, 0, 0) == 250);
	check("poll: client + fullscreen oom 0 -> 100 ms",
	      compute_poll_timeout(1, 0, 1, 1234, 0, 0, 0) == 100);
	check("poll: client + small-window oom 101 -> 100 ms",
	      compute_poll_timeout(1, 0, 1, 1234, 101, 0, 0) == 100);
	check("poll: client + in-flight probe -> 100 ms",
	      compute_poll_timeout(1, 0, 1, 1234, 0, 0, 1) == 100);
	check("poll: client + missing device + foreground -> 500 ms",
	      compute_poll_timeout(1, 0, 1, 1234, 0, 1, 0) == 500);

	printf("== %s: pass=%d fail=%d ==\n", DAEMON_NAME, pass, fail);
	return fail ? 1 : 0;
}

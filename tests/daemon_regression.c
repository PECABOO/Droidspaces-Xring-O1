/*
 * Offline regression harness for the patched host daemon:
 *  - T34 zero-idle policy (identical 20 checks as the reference
 *    daemon-idle-unit.c, exercised against the exact patched source)
 *  - T19-FS default require_fullscreen=1 and small-window fail-safe policy
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>

#define main u2604_touchpad_daemon_main
#include "../host/ksu-module/u2604_mali_host/persist/u2604-touchpad-grabd.c"
#undef main

static int pass, fail;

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
	u2604_focus f;
	u2604_focus_result fr;
	u2604_focus_dumpsys d;

	printf("== T34 touchpad idle-policy unit (patched source) ==\n");
	check("scan: never scanned -> scan now", should_scan_anland(0, 0, 0) == 1);
	check("scan: force overrides recent scan", should_scan_anland(100, 100, 1) == 1);
	check("scan: 1999 ms is throttled", should_scan_anland(2999, 1000, 0) == 0);
	check("scan: exactly 2000 ms is allowed", should_scan_anland(3000, 1000, 0) == 1);
	check("scan: later is allowed", should_scan_anland(5000, 1000, 0) == 1);
	check("discover: no missing device -> never", should_discover(100000, 0, 0, 1) == 0);
	check("discover: first retry immediate", should_discover(100, 0, 1, 0) == 1);
	check("discover: force overrides recent retry", should_discover(100, 100, 1, 1) == 1);
	check("discover: 1999 ms is throttled", should_discover(2999, 1000, 1, 0) == 0);
	check("discover: exactly 2000 ms is allowed", should_discover(3000, 1000, 1, 0) == 1);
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

	printf("== T19-FS default + small-window fail-safe unit ==\n");
	memset(&f, 0, sizeof(f));
	u2604_focus_init(&f, ANLAND_CMDLINE);
	u2604_focus_default_fullscreen(&f, 1);
	memset(&d, 0, sizeof(d));
	u2604_focus_dumpsys_init(&d, f.package, U2604_FOCUS_CMD_DEFAULT);
	u2604_focus_dumpsys_require_fullscreen(&d, f.require_fullscreen);
	check("touchpad default require_fullscreen=1", f.require_fullscreen == 1);
	check("dumpsys probe require_fullscreen mirrors policy",
	      d.require_fullscreen == 1);
	memset(&fr, 0, sizeof(fr));
	check("small window oom=101 releases (fg=0)",
	      u2604_focus_eval(&f, 101, 1, &fr) == 0 && fr.mode == U2604_FOCUS_MODE_FREEFORM);
	check("small window oom=101 does not fork a probe", f.n_probes == 0);
	check("background oom=900 releases (fg=0)",
	      u2604_focus_eval(&f, 900, 1, &fr) == 0 &&
	      fr.mode == U2604_FOCUS_MODE_BACKGROUND);
	check("screen off releases (fg=0)",
	      u2604_focus_eval(&f, 0, 0, &fr) == 0 && fr.mode == U2604_FOCUS_MODE_OFF);
	check("no anland process releases (fg=0)",
	      u2604_focus_eval(&f, -1, 1, &fr) == 0 && fr.mode == U2604_FOCUS_MODE_OFF);
	f.enable = 0; /* no dumpsys backend: oom=0 must fail safe, never grab */
	check("oom=0 without a completed fullscreen probe fails safe (fg=0)",
	      u2604_focus_eval(&f, 0, 1, &fr) == 0);
	check("EVIOCGKEY helper rejects invalid fd",
	      tp_touch_active_ioctl(-1) == 0);

	printf("== daemon regression: pass=%d fail=%d ==\n", pass, fail);
	return fail ? 1 : 0;
}

/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-focus-test.c - PC-side unit + regression tests for u2604_focus.h.
 *
 * No adb, no device, no root. Three layers:
 *
 *   PART A   pure parser tests       (no processes at all)
 *   PART A2  probe command resolution (the Wave 2B P0 defect)
 *   PART A3  windowing-mode parsing  (a real HyperOS `dumpsys window displays`
 *                                     excerpt: freeform / fullscreen /
 *                                     multi-window / pinned / truncated)
 *   PART B   policy tests            (fake clock, fake Android backend)
 *   PART B2  fullscreen-only policy  (require_fullscreen=1: never grab a small
 *                                     window, fail-safe first tick, no stale
 *                                     fullscreen cache, env precedence)
 *   PART C   transport tests         (real fork/execv/pipe/poll against shell
 *                                     scripts that impersonate dumpsys,
 *                                     including a 30 s hang to prove the hard
 *                                     timeout kills and reaps the child)
 *   PART D   loop simulation         (the daemon's tick loop, real backend,
 *                                     real clock: full-screen, small-window
 *                                     focus, small-window focus loss, screen
 *                                     off, probe failure)
 *   PART D2  the same loop with require_fullscreen=1 and the real dump
 *
 * Exit 0 only if every check passes.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "u2604_focus.h"

/* ------------------------------------------------------------------ */
/* Harness                                                             */
/* ------------------------------------------------------------------ */

static int g_pass;
static int g_fail;
static const char *g_section = "";

static void
section (const char *name)
{
	g_section = name;
	printf ("\n--- %s ---\n", name);
}

static void
check (int cond, const char *file, int line, const char *fmt, ...)
{
	va_list ap;

	if (cond) {
		g_pass++;
		return;
	}
	g_fail++;
	printf ("  FAIL [%s] %s:%d: ", g_section, file, line);
	va_start (ap, fmt);
	vprintf (fmt, ap);
	va_end (ap);
	printf ("\n");
}

static void
ok (const char *what)
{
	g_pass++;
	printf ("  ok   %s\n", what);
}

#define CHECK(cond, ...) check ((cond), __FILE__, __LINE__, __VA_ARGS__)

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static char g_tmpdir[256];

static void
mk_tmpdir (void)
{
	const char *base = getenv ("TMPDIR");

	/* Honours TMPDIR so the same binary can also run on the tablet
	 * (TMPDIR=/data/local/tmp), where /tmp does not exist. */
	if (!base || !*base)
		base = "/tmp";
	snprintf (g_tmpdir, sizeof (g_tmpdir), "%s/u2604-focus-test-%d",
	          base, (int) getpid ());
	(void) mkdir (g_tmpdir, 0700);
}

static void
rm_tmpdir (void)
{
	/* Explicit unlinks only: this file never shells out. */
	static const char *const names[] = {
		"runs", "dump-focus", "dump-other", "dump-hang", "dump-hang2",
		"dump-hang3", "dump-127", "dump-garbage", "dump-flood",
		"dump-early", "dump-nonl", "dump-slow-ok", "dump-anland",
		"dump-anland2", "dump-systemui", "dump-closeout", "dump-fs",
	};
	size_t i;
	char path[512];

	for (i = 0; i < sizeof (names) / sizeof (names[0]); i++) {
		snprintf (path, sizeof (path), "%s/%s", g_tmpdir, names[i]);
		(void) unlink (path);
	}
	(void) rmdir (g_tmpdir);
}

/* Write an executable shell script; returns its path in `out`. */
static void
write_script (const char *name, const char *body, char *out, size_t cap)
{
	char path[512];
	int fd;
	size_t len = strlen (body);

	char tmp[512];

	snprintf (path, sizeof (path), "%s/%s", g_tmpdir, name);
	snprintf (tmp, sizeof (tmp), "%s/.tmp-%s", g_tmpdir, name);
	fd = open (tmp, O_WRONLY | O_CREAT | O_TRUNC, 0755);
	if (fd < 0) {
		printf ("  FATAL cannot create %s: %s\n", path, strerror (errno));
		exit (1);
	}
	if (write (fd, body, len) != (ssize_t) len) {
		printf ("  FATAL short write %s\n", path);
		exit (1);
	}
	close (fd);
	(void) chmod (tmp, 0755);
	if (rename (tmp, path) != 0) {
		printf ("  FATAL rename %s: %s\n", path, strerror (errno));
		exit (1);
	}
	snprintf (out, cap, "%s", path);
}

/* How many times did the fake dumpsys actually run? */
static int
script_runs (void)
{
	char path[512];
	char buf[64];
	ssize_t n;
	int fd;

	snprintf (path, sizeof (path), "%s/runs", g_tmpdir);
	fd = open (path, O_RDONLY);
	if (fd < 0)
		return 0;
	n = read (fd, buf, sizeof (buf) - 1);
	close (fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	return atoi (buf);
}

static void
script_reset_runs (void)
{
	char path[512];
	int fd;

	snprintf (path, sizeof (path), "%s/runs", g_tmpdir);
	fd = open (path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		if (write (fd, "0\n", 2) != 2) { /* ignore */ }
		close (fd);
	}
}

/* A dumpsys impersonator that counts its invocations and prints `dump`. */
static void
write_fake_dumpsys (const char *name, const char *dump, char *out, size_t cap)
{
	char body[4096];
	char counter[512];

	snprintf (counter, sizeof (counter), "%s/runs", g_tmpdir);
	snprintf (body, sizeof (body),
	          "#!/bin/sh\n"
	          "n=$(cat '%s' 2>/dev/null || echo 0)\n"
	          "echo $((n+1)) > '%s'\n"
	          "cat <<'U2604EOF'\n"
	          "%s\n"
	          "U2604EOF\n",
	          counter, counter, dump);
	write_script (name, body, out, cap);
}

static void
sleep_ms (int ms)
{
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long) (ms % 1000) * 1000000L;
	(void) nanosleep (&ts, NULL);
}

/* ------------------------------------------------------------------ */
/* PART A - parser                                                     */
/* ------------------------------------------------------------------ */

static void
test_parse (void)
{
	static const char *const pkg = "com.anland.consumer";
	struct {
		const char *name;
		const char *dump;
		int         want;
	} cases[] = {
		{ "fullscreen window focused",
		  "  mCurrentFocus=Window{2b3a4b1 u0 com.anland.consumer/com.anland.consumer.MainActivity}\n"
		  "  mFocusedApp=ActivityRecord{1a2b3c u0 com.anland.consumer/.MainActivity t42}\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "small window focused (freeform)",
		  "WINDOW MANAGER DISPLAY CONTENTS\n"
		  "  Display: mDisplayId=0\n"
		  "    mCurrentFocus=Window{9f1c2d u0 com.anland.consumer/com.anland.consumer.MainActivity}\n"
		  "    mFocusedApp=ActivityRecord{aa11 u0 com.anland.consumer/.MainActivity t7}\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "focus on systemui (status bar)",
		  "  mCurrentFocus=Window{11 u0 com.android.systemui/com.android.systemui.statusbar.phone.StatusBar}\n"
		  "  mFocusedApp=ActivityRecord{22 u0 com.anland.consumer/.MainActivity t7}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "focus on launcher",
		  "  mCurrentFocus=Window{33 u0 com.miui.home/com.miui.home.launcher.Launcher}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "focus on IME",
		  "  mCurrentFocus=Window{44 u0 com.sohu.inputmethod.sogou/.SogouIME}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "focus on system dialog",
		  "  mCurrentFocus=Window{55 u0 com.android.permissioncontroller/com.android.permissioncontroller.permission.ui.GrantPermissionsActivity}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "mCurrentFocus=null",
		  "  mCurrentFocus=null\n"
		  "  mFocusedApp=null\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "bare window title without a package",
		  "  mCurrentFocus=Window{66 u0 StatusBar}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "near-miss package name must not match",
		  "  mCurrentFocus=Window{77 u0 com.anland.consumer.debug/com.anland.consumer.debug.Main}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "suffix of another package must not match",
		  "  mCurrentFocus=Window{88 u0 notcom.anland.consumer/com.anland.consumer.Main}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "mFocusedApp only (no mCurrentFocus)",
		  "  mFocusedApp=ActivityRecord{99 u0 com.anland.consumer/.MainActivity t3}\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "dumpsys input FocusedWindow (anland)",
		  "  FocusedWindows:\n"
		  "    0: name='Window{ab u0 com.anland.consumer/com.anland.consumer.MainActivity}'\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "dumpsys input FocusedWindow (StatusBar)",
		  "  FocusedWindows:\n"
		  "    0: name='Window{cd u0 StatusBar}'\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "dumpsys input FocusedApplication (anland)",
		  "  FocusedApplications:\n"
		  "    FocusedApplication: name='ActivityRecord{ef u0 com.anland.consumer/.MainActivity t1}'\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "mResumedActivity fallback",
		  "  mResumedActivity: ActivityRecord{12 u0 com.anland.consumer/.MainActivity t9}\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "priority: mCurrentFocus beats a later mFocusedApp",
		  "  mCurrentFocus=Window{1 u0 com.android.systemui/.StatusBar}\n"
		  "  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.MainActivity t1}\n",
		  U2604_FOCUS_PROBE_OTHER },

		{ "priority: mCurrentFocus beats an earlier mFocusedApp",
		  "  mFocusedApp=ActivityRecord{2 u0 com.android.systemui/.StatusBar}\n"
		  "  mCurrentFocus=Window{1 u0 com.anland.consumer/.MainActivity}\n",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "no trailing newline still parses",
		  "  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}",
		  U2604_FOCUS_PROBE_FOCUSED },

		{ "garbage output",
		  "Permission Denial: can't dump window from pid=1234\n",
		  U2604_FOCUS_PROBE_UNPARSED },

		{ "empty output",
		  "",
		  U2604_FOCUS_PROBE_UNPARSED },
	};
	size_t i;
	char detail[256];

	section ("A. parser");

	for (i = 0; i < sizeof (cases) / sizeof (cases[0]); i++) {
		int got = u2604_focus_parse (cases[i].dump, strlen (cases[i].dump),
		                             pkg, detail, sizeof (detail));
		CHECK (got == cases[i].want,
		       "%s: got %s (%s), want %s", cases[i].name,
		       u2604_focus_probe_name (got), detail,
		       u2604_focus_probe_name (cases[i].want));
	}
	ok ("21 dumpsys shapes classified");

	/* The detail buffer must be filled with the raw value, for logs. */
	{
		const char *dump =
			"  mCurrentFocus=Window{2b3a u0 com.anland.consumer/.MainActivity}\n";
		(void) u2604_focus_parse (dump, strlen (dump), pkg, detail,
		                          sizeof (detail));
		CHECK (strstr (detail, "com.anland.consumer") != NULL,
		       "detail='%s'", detail);
	}

	/* Package-name matcher boundary cases. */
	CHECK (u2604_focus_pkg_match ("com.anland.consumer/x", pkg), "slash");
	CHECK (u2604_focus_pkg_match ("com.anland.consumer:remote/x", pkg), "colon");
	CHECK (u2604_focus_pkg_match ("{u0 com.anland.consumer}", pkg), "brace");
	CHECK (!u2604_focus_pkg_match ("com.anland.consumer.debug/x", pkg), "dot");
	CHECK (!u2604_focus_pkg_match ("xcom.anland.consumer/x", pkg), "prefix");
	ok ("package boundary matcher");

	/* Early-stop detector: only complete, authoritative lines count. */
	CHECK (!u2604_focus_buf_ready ("  mCurrentFocus=Window{1", 21),
	       "incomplete line must not count as ready");
	CHECK (u2604_focus_buf_ready ("  mCurrentFocus=Window{1 u0 x}\n", 31),
	       "complete line must count as ready");
	CHECK (!u2604_focus_buf_ready ("  FocusedWindow: 0: name='x'\n", 29),
	       "weak marker must not trigger the early stop");
	ok ("early-stop detector");

	/* A 64 KiB buffer with the marker at the very end must still parse. */
	{
		char *big = malloc (U2604_FOCUS_BUF_CAP);
		int got;

		const char *needle =
			"\n  mCurrentFocus=Window{1 u0 com.anland.consumer/.M}\n";

		memset (big, 'x', U2604_FOCUS_BUF_CAP - 1);
		memcpy (big + 1000, needle, strlen (needle));
		big[U2604_FOCUS_BUF_CAP - 1] = '\0';
		got = u2604_focus_parse (big, U2604_FOCUS_BUF_CAP - 1, pkg,
		                         NULL, 0);
		CHECK (got == U2604_FOCUS_PROBE_FOCUSED, "large buffer parse: %s",
		       u2604_focus_probe_name (got));
		free (big);
	}
	ok ("64 KiB buffer parse");
}

/* ------------------------------------------------------------------ */
/* PART A2 - command resolution (the Wave 2B P0 defect)                */
/* ------------------------------------------------------------------ */

/*
 * Is there a real `dumpsys` on this host? On the PC usually not; on the tablet
 * /system/bin/dumpsys always exists. Both are handled: when nothing is found
 * the resolver falls back to the Android default, which is exactly the string
 * the device would have resolved anyway.
 */
static int
host_has_dumpsys (void)
{
	static const char *const dirs[] = {
		"/system/bin", "/vendor/bin", "/usr/bin", "/bin",
	};
	size_t i;

	for (i = 0; i < sizeof (dirs) / sizeof (dirs[0]); i++) {
		char cand[96];

		snprintf (cand, sizeof (cand), "%s/dumpsys", dirs[i]);
		if (access (cand, X_OK) == 0)
			return 1;
	}
	return 0;
}

static const char *
base_name (const char *p)
{
	const char *s = strrchr (p, '/');

	return s ? s + 1 : p;
}

/*
 * The daemon must exec the dumpsys *binary* and pass "window" / "displays" as
 * arguments. Wave 2B found the shipped default ("window displays") resolving to
 * /system/bin/window, which HyperOS does not ship, so every probe failed to
 * start and the small-window path was dead. These checks pin the fix:
 *
 *   argv[0] == /system/bin/dumpsys
 *   argv[1] == window
 *   argv[2] == displays
 *   argv[3] == NULL
 *
 * and never, under any spelling, /system/bin/window.
 */
static void
test_cmd_resolve (void)
{
	u2604_focus_dumpsys d;
	int found = host_has_dumpsys ();

	section ("A2. probe command resolution (default + legacy + custom)");

	/* --- A2.1 the shipped default ------------------------------ */
	unsetenv ("U2604_FOCUS_CMD");
	CHECK (strcmp (U2604_FOCUS_CMD_DEFAULT, "dumpsys window displays") == 0,
	       "U2604_FOCUS_CMD_DEFAULT is '%s', want 'dumpsys window displays'",
	       U2604_FOCUS_CMD_DEFAULT);

	/* The not-found branch must land on the Android path, whatever this
	 * host happens to have installed. This is the exact string the tablet
	 * resolves, and the one a stale PC build must never get wrong. */
	{
		char out[96];

		CHECK (u2604_focus_which ("u2604-no-such-binary-xyz", out,
		                          sizeof (out)) == 0,
		       "u2604_focus_which() claimed to find an impossible name");
		CHECK (strcmp (out, "/system/bin/u2604-no-such-binary-xyz") == 0,
		       "fallback path is '%s', want '/system/bin/...'", out);
		CHECK (u2604_focus_which ("/opt/x/y", out, sizeof (out)) == 1 &&
		       strcmp (out, "/opt/x/y") == 0,
		       "explicit path was rewritten into '%s'", out);
	}
	ok ("u2604_focus_which: Android default, explicit path kept verbatim");

	u2604_focus_dumpsys_init (&d, "com.anland.consumer",
	                          U2604_FOCUS_CMD_DEFAULT);
	CHECK (d.ntok == 3, "default split into %d tokens, want 3", d.ntok);
	CHECK (d.argv[0] == d.exe, "argv[0] is not the resolved exe");
	{
		const char *b = base_name (d.exe);

		CHECK (strcmp (b, "dumpsys") == 0,
		       "argv[0] basename is '%s', want 'dumpsys' (%s)", b, d.exe);
		if (!found)
			CHECK (strcmp (d.exe, "/system/bin/dumpsys") == 0,
			       "argv[0] is '%s', want '/system/bin/dumpsys'", d.exe);
	}
	CHECK (d.argv[1] && strcmp (d.argv[1], "window") == 0,
	       "argv[1] is '%s', want 'window'", d.argv[1] ? d.argv[1] : "(null)");
	CHECK (d.argv[2] && strcmp (d.argv[2], "displays") == 0,
	       "argv[2] is '%s', want 'displays'",
	       d.argv[2] ? d.argv[2] : "(null)");
	CHECK (d.argv[3] == NULL, "argv[3] is not NULL");
	CHECK (strcmp (d.exe, "/system/bin/window") != 0,
	       "argv[0] is '/system/bin/window' — the Wave 2B defect is back");
	CHECK (!u2604_focus_is_dumpsys_subcmd (base_name (d.exe)),
	       "'%s' was mistaken for a dumpsys subcommand", base_name (d.exe));
	ok ("default 'dumpsys window displays' -> dumpsys argv[1]=window argv[2]=displays");

	/* --- A2.2 the legacy spelling must still work --------------- */
	/*      "window displays" names a subcommand, not a binary:    */
	/*      prepend dumpsys, keep the word as an argument.         */
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", "window displays");
	CHECK (d.ntok == 2, "legacy split into %d tokens, want 2", d.ntok);
	CHECK (strcmp (base_name (d.exe), "dumpsys") == 0,
	       "legacy argv[0] basename is '%s', want 'dumpsys'",
	       base_name (d.exe));
	CHECK (d.argv[1] && strcmp (d.argv[1], "window") == 0,
	       "legacy argv[1] is '%s', want 'window'",
	       d.argv[1] ? d.argv[1] : "(null)");
	CHECK (d.argv[2] && strcmp (d.argv[2], "displays") == 0,
	       "legacy argv[2] is '%s', want 'displays'",
	       d.argv[2] ? d.argv[2] : "(null)");
	CHECK (d.argv[3] == NULL, "legacy argv[3] is not NULL");
	{
		const char *b = base_name (d.exe);

		CHECK (strcmp (b, "window") != 0,
		       "legacy 'window displays' resolved to a binary named window");
	}
	ok ("legacy 'window displays' is repaired into dumpsys window displays");

	CHECK (u2604_focus_is_dumpsys_subcmd ("window"), "'window' not a subcmd");
	CHECK (u2604_focus_is_dumpsys_subcmd ("input"), "'input' not a subcmd");
	CHECK (!u2604_focus_is_dumpsys_subcmd ("dumpsys"),
	       "'dumpsys' must not be classified as a subcommand");
	CHECK (!u2604_focus_is_dumpsys_subcmd ("myprobe"),
	       "'myprobe' must not be classified as a subcommand");
	ok ("subcommand classifier");

	/* --- A2.3 U2604_FOCUS_CMD overrides the default ------------- */
	setenv ("U2604_FOCUS_CMD", "input", 1);
	u2604_focus_dumpsys_init (&d, "com.anland.consumer",
	                          U2604_FOCUS_CMD_DEFAULT);
	CHECK (strcmp (base_name (d.exe), "dumpsys") == 0,
	       "custom 'input' argv[0] basename is '%s', want 'dumpsys'",
	       base_name (d.exe));
	CHECK (d.argv[1] && strcmp (d.argv[1], "input") == 0,
	       "custom argv[1] is '%s', want 'input'",
	       d.argv[1] ? d.argv[1] : "(null)");
	CHECK (d.argv[2] == NULL, "custom 'input' argv[2] is not NULL");
	ok ("U2604_FOCUS_CMD='input' -> dumpsys input");

	/* --- A2.4 explicit absolute path wins verbatim -------------- */
	setenv ("U2604_FOCUS_CMD", "/system/bin/dumpsys window displays", 1);
	u2604_focus_dumpsys_init (&d, "com.anland.consumer",
	                          U2604_FOCUS_CMD_DEFAULT);
	CHECK (strcmp (d.exe, "/system/bin/dumpsys") == 0,
	       "explicit path is '%s', want '/system/bin/dumpsys'", d.exe);
	CHECK (d.argv[1] && strcmp (d.argv[1], "window") == 0,
	       "explicit argv[1] is '%s', want 'window'",
	       d.argv[1] ? d.argv[1] : "(null)");
	CHECK (d.argv[2] && strcmp (d.argv[2], "displays") == 0,
	       "explicit argv[2] is '%s', want 'displays'",
	       d.argv[2] ? d.argv[2] : "(null)");
	CHECK (d.argv[3] == NULL, "explicit argv[3] is not NULL");
	ok ("explicit '/system/bin/dumpsys window displays' kept verbatim");

	/* --- A2.5 a script path (what the tests and operators use) -- */
	setenv ("U2604_FOCUS_CMD", "/tmp/u2604-fake-dumpsys window displays", 1);
	u2604_focus_dumpsys_init (&d, "com.anland.consumer",
	                          U2604_FOCUS_CMD_DEFAULT);
	CHECK (strcmp (d.exe, "/tmp/u2604-fake-dumpsys") == 0,
	       "script exe is '%s'", d.exe);
	CHECK (d.argv[1] && strcmp (d.argv[1], "window") == 0,
	       "script argv[1] is '%s'",
	       d.argv[1] ? d.argv[1] : "(null)");
	ok ("operator-supplied script path is exec'd as given");

	/* --- A2.6 empty / whitespace command degrades safely -------- */
	setenv ("U2604_FOCUS_CMD", "   ", 1);
	u2604_focus_dumpsys_init (&d, "com.anland.consumer",
	                          U2604_FOCUS_CMD_DEFAULT);
	CHECK (d.argv[0] == NULL, "blank command produced an argv[0]");
	ok ("blank command leaves argv[0] NULL (=> probe fails safe)");

	/* Leave the environment as we found it: the transport tests pass
	 * an explicit script path and must not be overridden. */
	unsetenv ("U2604_FOCUS_CMD");
}

/* ------------------------------------------------------------------ */
/* PART A3 - windowing mode of the focused task (real HyperOS dump)    */
/* ------------------------------------------------------------------ */

#define TP_PKG "com.anland.consumer"

/*
 * A faithful excerpt of `dumpsys window displays` captured on the tablet
 * (HyperOS OS4.0.5.0, 3200x2136). Task #356 is Anland in a small window; the
 * traps that matter are kept verbatim:
 *
 *   - mImeLayeringTarget also names com.anland.consumer (a window, not focus)
 *   - overrideConfig says mWindowingMode=fullscreen, twice
 *   - task #358 is mode=fullscreen although its TaskFragments are
 *     mode=multi-window (MIUI parallel view)
 *   - #356 / #35 / #359 / #5 differ only in digits
 *   - one whole visible task (#35) is mode=pinned
 *
 * The `%s` is the windowing mode of Anland's own task line.
 */
static const char hyperos_dump_fmt[] =
"WINDOW MANAGER DISPLAY CONTENTS (dumpsys window displays)\n"
"  Display: mDisplayId=0 (organized)\n"
"    init=2136x3200 360dpi mMinSizeOfResizeableTaskDp=200 base=2136x3200 359dpi cur=3200x2136 app=3200x2136 rng=2136x2136-3200x3200\n"
"    deferred=false mLayoutNeeded=false\n"
"  overrideConfig={1.1 ?mcc0mnc [zh_CN] ldltr sw952dp w1426dp h952dp 359dpi xlrg winConfig={ mBounds=Rect(0, 0 - 3200, 2136) mWindowingMode=fullscreen mActivityType=undefined } screenType=0/o}\n"
"  mSleeping=false mAllSleepTokens=[]\n"
"  mLayoutSeq=5208\n"
"  mImeWindow=Window{8b28e13 u0 InputMethod}\n"
"  mImeLayeringTarget=Window{df96979 u0 com.anland.consumer/com.anland.consumer.SecondaryActivity}\n"
"  mCurrentFocus=Window{df96979 u0 com.anland.consumer/com.anland.consumer.SecondaryActivity}\n"
"  mFocusedApp=ActivityRecord{135211314 u0 com.anland.consumer/.SecondaryActivity t356}\n"
"  mFixedRotationLaunchingApp=null\n"
"\n"
"  mHoldScreenWindow=Window{df96979 u0 com.anland.consumer/com.anland.consumer.SecondaryActivity}\n"
"  mObscuringWindow=null\n"
"\n"
"  Task display areas in top down Z order:\n"
"    TaskDisplayArea DefaultTaskDisplayArea\n"
"      overrideConfig={0.0 ?mcc0mnc winConfig={ mBounds=Rect(0, 0 - 0, 0) mWindowingMode=fullscreen } screenType=-2/0}\n"
"      mPreferredTopFocusableRootTask=Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity}\n"
"      mLastFocusedRootTask=Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity}\n"
"      Application tokens in top down Z order:\n"
"      * Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity U=0 visible=true visibleRequested=true mode=%s translucent=false sz=1}\n"
"        2 LocalInsetsSources\n"
"        bounds=[44,70][3244,2206]\n"
"        * ActivityRecord{135211314 u0 com.anland.consumer/.SecondaryActivity t356}\n"
"      * Task{d50028a #358 type=standard A=10062:com.coolapk.market U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=3}\n"
"        bounds=[0,0][3200,2136]\n"
"        * TaskFragment{d89ec39 mode=fullscreen organizerUid=10062 organizerProc=com.coolapk.market}\n"
"          * ActivityRecord{1315573 u0 com.coolapk.market/.view.message.ChattingActivity t358}\n"
"        * TaskFragment{a909b87 mode=multi-window organizerUid=10062 organizerProc=com.coolapk.market}\n"
"          * ActivityRecord{171693979 u0 com.coolapk.market/.view.base.SimpleActivity t358}\n"
"      * Task{ff85e7a #5 name=Bubbles type=undefined U=0 visible=false visibleRequested=false mode=multi-window translucent=true sz=1}\n"
"      * Task{8f82642 #35 type=standard A=10322:tv.danmaku.bili U=0 visible=true visibleRequested=true mode=pinned translucent=false sz=1}\n"
"      * Task{1f4774 #359 type=standard A=10256:com.tencent.mm U=0 visible=false visibleRequested=false mode=fullscreen translucent=true sz=2}\n";

static const char *
hyperos_dump (const char *anland_mode)
{
	static char buf[8192];

	snprintf (buf, sizeof (buf), hyperos_dump_fmt, anland_mode);
	return buf;
}

/* The same dump with the focus on another app (task #358, fullscreen). */
static const char hyperos_dump_other[] =
"WINDOW MANAGER DISPLAY CONTENTS (dumpsys window displays)\n"
"  mCurrentFocus=Window{a6773ea u0 com.coolapk.market/com.coolapk.market.view.message.ChattingActivity}\n"
"  mFocusedApp=ActivityRecord{1315573 u0 com.coolapk.market/.view.message.ChattingActivity t358}\n"
"      mPreferredTopFocusableRootTask=Task{d50028a #358 type=standard A=10062:com.coolapk.market}\n"
"      mLastFocusedRootTask=Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity}\n"
"      * Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity U=0 visible=true visibleRequested=true mode=freeform translucent=false sz=1}\n"
"      * Task{d50028a #358 type=standard A=10062:com.coolapk.market U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=3}\n";

/* Everything up to and including mFocusedApp - i.e. no Task block at all. */
static const char hyperos_dump_truncated[] =
"WINDOW MANAGER DISPLAY CONTENTS (dumpsys window displays)\n"
"  Display: mDisplayId=0 (organized)\n"
"  mImeWindow=Window{8b28e13 u0 InputMethod}\n"
"  mCurrentFocus=Window{df96979 u0 com.anland.consumer/com.anland.consumer.SecondaryActivity}\n"
"  mFocusedApp=ActivityRecord{135211314 u0 com.anland.consumer/.SecondaryActivity t356}\n";

/* mFocusedApp without a task id: the visible-task fallback must apply. */
static const char hyperos_dump_no_id[] =
"  mCurrentFocus=Window{df96979 u0 com.anland.consumer/com.anland.consumer.SecondaryActivity}\n"
"  mFocusedApp=ActivityRecord{135211314 u0 com.anland.consumer/.SecondaryActivity}\n"
"      * Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity U=0 visible=false visibleRequested=false mode=freeform translucent=true sz=1}\n"
"      * Task{0ff10e5 #400 type=standard I=com.anland.consumer/.MainActivity U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=1}\n";

static void
test_window_mode (void)
{
	const char *pkg = TP_PKG;
	const char *d;
	char line[512];
	int win = -1;
	size_t len;

	section ("A3. windowing mode of the focused task (real HyperOS dump)");

	/* --- freeform: the T19-FS bug ---------------------------------- */
	d = hyperos_dump ("freeform");
	len = strlen (d);
	CHECK (u2604_focus_parse_full (d, len, pkg, NULL, 0, &win) ==
	       U2604_FOCUS_PROBE_FOCUSED, "freeform dump lost the focus");
	CHECK (win == U2604_FOCUS_WIN_FREEFORM, "window_mode=%s, want freeform",
	       u2604_focus_window_mode_name (win));
	CHECK (u2604_focus_focused_task_id (d, len, pkg) == 356,
	       "task id=%ld, want 356 (mFocusedApp t356)",
	       u2604_focus_focused_task_id (d, len, pkg));
	CHECK (u2604_focus_task_window_mode (d, len, pkg, line, sizeof (line)) ==
	       U2604_FOCUS_WIN_FREEFORM && strstr (line, "#356") != NULL &&
	       strstr (line, "mode=freeform") != NULL,
	       "task line='%s'", line);

	/* The IME-layering window and the overrideConfig blob both name the
	 * app / say fullscreen; neither may decide the answer. */
	CHECK (strstr (d, "mWindowingMode=fullscreen") != NULL,
	       "fixture lost its mWindowingMode trap");
	CHECK (win != U2604_FOCUS_WIN_FULLSCREEN,
	       "overrideConfig's mWindowingMode=fullscreen leaked into the verdict");

	/* --- fullscreen ------------------------------------------------- */
	d = hyperos_dump ("fullscreen");
	CHECK (u2604_focus_parse_window_mode (d, strlen (d), pkg) ==
	       U2604_FOCUS_WIN_FULLSCREEN, "mode=fullscreen task not recognised");
	ok ("freeform vs fullscreen decided from the `* Task{` line");

	/* --- multi-window / pinned / unknown tokens -------------------- */
	CHECK (u2604_focus_parse_window_mode (hyperos_dump ("multi-window"),
	                                      strlen (hyperos_dump ("multi-window")),
	                                      pkg) == U2604_FOCUS_WIN_MULTI_WINDOW,
	       "mode=multi-window not recognised");
	CHECK (u2604_focus_parse_window_mode (hyperos_dump ("pinned"),
	                                      strlen (hyperos_dump ("pinned")),
	                                      pkg) == U2604_FOCUS_WIN_PINNED,
	       "mode=pinned not recognised");
	CHECK (u2604_focus_parse_window_mode (hyperos_dump ("freeformX"),
	                                      strlen (hyperos_dump ("freeformX")),
	                                      pkg) == U2604_FOCUS_WIN_UNKNOWN,
	       "mode=freeformX must not match mode=freeform");
	CHECK (u2604_focus_parse_window_mode (hyperos_dump (""),
	                                      strlen (hyperos_dump ("")),
	                                      pkg) == U2604_FOCUS_WIN_UNKNOWN,
	       "an empty mode= must be unknown, never fullscreen");
	ok ("multi-window / pinned / malformed mode= classified");

	/* --- a TaskFragment's mode must never win ---------------------- */
	d = hyperos_dump ("fullscreen");
	CHECK (strstr (d, "TaskFragment{a909b87 mode=multi-window") != NULL &&
	       u2604_focus_parse_window_mode (d, strlen (d), pkg) ==
	       U2604_FOCUS_WIN_FULLSCREEN,
	       "MIUI parallel-view TaskFragment mode=multi-window overrode the task");
	ok ("nested TaskFragment{mode=multi-window} inside a fullscreen task");

	/* --- task-id boundary: #35 is not #356 ------------------------ */
	d = hyperos_dump ("freeform");
	len = strlen (d);
	{
		const char *ls = NULL;
		size_t llen = 0;

		CHECK (u2604_focus_find_task_line (d, len, pkg, 356, &ls, &llen) == 1,
		       "#356 not found");
		CHECK (u2604_focus_find_task_line (d, len, pkg, 35, &ls, &llen) == 1 &&
		       u2604_focus_memfind (ls, llen, "#35 ") != NULL,
		       "#35 must match its own task, not #356");
		CHECK (u2604_focus_find_task_line (d, len, pkg, 3, &ls, &llen) == 0,
		       "#3 must not match #356/#35/#358");
	}
	ok ("#<digits> boundary: #3, #35 and #356 stay distinct");

	/* --- focus on another app ------------------------------------- */
	len = strlen (hyperos_dump_other);
	CHECK (u2604_focus_parse_full (hyperos_dump_other, len, pkg, NULL, 0,
	                               &win) == U2604_FOCUS_PROBE_OTHER,
	       "coolapk-focused dump must classify as OTHER");
	CHECK (win == U2604_FOCUS_WIN_UNKNOWN,
	       "mode must be UNKNOWN when the focus is not ours (%s)",
	       u2604_focus_window_mode_name (win));
	/* ... but the diagnostic view (pkg == NULL) still sees the real mode */
	CHECK (u2604_focus_parse_window_mode (hyperos_dump_other, len, NULL) ==
	       U2604_FOCUS_WIN_FULLSCREEN,
	       "diagnostic mode of the focused (foreign) task is not fullscreen");
	ok ("focus elsewhere: OTHER + no window mode for the policy");

	/* --- no task id: fall back to the visible task of our package -- */
	d = hyperos_dump_no_id;
	CHECK (u2604_focus_parse_window_mode (d, strlen (d), pkg) ==
	       U2604_FOCUS_WIN_FULLSCREEN,
	       "without a task id the visible task of the package must be used");

	/* --- truncated dump: no Task block ---------------------------- */
	d = hyperos_dump_truncated;
	len = strlen (d);
	CHECK (u2604_focus_parse (d, len, pkg, NULL, 0) == U2604_FOCUS_PROBE_FOCUSED,
	       "truncated dump lost the focus");
	CHECK (u2604_focus_parse_window_mode (d, len, pkg) == U2604_FOCUS_WIN_UNKNOWN,
	       "a dump without a Task block must be UNKNOWN, not fullscreen");
	ok ("missing Task block => UNKNOWN (=> release)");

	/* --- early-stop predicate ------------------------------------- */
	{
		const char *full = hyperos_dump ("fullscreen");
		size_t cut;

		cut = (size_t) (strstr (full, "mFocusedApp=") - full);
		cut += strlen ("mFocusedApp=ActivityRecord{135211314 u0 com.anland.consumer/.SecondaryActivity t356}\n");
		CHECK (!u2604_focus_buf_ready_full (full, cut, pkg),
		       "stopped reading before the Task block");
		CHECK (u2604_focus_buf_ready (full, cut),
		       "the keyboard path must still stop at mCurrentFocus");
		cut = (size_t) (strstr (full, "* Task{b4f77df #356") - full);
		cut += strlen ("* Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=1}\n");
		CHECK (u2604_focus_buf_ready_full (full, cut, pkg),
		       "the fullscreen answer was complete but not accepted");
	}
	ok ("require_fullscreen early stop waits for the `* Task{` block");
}

/* ------------------------------------------------------------------ */
/* PART B - policy with a fake backend                                 */
/* ------------------------------------------------------------------ */

enum {
	FAKE_INSTANT_FOCUSED = 0,
	FAKE_INSTANT_OTHER,
	FAKE_FAIL_START,
	FAKE_NEVER,
	FAKE_DELAY_FOCUSED,   /* completes after `delay` poll calls */
};

typedef struct {
	int  mode;
	int  delay;
	int  wmode;           /* U2604_FOCUS_WIN_* answers window_mode() */
	int  starts;
	int  polls;
	int  cancels;
	int  pending;
	int  verdict;
	int  status;
} fake_android;

static int
fake_start (void *ctx, int timeout_ms)
{
	fake_android *fa = ctx;

	(void) timeout_ms;
	fa->starts++;
	switch (fa->mode) {
	case FAKE_FAIL_START:
		fa->status = U2604_FOCUS_PROBE_FAILED;
		return -1;
	case FAKE_INSTANT_FOCUSED:
		fa->verdict = 1;
		fa->status = U2604_FOCUS_PROBE_FOCUSED;
		fa->pending = 0;
		return 0;
	case FAKE_INSTANT_OTHER:
		fa->verdict = 0;
		fa->status = U2604_FOCUS_PROBE_OTHER;
		fa->pending = 0;
		return 0;
	case FAKE_NEVER:
		fa->pending = -1;
		return 0;
	default:
		fa->verdict = 1;
		fa->status = U2604_FOCUS_PROBE_FOCUSED;
		fa->pending = fa->delay;
		return 0;
	}
}

static int
fake_window_mode (void *ctx)
{
	fake_android *fa = ctx;

	return fa->wmode;
}

static int
fake_poll (void *ctx, int *verdict, int *status)
{
	fake_android *fa = ctx;

	fa->polls++;
	if (fa->pending < 0)
		return 0;              /* never finishes */
	if (fa->pending > 0) {
		fa->pending--;
		return 0;
	}
	*verdict = fa->verdict;
	if (status)
		*status = fa->status;
	return 1;
}

static void
fake_cancel (void *ctx)
{
	fake_android *fa = ctx;

	fa->cancels++;
	fa->pending = -1;
}

static int64_t
fake_clock (void *user)
{
	return *(int64_t *) user;
}

static void
test_policy (void)
{
	u2604_focus f;
	u2604_focus_backend be;
	fake_android fa;
	u2604_focus_result r;
	int64_t now = 1000000;

	section ("B. policy");

	/* --- B1: full-screen fast path, zero probes ------------------- */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_INSTANT_FOCUSED;
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_clock (&f, fake_clock, &now);
	memset (&be, 0, sizeof (be));
	be.ctx = &fa;
	be.start = fake_start;
	be.poll = fake_poll;
	be.cancel = fake_cancel;
	be.fd = NULL;
	be.window_mode = fake_window_mode;
	u2604_focus_set_backend (&f, &be);

	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1, "oom=0 must grab");
	CHECK (r.mode == U2604_FOCUS_MODE_FULLSCREEN, "mode=%d", r.mode);
	CHECK (fa.starts == 0, "full-screen path forked %d probes", fa.starts);
	CHECK (f.n_probes == 0, "n_probes=%lu", f.n_probes);
	ok ("B1 oom=0 full-screen fast path: grab, 0 probes, 0 forks");

	/* --- B2: small window, focus confirmed ----------------------- */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_INSTANT_FOCUSED;
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);

	/* First tick: unknown -> release (fail safe), probe started. */
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0,
	       "first small-window tick must be fail-safe (release)");
	CHECK (r.mode == U2604_FOCUS_MODE_FREEFORM, "mode=%d", r.mode);
	CHECK (f.in_flight == 1, "probe should be in flight");
	CHECK (u2604_focus_service (&f) == 1, "probe should complete");
	/* Second tick: confirmed -> grab. */
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 1,
	       "small window with focus on anland must grab");
	CHECK (fa.starts == 1, "starts=%d", fa.starts);
	ok ("B2 oom=101 + focus=anland: grab after one probe");

	/* --- B3: cached verdict, rate limited ------------------------ */
	{
		int before = fa.starts;
		int i;
		int grabbed = 1;

		for (i = 0; i < 10; i++) {
			now += 20;                 /* 200 ms of ticks */
			if (u2604_focus_eval (&f, 101, 1, &r) != 1)
				grabbed = 0;
			(void) u2604_focus_service (&f);
		}
		CHECK (grabbed == 1, "cached verdict must keep the grab");
		CHECK (fa.starts == before,
		       "10 ticks in 200 ms started %d extra probes",
		       fa.starts - before);
	}
	ok ("B3 cached verdict: no re-probe inside interval/ttl");

	/* --- B4: ttl expiry triggers a fresh probe ------------------- */
	{
		int before = fa.starts;

		now += f.ttl_ms + 1;
		(void) u2604_focus_eval (&f, 101, 1, &r);
		CHECK (fa.starts == before + 1,
		       "expired verdict must trigger a probe (%d)", fa.starts - before);
		(void) u2604_focus_service (&f);
	}
	ok ("B4 expired verdict re-probes");

	/* --- B5: focus moved to another app -> release --------------- */
	fa.mode = FAKE_INSTANT_OTHER;
	now += f.ttl_ms + 1;
	(void) u2604_focus_eval (&f, 102, 1, &r);
	(void) u2604_focus_service (&f);
	now += 1;
	CHECK (u2604_focus_eval (&f, 102, 1, &r) == 0,
	       "focus elsewhere must release (oom=102)");
	CHECK (r.mode == U2604_FOCUS_MODE_FREEFORM, "mode=%d", r.mode);
	ok ("B5 oom=102 + focus=other: release");

	/* --- B6: probe failure -> release (I5) ---------------------- */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_INSTANT_FOCUSED;
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);
	(void) u2604_focus_eval (&f, 101, 1, &r);
	(void) u2604_focus_service (&f);
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 1, "precondition: grabbed");

	fa.mode = FAKE_FAIL_START;
	now += f.ttl_ms + 1;
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0,
	       "probe that cannot start must release");
	CHECK (r.reason && strstr (r.reason, "failed"), "reason='%s'", r.reason);
	CHECK (f.n_failed >= 1, "n_failed=%lu", f.n_failed);
	ok ("B6 probe start failure -> fail-safe release");

	/* --- B7: probe never completes -> wedged, release ----------- */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_NEVER;
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);
	(void) u2604_focus_eval (&f, 101, 1, &r);
	CHECK (f.in_flight == 1, "probe in flight");
	now += f.timeout_ms + f.ttl_ms + 1;
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0,
	       "wedged probe must release");
	CHECK (r.reason && strstr (r.reason, "wedged"), "reason='%s'", r.reason);
	CHECK (fa.cancels >= 1, "wedged probe must be cancelled (%d)", fa.cancels);
	CHECK (f.in_flight == 0, "in_flight must be cleared");
	ok ("B7 wedged probe -> cancel + fail-safe release");

	/* --- B8: screen off always releases (I1) -------------------- */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_INSTANT_FOCUSED;
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);
	(void) u2604_focus_eval (&f, 101, 1, &r);
	(void) u2604_focus_service (&f);
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 1, "precondition: grabbed");
	CHECK (u2604_focus_eval (&f, 101, 0, &r) == 0, "screen off must release");
	CHECK (r.reason && strstr (r.reason, "screen off"), "reason='%s'", r.reason);
	CHECK (f.have_verdict == 0, "screen off must drop the cached verdict");
	CHECK (u2604_focus_eval (&f, 0, 0, &r) == 0,
	       "screen off beats the full-screen fast path");
	ok ("B8 screen off overrides everything");

	/* --- B9: oom outside the band, no probe (I3) ---------------- */
	{
		int vals[] = { 900, 1000, 251, -1000, -1 };
		size_t i;

		memset (&fa, 0, sizeof (fa));
		fa.mode = FAKE_INSTANT_FOCUSED;
		u2604_focus_init (&f, "com.anland.consumer");
		u2604_focus_set_clock (&f, fake_clock, &now);
		u2604_focus_set_backend (&f, &be);
		for (i = 0; i < sizeof (vals) / sizeof (vals[0]); i++) {
			now += 10000;
			CHECK (u2604_focus_eval (&f, vals[i], 1, &r) == 0,
			       "oom=%d must release", vals[i]);
			CHECK (fa.starts == 0, "oom=%d started a probe", vals[i]);
		}
	}
	ok ("B9 background/cached/unknown oom: release without probing");

	/* --- B10: band edges --------------------------------------- */
	{
		int lo = 1, hi = 250;

		memset (&fa, 0, sizeof (fa));
		fa.mode = FAKE_INSTANT_FOCUSED;
		u2604_focus_init (&f, "com.anland.consumer");
		u2604_focus_set_clock (&f, fake_clock, &now);
		u2604_focus_set_backend (&f, &be);
		now += 10000;
		(void) u2604_focus_eval (&f, lo, 1, &r);
		CHECK (r.mode == U2604_FOCUS_MODE_FREEFORM, "lo edge mode=%d", r.mode);
		(void) u2604_focus_service (&f);
		now += 10000;
		(void) u2604_focus_eval (&f, hi, 1, &r);
		CHECK (r.mode == U2604_FOCUS_MODE_FREEFORM, "hi edge mode=%d", r.mode);
		now += 10000;
		(void) u2604_focus_eval (&f, hi + 1, 1, &r);
		CHECK (r.mode == U2604_FOCUS_MODE_BACKGROUND, "hi+1 mode=%d", r.mode);
	}
	ok ("B10 perceptible band edges 1..250");

	/* --- B11: disabled probe means release --------------------- */
	{
		u2604_focus f2;
		u2604_focus_result r2;

		memset (&fa, 0, sizeof (fa));
		fa.mode = FAKE_INSTANT_FOCUSED;
		u2604_focus_init (&f2, "com.anland.consumer");
		u2604_focus_set_clock (&f2, fake_clock, &now);
		u2604_focus_set_backend (&f2, &be);
		f2.enable = 0;
		now += 10000;
		CHECK (u2604_focus_eval (&f2, 101, 1, &r2) == 0,
		       "disabled probe must release");
		CHECK (fa.starts == 0, "disabled probe still forked");
		CHECK (u2604_focus_eval (&f2, 0, 1, &r2) == 1,
		       "disabled probe must not affect the fast path");
	}
	ok ("B11 U2604_FOCUS_ENABLE=0: small window released, full screen kept");

	/* --- B12: transition small-window -> full-screen cancels ---- */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_NEVER;
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);
	now += 10000;
	(void) u2604_focus_eval (&f, 101, 1, &r);
	CHECK (f.in_flight == 1, "probe in flight");
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1, "full screen grabs");
	CHECK (f.in_flight == 0, "full-screen must cancel the small-window probe");
	ok ("B12 leaving small-window mode cancels the probe");
}


/* ------------------------------------------------------------------ */
/* PART B2 - require_fullscreen policy (what the touchpad daemon runs) */
/* ------------------------------------------------------------------ */

static void
test_policy_fullscreen (void)
{
	u2604_focus f;
	u2604_focus_backend be;
	fake_android fa;
	u2604_focus_result r;
	int64_t now = 5000000;

	section ("B2. fullscreen-only policy (require_fullscreen=1)");

	memset (&be, 0, sizeof (be));
	be.ctx = &fa;
	be.start = fake_start;
	be.poll = fake_poll;
	be.cancel = fake_cancel;
	be.window_mode = fake_window_mode;

	/* --- B13: first oom=0 tick is fail-safe, then fullscreen grabs - */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_INSTANT_FOCUSED;
	fa.wmode = U2604_FOCUS_WIN_FULLSCREEN;
	u2604_focus_init (&f, TP_PKG);
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);
	u2604_focus_default_fullscreen (&f, 1);
	CHECK (f.require_fullscreen == 1, "require_fullscreen=%d",
	       f.require_fullscreen);

	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
	       "the first oom=0 tick must be fail-safe (release)");
	CHECK (fa.starts == 1, "no probe was started (starts=%d)", fa.starts);
	CHECK (r.mode == U2604_FOCUS_MODE_FREEFORM, "mode=%d", r.mode);
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
	       "must stay released while the probe is in flight");
	CHECK (u2604_focus_service (&f) == 1, "probe should complete");
	now += 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1,
	       "fullscreen confirmed -> grab");
	CHECK (r.mode == U2604_FOCUS_MODE_FULLSCREEN, "mode=%s",
	       u2604_focus_mode_name (r.mode));
	CHECK (r.window_mode == U2604_FOCUS_WIN_FULLSCREEN, "window=%s",
	       u2604_focus_window_mode_name (r.window_mode));
	CHECK (f.n_probes == 1, "n_probes=%lu", f.n_probes);
	ok ("B13 oom=0 + mode=fullscreen: release first, grab after the probe");

	/* --- B14: fullscreen -> freeform at the very same oom=0 -------- */
	fa.wmode = U2604_FOCUS_WIN_FREEFORM;
	{
		int before = fa.starts;

		now += f.interval_ms + 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1,
		       "the previous answer may hold while the re-probe runs");
		CHECK (fa.starts == before + 1,
		       "a positive verdict must be re-probed every %d ms (starts=%d)",
		       f.interval_ms, fa.starts - before);
		CHECK (u2604_focus_service (&f) == 1, "probe should complete");
		now += 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
		       "mode=freeform at oom=0 must release");
		CHECK (r.window_mode == U2604_FOCUS_WIN_FREEFORM, "window=%s",
		       u2604_focus_window_mode_name (r.window_mode));
	}
	ok ("B14 oom=0 + mode=freeform: release (the HyperOS 0/0 case)");

	/* --- B15: multi-window / pinned ------------------------------- */
	{
		int w[] = { U2604_FOCUS_WIN_MULTI_WINDOW, U2604_FOCUS_WIN_PINNED };
		size_t i;

		for (i = 0; i < sizeof (w) / sizeof (w[0]); i++) {
			fa.wmode = w[i];
			now += f.ttl_ms + 1;
			(void) u2604_focus_eval (&f, 0, 1, &r);
			(void) u2604_focus_service (&f);
			now += 1;
			CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
			       "window mode %s must release",
			       u2604_focus_window_mode_name (w[i]));
		}
	}
	ok ("B15 multi-window and pinned never grab");

	/* --- B16: oom 101/102/700/unknown: 0 forks, release ----------- */
	fa.wmode = U2604_FOCUS_WIN_FULLSCREEN;
	now += f.ttl_ms + 1;
	(void) u2604_focus_eval (&f, 0, 1, &r);
	(void) u2604_focus_service (&f);
	now += 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1, "precondition: grabbed");

	{
		int vals[] = { 101, 102, 700, 1000, -1 };
		size_t i;

		for (i = 0; i < sizeof (vals) / sizeof (vals[0]); i++) {
			int before = fa.starts;

			now += 10;
			CHECK (u2604_focus_eval (&f, vals[i], 1, &r) == 0,
			       "oom=%d must release", vals[i]);
			CHECK (fa.starts == before, "oom=%d forked a probe", vals[i]);
			CHECK (f.have_verdict == 0, "oom=%d kept a cached verdict",
			       vals[i]);
			CHECK (f.verdict_mode == U2604_FOCUS_WIN_UNKNOWN,
			       "oom=%d kept the cached window mode (%s)", vals[i],
			       u2604_focus_window_mode_name (f.verdict_mode));
		}
	}
	ok ("B16 oom 101/102/700/1000/-1: 0 forks, release, cache dropped");

	/* --- B17: fullscreen -> background -> back as a small window -- */
	fa.wmode = U2604_FOCUS_WIN_FULLSCREEN;
	now += f.interval_ms + 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
	       "the first tick back at oom=0 must be fail-safe");
	(void) u2604_focus_service (&f);
	now += 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1, "precondition: grabbed");

	/* go to the background (HyperOS 700), then come back as a small
	 * window: the old fullscreen verdict must not be reused. */
	now += 10;
	CHECK (u2604_focus_eval (&f, 700, 1, &r) == 0, "background releases");
	{
		int before = fa.starts;

		fa.wmode = U2604_FOCUS_WIN_FREEFORM;
		now += f.interval_ms + 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
		       "coming back as a small window must release on the first tick");
		CHECK (fa.starts == before + 1,
		       "the answer must be re-probed, not inherited (starts=%d)",
		       fa.starts - before);
		(void) u2604_focus_service (&f);
		now += 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
		       "still released once the probe confirms freeform");
	}

	/* the same round trip, but the app really is fullscreen again: the
	 * grab has to be re-earned with a probe, never inherited. */
	now += f.interval_ms + 1;
	CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0, "small window releases");
	fa.wmode = U2604_FOCUS_WIN_FULLSCREEN;
	{
		int before = fa.starts;

		now += f.interval_ms + 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
		       "first tick after oom=0 is always a release");
		CHECK (fa.starts == before + 1, "a fresh probe must run");
		(void) u2604_focus_service (&f);
		now += 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1,
		       "grab re-earned after the probe");
	}
	ok ("B17 no stale fullscreen cache across a background round trip");

	/* --- B18: screen off drops the cache and releases ------------- */
	now += 10;
	CHECK (u2604_focus_eval (&f, 0, 0, &r) == 0, "screen off releases");
	CHECK (f.have_verdict == 0, "screen off kept the cached verdict");
	CHECK (f.verdict_mode == U2604_FOCUS_WIN_UNKNOWN,
	       "screen off kept the cached window mode");
	now += 10;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
	       "after screen-on the first tick is a release again");
	(void) u2604_focus_service (&f);
	ok ("B18 screen off: release + cache dropped");

	/* --- B19: probe failure / timeout ----------------------------- */
	fa.mode = FAKE_FAIL_START;
	now += f.ttl_ms + 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
	       "a probe that cannot start must release");
	CHECK (r.reason && strstr (r.reason, "failed"), "reason='%s'",
	       r.reason ? r.reason : "?");

	fa.mode = FAKE_NEVER;
	now += f.interval_ms + 1;
	(void) u2604_focus_eval (&f, 0, 1, &r);
	CHECK (f.in_flight == 1, "probe in flight");
	now += f.timeout_ms + f.ttl_ms + 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
	       "a wedged probe must release");
	CHECK (r.reason && strstr (r.reason, "wedged"), "reason='%s'",
	       r.reason ? r.reason : "?");
	ok ("B19 probe failure and wedged probe: fail-safe release");

	/* --- B20: the positive cache never outlives one interval ------ */
	memset (&fa, 0, sizeof (fa));
	fa.mode = FAKE_INSTANT_FOCUSED;
	fa.wmode = U2604_FOCUS_WIN_FULLSCREEN;
	u2604_focus_init (&f, TP_PKG);
	u2604_focus_set_clock (&f, fake_clock, &now);
	u2604_focus_set_backend (&f, &be);
	u2604_focus_default_fullscreen (&f, 1);
	f.ttl_ms = 5000;                 /* ask for a long cache on purpose */
	(void) u2604_focus_eval (&f, 0, 1, &r);
	(void) u2604_focus_service (&f);
	now += 1;
	CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1, "precondition: grabbed");
	{
		int before = fa.starts;

		now = f.verdict_ms + f.interval_ms;   /* exactly one interval later */
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1 &&
		       fa.starts == before,
		       "inside the interval the answer is reused");
		now += 1;
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1,
		       "the grab is held while the re-probe runs");
		CHECK (fa.starts == before + 1,
		       "ttl_ms=%d must not extend a positive fullscreen verdict "
		       "past interval_ms=%d (starts=%d)", f.ttl_ms, f.interval_ms,
		       fa.starts - before);
	}
	ok ("B20 positive verdict re-probed every interval_ms, ttl cannot stretch it");

	/* --- B21: environment precedence ------------------------------ */
	setenv ("U2604_FOCUS_REQUIRE_FULLSCREEN", "1", 1);
	u2604_focus_init (&f, TP_PKG);
	CHECK (f.require_fullscreen == 1, "env=1 ignored (%d)",
	       f.require_fullscreen);
	u2604_focus_default_fullscreen (&f, 0);
	CHECK (f.require_fullscreen == 1,
	       "the daemon default overrode an explicit env=1");

	setenv ("U2604_FOCUS_REQUIRE_FULLSCREEN", "0", 1);
	u2604_focus_init (&f, TP_PKG);
	CHECK (f.require_fullscreen == 0, "env=0 ignored (%d)",
	       f.require_fullscreen);
	u2604_focus_default_fullscreen (&f, 1);
	CHECK (f.require_fullscreen == 0,
	       "the touchpad default overrode an explicit env=0");

	unsetenv ("U2604_FOCUS_REQUIRE_FULLSCREEN");
	u2604_focus_init (&f, TP_PKG);
	CHECK (f.require_fullscreen == 0,
	       "the header default must stay 0 (keyboard compatibility)");
	u2604_focus_default_fullscreen (&f, 1);
	CHECK (f.require_fullscreen == 1, "the touchpad default is not 1");
	u2604_focus_default_fullscreen (&f, 0);
	CHECK (f.require_fullscreen == 0, "default_fullscreen(x, 0) did not apply");
	ok ("B21 U2604_FOCUS_REQUIRE_FULLSCREEN beats the daemon default");
}

/* ------------------------------------------------------------------ */
/* PART C - transport: real fork/execv/pipe/poll                       */
/* ------------------------------------------------------------------ */

static int
no_children_left (void)
{
	int st;
	pid_t p = waitpid (-1, &st, WNOHANG);

	return (p < 0 && errno == ECHILD);
}

static void
test_transport (void)
{
	u2604_focus_dumpsys d;
	u2604_focus_backend be;
	u2604_focus f;
	char exe[512];
	int status = 0;
	int verdict;
	int64_t t0, dt;

	section ("C. transport (fork + execv + pipe + poll)");

	script_reset_runs ();

	/* --- C1: focused ------------------------------------------- */
	write_fake_dumpsys ("dump-focus",
	                    "WINDOW MANAGER DISPLAY CONTENTS\n"
	                    "  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}\n"
	                    "  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.Main t1}",
	                    exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_backend (&f, &be);

	t0 = u2604_focus_mono_ms ();
	verdict = u2604_focus_probe_sync (&f, &status);
	dt = u2604_focus_mono_ms () - t0;
	CHECK (verdict == 1, "verdict=%d", verdict);
	CHECK (status == U2604_FOCUS_PROBE_FOCUSED, "status=%s",
	       u2604_focus_probe_name (status));
	CHECK (dt < 2000, "took %lld ms", (long long) dt);
	CHECK (no_children_left (), "child not reaped");
	ok ("C1 real dumpsys impersonator: focused, child reaped");

	/* --- C2: focus elsewhere ----------------------------------- */
	write_fake_dumpsys ("dump-other",
	                    "  mCurrentFocus=Window{1 u0 com.android.systemui/.StatusBar}",
	                    exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	verdict = u2604_focus_probe_sync (&f, &status);
	CHECK (verdict == 0, "verdict=%d", verdict);
	CHECK (status == U2604_FOCUS_PROBE_OTHER, "status=%s",
	       u2604_focus_probe_name (status));
	ok ("C2 focus on systemui: other, child reaped");

	/* --- C3: hard timeout kills a 30 s hang -------------------- */
	{
		char body[256];

		snprintf (body, sizeof (body), "#!/bin/sh\nexec sleep 30\n");
		write_script ("dump-hang", body, exe, sizeof (exe));
		u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, "com.anland.consumer");
		u2604_focus_set_backend (&f, &be);
		f.timeout_ms = 150;

		t0 = u2604_focus_mono_ms ();
		verdict = u2604_focus_probe_sync (&f, &status);
		dt = u2604_focus_mono_ms () - t0;
		CHECK (verdict < 0, "timeout must not produce a verdict (%d)", verdict);
		CHECK (status == U2604_FOCUS_PROBE_TIMEOUT, "status=%s",
		       u2604_focus_probe_name (status));
		CHECK (dt >= 140 && dt < 900,
		       "timeout took %lld ms, expected ~150", (long long) dt);
		CHECK (no_children_left (), "hung child not killed/reaped");
	}
	ok ("C3 30 s hang: killed at the 150 ms deadline, reaped");

	/* --- C4: exec failure ------------------------------------- */
	{
		char missing[512];

		snprintf (missing, sizeof (missing), "%s/does-not-exist", g_tmpdir);
		u2604_focus_dumpsys_init (&d, "com.anland.consumer", missing);
		u2604_focus_dumpsys_ops (&be, &d);
		verdict = u2604_focus_probe_sync (&f, &status);
		CHECK (verdict < 0, "missing binary must not produce a verdict");
		CHECK (status == U2604_FOCUS_PROBE_FAILED, "status=%s",
		       u2604_focus_probe_name (status));
	}
	ok ("C4 missing dumpsys: FAILED (fail-safe)");

	/* --- C5: script exits 127 (exec of the target failed) ------ */
	write_script ("dump-127", "#!/bin/sh\nexit 127\n", exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	verdict = u2604_focus_probe_sync (&f, &status);
	CHECK (verdict < 0, "exit 127 must not produce a verdict");
	CHECK (status == U2604_FOCUS_PROBE_FAILED, "status=%s",
	       u2604_focus_probe_name (status));
	ok ("C5 child exit 127 mapped to FAILED");

	/* --- C6: unparseable output -------------------------------- */
	write_script ("dump-garbage",
	              "#!/bin/sh\necho 'Permission Denial: can not dump'\n",
	              exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	verdict = u2604_focus_probe_sync (&f, &status);
	CHECK (verdict < 0, "garbage must not produce a verdict");
	CHECK (status == U2604_FOCUS_PROBE_UNPARSED, "status=%s",
	       u2604_focus_probe_name (status));
	ok ("C6 unparseable output: UNPARSED (fail-safe)");

	/* --- C7: 82 KiB of junk, no marker, must not hang ---------- */
	write_script ("dump-flood",
	              "#!/bin/sh\n"
	              "i=0\n"
	              "while [ $i -lt 2000 ]; do\n"
	              "  echo 'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA'\n"
	              "  i=$((i+1))\n"
	              "done\n",
	              exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	f.timeout_ms = 1500;
	t0 = u2604_focus_mono_ms ();
	verdict = u2604_focus_probe_sync (&f, &status);
	dt = u2604_focus_mono_ms () - t0;
	CHECK (verdict < 0, "flood must not produce a verdict");
	CHECK (status == U2604_FOCUS_PROBE_UNPARSED, "status=%s",
	       u2604_focus_probe_name (status));
	CHECK (dt < 1500, "flood took %lld ms (deadlock?)", (long long) dt);
	CHECK (no_children_left (), "flood child not reaped");
	ok ("C7 82 KiB flood: bounded, no deadlock, child reaped");

	/* --- C8: marker in the middle of a flood: early stop ------ */
	write_script ("dump-early",
	              "#!/bin/sh\n"
	              "i=0\n"
	              "while [ $i -lt 500 ]; do\n"
	              "  echo 'AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA'\n"
	              "  i=$((i+1))\n"
	              "done\n"
	              "echo '  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}'\n"
	              "exec sleep 30\n",
	              exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	f.timeout_ms = 1500;
	t0 = u2604_focus_mono_ms ();
	verdict = u2604_focus_probe_sync (&f, &status);
	dt = u2604_focus_mono_ms () - t0;
	CHECK (verdict == 1, "early stop verdict=%d", verdict);
	CHECK (status == U2604_FOCUS_PROBE_FOCUSED, "status=%s",
	       u2604_focus_probe_name (status));
	CHECK (dt < 1400, "early stop took %lld ms", (long long) dt);
	CHECK (no_children_left (), "early-stop child not reaped");
	ok ("C8 early stop: answer read, dumpsys killed before it hangs");

	/* --- C9: no trailing newline at EOF ----------------------- */
	write_script ("dump-nonl",
	              "#!/bin/sh\n"
	              "printf '  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}'\n",
	              exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	verdict = u2604_focus_probe_sync (&f, &status);
	CHECK (verdict == 1, "unterminated last line verdict=%d", verdict);
	ok ("C9 output without a trailing newline still parses");

	/* --- C10: fd is exposed while a probe runs ---------------- */
	write_script ("dump-slow-ok",
	              "#!/bin/sh\nsleep 0.15\n"
	              "echo '  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}'\n",
	              exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_backend (&f, &be);
	f.timeout_ms = 1000;
	CHECK (u2604_focus_probe_fd (&f) == -1, "no fd before a probe");
	CHECK (f.be.start (f.be.ctx, f.timeout_ms) == 0, "start failed");
	f.in_flight = 1;
	CHECK (u2604_focus_probe_fd (&f) >= 0, "fd must be exposed");
	{
		int spins = 0;
		while (!u2604_focus_service (&f) && spins++ < 2000)
			sleep_ms (5);
	}
	CHECK (u2604_focus_probe_fd (&f) == -1, "fd must be withdrawn");
	CHECK (f.have_verdict == 1 && f.verdict == 1, "slow probe must succeed");
	ok ("C10 probe fd exposed to the daemon's poll set and withdrawn");

	/* --- C12: child closes stdout but keeps running ----------- */
	{
		/* EOF arrives immediately, but the child lives on. A blocking
		 * waitpid() here would wedge the daemon forever. */
		write_script ("dump-closeout",
		              "#!/bin/sh\nexec 1>&-\nexec sleep 30\n",
		              exe, sizeof (exe));
		u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, "com.anland.consumer");
		u2604_focus_set_backend (&f, &be);
		f.timeout_ms = 1000;
		t0 = u2604_focus_mono_ms ();
		verdict = u2604_focus_probe_sync (&f, &status);
		dt = u2604_focus_mono_ms () - t0;
		CHECK (verdict < 0, "closed-stdout child must not produce a verdict");
		CHECK (dt < 500, "reaping a closed-stdout child took %lld ms",
		       (long long) dt);
		CHECK (no_children_left (), "closed-stdout child not reaped");
	}
	ok ("C12 child that closes stdout and keeps running: killed, not waited on");

	/* --- C11: cancel mid-flight ------------------------------- */
	write_script ("dump-hang2", "#!/bin/sh\nexec sleep 30\n", exe, sizeof (exe));
	u2604_focus_dumpsys_init (&d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&be, &d);
	u2604_focus_init (&f, "com.anland.consumer");
	u2604_focus_set_backend (&f, &be);
	f.timeout_ms = 5000;
	CHECK (f.be.start (f.be.ctx, f.timeout_ms) == 0, "start failed");
	f.in_flight = 1;
	u2604_focus_shutdown (&f);
	CHECK (f.in_flight == 0, "shutdown must clear in_flight");
	CHECK (no_children_left (), "cancelled child not reaped");
	ok ("C11 cancel mid-flight kills and reaps");
}

/* ------------------------------------------------------------------ */
/* PART D - daemon loop simulation                                     */
/* ------------------------------------------------------------------ */

/*
 * Mirrors what u2604-kbd-grabd / u2604-touchpad-grabd do every tick:
 *   screen state -> focus eval -> grab or release
 * with the real transport and a real clock, against a fake dumpsys.
 */
struct sim {
	u2604_focus         f;
	u2604_focus_dumpsys d;
	u2604_focus_backend be;
	int                 grabbed;
	int                 ticks;
};

static void
sim_tick (struct sim *s, int oom, int screen_on)
{
	u2604_focus_result r;
	int want;

	(void) u2604_focus_service (&s->f);
	want = u2604_focus_eval (&s->f, oom, screen_on, &r);
	s->grabbed = want;
	s->ticks++;
}

/* Run ticks until `want` is observed or the deadline expires. */
static int
sim_until (struct sim *s, int oom, int screen_on, int want, int budget_ms)
{
	int waited = 0;

	while (waited < budget_ms) {
		sim_tick (s, oom, screen_on);
		if (s->grabbed == want)
			return 1;
		sleep_ms (10);
		waited += 10;
	}
	return 0;
}

static void
test_sim (void)
{
	struct sim s;
	char exe[512];
	int runs_before;

	section ("D. daemon loop simulation (real backend, real clock)");

	script_reset_runs ();
	write_fake_dumpsys ("dump-anland",
	                    "WINDOW MANAGER DISPLAY CONTENTS\n"
	                    "  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}",
	                    exe, sizeof (exe));
	memset (&s, 0, sizeof (s));
	u2604_focus_dumpsys_init (&s.d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&s.be, &s.d);
	u2604_focus_init (&s.f, "com.anland.consumer");
	u2604_focus_set_backend (&s.f, &s.be);

	/* D1: full screen grabs on the first tick, no probe. */
	runs_before = script_runs ();
	sim_tick (&s, 0, 1);
	CHECK (s.grabbed == 1, "full screen must grab immediately");
	sleep_ms (50);
	CHECK (script_runs () == runs_before,
	       "full screen ran the probe (%d -> %d)", runs_before,
	       script_runs ());
	ok ("D1 full screen: grabbed on tick 1, dumpsys never executed");

	/* D2: small window, focus on anland -> grabbed within 400 ms. */
	CHECK (sim_until (&s, 101, 1, 1, 1500),
	       "small window with focus must grab within 1500 ms");
	CHECK (script_runs () > runs_before, "probe did not run");
	ok ("D2 small window (oom=101) + focus=anland: grabbed");

	/* D3: it stays grabbed and does not fork on every tick. */
	{
		int before = script_runs ();
		int i;

		for (i = 0; i < 20; i++) {
			sim_tick (&s, 102, 1);
			sleep_ms (10);
		}
		CHECK (s.grabbed == 1, "must stay grabbed while focused");
		CHECK (script_runs () - before <= 3,
		       "200 ms of ticks ran %d probes (rate limit broken)",
		       script_runs () - before);
	}
	ok ("D3 rate limit holds: <=3 probes per 200 ms window");

	/* D4: focus moves to the status bar -> released. The path must stay the
	 * same one the daemon resolved, because that is what it execs. */
	{
		char same[512];

		write_fake_dumpsys ("dump-anland",
		                    "  mCurrentFocus=Window{9 u0 com.android.systemui/.StatusBar}",
		                    same, sizeof (same));
	}
	CHECK (sim_until (&s, 101, 1, 0, 2000),
	       "focus on systemui must release within 2000 ms");
	ok ("D4 small window, focus stolen by systemui: released");

	/* D5: focus comes back -> grabbed again. */
	{
		char same[512];

		write_fake_dumpsys ("dump-anland",
		                    "  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}",
		                    same, sizeof (same));
	}
	CHECK (sim_until (&s, 101, 1, 1, 2000),
	       "focus returning must re-grab within 2000 ms");
	ok ("D5 focus returns: re-grabbed");

	/* D6: screen off -> released on the very next tick. */
	sim_tick (&s, 101, 0);
	CHECK (s.grabbed == 0, "screen off must release immediately");
	sim_tick (&s, 0, 0);
	CHECK (s.grabbed == 0, "screen off beats the fast path");
	ok ("D6 screen off: released immediately");

	/* D7: a hung dumpsys must not keep the grab. */
	write_script ("dump-hang3", "#!/bin/sh\nexec sleep 30\n", exe, sizeof (exe));
	u2604_focus_shutdown (&s.f);
	memset (&s, 0, sizeof (s));
	u2604_focus_dumpsys_init (&s.d, "com.anland.consumer", exe);
	u2604_focus_dumpsys_ops (&s.be, &s.d);
	u2604_focus_init (&s.f, "com.anland.consumer");
	u2604_focus_set_backend (&s.f, &s.be);
	s.f.timeout_ms = 150;
	{
		int i;
		for (i = 0; i < 40; i++) {
			sim_tick (&s, 101, 1);
			sleep_ms (10);
		}
	}
	CHECK (s.grabbed == 0, "hung probe must never grab");
	CHECK (s.f.n_timeout >= 1, "timeouts=%lu", s.f.n_timeout);
	ok ("D7 hung dumpsys: never grabs, timeouts counted");

	/* D8: a missing binary must not keep the grab. */
	{
		char missing[512];

		snprintf (missing, sizeof (missing), "%s/nope", g_tmpdir);
		u2604_focus_shutdown (&s.f);
		memset (&s, 0, sizeof (s));
		u2604_focus_dumpsys_init (&s.d, "com.anland.consumer", missing);
		u2604_focus_dumpsys_ops (&s.be, &s.d);
		u2604_focus_init (&s.f, "com.anland.consumer");
		u2604_focus_set_backend (&s.f, &s.be);
		s.f.timeout_ms = 150;
		{
			int i;
			for (i = 0; i < 20; i++) {
				sim_tick (&s, 101, 1);
				sleep_ms (10);
			}
		}
		CHECK (s.grabbed == 0, "missing binary must never grab");
		CHECK (s.f.n_failed >= 1, "failures=%lu", s.f.n_failed);
	}
	ok ("D8 missing dumpsys: never grabs, failures counted");

	u2604_focus_shutdown (&s.f);
	CHECK (no_children_left (), "children left behind by the simulation");
}


/* ------------------------------------------------------------------ */
/* PART D2 - fullscreen-only loop simulation (real dumpsys, real clock) */
/* ------------------------------------------------------------------ */

/* Run `ms` worth of 10 ms ticks and report whether the grab ever closed. */
static int
sim_grabbed_during (struct sim *s, int oom, int screen_on, int ms)
{
	int waited = 0;
	int grabbed = 0;

	while (waited < ms) {
		sim_tick (s, oom, screen_on);
		if (s->grabbed)
			grabbed = 1;
		sleep_ms (10);
		waited += 10;
	}
	return grabbed;
}

static void
sim_fs_setup (struct sim *s, const char *dump, char *exe, size_t cap)
{
	write_fake_dumpsys ("dump-fs", dump, exe, cap);
	memset (s, 0, sizeof (*s));
	u2604_focus_dumpsys_init (&s->d, TP_PKG, exe);
	u2604_focus_dumpsys_require_fullscreen (&s->d, 1);
	u2604_focus_dumpsys_ops (&s->be, &s->d);
	u2604_focus_init (&s->f, TP_PKG);
	u2604_focus_default_fullscreen (&s->f, 1);
	u2604_focus_set_backend (&s->f, &s->be);
}

static void
test_sim_fullscreen (void)
{
	struct sim s;
	char exe[512];
	int runs_before;

	section ("D2. fullscreen-only loop (real HyperOS dump, real backend)");

	/* --- D9: real small window at oom=0 --------------------------- */
	sim_fs_setup (&s, hyperos_dump ("freeform"), exe, sizeof (exe));
	runs_before = script_runs ();
	CHECK (!sim_grabbed_during (&s, 0, 1, 400),
	       "a focused Freeform window at oom=0 must never grab");
	CHECK (script_runs () > runs_before, "the probe never ran");
	CHECK (s.f.n_probes > 0, "n_probes=%lu", s.f.n_probes);
	CHECK (s.d.len > 0 && strstr (s.d.buf, "* Task{b4f77df #356") != NULL,
	       "the probe stopped before the `* Task{` block (%lu bytes)",
	       (unsigned long) s.d.len);
	ok ("D9 real dump, mode=freeform at oom=0: probed, never grabbed");
	u2604_focus_shutdown (&s.f);

	/* --- D10: real fullscreen task grabs -------------------------- */
	sim_fs_setup (&s, hyperos_dump ("fullscreen"), exe, sizeof (exe));
	CHECK (sim_until (&s, 0, 1, 1, 1500),
	       "mode=fullscreen at oom=0 must grab within 1500 ms");
	ok ("D10 real dump, mode=fullscreen at oom=0: grabbed");

	/* --- D11: fullscreen -> small window (oom stays 0) ------------ */
	{
		char same[512];

		write_fake_dumpsys ("dump-fs", hyperos_dump ("freeform"),
		                    same, sizeof (same));
	}
	CHECK (sim_until (&s, 0, 1, 0, 2500),
	       "shrinking the window at a constant oom=0 must release within 2500 ms");
	CHECK (!sim_grabbed_during (&s, 0, 1, 300),
	       "it grabbed again after the window had become a small one");
	ok ("D11 fullscreen -> freeform at oom=0: released and stayed released");

	/* --- D12: oom 101 releases on the same tick ------------------- */
	{
		char same[512];

		write_fake_dumpsys ("dump-fs", hyperos_dump ("fullscreen"),
		                    same, sizeof (same));
	}
	CHECK (sim_until (&s, 0, 1, 1, 1500), "precondition: grabbed");
	sim_tick (&s, 101, 1);
	CHECK (s.grabbed == 0, "oom=101 must release on the very same tick");
	sim_tick (&s, 0, 1);
	CHECK (s.grabbed == 0,
	       "coming back at oom=0 must start with a release (fail-safe)");
	ok ("D12 oom=101: released synchronously, then re-earned");

	/* --- D13: multi-window split --------------------------------- */
	sim_fs_setup (&s, hyperos_dump ("multi-window"), exe, sizeof (exe));
	CHECK (!sim_grabbed_during (&s, 0, 1, 300),
	       "mode=multi-window must never grab");
	ok ("D13 real dump, mode=multi-window: never grabbed");
	u2604_focus_shutdown (&s.f);

	/* --- D14: truncated dump (no Task block) --------------------- */
	sim_fs_setup (&s, hyperos_dump_truncated, exe, sizeof (exe));
	CHECK (!sim_grabbed_during (&s, 0, 1, 400),
	       "a dump without a Task block must never grab");
	CHECK (s.f.n_probes > 0, "the probe never ran");
	ok ("D14 truncated dump: fail-safe, never grabbed");
	u2604_focus_shutdown (&s.f);

	/* --- D15: the same real dump under the keyboard policy -------- */
	{
		int runs0 = script_runs ();

		write_fake_dumpsys ("dump-fs", hyperos_dump ("freeform"),
		                    exe, sizeof (exe));
		memset (&s, 0, sizeof (s));
		u2604_focus_dumpsys_init (&s.d, TP_PKG, exe);
		u2604_focus_dumpsys_ops (&s.be, &s.d);
		u2604_focus_init (&s.f, TP_PKG);   /* require_fullscreen stays 0 */
		u2604_focus_set_backend (&s.f, &s.be);

		sim_tick (&s, 0, 1);
		CHECK (s.grabbed == 1,
		       "kbd: oom=0 must still grab on the first tick");
		sleep_ms (50);
		CHECK (script_runs () == runs0,
		       "kbd: the oom=0 fast path forked a probe");
		CHECK (sim_until (&s, 101, 1, 1, 1500),
		       "kbd: a focused small window must still grab");
		u2604_focus_shutdown (&s.f);
	}
	ok ("D15 keyboard policy (require_fullscreen=0) unchanged on the same dump");

	CHECK (no_children_left (), "children left behind by the fullscreen sim");
}

/* ------------------------------------------------------------------ */

int
main (void)
{
	printf ("u2604 focus policy tests (T19 freeform/small-window focus)\n");
	printf ("package under test: com.anland.consumer\n");

	mk_tmpdir ();

	test_parse ();
	test_cmd_resolve ();
	test_window_mode ();
	test_policy ();
	test_policy_fullscreen ();
	test_transport ();
	test_sim ();
	test_sim_fullscreen ();

	rm_tmpdir ();

	printf ("\n=== %d checks passed, %d failed ===\n", g_pass, g_fail);
	if (g_fail) {
		printf ("RESULT: FAIL\n");
		return 1;
	}
	printf ("RESULT: PASS\n");
	return 0;
}

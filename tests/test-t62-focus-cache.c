/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * tests/test-t62-focus-cache.c - PC-side regression tests for T62:
 *
 *   * relaxed default probe interval (300 ms -> 800 ms);
 *   * shared focus cache file at U2604_FOCUS_CACHE_PATH:
 *       - format round-trip, mode 0600, atomic publish (no temp left);
 *       - freshness threshold = interval_ms - 50;
 *       - monotonic clock sanity (future/stale/corrupt rejected);
 *       - package mismatch rejected;
 *       - T19-FS (require_fullscreen=1) rejects focused+unknown cache;
 *       - second daemon reuses a fresh entry without forking dumpsys;
 *       - T19-FS fail-safe first tick and T15 fast path unchanged.
 *
 * No adb, no device, no root.
 */
#define _GNU_SOURCE

#include <dirent.h>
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

#include "../host/ksu-module/u2604_mali_host/persist/u2604_focus.h"

static int g_pass;
static int g_fail;
static const char *g_section = "";
static char g_tmpdir[256];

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

#define TP_PKG "com.anland.consumer"

/* ------------------------------------------------------------------ */
/* Filesystem helpers                                                  */
/* ------------------------------------------------------------------ */

static void
mk_tmpdir (void)
{
	const char *base = getenv ("TMPDIR");

	if (!base || !*base)
		base = "/tmp";
	snprintf (g_tmpdir, sizeof (g_tmpdir), "%s/u2604-t62-test-%d",
	          base, (int) getpid ());
	if (mkdir (g_tmpdir, 0700) != 0 && errno != EEXIST) {
		printf ("FATAL cannot mkdir %s: %s\n", g_tmpdir, strerror (errno));
		exit (1);
	}
}

static void
cleanup_dir (void)
{
	DIR *d = opendir (g_tmpdir);
	struct dirent *de;

	if (!d)
		return;
	while ((de = readdir (d)) != NULL) {
		char path[512];

		if (strcmp (de->d_name, ".") == 0 ||
		    strcmp (de->d_name, "..") == 0)
			continue;
		snprintf (path, sizeof (path), "%s/%s", g_tmpdir, de->d_name);
		(void) unlink (path);
	}
	closedir (d);
	(void) rmdir (g_tmpdir);
}

static void
tpath (const char *name, char *out, size_t cap)
{
	snprintf (out, cap, "%s/%s", g_tmpdir, name);
}

static int
write_file (const char *path, const char *body, mode_t mode)
{
	int fd = open (path, O_WRONLY | O_CREAT | O_TRUNC, mode);
	size_t len = strlen (body);
	size_t off = 0;

	if (fd < 0)
		return -1;
	while (off < len) {
		ssize_t w = write (fd, body + off, len - off);

		if (w <= 0) {
			close (fd);
			return -1;
		}
		off += (size_t) w;
	}
	if (close (fd) != 0)
		return -1;
	return 0;
}

static int
read_file (const char *path, char *buf, size_t cap)
{
	int fd = open (path, O_RDONLY);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read (fd, buf, cap - 1);
	close (fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	return (int) n;
}

static int
count_tmp_files (void)
{
	DIR *d = opendir (g_tmpdir);
	struct dirent *de;
	int n = 0;

	if (!d)
		return 0;
	while ((de = readdir (d)) != NULL) {
		if (strstr (de->d_name, ".tmp.") != NULL)
			n++;
	}
	closedir (d);
	return n;
}

/* A fake dumpsys: counts invocations in `counter` and prints `dump`. */
static void
write_fake_dumpsys (const char *name, const char *counter,
                    const char *dump, char *out, size_t cap)
{
	char body[4096];
	char path[512];

	tpath (name, path, sizeof (path));
	snprintf (body, sizeof (body),
	          "#!/bin/sh\n"
	          "n=$(cat '%s' 2>/dev/null || echo 0)\n"
	          "echo $((n+1)) > '%s'\n"
	          "printf '%%s' '%s'\n",
	          counter, counter, dump);
	if (write_file (path, body, 0755) != 0) {
		printf ("FATAL cannot write fake dumpsys %s\n", path);
		exit (1);
	}
	(void) chmod (path, 0755);
	snprintf (out, cap, "%s", path);
}

static void
reset_counter (const char *counter)
{
	(void) write_file (counter, "0\n", 0644);
}

static int
script_runs (const char *counter)
{
	char buf[64];

	if (read_file (counter, buf, sizeof (buf)) < 0)
		return 0;
	return atoi (buf);
}

static const char fake_full[] =
"WINDOW MANAGER DISPLAY CONTENTS\n"
"  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}\n"
"  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.Main t7}\n"
"      * Task{aa #7 type=standard I=com.anland.consumer/.Main U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=1}\n";

static const char fake_freeform[] =
"WINDOW MANAGER DISPLAY CONTENTS\n"
"  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}\n"
"  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.Main t7}\n"
"      * Task{aa #7 type=standard I=com.anland.consumer/.Main U=0 visible=true visibleRequested=true mode=freeform translucent=false sz=1}\n";

static const char fake_other[] =
"  mCurrentFocus=Window{9 u0 com.android.systemui/.StatusBar}\n";

static const char fake_no_task[] =
"  mCurrentFocus=Window{1 u0 com.anland.consumer/.Main}\n";

static void
clear_focus_env (void)
{
	unsetenv ("U2604_FOCUS_FORCE");
	unsetenv ("U2604_FOCUS_CMD");
	unsetenv ("U2604_FOCUS_ENABLE");
	unsetenv ("U2604_FOCUS_REQUIRE_FULLSCREEN");
	unsetenv ("U2604_FOCUS_PKG");
	unsetenv ("U2604_FOCUS_OOM_MIN");
	unsetenv ("U2604_FOCUS_OOM_MAX");
	unsetenv ("U2604_FOCUS_TIMEOUT_MS");
	unsetenv ("U2604_FOCUS_TTL_MS");
	unsetenv ("U2604_FOCUS_INTERVAL_MS");
	unsetenv ("U2604_FOCUS_CACHE_PATH");
}

/* ------------------------------------------------------------------ */
/* 1. Defaults                                                         */
/* ------------------------------------------------------------------ */

static void
test_defaults (void)
{
	u2604_focus f;
	u2604_focus_dumpsys d;

	section ("T62 defaults");

	clear_focus_env ();
	u2604_focus_init (&f, TP_PKG);
	CHECK (f.interval_ms == 800, "focus default interval_ms=%d, want 800",
	       f.interval_ms);
	CHECK (f.ttl_ms == 800, "ttl_ms=%d must be raised to interval 800",
	       f.ttl_ms);
	u2604_focus_dumpsys_init (&d, TP_PKG, U2604_FOCUS_CMD_DEFAULT);
	CHECK (d.interval_ms == 800, "dumpsys default interval_ms=%d, want 800",
	       d.interval_ms);
#ifdef U2604_FOCUS_INTERVAL_DEFAULT
	CHECK (U2604_FOCUS_INTERVAL_DEFAULT == 800,
	       "U2604_FOCUS_INTERVAL_DEFAULT=%d", U2604_FOCUS_INTERVAL_DEFAULT);
#endif
	ok ("default U2604_FOCUS_INTERVAL_MS relaxed 300 -> 800 ms");

	setenv ("U2604_FOCUS_INTERVAL_MS", "400", 1);
	u2604_focus_init (&f, TP_PKG);
	CHECK (f.interval_ms == 400, "env interval=%d, want 400", f.interval_ms);
	u2604_focus_dumpsys_init (&d, TP_PKG, U2604_FOCUS_CMD_DEFAULT);
	CHECK (d.interval_ms == 400, "dumpsys env interval=%d, want 400",
	       d.interval_ms);
	unsetenv ("U2604_FOCUS_INTERVAL_MS");
	ok ("U2604_FOCUS_INTERVAL_MS override reaches policy and backend");

	/* U2604_FOCUS_CACHE_PATH="" disables the cache. */
	setenv ("U2604_FOCUS_CACHE_PATH", "", 1);
	u2604_focus_dumpsys_init (&d, TP_PKG, U2604_FOCUS_CMD_DEFAULT);
	CHECK (d.cache_path[0] == '\0', "empty cache path must disable cache");
	unsetenv ("U2604_FOCUS_CACHE_PATH");
	u2604_focus_dumpsys_init (&d, TP_PKG, U2604_FOCUS_CMD_DEFAULT);
	CHECK (strstr (d.cache_path, "focus.cache") != NULL,
	       "default cache path '%s' has no focus.cache", d.cache_path);
	ok ("cache path env empty disables, default ends in focus.cache");
}

/* ------------------------------------------------------------------ */
/* 2. Cache parsing: freshness, sanity, corrupt input                  */
/* ------------------------------------------------------------------ */

static void
make_cache_line (char *buf, size_t cap, long long ts, const char *status,
                 const char *window, const char *pkg)
{
	snprintf (buf, cap,
	          "u2604fc1 ts=%lld status=%s window=%s pkg=%s\n",
	          ts, status, window, pkg);
}

static void
test_cache_parse (void)
{
	const int64_t ts = 123456789LL;
	char line[256];
	int st, win;
	int64_t got;

	section ("T62 cache parsing");

	st = win = -1;
	got = -1;
	make_cache_line (line, sizeof (line), (long long) ts, "focused",
	                 "fullscreen", TP_PKG);
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 800, ts + 100,
	                                &st, &win, &got) == 1 &&
	       st == U2604_FOCUS_PROBE_FOCUSED &&
	       win == U2604_FOCUS_WIN_FULLSCREEN && got == ts,
	       "valid fresh entry rejected (st=%d win=%d ts=%lld)",
	       st, win, (long long) got);
	/* age 749 < 750 accepted, age 750 rejected */
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 800, ts + 749,
	                                NULL, NULL, NULL) == 1,
	       "age interval-51 must be fresh");
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 800, ts + 750,
	                                NULL, NULL, NULL) == 0,
	       "age interval-50 must be stale");
	ok ("freshness threshold exact: fresher than interval_ms - 50");

	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 800, ts - 1,
	                                NULL, NULL, NULL) == 0,
	       "future timestamp must be ignored");
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 800, ts + 900,
	                                NULL, NULL, NULL) == 0,
	       "stale timestamp must be ignored");
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 50, ts,
	                                NULL, NULL, NULL) == 0,
	       "non-positive freshness window must reject everything");
	CHECK (u2604_focus_cache_parse (line, "com.anland.consumer.debug", 0,
	                                800, ts + 1, NULL, NULL, NULL) == 0,
	       "different package must be rejected");
	ok ("future/stale/package-mismatch rejected");

	/* OTHER normalises window to UNKNOWN */
	make_cache_line (line, sizeof (line), (long long) ts, "other",
	                 "fullscreen", TP_PKG);
	st = win = -1;
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 1, 800, ts + 1,
	                                &st, &win, NULL) == 1 &&
	       st == U2604_FOCUS_PROBE_OTHER &&
	       win == U2604_FOCUS_WIN_UNKNOWN,
	       "other entry st=%d win=%d", st, win);
	ok ("status=other accepted for require_fullscreen, window=unknown");

	/* focused + known non-fullscreen window is accepted (release) */
	make_cache_line (line, sizeof (line), (long long) ts, "focused",
	                 "freeform", TP_PKG);
	st = win = -1;
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 1, 800, ts + 1,
	                                &st, &win, NULL) == 1 &&
	       st == U2604_FOCUS_PROBE_FOCUSED &&
	       win == U2604_FOCUS_WIN_FREEFORM,
	       "focused/freeform rejected under require_fullscreen");
	make_cache_line (line, sizeof (line), (long long) ts, "focused",
	                 "multi-window", TP_PKG);
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 1, 800, ts + 1,
	                                NULL, NULL, NULL) == 1,
	       "focused/multi-window rejected under require_fullscreen");
	make_cache_line (line, sizeof (line), (long long) ts, "focused",
	                 "pinned", TP_PKG);
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 1, 800, ts + 1,
	                                NULL, NULL, NULL) == 1,
	       "focused/pinned rejected under require_fullscreen");
	ok ("focused freeform/multi-window/pinned usable with T19-FS");

	/* focused + unknown window: rejected for require_fullscreen, accepted
	 * for the keyboard policy (T15/T19 require_fullscreen=0). */
	make_cache_line (line, sizeof (line), (long long) ts, "focused",
	                 "unknown", TP_PKG);
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 1, 800, ts + 1,
	                                NULL, NULL, NULL) == 0,
	       "require_fullscreen must reject focused+unknown");
	st = win = -1;
	CHECK (u2604_focus_cache_parse (line, TP_PKG, 0, 800, ts + 1,
	                                &st, &win, NULL) == 1 &&
	       st == U2604_FOCUS_PROBE_FOCUSED &&
	       win == U2604_FOCUS_WIN_UNKNOWN,
	       "require_fullscreen=0 should accept focused+unknown");
	ok ("focused+unknown rejected for T19-FS, accepted for kbd");

	/* corrupt / malformed entries */
	{
		static const struct {
			const char *name;
			const char *buf;
		} bad[] = {
			{ "empty", "" },
			{ "garbage", "not a cache line\n" },
			{ "bad version",
			  "u2604fc0 ts=123 status=focused window=fullscreen pkg=com.anland.consumer\n" },
			{ "missing window",
			  "u2604fc1 ts=123 status=focused pkg=com.anland.consumer\n" },
			{ "bad status",
			  "u2604fc1 ts=123 status=maybe window=fullscreen pkg=com.anland.consumer\n" },
			{ "bad window",
			  "u2604fc1 ts=123 status=focused window=fullscreenX pkg=com.anland.consumer\n" },
			{ "negative ts",
			  "u2604fc1 ts=-1 status=focused window=fullscreen pkg=com.anland.consumer\n" },
			{ "trailing junk",
			  "u2604fc1 ts=123 status=focused window=fullscreen pkg=com.anland.consumer extra\n" },
			{ "non-numeric ts",
			  "u2604fc1 ts=abc status=focused window=fullscreen pkg=com.anland.consumer\n" },
			{ "truncated pkg",
			  "u2604fc1 ts=123 status=focused window=fullscreen pkg=com.anland.\n" },
		};
		size_t i;
		int all_rejected = 1;

		for (i = 0; i < sizeof (bad) / sizeof (bad[0]); i++) {
			if (u2604_focus_cache_parse (bad[i].buf, TP_PKG, 0, 800,
			                             200, NULL, NULL, NULL) != 0) {
				all_rejected = 0;
				printf ("  FAIL accepted corrupt '%s'\n",
				        bad[i].name);
			}
		}
		CHECK (all_rejected, "one or more corrupt cache lines accepted");
	}
	ok ("corrupt/malformed cache lines rejected");

	CHECK (u2604_focus_cache_parse (NULL, TP_PKG, 0, 800, 200,
	                                NULL, NULL, NULL) == 0,
	       "NULL buffer must be rejected");
	CHECK (u2604_focus_cache_parse (line, "", 0, 800, ts + 1,
	                                NULL, NULL, NULL) == 0,
	       "empty package must be rejected");
	ok ("NULL/empty arguments rejected");
}

/* ------------------------------------------------------------------ */
/* 3. Cache file write/read: atomic, 0600, no temp leftovers           */
/* ------------------------------------------------------------------ */

static void
test_cache_file (void)
{
	char path[512];
	char buf[512];
	struct stat st;
	const int64_t ts = 5000000;
	int r;
	int cstatus = -1, cwindow = -1;
	int64_t cts = 0;

	section ("T62 cache file (atomic publish, mode 0600)");

	tpath ("cache1.cache", path, sizeof (path));
	(void) unlink (path);

	r = u2604_focus_cache_write (path, TP_PKG,
	                             U2604_FOCUS_PROBE_FOCUSED,
	                             U2604_FOCUS_WIN_FULLSCREEN, ts);
	CHECK (r == 0, "cache_write failed (%d)", r);
	CHECK (stat (path, &st) == 0, "cache file missing");
	CHECK ((st.st_mode & 0777) == 0600, "cache mode=%04o, want 0600",
	       (unsigned) (st.st_mode & 0777));
	CHECK (count_tmp_files () == 0, "temp files left after publish");
	CHECK (read_file (path, buf, sizeof (buf)) > 0, "cannot read cache");
	CHECK (strstr (buf, "u2604fc1 ts=5000000 status=focused window=fullscreen pkg=com.anland.consumer") != NULL,
	       "cache content unexpected: '%s'", buf);
	ok ("write publishes expected line, mode 0600, no temp file");

	CHECK (u2604_focus_cache_read (path, TP_PKG, 0, 800, ts + 10,
	                               &cstatus, &cwindow, &cts) == 1 &&
	       cstatus == U2604_FOCUS_PROBE_FOCUSED &&
	       cwindow == U2604_FOCUS_WIN_FULLSCREEN && cts == ts,
	       "cache_read mismatch st=%d win=%d ts=%lld",
	       cstatus, cwindow, (long long) cts);
	ok ("cache_read returns parsed status/window/timestamp");

	/* overwrite in place: replaces atomically, still 0600 */
	r = u2604_focus_cache_write (path, TP_PKG,
	                             U2604_FOCUS_PROBE_OTHER,
	                             U2604_FOCUS_WIN_FULLSCREEN, ts + 5);
	CHECK (r == 0, "overwrite failed");
	CHECK (stat (path, &st) == 0 && (st.st_mode & 0777) == 0600,
	       "overwritten cache mode wrong");
	CHECK (count_tmp_files () == 0, "temp files left after overwrite");
	cstatus = cwindow = -1;
	CHECK (u2604_focus_cache_read (path, TP_PKG, 1, 800, ts + 10,
	                               &cstatus, &cwindow, &cts) == 1 &&
	       cstatus == U2604_FOCUS_PROBE_OTHER && cts == ts + 5,
	       "overwrite not visible (st=%d ts=%lld)",
	       cstatus, (long long) cts);
	CHECK (read_file (path, buf, sizeof (buf)) > 0 &&
	       strstr (buf, "status=other window=unknown") != NULL,
	       "other entry must normalise window=unknown: '%s'", buf);
	ok ("overwrite is atomic, 0600, status=other normalises window");

	/* focused+unknown: accepted without require_fullscreen, rejected with */
	r = u2604_focus_cache_write (path, TP_PKG,
	                             U2604_FOCUS_PROBE_FOCUSED,
	                             U2604_FOCUS_WIN_UNKNOWN, ts + 7);
	CHECK (r == 0, "write focused/unknown failed");
	CHECK (u2604_focus_cache_read (path, TP_PKG, 0, 800, ts + 10,
	                               &cstatus, &cwindow, NULL) == 1 &&
	       cwindow == U2604_FOCUS_WIN_UNKNOWN,
	       "focused/unknown should be readable for kbd");
	CHECK (u2604_focus_cache_read (path, TP_PKG, 1, 800, ts + 10,
	                               NULL, NULL, NULL) == 0,
	       "focused/unknown must be rejected for require_fullscreen");
	ok ("focused+unknown cache obeys require_fullscreen");

	/* invalid inputs return -1 and never create junk */
	CHECK (u2604_focus_cache_write (path, TP_PKG,
	                                U2604_FOCUS_PROBE_FAILED,
	                                U2604_FOCUS_WIN_UNKNOWN, ts) == -1,
	       "non-cacheable status must be refused");
	CHECK (u2604_focus_cache_write (path, "bad pkg",
	                                U2604_FOCUS_PROBE_FOCUSED,
	                                U2604_FOCUS_WIN_FULLSCREEN, ts) == -1,
	       "package with whitespace must be refused");
	CHECK (u2604_focus_cache_write (path, TP_PKG,
	                                U2604_FOCUS_PROBE_FOCUSED,
	                                U2604_FOCUS_WIN_FULLSCREEN, -1) == -1,
	       "negative timestamp must be refused");
	{
		char missing[512];

		tpath ("no-such-dir/focus.cache", missing, sizeof (missing));
		CHECK (u2604_focus_cache_write (missing, TP_PKG,
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_FULLSCREEN,
		                                ts) == -1,
		       "missing directory must fail cleanly");
	}
	CHECK (count_tmp_files () == 0, "invalid writes left temp files");
	ok ("invalid write inputs refused cleanly");
}

/* ------------------------------------------------------------------ */
/* 4. Backend reuse + T19-FS / T15 semantics                           */
/* ------------------------------------------------------------------ */

static void
test_backend_shared (void)
{
	char cache[512];
	char counter1[512];
	char counter2[512];
	char counter3[512];
	char script_full[512];
	char script_free[512];
	char script_other[512];
	char script_notask[512];
	char buf[512];
	int verdict = -1;
	int status = U2604_FOCUS_PROBE_NONE;

	section ("T62 backend reuse and shared cache");

	clear_focus_env ();
	setenv ("U2604_FOCUS_INTERVAL_MS", "800", 1);
	setenv ("U2604_FOCUS_TTL_MS", "800", 1);

	tpath ("runs1", counter1, sizeof (counter1));
	tpath ("runs2", counter2, sizeof (counter2));
	tpath ("runs3", counter3, sizeof (counter3));
	reset_counter (counter1);
	reset_counter (counter2);
	reset_counter (counter3);
	write_fake_dumpsys ("dump-full", counter1, fake_full,
	                    script_full, sizeof (script_full));
	write_fake_dumpsys ("dump-free", counter2, fake_freeform,
	                    script_free, sizeof (script_free));
	write_fake_dumpsys ("dump-other", counter3, fake_other,
	                    script_other, sizeof (script_other));
	write_fake_dumpsys ("dump-notask", counter3, fake_no_task,
	                    script_notask, sizeof (script_notask));

	/* --- real probe publishes, second daemon reuses --------------- */
	tpath ("cache-full.cache", cache, sizeof (cache));
	(void) unlink (cache);
	setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);

	{
		u2604_focus_dumpsys d1, d2;
		u2604_focus_backend be1, be2;
		u2604_focus f1, f2;

		u2604_focus_dumpsys_init (&d1, TP_PKG, script_full);
		u2604_focus_dumpsys_ops (&be1, &d1);
		u2604_focus_init (&f1, TP_PKG);
		u2604_focus_set_backend (&f1, &be1);

		verdict = u2604_focus_probe_sync (&f1, &status);
		CHECK (verdict == 1, "first real probe verdict=%d", verdict);
		CHECK (status == U2604_FOCUS_PROBE_FOCUSED, "status=%d", status);
		CHECK (d1.window_mode == U2604_FOCUS_WIN_FULLSCREEN,
		       "window_mode=%s",
		       u2604_focus_window_mode_name (d1.window_mode));
		CHECK (script_runs (counter1) == 1, "script runs=%d, want 1",
		       script_runs (counter1));
		CHECK (d1.from_cache == 0, "real probe marked from_cache");
		CHECK (access (cache, F_OK) == 0, "real probe did not publish cache");
		CHECK (read_file (cache, buf, sizeof (buf)) > 0 &&
		       strstr (buf, "status=focused window=fullscreen") != NULL,
		       "cache content wrong: '%s'", buf);
		{
			struct stat st;

			CHECK (stat (cache, &st) == 0 &&
			       (st.st_mode & 0777) == 0600,
			       "published cache mode wrong");
		}
		ok ("real dumpsys publishes focused/fullscreen cache (0600)");

		u2604_focus_dumpsys_init (&d2, TP_PKG, script_full);
		u2604_focus_dumpsys_ops (&be2, &d2);
		u2604_focus_init (&f2, TP_PKG);
		u2604_focus_set_backend (&f2, &be2);
		verdict = u2604_focus_probe_sync (&f2, &status);
		CHECK (verdict == 1 && status == U2604_FOCUS_PROBE_FOCUSED,
		       "cached probe verdict=%d status=%d", verdict, status);
		CHECK (d2.from_cache == 1, "second daemon did not use cache");
		CHECK (d2.window_mode == U2604_FOCUS_WIN_FULLSCREEN,
		       "cached window_mode=%s",
		       u2604_focus_window_mode_name (d2.window_mode));
		CHECK (script_runs (counter1) == 1,
		       "second daemon forked dumpsys (runs=%d)",
		       script_runs (counter1));
		ok ("second daemon reuses fresh cache without forking");
	}

	/* --- package mismatch misses and runs the real probe ---------- */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;

		tpath ("cache-pkg.cache", cache, sizeof (cache));
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, "com.other.app",
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_FULLSCREEN,
		                                u2604_focus_mono_ms ()) == 0,
		       "prep cache-pkg failed");
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_full);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		verdict = u2604_focus_probe_sync (&f, &status);
		CHECK (verdict == 1 && d.from_cache == 0,
		       "wrong-package cache was reused");
		CHECK (script_runs (counter1) == 2,
		       "wrong-package cache skipped dumpsys (runs=%d)",
		       script_runs (counter1));
		ok ("cache from another package is ignored");
	}

	/* --- T19-FS: kbd(real freeform) -> tp reuses, releases -------- */
	{
		u2604_focus_dumpsys dk, dt;
		u2604_focus_backend bek, bet;
		u2604_focus fk, ft;
		u2604_focus_result r;

		tpath ("cache-share.cache", cache, sizeof (cache));
		(void) unlink (cache);
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);

		u2604_focus_dumpsys_init (&dk, TP_PKG, script_free);
		u2604_focus_dumpsys_ops (&bek, &dk);
		u2604_focus_init (&fk, TP_PKG);
		u2604_focus_set_backend (&fk, &bek);
		verdict = u2604_focus_probe_sync (&fk, &status);
		CHECK (verdict == 1 && status == U2604_FOCUS_PROBE_FOCUSED,
		       "kbd freeform probe verdict=%d status=%d", verdict, status);
		CHECK (dk.window_mode == U2604_FOCUS_WIN_FREEFORM,
		       "kbd probe window_mode=%s (want freeform)",
		       u2604_focus_window_mode_name (dk.window_mode));
		CHECK (script_runs (counter2) == 1, "freeform script runs=%d",
		       script_runs (counter2));
		CHECK (access (cache, F_OK) == 0, "kbd did not publish cache");
		CHECK (read_file (cache, buf, sizeof (buf)) > 0 &&
		       strstr (buf, "status=focused window=freeform") != NULL,
		       "shared cache content wrong: '%s'", buf);

		/* tp: require_fullscreen=1 reuses freeform entry, releases */
		u2604_focus_dumpsys_init (&dt, TP_PKG, script_free);
		u2604_focus_dumpsys_require_fullscreen (&dt, 1);
		u2604_focus_dumpsys_ops (&bet, &dt);
		u2604_focus_init (&ft, TP_PKG);
		u2604_focus_default_fullscreen (&ft, 1);
		u2604_focus_set_backend (&ft, &bet);
		CHECK (u2604_focus_eval (&ft, 0, 1, &r) == 0,
		       "T19-FS first tick must release (fail-safe)");
		CHECK (ft.in_flight == 1, "tp probe not started from cache");
		CHECK (script_runs (counter2) == 1,
		       "tp forked dumpsys despite fresh cache (runs=%d)",
		       script_runs (counter2));
		CHECK (u2604_focus_service (&ft) == 1, "tp service did not finish");
		CHECK (dt.from_cache == 1, "tp answer not from shared cache");
		CHECK (u2604_focus_eval (&ft, 0, 1, &r) == 0,
		       "freeform cached answer must release at oom=0");
		CHECK (r.window_mode == U2604_FOCUS_WIN_FREEFORM,
		       "tp window_mode=%s",
		       u2604_focus_window_mode_name (r.window_mode));
		CHECK (script_runs (counter2) == 1,
		       "tp forked dumpsys during cached commit");
		ok ("kbd real probe -> tp reuses shared cache, still releases freeform");
	}

	/* --- T19-FS: fullscreen cache: fail-safe first tick, then grab - */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;
		u2604_focus_result r;
		int before;

		tpath ("cache-fs.cache", cache, sizeof (cache));
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_FULLSCREEN,
		                                u2604_focus_mono_ms ()) == 0,
		       "prep cache-fs failed");
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_full);
		u2604_focus_dumpsys_require_fullscreen (&d, 1);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_default_fullscreen (&f, 1);
		u2604_focus_set_backend (&f, &be);
		before = script_runs (counter1);

		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 0,
		       "cached fullscreen must still release on first tick");
		CHECK (f.in_flight == 1, "cached probe not in flight");
		CHECK (u2604_focus_service (&f) == 1, "service failed");
		CHECK (d.from_cache == 1, "fullscreen cache not reused");
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1 &&
		       r.mode == U2604_FOCUS_MODE_FULLSCREEN &&
		       r.window_mode == U2604_FOCUS_WIN_FULLSCREEN,
		       "cached fullscreen should grab after service (fg=%d mode=%d win=%d)",
		       r.fg, r.mode, r.window_mode);
		CHECK (script_runs (counter1) == before,
		       "fullscreen cache caused a fork");
		ok ("T19-FS fullscreen from cache: fail-safe first tick, then grab");
	}

	/* --- require_fullscreen rejects focused+unknown cache ---------- */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;
		int runs_before;

		tpath ("cache-unk.cache", cache, sizeof (cache));
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_UNKNOWN,
		                                u2604_focus_mono_ms ()) == 0,
		       "prep cache-unk failed");
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);
		runs_before = script_runs (counter3);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_notask);
		u2604_focus_dumpsys_require_fullscreen (&d, 1);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_default_fullscreen (&f, 1);
		u2604_focus_set_backend (&f, &be);
		verdict = u2604_focus_probe_sync (&f, &status);
		CHECK (verdict == 1 && status == U2604_FOCUS_PROBE_FOCUSED,
		       "real probe verdict=%d status=%d", verdict, status);
		CHECK (d.from_cache == 0, "require_fullscreen reused unknown cache");
		CHECK (script_runs (counter3) == runs_before + 1,
		       "require_fullscreen did not run real probe (runs=%d)",
		       script_runs (counter3));
		ok ("T19-FS ignores focused+unknown cache entry and probes");
	}

	/* --- non-fullscreen (kbd) accepts focused+unknown cache -------- */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;
		int runs_before;

		tpath ("cache-unk2.cache", cache, sizeof (cache));
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_UNKNOWN,
		                                u2604_focus_mono_ms ()) == 0,
		       "prep cache-unk2 failed");
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);
		runs_before = script_runs (counter3);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_notask);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		verdict = u2604_focus_probe_sync (&f, &status);
		CHECK (verdict == 1 && d.from_cache == 1,
		       "kbd should reuse focused+unknown cache");
		CHECK (script_runs (counter3) == runs_before,
		       "kbd forked dumpsys on focused+unknown cache");
		ok ("kbd accepts focused+unknown cache entry without forking");
	}

	/* --- stale / future / corrupt cache entries force real probe --- */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;
		int64_t now;
		int before;

		tpath ("cache-stale.cache", cache, sizeof (cache));
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);

		/* stale */
		(void) unlink (cache);
		now = u2604_focus_mono_ms ();
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_FULLSCREEN,
		                                now - 2000) == 0,
		       "prep stale failed");
		before = script_runs (counter3);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_notask);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		(void) u2604_focus_probe_sync (&f, &status);
		CHECK (d.from_cache == 0 && script_runs (counter3) == before + 1,
		       "stale cache entry was reused");

		/* future */
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_FOCUSED,
		                                U2604_FOCUS_WIN_FULLSCREEN,
		                                u2604_focus_mono_ms () + 60000) == 0,
		       "prep future failed");
		before = script_runs (counter3);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_notask);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		(void) u2604_focus_probe_sync (&f, &status);
		CHECK (d.from_cache == 0 && script_runs (counter3) == before + 1,
		       "future cache entry was reused");

		/* corrupt */
		(void) unlink (cache);
		CHECK (write_file (cache, "total garbage\n", 0600) == 0,
		       "prep corrupt failed");
		before = script_runs (counter3);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_notask);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		(void) u2604_focus_probe_sync (&f, &status);
		CHECK (d.from_cache == 0 && script_runs (counter3) == before + 1,
		       "corrupt cache entry was reused");

		/* oversize file (> buffer) */
		(void) unlink (cache);
		memset (buf, 'x', sizeof (buf) - 1);
		buf[sizeof (buf) - 1] = '\0';
		CHECK (write_file (cache, buf, 0600) == 0,
		       "prep oversize failed");
		before = script_runs (counter3);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_notask);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		(void) u2604_focus_probe_sync (&f, &status);
		CHECK (d.from_cache == 0 && script_runs (counter3) == before + 1,
		       "oversize cache entry was reused");
		ok ("stale / future / corrupt / oversize cache entries miss");
	}

	/* --- kbd small-window cached 'other' releases, no fork --------- */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;
		u2604_focus_result r;

		tpath ("cache-other.cache", cache, sizeof (cache));
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_OTHER,
		                                U2604_FOCUS_WIN_UNKNOWN,
		                                u2604_focus_mono_ms ()) == 0,
		       "prep cache-other failed");
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_other);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0,
		       "cached other first tick must release");
		CHECK (u2604_focus_service (&f) == 1, "service failed");
		CHECK (d.from_cache == 1, "other cache not reused");
		CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0 &&
		       r.window_mode == U2604_FOCUS_WIN_UNKNOWN,
		       "cached other must release with unknown window");
		ok ("kbd small-window cached 'other': release without fork");
	}

	/* --- T15/T19 kbd fast path unchanged by fresh cache ------------ */
	{
		u2604_focus_dumpsys d;
		u2604_focus_backend be;
		u2604_focus f;
		u2604_focus_result r;

		tpath ("cache-fast.cache", cache, sizeof (cache));
		(void) unlink (cache);
		CHECK (u2604_focus_cache_write (cache, TP_PKG,
		                                U2604_FOCUS_PROBE_OTHER,
		                                U2604_FOCUS_WIN_UNKNOWN,
		                                u2604_focus_mono_ms ()) == 0,
		       "prep cache-fast failed");
		setenv ("U2604_FOCUS_CACHE_PATH", cache, 1);
		u2604_focus_dumpsys_init (&d, TP_PKG, script_other);
		u2604_focus_dumpsys_ops (&be, &d);
		u2604_focus_init (&f, TP_PKG);
		u2604_focus_set_backend (&f, &be);
		CHECK (u2604_focus_eval (&f, 0, 1, &r) == 1 &&
		       r.mode == U2604_FOCUS_MODE_FULLSCREEN,
		       "T15 oom=0 fast path broken by cache");
		CHECK (f.n_probes == 0, "T15 fast path started a probe");
		ok ("T15 kbd oom=0 fast path unchanged (no probe, no cache read)");
	}

	/* --- screen off / oom band still release immediately ----------- */
	{
		u2604_focus f;
		u2604_focus_result r;

		clear_focus_env ();
		setenv ("U2604_FOCUS_CACHE_PATH",
		        "/tmp/u2604-t62-nonexistent.cache", 1);
		u2604_focus_init (&f, TP_PKG);
		f.require_fullscreen = 1;
		CHECK (u2604_focus_eval (&f, 0, 0, &r) == 0 &&
		       r.mode == U2604_FOCUS_MODE_OFF,
		       "screen off must release before any probe");
		CHECK (u2604_focus_eval (&f, 101, 1, &r) == 0 &&
		       f.have_verdict == 0 && f.n_probes == 0,
		       "T19-FS oom=101 must release without probing");
		ok ("I1/I3/T19-FS immediate release paths unchanged");
	}

	(void) unlink ("/tmp/u2604-t62-nonexistent.cache");
}

static int
no_children_left (void)
{
	int st;
	pid_t p = waitpid (-1, &st, WNOHANG);

	return p < 0 && errno == ECHILD;
}

int
main (void)
{
	printf ("u2604 T62 focus cache regression tests\n");

	mk_tmpdir ();
	test_defaults ();
	test_cache_parse ();
	test_cache_file ();
	test_backend_shared ();

	CHECK (no_children_left (), "probe children left behind");
	cleanup_dir ();

	printf ("\n=== T62 focus cache: %d passed, %d failed ===\n",
	        g_pass, g_fail);
	if (g_fail) {
		printf ("RESULT: FAIL\n");
		return 1;
	}
	printf ("RESULT: PASS\n");
	return 0;
}

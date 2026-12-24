/*
 * u2604_focus.h - "is com.anland.consumer the focused app right now?" for the
 * two Android-host grab daemons (u2604-kbd-grabd, u2604-touchpad-grabd).
 *
 * WHY THIS EXISTS (T19)
 * ---------------------
 * Until T19 both daemons answered that question with one number:
 *
 *     /proc/<anland>/oom_score_adj == 0  =>  foreground
 *
 * That is correct for a full-screen app and wrong for everything else. In
 * HyperOS Freeform ("small window") mode a focused com.anland.consumer is
 * *perceptible*, not foreground, so its oom_score_adj reads 101 or 102. The
 * daemon then concluded "anland is not foreground", revoked the grab and handed
 * the keyboard back to HyperOS while the user was typing into the small window.
 *
 * WHAT IT DOES
 * ------------
 * Two paths, in this order:
 *
 *   1. FULL-SCREEN FAST PATH - oom_score_adj == 0 means foreground, full stop.
 *      No process is forked, no file is read beyond the one the daemon already
 *      reads. Zero added cost on the path that matters most (T15 behaviour is
 *      bit-for-bit unchanged here). Used by the keyboard daemon only; see
 *      FULLSCREEN-ONLY MODE below for why it cannot be trusted for the
 *      touchpad.
 *
 *   2. SMALL-WINDOW PATH - only when the screen is on *and* oom_score_adj sits
 *      in the visible/perceptible band (default 1..250) do we ask Android who
 *      owns the focus, by running `dumpsys window displays` and parsing
 *      mCurrentFocus / mFocusedApp (falling back to `dumpsys input`'s
 *      FocusedWindow / FocusedApplication). That fork is rate limited
 *      (default: at most one per 800 ms) and hard timed out (default 200 ms),
 *      and its answer is cached for ttl_ms so the common case costs nothing.
 *
 * FULLSCREEN-ONLY MODE (require_fullscreen)
 * -----------------------------------------
 * The touchpad daemon may not grab in a HyperOS small window at all - a grab
 * there pins the pointer inside the window and HyperOS never sees the motion
 * that should carry it out. `f->require_fullscreen = 1` (set by
 * u2604-touchpad-grabd, never by u2604-kbd-grabd) turns the rule into:
 *
 *     grab only when oom_score_adj == 0 AND the focused task's
 *     `* Task{...}` line in `dumpsys window displays` says mode=fullscreen.
 *
 * That matters because HyperOS also parks a *focused Freeform window* at
 * oom_score_adj 0, so the old fast path was itself a source of false
 * positives. With require_fullscreen the fast path is disabled: oom==0 only
 * means "ask the probe", every other value (101/102 included) is an immediate
 * release that also drops the cached verdict, and a probe that has not
 * answered yet always means release (fail-safe first tick).
 *
 * FAIL-SAFE INVARIANTS (each one is a unit test)
 * ----------------------------------------------
 *   I1  screen off            => release, immediately, whatever else is true.
 *   I2  anland not running    => release.
 *   I3  oom outside the band  => release (background / cached / empty process).
 *   I4  focus on any other app, the launcher, the status bar, an IME or a
 *       system dialog => release. Only the *focused window's* package counts;
 *       "anland is still visible underneath" is explicitly not enough.
 *   I5  probe failed / timed out / output unparseable / probe could not even be
 *       started => release. We never hold the grab on a guess.
 *   I6  the probe is asynchronous: the daemon's poll() loop is never blocked by
 *       a dumpsys call. A wedged child is SIGKILLed and reaped by the deadline,
 *       and even if the whole probe mechanism dies the policy still returns
 *       "release" after ttl_ms.
 *
 * Everything here is `static inline` and side-effect free apart from the
 * explicitly named process helpers, so a single test binary can link *the same
 * code* the shipping daemons run. The probe is behind a small vtable, so the
 * tests inject a fake Android instead of forking anything, and every knob
 * is also settable from the environment (see u2604_focus_init) so Wave 2 can
 * retune a deployed daemon without a rebuild.
 *
 * Deliberately no threads, no globals, no allocations, no system()/popen().
 */

#ifndef U2604_FOCUS_H
#define U2604_FOCUS_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/*
 * One dumpsys dump.
 *
 * mCurrentFocus sits near the top (line ~19 on HyperOS), but the
 * `* Task{...}` block that carries the windowing mode comes *after* the whole
 * task list (line ~100 and up, and it grows with every task the user leaves
 * behind in recents). The real `dumpsys window displays` on this tablet is
 * ~24 KiB today; 128 KiB leaves room for a long-lived session before a
 * truncated dump could hide the Task line (truncation is handled as "unknown
 * mode" => release, never as a grab).
 */
#define U2604_FOCUS_BUF_CAP      131072
#define U2604_FOCUS_ARGV_MAX     8
#define U2604_FOCUS_PKG_DEFAULT  "com.anland.consumer"
/*
 * The whole command line, executable included. `dumpsys` is the only binary
 * that exists on every Android build; the bare `window` helper it used to name
 * is an AOSP debug stub that HyperOS does not ship, which made every probe die
 * with "failed to start" (Wave 2B P0). resolve() below turns this into
 * argv = {"/system/bin/dumpsys", "window", "displays", NULL}.
 */
#define U2604_FOCUS_CMD_DEFAULT  "dumpsys window displays"

/*
 * T62: shared focus cache.  Both grab daemons run `dumpsys window displays`
 * (which takes the WMS lock), so a real probe publishes its parsed verdict to
 * a small root-only 0600 file; the other daemon reuses a fresh entry instead
 * of forking dumpsys again.  U2604_FOCUS_CACHE_PATH overrides the path and an
 * empty value disables the cache.  The default is the gate's
 * $RUN_DIR/focus.cache.
 */
#define U2604_FOCUS_CACHE_PATH_DEFAULT "/data/adb/u2604-mali-host/run/focus.cache"
#define U2604_FOCUS_CACHE_BUF          256
#define U2604_FOCUS_CACHE_FRESH_SLACK  50
#define U2604_FOCUS_INTERVAL_DEFAULT   800

/* ---------------------------------------------------------------- */
/* Probe outcomes                                                    */
/* ---------------------------------------------------------------- */

enum {
	U2604_FOCUS_PROBE_NONE       = 0, /* nothing has run yet            */
	U2604_FOCUS_PROBE_FOCUSED    = 1, /* a window of our package has focus */
	U2604_FOCUS_PROBE_OTHER      = 2, /* focus is somewhere else        */
	U2604_FOCUS_PROBE_UNPARSED   = 3, /* output had no focus marker     */
	U2604_FOCUS_PROBE_FAILED     = 4, /* fork/pipe/exec error           */
	U2604_FOCUS_PROBE_TIMEOUT    = 5, /* deadline hit, child killed     */
};

/* Why the daemon is (not) holding the grab. */
enum {
	U2604_FOCUS_MODE_OFF = 0,
	U2604_FOCUS_MODE_FULLSCREEN,
	U2604_FOCUS_MODE_FREEFORM,
	U2604_FOCUS_MODE_BACKGROUND,
};

typedef struct {
	int         fg;      /* 1 = hold the grab, 0 = release            */
	int         mode;    /* U2604_FOCUS_MODE_*                        */
	int         status;  /* last U2604_FOCUS_PROBE_*                  */
	int         oom;     /* oom_score_adj the decision used, -1=unknown */
	int         window_mode; /* U2604_FOCUS_WIN_*, UNKNOWN if not known */
	const char *reason;  /* static string, safe to log                */
} u2604_focus_result;

static inline const char *
u2604_focus_mode_name (int mode)
{
	switch (mode) {
	case U2604_FOCUS_MODE_FULLSCREEN: return "fullscreen";
	case U2604_FOCUS_MODE_FREEFORM:   return "freeform";
	case U2604_FOCUS_MODE_BACKGROUND: return "background";
	default:                          return "off";
	}
}

static inline const char *
u2604_focus_probe_name (int status)
{
	switch (status) {
	case U2604_FOCUS_PROBE_FOCUSED:  return "focused";
	case U2604_FOCUS_PROBE_OTHER:    return "other";
	case U2604_FOCUS_PROBE_UNPARSED: return "unparsed";
	case U2604_FOCUS_PROBE_FAILED:   return "failed";
	case U2604_FOCUS_PROBE_TIMEOUT:  return "timeout";
	default:                         return "none";
	}
}

/* ---------------------------------------------------------------- */
/* Windowing mode of the focused task (require_fullscreen)           */
/* ---------------------------------------------------------------- */

/*
 * HyperOS prints the windowing mode on the task's own `* Task{...}` line:
 *
 *   * Task{b4f77df #356 type=standard I=com.anland.consumer/.SecondaryActivity
 *           U=0 visible=true visibleRequested=true mode=freeform ...}
 *
 * That line - not a child `TaskFragment{... mode=multi-window}`, which MIUI
 * parallel-view prints *inside* a fullscreen task - is the authority.
 * Anything we cannot read is UNKNOWN, and UNKNOWN never becomes a grab when
 * require_fullscreen is set.
 */
enum {
	U2604_FOCUS_WIN_UNKNOWN = 0,
	U2604_FOCUS_WIN_FULLSCREEN,
	U2604_FOCUS_WIN_FREEFORM,
	U2604_FOCUS_WIN_MULTI_WINDOW,
	U2604_FOCUS_WIN_PINNED,
};

static inline const char *
u2604_focus_window_mode_name (int m)
{
	switch (m) {
	case U2604_FOCUS_WIN_FULLSCREEN:   return "fullscreen";
	case U2604_FOCUS_WIN_FREEFORM:     return "freeform";
	case U2604_FOCUS_WIN_MULTI_WINDOW: return "multi-window";
	case U2604_FOCUS_WIN_PINNED:       return "pinned";
	default:                           return "unknown";
	}
}

/* ---------------------------------------------------------------- */
/* Clock (monotonic, never jumps when the wall clock is corrected)   */
/* ---------------------------------------------------------------- */

static inline int64_t
u2604_focus_mono_ms (void)
{
	struct timespec ts;

	if (clock_gettime (CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t) ts.tv_sec * 1000 + (int64_t) (ts.tv_nsec / 1000000);
}

/*
 * Integer knob from the environment, clamped to [lo, hi]. A missing, empty or
 * malformed value yields `dflt`.
 */
static inline int
u2604_focus_env_int (const char *name, int dflt, int lo, int hi)
{
	const char *s = getenv (name);
	char *end = NULL;
	long v;

	if (!s || !*s)
		return dflt;
	v = strtol (s, &end, 10);
	if (!end || *end != '\0')
		return dflt;
	if (v < lo)
		v = lo;
	if (v > hi)
		v = hi;
	return (int) v;
}

/* ---------------------------------------------------------------- */
/* Shared focus cache file (T62)                                     */
/* ---------------------------------------------------------------- */

/*
 * Cache file format (one line):
 *
 *   u2604fc1 ts=<CLOCK_MONOTONIC ms> status=focused|other window=<mode> pkg=<pkg>
 *
 * `ts` is CLOCK_MONOTONIC in milliseconds.  An entry is usable only when it
 * is not from the future, no older than interval_ms - 50, carries the same
 * package, and holds a valid focused/other status.  A focused entry with an
 * unknown windowing mode is not usable when require_fullscreen is set: that
 * would force a release on a guess instead of letting the fullscreen-only
 * daemon run a real probe.
 */

static inline const char *
u2604_focus_cache_status_name (int status)
{
	switch (status) {
	case U2604_FOCUS_PROBE_FOCUSED: return "focused";
	case U2604_FOCUS_PROBE_OTHER:   return "other";
	default:                        return NULL;
	}
}

static inline int
u2604_focus_cache_parse (const char *buf, const char *pkg,
                         int require_fullscreen, int interval_ms,
                         int64_t now_ms, int *status_out, int *window_out,
                         int64_t *ts_out)
{
	long long ts = -1;
	char st[16];
	char win[32];
	char cpkg[64];
	char extra;
	int status;
	int wmode;
	int fresh;
	int r;

	if (!buf || !pkg || !*pkg)
		return 0;
	st[0] = '\0';
	win[0] = '\0';
	cpkg[0] = '\0';
	extra = '\0';
	r = sscanf (buf, "u2604fc1 ts=%lld status=%15s window=%31s pkg=%63s %c",
	            &ts, st, win, cpkg, &extra);
	if (r != 4)
		return 0;
	if (ts < 0 || (int64_t) ts > now_ms)
		return 0;
	fresh = interval_ms - U2604_FOCUS_CACHE_FRESH_SLACK;
	/*
	 * "fresher than interval_ms - 50": an entry whose age has reached the
	 * threshold is stale.  A non-positive threshold means no entry can be
	 * fresher, so the cache is unusable.
	 */
	if (fresh <= 0 || now_ms - (int64_t) ts >= (int64_t) fresh)
		return 0;

	if (strcmp (st, "focused") == 0) {
		status = U2604_FOCUS_PROBE_FOCUSED;
	} else if (strcmp (st, "other") == 0) {
		status = U2604_FOCUS_PROBE_OTHER;
	} else {
		return 0;
	}

	if (strcmp (win, "fullscreen") == 0) {
		wmode = U2604_FOCUS_WIN_FULLSCREEN;
	} else if (strcmp (win, "freeform") == 0) {
		wmode = U2604_FOCUS_WIN_FREEFORM;
	} else if (strcmp (win, "multi-window") == 0) {
		wmode = U2604_FOCUS_WIN_MULTI_WINDOW;
	} else if (strcmp (win, "pinned") == 0) {
		wmode = U2604_FOCUS_WIN_PINNED;
	} else if (strcmp (win, "unknown") == 0) {
		wmode = U2604_FOCUS_WIN_UNKNOWN;
	} else {
		return 0;
	}

	if (strcmp (cpkg, pkg) != 0)
		return 0;
	if (status == U2604_FOCUS_PROBE_OTHER) {
		wmode = U2604_FOCUS_WIN_UNKNOWN;
	} else if (require_fullscreen &&
	           wmode == U2604_FOCUS_WIN_UNKNOWN) {
		return 0;
	}

	if (status_out)
		*status_out = status;
	if (window_out)
		*window_out = wmode;
	if (ts_out)
		*ts_out = (int64_t) ts;
	return 1;
}

static inline int
u2604_focus_cache_read (const char *path, const char *pkg,
                        int require_fullscreen, int interval_ms,
                        int64_t now_ms, int *status_out, int *window_out,
                        int64_t *ts_out)
{
	char buf[U2604_FOCUS_CACHE_BUF];
	int fd;
	ssize_t n;

	if (!path || !*path)
		return 0;
	fd = open (path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	n = read (fd, buf, sizeof (buf) - 1);
	close (fd);
	if (n <= 0 || (size_t) n >= sizeof (buf) - 1)
		return 0;
	buf[n] = '\0';
	return u2604_focus_cache_parse (buf, pkg, require_fullscreen,
	                                interval_ms, now_ms, status_out,
	                                window_out, ts_out);
}

/*
 * Publish one parsed real-probe answer atomically: write a 0600 temp file in
 * the same directory, fsync it, then rename(2) over the cache path.  Readers
 * therefore always see either the previous complete line or the new one.
 * Best effort: any failure (missing run dir, read-only fs) is ignored.
 */
static inline int
u2604_focus_cache_write (const char *path, const char *pkg, int status,
                         int window_mode, int64_t ts_ms)
{
	char line[U2604_FOCUS_CACHE_BUF];
	char tmp[300];
	const char *st;
	const char *win;
	size_t len;
	size_t off;
	size_t i;
	int fd;
	int n;
	ssize_t w;

	if (!path || !*path || !pkg || !*pkg || ts_ms < 0)
		return -1;
	st = u2604_focus_cache_status_name (status);
	if (!st)
		return -1;
	if (strlen (pkg) >= 64)
		return -1;
	for (i = 0; pkg[i]; i++) {
		if (pkg[i] == ' ' || pkg[i] == '\t' || pkg[i] == '\n' ||
		    pkg[i] == '\r')
			return -1;
	}
	if (status == U2604_FOCUS_PROBE_FOCUSED) {
		win = u2604_focus_window_mode_name (window_mode);
	} else {
		win = "unknown";
	}
	n = snprintf (line, sizeof (line),
	              "u2604fc1 ts=%lld status=%s window=%s pkg=%s\n",
	              (long long) ts_ms, st, win, pkg);
	if (n <= 0 || (size_t) n >= sizeof (line))
		return -1;
	n = snprintf (tmp, sizeof (tmp), "%s.tmp.%ld", path,
	              (long) getpid ());
	if (n <= 0 || (size_t) n >= sizeof (tmp))
		return -1;
	fd = open (tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	(void) fchmod (fd, 0600);
	len = strlen (line);
	off = 0;
	while (off < len) {
		w = write (fd, line + off, len - off);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			close (fd);
			unlink (tmp);
			return -1;
		}
		if (w == 0) {
			close (fd);
			unlink (tmp);
			return -1;
		}
		off += (size_t) w;
	}
	(void) fsync (fd);
	if (close (fd) != 0) {
		unlink (tmp);
		return -1;
	}
	if (rename (tmp, path) != 0) {
		unlink (tmp);
		return -1;
	}
	return 0;
}

/* ---------------------------------------------------------------- */
/* Pure parsing                                                      */
/* ---------------------------------------------------------------- */

/*
 * Bounded substring search. (memmem is GNU-only and would drag _GNU_SOURCE into
 * the test translation unit, so do it by hand.)
 */
static inline const char *
u2604_focus_memfind (const char *hay, size_t hlen, const char *needle)
{
	size_t nlen = strlen (needle);
	size_t i;

	if (nlen == 0 || hlen < nlen)
		return NULL;

	for (i = 0; i + nlen <= hlen; i++) {
		if (hay[i] == needle[0] && memcmp (hay + i, needle, nlen) == 0)
			return hay + i;
	}
	return NULL;
}

/*
 * Does hay[0..hlen) contain `pkg` as a whole component name?
 *
 * A dumpsys window line looks like
 *     mCurrentFocus=Window{2b3a4b1 u0 com.anland.consumer/com.anland.consumer.MainActivity}
 * so the package must be followed by '/', ':', ' ', '}' or end-of-line and
 * preceded by a non-identifier character. That rejects the near-misses which
 * would otherwise hand the keyboard to Ubuntu by accident:
 *     com.anland.consumer.debug      (different package)
 *     notcom.anland.consumer         (suffix of another name)
 *
 * The bound is not optional: the value a marker points at runs to the end of
 * *its own line*, and an unbounded scan would happily read the next line -
 * which in a real dump is often mFocusedApp naming the very app whose window
 * just lost focus.
 */
static inline int
u2604_focus_pkg_match_n (const char *hay, size_t hlen, const char *pkg)
{
	size_t n = strlen (pkg);
	size_t i;

	if (n == 0 || hlen < n)
		return 0;

	for (i = 0; i + n <= hlen; i++) {
		char nxt;
		char prv;
		int ok_next;
		int ok_prev;

		if (hay[i] != pkg[0] || memcmp (hay + i, pkg, n) != 0)
			continue;

		nxt = (i + n < hlen) ? hay[i + n] : '\0';
		prv = (i == 0) ? '\0' : hay[i - 1];
		ok_next = (nxt == '\0' || nxt == '/' || nxt == ':' ||
		           nxt == ' ' || nxt == '}' || nxt == ',' ||
		           nxt == '\n' || nxt == '\r' || nxt == '\t' ||
		           nxt == ';' || nxt == '\'');
		ok_prev = !((prv >= 'a' && prv <= 'z') ||
		            (prv >= 'A' && prv <= 'Z') ||
		            (prv >= '0' && prv <= '9') ||
		            prv == '.' || prv == '_' || prv == '-');

		if (ok_next && ok_prev)
			return 1;
	}
	return 0;
}

static inline int
u2604_focus_pkg_match (const char *hay, const char *pkg)
{
	return u2604_focus_pkg_match_n (hay, strlen (hay), pkg);
}

/*
 * A dumpsys section header: exactly two spaces of indent, starts with a
 * letter, ends with ':'. Used to stop scanning the dumpsys-input focus block.
 */
static inline int
u2604_focus_is_section_header (const char *ls, size_t llen)
{
	size_t i = 0;
	size_t indent = 0;

	while (i < llen && ls[i] == ' ') {
		indent++;
		i++;
	}
	if (indent != 2 || i >= llen)
		return 0;
	if (!((ls[i] >= 'A' && ls[i] <= 'Z') || (ls[i] >= 'a' && ls[i] <= 'z')))
		return 0;
	while (llen > i && (ls[llen - 1] == '\r' || ls[llen - 1] == ' '))
		llen--;
	return llen > i && ls[llen - 1] == ':';
}

struct u2604_focus_marker {
	const char *key;
	int         prio;   /* lower wins; mCurrentFocus is the authority */
};

/*
 * Parse one dumpsys dump and answer "whose window has focus?".
 *
 * Returns U2604_FOCUS_PROBE_FOCUSED, _OTHER, or _UNPARSED. `detail` (optional)
 * receives the raw text after the winning marker, for logs.
 *
 * Phase 1 - single-line markers, in priority order:
 *   0 mCurrentFocus=        dumpsys window displays   (authoritative)
 *   1 mFocusedWindow=       some Android builds
 *   2 mFocusedApp=          dumpsys window displays   (activity record)
 *   3 mResumedActivity:     dumpsys activity (last resort)
 *
 * Phase 2 - `dumpsys input` style blocks, where the answer is on the line
 * *after* the header:
 *       FocusedWindows:
 *         0: name='Window{... u0 com.anland.consumer/.MainActivity}'
 *       FocusedApplications:
 *         FocusedApplication: name='ActivityRecord{... com.anland.consumer/...}'
 *
 * A marker whose value is "null" means nothing has focus -> OTHER. A marker
 * whose value does not name our package -> OTHER. That is how status bar, IME,
 * launcher and system-dialog focus is rejected: they are simply not us.
 */
static inline int
u2604_focus_parse (const char *buf, size_t len, const char *pkg,
                   char *detail, size_t detail_cap)
{
	static const struct u2604_focus_marker marks[] = {
		{ "mCurrentFocus=",     0 },
		{ "mFocusedWindow=",    1 },
		{ "mFocusedApp=",       2 },
		{ "mResumedActivity:",  3 },
	};
	const size_t nmarks = sizeof (marks) / sizeof (marks[0]);
	const char *best = NULL;
	size_t best_len = 0;
	int best_prio = 1 << 30;
	int in_focus = 0;
	int focus_budget = 0;
	size_t pos = 0;

	if (detail && detail_cap)
		detail[0] = '\0';

	while (pos < len) {
		const char *ls = buf + pos;
		const char *le = (const char *) memchr (ls, '\n', len - pos);
		size_t llen = le ? (size_t) (le - ls) : (len - pos);
		size_t i;

		/* --- phase 1 --- */
		for (i = 0; i < nmarks; i++) {
			const char *hit = u2604_focus_memfind (ls, llen,
			                                       marks[i].key);
			const char *val;
			size_t vlen;

			if (!hit || marks[i].prio >= best_prio)
				continue;

			val = hit + strlen (marks[i].key);
			vlen = llen - (size_t) (val - ls);
			while (vlen && (*val == ' ' || *val == '\t')) {
				val++;
				vlen--;
			}
			while (vlen && (val[vlen - 1] == '\r' ||
			                val[vlen - 1] == ' ' ||
			                val[vlen - 1] == '\t'))
				vlen--;

			best = val;
			best_len = vlen;
			best_prio = marks[i].prio;
		}

		/* --- phase 2 --- */
		if (!in_focus &&
		    (u2604_focus_memfind (ls, llen, "FocusedWindow") ||
		     u2604_focus_memfind (ls, llen, "FocusedApplication"))) {
			in_focus = 1;
			focus_budget = 8;
		} else if (in_focus) {
			const char *nm = u2604_focus_memfind (ls, llen, "name='");

			if (u2604_focus_is_section_header (ls, llen)) {
				in_focus = 0;
			} else if (nm) {
				const char *val = nm + 6;   /* past name=' */
				size_t vlen = llen - (size_t) (val - ls);
				const char *q = (const char *) memchr (val, '\'',
				                                       vlen);

				if (q)
					vlen = (size_t) (q - val);
				if (best_prio > 6) {
					best = val;
					best_len = vlen;
					best_prio = 6;
				}
				in_focus = 0;   /* first entry is the focused one */
			}
			if (--focus_budget <= 0)
				in_focus = 0;
		}

		if (!le)
			break;
		pos = (size_t) (le - buf) + 1;
	}

	if (!best)
		return U2604_FOCUS_PROBE_UNPARSED;

	if (detail && detail_cap) {
		size_t n = best_len < detail_cap - 1 ? best_len : detail_cap - 1;
		memcpy (detail, best, n);
		detail[n] = '\0';
	}

	if (best_len == 0)
		return U2604_FOCUS_PROBE_OTHER;
	if (best_len >= 4 && memcmp (best, "null", 4) == 0)
		return U2604_FOCUS_PROBE_OTHER;

	return u2604_focus_pkg_match_n (best, best_len, pkg)
	       ? U2604_FOCUS_PROBE_FOCUSED : U2604_FOCUS_PROBE_OTHER;
}

/*
 * Have we read a *complete* line that already answers the question?
 *
 * Used to stop reading (and kill dumpsys) the moment mCurrentFocus appears,
 * which is what keeps the probe at single-digit milliseconds instead of the
 * hundreds `dumpsys window displays` needs to finish. Only the authoritative
 * markers count; the weaker dumpsys-input ones are read to EOF.
 */
static inline int
u2604_focus_buf_ready (const char *buf, size_t len)
{
	static const char *const keys[] = {
		"mCurrentFocus=", "mFocusedWindow=", "mFocusedApp=",
	};
	const size_t nkeys = sizeof (keys) / sizeof (keys[0]);
	size_t full = 0;
	size_t i;

	/* last newline in the buffer */
	for (i = len; i > 0; i--) {
		if (buf[i - 1] == '\n') {
			full = i;
			break;
		}
	}
	if (full == 0)
		return 0;

	for (i = 0; i < nkeys; i++) {
		if (u2604_focus_memfind (buf, full, keys[i]))
			return 1;
	}
	return 0;
}

/* ---------------------------------------------------------------- */
/* Task / windowing-mode parsing (require_fullscreen)                */
/* ---------------------------------------------------------------- */

/* Iterate the lines of buf[0..len). Returns 0 at end of buffer. */
static inline int
u2604_focus_next_line (const char *buf, size_t len, size_t *pos,
                       const char **ls, size_t *llen)
{
	const char *p;
	const char *e;

	if (*pos >= len)
		return 0;
	p = buf + *pos;
	e = (const char *) memchr (p, '\n', len - *pos);
	*ls = p;
	*llen = e ? (size_t) (e - p) : (len - *pos);
	*pos = e ? (size_t) (e - buf) + 1 : len;
	return 1;
}

static inline size_t
u2604_focus_rtrim (const char *ls, size_t llen)
{
	while (llen) {
		char c = ls[llen - 1];

		if (c != '\r' && c != '\n' && c != ' ' && c != '\t')
			break;
		llen--;
	}
	return llen;
}

/* Value of the decimal run [p, end); -1 when it is empty or absurd. */
static inline long
u2604_focus_dec_value (const char *p, const char *end)
{
	long v = 0;

	if (p >= end)
		return -1;
	while (p < end) {
		if (v > 100000000L)      /* task ids are small; refuse garbage */
			return -1;
		v = v * 10 + (long) (*p - '0');
		p++;
	}
	return v;
}

/*
 * The trailing `t<digits>` of an activity-record line:
 *     mFocusedApp=ActivityRecord{... com.anland.consumer/.X t356}
 * Returns the task id, or -1 when the line does not end that way. The `t`
 * must be a word start (so `...FocusedApp t12` cannot match `...Target12`).
 */
static inline long
u2604_focus_app_line_task_id (const char *ls, size_t llen)
{
	const char *end;
	const char *p;
	size_t n = u2604_focus_rtrim (ls, llen);

	if (n == 0)
		return -1;
	end = ls + n;
	if (end[-1] == '}')
		end--;
	p = end;
	while (p > ls && p[-1] >= '0' && p[-1] <= '9')
		p--;
	if (p == end || p - 1 < ls || p[-1] != 't')
		return -1;
	if (p - 2 >= ls) {
		char c = p[-2];

		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		    (c >= '0' && c <= '9') || c == '_' || c == '.')
			return -1;
	}
	return u2604_focus_dec_value (p, end);
}

/*
 * `#<digits>` inside a Task description, with strict boundaries:
 * `#35` must never match `#356`, and nothing that is not preceded by a space
 * or '{' counts. Returns the id, or -1.
 */
static inline long
u2604_focus_hash_task_id (const char *ls, size_t llen)
{
	size_t i;

	for (i = 0; i < llen; i++) {
		size_t j;

		if (ls[i] != '#')
			continue;
		if (i == 0 || (ls[i - 1] != ' ' && ls[i - 1] != '{' &&
		               ls[i - 1] != '\t'))
			continue;
		j = i + 1;
		while (j < llen && ls[j] >= '0' && ls[j] <= '9')
			j++;
		if (j == i + 1)
			continue;
		if (j < llen && ls[j] != ' ' && ls[j] != '}' && ls[j] != '\t' &&
		    ls[j] != '\r')
			continue;      /* e.g. "#35x" */
		return u2604_focus_dec_value (ls + i + 1, ls + j);
	}
	return -1;
}

/*
 * Is this the start of a real task entry - `* Task{` - and not
 * `* TaskFragment{`, an `* ActivityRecord{` or a bare mention in prose?
 */
static inline int
u2604_focus_is_task_line (const char *ls, size_t llen)
{
	static const char tag[] = "* Task{";
	size_t i = 0;

	while (i < llen && (ls[i] == ' ' || ls[i] == '\t'))
		i++;
	if (llen - i < sizeof (tag) - 1)
		return 0;
	return memcmp (ls + i, tag, sizeof (tag) - 1) == 0;
}

/*
 * The windowing mode on one `* Task{...}` line. A whole word is required, so
 * `mode=fullscreenX` is not fullscreen and `mode=pinned` is not a prefix of
 * anything else. UNKNOWN means "no mode= field on this line".
 */
static inline int
u2604_focus_line_window_mode (const char *ls, size_t llen)
{
	size_t i;

	for (i = 0; i + 5 <= llen; i++) {
		const char *v;
		size_t vlen;
		size_t j;
		char prv;

		if (memcmp (ls + i, "mode=", 5) != 0)
			continue;
		if (i > 0) {
			prv = ls[i - 1];
			if ((prv >= 'a' && prv <= 'z') ||
			    (prv >= 'A' && prv <= 'Z') ||
			    (prv >= '0' && prv <= '9') ||
			    prv == '_' || prv == '-')
				continue;
		}
		v = ls + i + 5;
		j = 0;
		while (i + 5 + j < llen) {
			char c = ls[i + 5 + j];

			if (c == ' ' || c == '}' || c == '\t' || c == '\r' ||
			    c == '\n' || c == ',')
				break;
			j++;
		}
		vlen = j;

		if (vlen == 10 && memcmp (v, "fullscreen", 10) == 0)
			return U2604_FOCUS_WIN_FULLSCREEN;
		if (vlen == 8 && memcmp (v, "freeform", 8) == 0)
			return U2604_FOCUS_WIN_FREEFORM;
		if (vlen == 12 && memcmp (v, "multi-window", 12) == 0)
			return U2604_FOCUS_WIN_MULTI_WINDOW;
		if (vlen == 6 && memcmp (v, "pinned", 6) == 0)
			return U2604_FOCUS_WIN_PINNED;
		i += 4;      /* some other mode=; keep looking */
	}
	return U2604_FOCUS_WIN_UNKNOWN;
}

/*
 * The Task id of the *focused* activity.
 *
 *   1. mFocusedApp=ActivityRecord{... t<digits>}   (HyperOS, authoritative)
 *   2. mPreferredTopFocusableRootTask=Task{...#<digits> ...}
 *      mLastFocusedRootTask=Task{...#<digits> ...}  (same task, other side)
 *
 * `pkg` != NULL restricts both passes to lines that name our package, so
 * another app's task id can never be used to judge our window. `pkg` == NULL
 * means "whoever has focus" and is only used by --probe-focus diagnostics.
 * Returns -1 when nothing matched.
 */
static inline long
u2604_focus_focused_task_id (const char *buf, size_t len, const char *pkg)
{
	static const char *const root_keys[] = {
		"mPreferredTopFocusableRootTask=", "mLastFocusedRootTask=",
	};
	const char *ls;
	size_t llen;
	size_t pos;
	size_t i;

	pos = 0;
	while (u2604_focus_next_line (buf, len, &pos, &ls, &llen)) {
		long id;

		if (!u2604_focus_memfind (ls, llen, "mFocusedApp="))
			continue;
		if (pkg && !u2604_focus_pkg_match_n (ls, llen, pkg))
			continue;
		id = u2604_focus_app_line_task_id (ls, llen);
		if (id >= 0)
			return id;
	}

	pos = 0;
	while (u2604_focus_next_line (buf, len, &pos, &ls, &llen)) {
		long id;

		for (i = 0; i < sizeof (root_keys) / sizeof (root_keys[0]); i++) {
			if (!u2604_focus_memfind (ls, llen, root_keys[i]))
				continue;
			if (pkg && !u2604_focus_pkg_match_n (ls, llen, pkg))
				break;
			id = u2604_focus_hash_task_id (ls, llen);
			if (id >= 0)
				return id;
			break;
		}
	}
	return -1;
}

/*
 * Locate the `* Task{...}` line of the focused task.
 *
 *   id >= 0 : that exact task, `#<id>` with a strict boundary.
 *   id <  0 : first `* Task{` line that names `pkg` whole and is visible=true
 *             (the documented fallback when the dump has no task id).
 *
 * Returns 1 and the line span, or 0.
 */
static inline int
u2604_focus_find_task_line (const char *buf, size_t len, const char *pkg,
                            long id, const char **out_ls, size_t *out_llen)
{
	const char *ls;
	size_t llen;
	size_t pos = 0;

	while (u2604_focus_next_line (buf, len, &pos, &ls, &llen)) {
		if (!u2604_focus_is_task_line (ls, llen))
			continue;
		if (id >= 0) {
			if (u2604_focus_hash_task_id (ls, llen) != id)
				continue;
		} else {
			if (!pkg || !*pkg)
				continue;   /* cannot fall back without a name */
			if (!u2604_focus_pkg_match_n (ls, llen, pkg))
				continue;
			if (!u2604_focus_memfind (ls, llen, "visible=true"))
				continue;
		}
		*out_ls = ls;
		*out_llen = llen;
		return 1;
	}
	return 0;
}

/*
 * Windowing mode of the focused task, and optionally the raw `* Task{` line
 * that decided it (for --probe-focus). Always UNKNOWN when the task cannot be
 * found - a truncated dump, an unfamiliar format or another app's focus.
 */
static inline int
u2604_focus_task_window_mode (const char *buf, size_t len, const char *pkg,
                              char *line_out, size_t line_cap)
{
	const char *ls = NULL;
	size_t llen = 0;
	long id = u2604_focus_focused_task_id (buf, len, pkg);

	if (line_out && line_cap)
		line_out[0] = '\0';

	if (!u2604_focus_find_task_line (buf, len, pkg, id, &ls, &llen))
		return U2604_FOCUS_WIN_UNKNOWN;

	if (line_out && line_cap) {
		size_t n = u2604_focus_rtrim (ls, llen);

		if (n > line_cap - 1)
			n = line_cap - 1;
		memcpy (line_out, ls, n);
		line_out[n] = '\0';
	}
	return u2604_focus_line_window_mode (ls, llen);
}

static inline int
u2604_focus_parse_window_mode (const char *buf, size_t len, const char *pkg)
{
	return u2604_focus_task_window_mode (buf, len, pkg, NULL, 0);
}

/*
 * Focus verdict plus the windowing mode, in one pass over the same buffer.
 * The mode is only meaningful when the focus is ours; `window_mode` is set to
 * UNKNOWN otherwise (and is never allowed to turn into a grab by itself).
 */
static inline int
u2604_focus_parse_full (const char *buf, size_t len, const char *pkg,
                        char *detail, size_t detail_cap, int *window_mode)
{
	int status = u2604_focus_parse (buf, len, pkg, detail, detail_cap);

	if (window_mode) {
		*window_mode = (status == U2604_FOCUS_PROBE_FOCUSED)
			? u2604_focus_parse_window_mode (buf, len, pkg)
			: U2604_FOCUS_WIN_UNKNOWN;
	}
	return status;
}

/*
 * Early-stop predicate for require_fullscreen: an answer is complete only
 * when both the focus and the focused task's windowing mode are known.
 *
 * mCurrentFocus alone is *not* enough here: the `* Task{` block is printed
 * after the whole task list, so stopping at mCurrentFocus (what the keyboard
 * daemon does, and must keep doing) would always yield "unknown mode".
 * A focus that is already known not to be ours is decided at once.
 */
static inline int
u2604_focus_buf_ready_full (const char *buf, size_t len, const char *pkg)
{
	size_t full = 0;
	size_t i;
	int status;

	for (i = len; i > 0; i--) {
		if (buf[i - 1] == '\n') {
			full = i;
			break;
		}
	}
	if (full == 0)
		return 0;

	status = u2604_focus_parse (buf, full, pkg, NULL, 0);
	if (status == U2604_FOCUS_PROBE_FOCUSED)
		return u2604_focus_parse_window_mode (buf, full, pkg) !=
		       U2604_FOCUS_WIN_UNKNOWN;
	if (status == U2604_FOCUS_PROBE_OTHER)
		return 1;
	return 0;
}

/* ---------------------------------------------------------------- */
/* Backend vtable: how the policy asks Android (injectable)          */
/* ---------------------------------------------------------------- */

/*
 *   start(ctx, timeout_ms) -> 0 started / -1 could not start (=> fail safe)
 *   poll(ctx, &verdict, &status) -> 0 still running / 1 finished
 *                                  verdict: 1 focused, 0 not, -1 unknown
 *   cancel(ctx)            -> kill and reap anything in flight
 *   fd(ctx)                -> readable fd to add to the daemon's poll set,
 *                             or -1 (optional, may be NULL)
 *   window_mode(ctx)       -> U2604_FOCUS_WIN_* behind the last verdict,
 *                             UNKNOWN when the backend cannot tell
 *                             (optional; NULL counts as UNKNOWN, which
 *                             require_fullscreen treats as "release")
 */
typedef struct {
	void *ctx;
	int  (*start)  (void *ctx, int timeout_ms);
	int  (*poll)   (void *ctx, int *verdict, int *status);
	void (*cancel) (void *ctx);
	int  (*fd)     (void *ctx);
	int  (*window_mode) (void *ctx);
} u2604_focus_backend;

/* ---------------------------------------------------------------- */
/* The real backend: fork + execv + pipe + poll + SIGKILL            */
/* ---------------------------------------------------------------- */

typedef struct {
	char    package[64];
	char    cmdline[192];            /* mutable, split in place        */
	char   *tok[U2604_FOCUS_ARGV_MAX];
	int     ntok;
	char    exe[96];                 /* resolved absolute path         */
	char   *argv[U2604_FOCUS_ARGV_MAX + 1];

	int     force;                   /* U2604_FOCUS_PROBE_* or NONE    */
	int     instant;                 /* forced result is ready at once */
	int     active;
	pid_t   pid;
	int     rfd;
	int64_t deadline_ms;
	size_t  len;
	int     status;
	int     window_mode;             /* U2604_FOCUS_WIN_* of `status`  */
	int     require_fullscreen;      /* wait for the `* Task{` block   */

	/* T62: shared focus cache (optional; U2604_FOCUS_CACHE_PATH) */
	char    cache_path[256];
	int     cache_disable;           /* 1: never read/write the cache  */
	int     from_cache;              /* answer came from the cache     */
	int64_t cache_ts_ms;             /* CLOCK_MONOTONIC ms of entry    */
	int     interval_ms;             /* U2604_FOCUS_INTERVAL_MS, 800   */
	char    buf[U2604_FOCUS_BUF_CAP];
} u2604_focus_dumpsys;

static inline void
u2604_focus_dumpsys_split (u2604_focus_dumpsys *d)
{
	char *p = d->cmdline;

	d->ntok = 0;
	while (*p && d->ntok < U2604_FOCUS_ARGV_MAX) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (!*p)
			break;
		d->tok[d->ntok++] = p;
		while (*p && *p != ' ' && *p != '\t')
			p++;
		if (*p)
			*p++ = '\0';
	}
}

/*
 * Words that name a `dumpsys` *subcommand* rather than an executable.
 *
 * This distinction is the whole point of the resolve step on HyperOS: the
 * Android tool is `/system/bin/dumpsys`, and `window` is merely the first
 * argument it takes. A command line that starts with one of these words (an
 * old hand-written `U2604_FOCUS_CMD="window displays"`, say) must therefore be
 * run as `/system/bin/dumpsys window displays` - never as `/system/bin/window`,
 * which does not exist outside AOSP debug builds and made every probe fail to
 * start on the tablet.
 */
static inline int
u2604_focus_is_dumpsys_subcmd (const char *word)
{
	static const char *const sub[] = {
		"window", "input", "activity", "display", "display_size",
		"meminfo", "battery", "power", "wifi", "package",
		"surfaceflinger", "media.audio_flinger", "audio",
	};
	size_t i;

	for (i = 0; i < sizeof (sub) / sizeof (sub[0]); i++) {
		if (strcmp (word, sub[i]) == 0)
			return 1;
	}
	return 0;
}

/*
 * Locate an executable by name. Searched in the order a bionic linker would
 * (Android first, then the host dirs the PC-side tests use).
 *
 * Returns 1 when `out` is a path that exists and is executable, or when `name`
 * already carried a '/' (the caller asked for that exact path). Returns 0 when
 * nothing matched; `out` then holds the Android default so `--probe-focus` can
 * still print a truthful `command:` line and the exec failure stays visible.
 */
static inline int
u2604_focus_which (const char *name, char *out, size_t cap)
{
	static const char *const dirs[] = {
		"/system/bin", "/vendor/bin", "/usr/bin", "/bin",
	};
	size_t i;

	out[0] = '\0';
	if (strchr (name, '/')) {
		snprintf (out, cap, "%s", name);
		return 1;
	}

	for (i = 0; i < sizeof (dirs) / sizeof (dirs[0]); i++) {
		char cand[96];

		snprintf (cand, sizeof (cand), "%s/%s", dirs[i], name);
		if (access (cand, X_OK) == 0) {
			snprintf (out, cap, "%s", cand);
			return 1;
		}
	}

	snprintf (out, cap, "%s/%s", dirs[0], name);
	return 0;
}

/*
 * Resolve argv[0] and the argument vector. `dumpsys` lives in /system/bin on
 * Android; the host build has it in /usr/bin, which is what the PC-side tests
 * use.
 *
 * Three shapes reach this function:
 *
 *   "dumpsys window displays"          the default -> argv[0] is the resolved
 *                                      dumpsys, argv[1..2] are the subcommand
 *   "/some/path/dumpsys input"         an explicit path wins verbatim
 *   "window displays"                  legacy / hand-written: tok[0] is a
 *                                      known dumpsys subcommand, so dumpsys is
 *                                      prepended and tok[0] survives as a plain
 *                                      argument
 *
 * The subcommand test comes first and is decided on the word alone, not on what
 * happens to be installed: a host (or a ROM) that ships a binary called `window`
 * must not change how a given command line is interpreted. That determinism is
 * what makes the unit test meaningful on both the PC and the tablet.
 *
 * In every shape argv[0] is the *binary*. A word can never end up as both, so
 * `/system/bin/window` is unreachable by construction.
 */
static inline void
u2604_focus_dumpsys_resolve (u2604_focus_dumpsys *d)
{
	char exe[96];
	int first = 1;          /* tok index that becomes argv[1]   */
	int i;
	int n;

	d->argv[0] = NULL;
	if (d->ntok == 0)
		return;

	if (!strchr (d->tok[0], '/') && u2604_focus_is_dumpsys_subcmd (d->tok[0])) {
		/* tok[0] is a subcommand, not a binary: prepend dumpsys and let
		 * the word flow through as argv[1]. */
		(void) u2604_focus_which ("dumpsys", exe, sizeof (exe));
		first = 0;
	} else {
		(void) u2604_focus_which (d->tok[0], exe, sizeof (exe));
	}

	snprintf (d->exe, sizeof (d->exe), "%s", exe);
	d->argv[0] = d->exe;

	/* argv[0] plus at most U2604_FOCUS_ARGV_MAX-1 arguments, plus NULL. */
	n = 0;
	for (i = first; i < d->ntok && n < U2604_FOCUS_ARGV_MAX - 1; i++)
		d->argv[++n] = d->tok[i];
	d->argv[n + 1] = NULL;
}

/*
 * U2604_FOCUS_FORCE is the on-device stub: it makes the daemon behave as if
 * Android had answered, without running anything. Values:
 *   anland   -> probe says "focused"     (exercise the grab path)
 *   other    -> probe says "focus elsewhere"
 *   fail     -> probe could not start    (I5: must release)
 *   timeout  -> probe timed out          (I5: must release)
 *   off      -> disabled
 */
static inline int
u2604_focus_force_from_env (void)
{
	const char *s = getenv ("U2604_FOCUS_FORCE");

	if (!s || !*s)
		return U2604_FOCUS_PROBE_NONE;
	if (strcmp (s, "anland") == 0)
		return U2604_FOCUS_PROBE_FOCUSED;
	if (strcmp (s, "other") == 0)
		return U2604_FOCUS_PROBE_OTHER;
	if (strcmp (s, "fail") == 0)
		return U2604_FOCUS_PROBE_FAILED;
	if (strcmp (s, "timeout") == 0)
		return U2604_FOCUS_PROBE_TIMEOUT;
	if (strcmp (s, "unparsed") == 0)
		return U2604_FOCUS_PROBE_UNPARSED;
	return U2604_FOCUS_PROBE_NONE;
}

static inline void
u2604_focus_dumpsys_init (u2604_focus_dumpsys *d, const char *package,
                          const char *cmd)
{
	const char *env_cmd = getenv ("U2604_FOCUS_CMD");

	memset (d, 0, sizeof (*d));
	snprintf (d->package, sizeof (d->package), "%s", package);
	snprintf (d->cmdline, sizeof (d->cmdline), "%s",
	          (env_cmd && *env_cmd) ? env_cmd : cmd);
	d->rfd = -1;
	d->pid = -1;
	d->status = U2604_FOCUS_PROBE_NONE;
	d->window_mode = U2604_FOCUS_WIN_UNKNOWN;
	d->interval_ms = u2604_focus_env_int ("U2604_FOCUS_INTERVAL_MS",
	                                      U2604_FOCUS_INTERVAL_DEFAULT,
	                                      50, 5000);
	{
		const char *cp = getenv ("U2604_FOCUS_CACHE_PATH");

		d->cache_path[0] = '\0';
		if (cp) {
			if (*cp && strlen (cp) < sizeof (d->cache_path))
				snprintf (d->cache_path, sizeof (d->cache_path),
				          "%s", cp);
		} else {
			snprintf (d->cache_path, sizeof (d->cache_path), "%s",
			          U2604_FOCUS_CACHE_PATH_DEFAULT);
		}
	}
	d->cache_disable = 0;
	d->from_cache = 0;
	d->cache_ts_ms = 0;
	/*
	 * The daemon's own default is applied afterwards through
	 * u2604_focus_dumpsys_require_fullscreen(); reading the environment
	 * here keeps a bare dumpsys struct honest when only the env is set.
	 */
	d->require_fullscreen = u2604_focus_env_int ("U2604_FOCUS_REQUIRE_FULLSCREEN",
	                                             0, 0, 1);
	d->force = u2604_focus_force_from_env ();
	u2604_focus_dumpsys_split (d);
	u2604_focus_dumpsys_resolve (d);
}

/*
 * Reap the probe child. `kill_first` is the fast path (timeout, cancel, early
 * stop). Without it we still refuse to block forever: a child that closed its
 * stdout but kept running would otherwise wedge the daemon in waitpid(), which
 * is exactly the failure this whole module exists to prevent. So: give it a
 * short grace period, then SIGKILL. SIGKILL cannot be ignored, so the final
 * wait always returns.
 */
static inline void
u2604_focus_dumpsys_reap (u2604_focus_dumpsys *d, int kill_first)
{
	int st = 0;
	int done = 0;
	int spins;

	if (d->pid > 0) {
		if (kill_first) {
			(void) kill (d->pid, SIGKILL);
		} else {
			int64_t deadline = u2604_focus_mono_ms () + 50;

			for (spins = 0; spins < 200; spins++) {
				pid_t r = waitpid (d->pid, &st, WNOHANG);
				struct timespec ts;

				if (r == d->pid || (r < 0 && errno == ECHILD)) {
					done = 1;
					break;
				}
				if (u2604_focus_mono_ms () >= deadline)
					break;
				ts.tv_sec = 0;
				ts.tv_nsec = 1000000L;   /* 1 ms */
				(void) nanosleep (&ts, NULL);
			}
			if (!done)
				(void) kill (d->pid, SIGKILL);
		}
		if (!done) {
			while (waitpid (d->pid, &st, 0) < 0 && errno == EINTR)
				;
		}
		if (d->status == U2604_FOCUS_PROBE_UNPARSED &&
		    WIFEXITED (st) && WEXITSTATUS (st) == 127)
			d->status = U2604_FOCUS_PROBE_FAILED;
	}
	if (d->rfd >= 0) {
		close (d->rfd);
		d->rfd = -1;
	}
	d->pid = -1;
	d->active = 0;
}

static inline void
u2604_focus_dumpsys_cancel (void *ctx)
{
	u2604_focus_dumpsys *d = ctx;

	if (!d->active)
		return;
	u2604_focus_dumpsys_reap (d, 1);
	d->status = U2604_FOCUS_PROBE_NONE;
	d->len = 0;
}

/*
 * A probe status is only allowed to produce a verdict for the two answers that
 * actually mean something. Everything else (timeout, exec failure, unparseable
 * dump) is -1 = "no idea", which the policy turns into a release.
 */
static inline int
u2604_focus_status_verdict (int status)
{
	if (status == U2604_FOCUS_PROBE_FOCUSED)
		return 1;
	if (status == U2604_FOCUS_PROBE_OTHER)
		return 0;
	return -1;
}

static inline int
u2604_focus_dumpsys_start (void *ctx, int timeout_ms)
{
	u2604_focus_dumpsys *d = ctx;
	int pfd[2];
	pid_t pid;

	u2604_focus_dumpsys_cancel (ctx);
	d->window_mode = U2604_FOCUS_WIN_UNKNOWN;
	d->from_cache = 0;
	d->cache_ts_ms = 0;

	/*
	 * Forced (test / on-device stub) results never fork anything.
	 * "anland" means "pretend Android says: ours, in a fullscreen window",
	 * which is the only shape that may grab under require_fullscreen.
	 */
	if (d->force != U2604_FOCUS_PROBE_NONE) {
		if (d->force == U2604_FOCUS_PROBE_FOCUSED ||
		    d->force == U2604_FOCUS_PROBE_OTHER) {
			d->status = d->force;
			if (d->force == U2604_FOCUS_PROBE_FOCUSED)
				d->window_mode = U2604_FOCUS_WIN_FULLSCREEN;
			d->instant = 1;
			d->active = 1;
			d->pid = -1;
			d->rfd = -1;
			return 0;
		}
		d->status = d->force;
		return -1;
	}

	if (!d->argv[0] || !d->exe[0]) {
		d->status = U2604_FOCUS_PROBE_FAILED;
		return -1;
	}
	if (access (d->exe, X_OK) != 0) {
		d->status = U2604_FOCUS_PROBE_FAILED;
		return -1;
	}
	if (d->cache_path[0] && !d->cache_disable) {
		int cstatus = U2604_FOCUS_PROBE_NONE;
		int cwindow = U2604_FOCUS_WIN_UNKNOWN;
		int64_t cts = 0;

		if (u2604_focus_cache_read (d->cache_path, d->package,
		                            d->require_fullscreen,
		                            d->interval_ms,
		                            u2604_focus_mono_ms (),
		                            &cstatus, &cwindow, &cts)) {
			d->status = cstatus;
			d->window_mode = cwindow;
			d->cache_ts_ms = cts;
			d->from_cache = 1;
			d->instant = 1;
			d->active = 1;
			d->pid = -1;
			d->rfd = -1;
			d->len = 0;
			d->buf[0] = '\0';
			return 0;
		}
	}
	if (pipe (pfd) < 0) {
		d->status = U2604_FOCUS_PROBE_FAILED;
		return -1;
	}
	(void) fcntl (pfd[0], F_SETFD, FD_CLOEXEC);
	(void) fcntl (pfd[1], F_SETFD, FD_CLOEXEC);

	pid = fork ();
	if (pid < 0) {
		close (pfd[0]);
		close (pfd[1]);
		d->status = U2604_FOCUS_PROBE_FAILED;
		return -1;
	}
	if (pid == 0) {
		int devnull;

		/* child: stdout -> pipe, stderr -> /dev/null, then exec.
		 * Nothing is ever interpreted by a shell: argv is passed
		 * straight through, so no string can be injected. */
		(void) close (pfd[0]);
		if (dup2 (pfd[1], STDOUT_FILENO) < 0)
			_exit (126);
		if (pfd[1] != STDOUT_FILENO)
			(void) close (pfd[1]);
		devnull = open ("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			(void) dup2 (devnull, STDERR_FILENO);
			if (devnull != STDERR_FILENO)
				(void) close (devnull);
		}
		execv (d->exe, d->argv);
		_exit (127);
	}

	close (pfd[1]);
	d->pid = pid;
	d->rfd = pfd[0];
	d->len = 0;
	d->buf[0] = '\0';
	d->status = U2604_FOCUS_PROBE_NONE;
	d->window_mode = U2604_FOCUS_WIN_UNKNOWN;
	d->deadline_ms = u2604_focus_mono_ms () +
	                 (timeout_ms > 0 ? timeout_ms : 200);
	d->active = 1;
	d->instant = 0;
	return 0;
}

/*
 * Parse whatever has been read so far into (status, window_mode). Used both
 * for the early stop and at EOF, so the two paths can never disagree.
 */
static inline void
u2604_focus_dumpsys_parse_result (u2604_focus_dumpsys *d)
{
	d->status = u2604_focus_parse (d->buf, d->len, d->package, NULL, 0);
	d->window_mode = (d->status == U2604_FOCUS_PROBE_FOCUSED)
		? u2604_focus_parse_window_mode (d->buf, d->len, d->package)
		: U2604_FOCUS_WIN_UNKNOWN;
}

/* Publish a completed real dumpsys answer to the shared cache (best effort). */
static inline void
u2604_focus_dumpsys_publish (u2604_focus_dumpsys *d)
{
	if (!d->cache_path[0] || d->cache_disable || d->from_cache)
		return;
	if (d->status != U2604_FOCUS_PROBE_FOCUSED &&
	    d->status != U2604_FOCUS_PROBE_OTHER)
		return;
	(void) u2604_focus_cache_write (d->cache_path, d->package, d->status,
	                                d->window_mode, u2604_focus_mono_ms ());
}

/*
 * Advance an in-flight probe without ever blocking past the deadline.
 * Returns 1 when finished (verdict/status set), 0 while still running.
 */
static inline int
u2604_focus_dumpsys_poll (void *ctx, int *verdict, int *status)
{
	u2604_focus_dumpsys *d = ctx;

	if (!d->active) {
		*verdict = -1;
		if (status)
			*status = d->status;
		return 1;
	}

	if (d->instant) {
		d->instant = 0;
		d->active = 0;
		*verdict = u2604_focus_status_verdict (d->status);
		if (status)
			*status = d->status;
		return 1;
	}

	for (;;) {
		int64_t left = d->deadline_ms - u2604_focus_mono_ms ();
		struct pollfd p;
		ssize_t n;
		int rc;

		if (left <= 0) {
			d->status = U2604_FOCUS_PROBE_TIMEOUT;
			u2604_focus_dumpsys_reap (d, 1);
			*verdict = -1;
			if (status)
				*status = d->status;
			return 1;
		}

		p.fd = d->rfd;
		p.events = POLLIN;
		p.revents = 0;
		rc = poll (&p, 1, (int) (left > 1000 ? 1000 : left));
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			d->status = U2604_FOCUS_PROBE_FAILED;
			u2604_focus_dumpsys_reap (d, 1);
			*verdict = -1;
			if (status)
				*status = d->status;
			return 1;
		}
		if (rc == 0)
			continue;   /* recompute the remaining budget */

		if (p.revents & POLLNVAL) {
			d->status = U2604_FOCUS_PROBE_FAILED;
			u2604_focus_dumpsys_reap (d, 1);
			*verdict = -1;
			if (status)
				*status = d->status;
			return 1;
		}

		n = read (d->rfd, d->buf + d->len,
		          U2604_FOCUS_BUF_CAP - 1 - d->len);
		if (n > 0) {
			d->len += (size_t) n;
			d->buf[d->len] = '\0';

			/*
			 * Answer already complete? Stop dumpsys now.
			 *
			 * With require_fullscreen the early stop must wait for
			 * the `* Task{` block (the windowing mode), which is
			 * printed after the task list - mCurrentFocus alone
			 * would always be "unknown mode".
			 */
			if ((d->require_fullscreen
			     ? u2604_focus_buf_ready_full (d->buf, d->len,
			                                   d->package)
			     : u2604_focus_buf_ready (d->buf, d->len)) ||
			    d->len >= U2604_FOCUS_BUF_CAP - 1) {
				u2604_focus_dumpsys_parse_result (d);
				u2604_focus_dumpsys_publish (d);
				u2604_focus_dumpsys_reap (d, 1);
				*verdict = u2604_focus_status_verdict (d->status);
				if (status)
					*status = d->status;
				return 1;
			}
			continue;
		}
		if (n == 0) {
			u2604_focus_dumpsys_parse_result (d);
			u2604_focus_dumpsys_publish (d);
			u2604_focus_dumpsys_reap (d, 0);
			*verdict = u2604_focus_status_verdict (d->status);
			if (status)
				*status = d->status;
			return 1;
		}
		if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
			continue;

		d->status = U2604_FOCUS_PROBE_FAILED;
		u2604_focus_dumpsys_reap (d, 1);
		*verdict = -1;
		if (status)
			*status = d->status;
		return 1;
	}
}

static inline int
u2604_focus_dumpsys_fd (void *ctx)
{
	u2604_focus_dumpsys *d = ctx;

	return (d->active && d->rfd >= 0) ? d->rfd : -1;
}

static inline int
u2604_focus_dumpsys_window_mode (void *ctx)
{
	u2604_focus_dumpsys *d = ctx;

	return d->window_mode;
}

/*
 * Wait for the `* Task{` block before stopping an early probe. Must be kept in
 * sync with the policy's require_fullscreen; the daemon calls this right after
 * deciding its default (see u2604-touchpad-grabd).
 */
static inline void
u2604_focus_dumpsys_require_fullscreen (u2604_focus_dumpsys *d, int on)
{
	d->require_fullscreen = on ? 1 : 0;
}

static inline void
u2604_focus_dumpsys_ops (u2604_focus_backend *be, u2604_focus_dumpsys *d)
{
	memset (be, 0, sizeof (*be));
	be->ctx = d;
	be->start = u2604_focus_dumpsys_start;
	be->poll = u2604_focus_dumpsys_poll;
	be->cancel = u2604_focus_dumpsys_cancel;
	be->fd = u2604_focus_dumpsys_fd;
	be->window_mode = u2604_focus_dumpsys_window_mode;
}

/* ---------------------------------------------------------------- */
/* Policy                                                            */
/* ---------------------------------------------------------------- */

typedef struct {
	/* configuration */
	int  enable;        /* U2604_FOCUS_ENABLE, default 1             */
	int  oom_fast;      /* 0: the full-screen fast path              */
	int  oom_lo;        /* U2604_FOCUS_OOM_MIN, default 1            */
	int  oom_hi;        /* U2604_FOCUS_OOM_MAX, default 250          */
	int  interval_ms;   /* U2604_FOCUS_INTERVAL_MS, default 800      */
	int  timeout_ms;    /* U2604_FOCUS_TIMEOUT_MS, default 200       */
	int  ttl_ms;        /* U2604_FOCUS_TTL_MS, default 600           */
	int  require_fullscreen; /* U2604_FOCUS_REQUIRE_FULLSCREEN, default 0 */
	char package[64];

	/* injection */
	u2604_focus_backend be;
	int64_t (*clock) (void *user);
	void   *clock_user;

	/* state */
	int      have_verdict;
	int      verdict;
	int      verdict_mode;   /* U2604_FOCUS_WIN_* behind `verdict`  */
	int64_t  verdict_ms;
	int      attempted;
	int64_t  last_attempt_ms;
	int      in_flight;
	int64_t  in_flight_since;
	int      last_status;
	int      last_mode;

	/* counters, for the status line and the tests */
	unsigned long n_probes;
	unsigned long n_focused;
	unsigned long n_other;
	unsigned long n_failed;
	unsigned long n_timeout;
	unsigned long n_unparsed;
} u2604_focus;

static inline int64_t
u2604_focus_now (u2604_focus *f)
{
	if (f->clock)
		return f->clock (f->clock_user);
	return u2604_focus_mono_ms ();
}

static inline void
u2604_focus_init (u2604_focus *f, const char *package)
{
	const char *pkg = getenv ("U2604_FOCUS_PKG");

	memset (f, 0, sizeof (*f));

	f->enable      = u2604_focus_env_int ("U2604_FOCUS_ENABLE", 1, 0, 1);
	f->oom_fast    = 0;
	f->oom_lo      = u2604_focus_env_int ("U2604_FOCUS_OOM_MIN", 1, 0, 1000);
	f->oom_hi      = u2604_focus_env_int ("U2604_FOCUS_OOM_MAX", 250, 0, 1000);
	f->interval_ms = u2604_focus_env_int ("U2604_FOCUS_INTERVAL_MS",
	                                      U2604_FOCUS_INTERVAL_DEFAULT,
	                                      50, 5000);
	f->timeout_ms  = u2604_focus_env_int ("U2604_FOCUS_TIMEOUT_MS", 200,
	                                      20, 2000);
	f->ttl_ms      = u2604_focus_env_int ("U2604_FOCUS_TTL_MS", 600,
	                                      50, 20000);
	/*
	 * 0 (default) keeps the pre-existing semantics: oom_score_adj == 0 is
	 * the full-screen answer (keyboard daemon, bit-for-bit T19 behaviour).
	 * 1 adds the "and the focused task really is mode=fullscreen" test -
	 * see u2604_focus_default_fullscreen() for a daemon default.
	 */
	f->require_fullscreen = u2604_focus_env_int ("U2604_FOCUS_REQUIRE_FULLSCREEN",
	                                             0, 0, 1);
	if (f->oom_lo > f->oom_hi)
		f->oom_lo = f->oom_hi;
	/* The cached answer must outlive one whole probe, otherwise the
	 * daemon would flap between "known" and "unknown" every tick. */
	if (f->ttl_ms < f->interval_ms)
		f->ttl_ms = f->interval_ms;

	snprintf (f->package, sizeof (f->package), "%s",
	          (pkg && *pkg) ? pkg : ((package && *package) ? package
	                                                    : U2604_FOCUS_PKG_DEFAULT));

	f->last_status = U2604_FOCUS_PROBE_NONE;
	f->last_mode = U2604_FOCUS_MODE_OFF;
}

static inline void
u2604_focus_set_backend (u2604_focus *f, const u2604_focus_backend *be)
{
	if (be)
		f->be = *be;
	else
		memset (&f->be, 0, sizeof (f->be));
}

/*
 * True when the operator pinned require_fullscreen through the environment
 * (a value u2604_focus_env_int would accept). Used so a daemon default can
 * never silently override an explicit U2604_FOCUS_REQUIRE_FULLSCREEN=0.
 */
static inline int
u2604_focus_env_isset (const char *name)
{
	const char *s = getenv (name);
	char *end = NULL;
	long v;

	if (!s || !*s)
		return 0;
	v = strtol (s, &end, 10);
	if (!end || *end != '\0')
		return 0;
	return v == 0 || v == 1;
}

/*
 * Apply a daemon's built-in default for require_fullscreen *after*
 * u2604_focus_init(), without overriding an operator setting. The touchpad
 * daemon uses 1, the keyboard daemon leaves it at 0.
 */
static inline void
u2604_focus_default_fullscreen (u2604_focus *f, int dflt)
{
	if (!u2604_focus_env_isset ("U2604_FOCUS_REQUIRE_FULLSCREEN"))
		f->require_fullscreen = dflt ? 1 : 0;
}

static inline void
u2604_focus_set_clock (u2604_focus *f, int64_t (*clock) (void *), void *user)
{
	f->clock = clock;
	f->clock_user = user;
}

static inline int
u2604_focus_probe_fd (u2604_focus *f)
{
	if (!f->in_flight || !f->be.fd)
		return -1;
	return f->be.fd (f->be.ctx);
}

static inline void
u2604_focus_cancel (u2604_focus *f)
{
	if (f->in_flight && f->be.cancel)
		f->be.cancel (f->be.ctx);
	f->in_flight = 0;
}

static inline void
u2604_focus_shutdown (u2604_focus *f)
{
	u2604_focus_cancel (f);
}

/*
 * Drop the cached answer - verdict *and* the windowing mode behind it.
 *
 * Every path that says "the grab must go now" (screen off, oom out of band,
 * focus elsewhere, probe failure) calls this, which is what stops a stale
 * "fullscreen" from a previous session being reused when Anland comes back as
 * a small window at the very same oom_score_adj 0.
 */
static inline void
u2604_focus_forget (u2604_focus *f)
{
	f->have_verdict = 0;
	f->verdict = 0;
	f->verdict_mode = U2604_FOCUS_WIN_UNKNOWN;
}

/*
 * How long a committed verdict may be reused.
 *
 * A *positive* answer is the dangerous one under require_fullscreen: HyperOS
 * keeps a focused Freeform window at oom_score_adj 0, exactly like a
 * fullscreen one, so "cached fullscreen" can outlive a window-mode change
 * nobody else reports. A positive fullscreen verdict therefore lives only one
 * probe interval (interval_ms, 800 ms by default) - the cadence the probe is
 * already rate-limited to - instead of a whole ttl. Negative answers keep the
 * full ttl: they can only ever cost a delayed grab, never a stuck pointer.
 */
static inline int64_t
u2604_focus_cache_ms (const u2604_focus *f)
{
	if (f->require_fullscreen && f->have_verdict && f->verdict &&
	    f->verdict_mode == U2604_FOCUS_WIN_FULLSCREEN) {
		return f->interval_ms < f->ttl_ms ? f->interval_ms : f->ttl_ms;
	}
	return f->ttl_ms;
}

/* The cached answer, as a grab/no-grab decision. */
static inline int
u2604_focus_effective (const u2604_focus *f)
{
	if (!f->have_verdict || !f->verdict)
		return 0;
	if (f->require_fullscreen)
		return f->verdict_mode == U2604_FOCUS_WIN_FULLSCREEN;
	return 1;
}

/*
 * Report "we are grabbing because the window is fullscreen" - but only where
 * that is what the decision really rested on. Without require_fullscreen the
 * probe path is still the old small-window path and keeps reporting FREEFORM
 * (so the keyboard daemon's status line and logs are unchanged).
 */
static inline void
u2604_focus_mark_fullscreen (u2604_focus *f, u2604_focus_result *res)
{
	if (!f->require_fullscreen)
		return;
	res->mode = U2604_FOCUS_MODE_FULLSCREEN;
	f->last_mode = U2604_FOCUS_MODE_FULLSCREEN;
}

/* Fold a finished probe into the cache and the counters. */
static inline void
u2604_focus_commit (u2604_focus *f, int verdict, int status)
{
	int wmode = U2604_FOCUS_WIN_UNKNOWN;

	f->last_status = status;

	switch (status) {
	case U2604_FOCUS_PROBE_FOCUSED:
		f->n_focused++;
		break;
	case U2604_FOCUS_PROBE_OTHER:
		f->n_other++;
		break;
	case U2604_FOCUS_PROBE_TIMEOUT:
		f->n_timeout++;
		break;
	case U2604_FOCUS_PROBE_UNPARSED:
		f->n_unparsed++;
		break;
	default:
		f->n_failed++;
		break;
	}

	if (verdict >= 0 && f->be.window_mode)
		wmode = f->be.window_mode (f->be.ctx);

	if (verdict < 0) {
		/* I5: no answer means no grab. */
		u2604_focus_forget (f);
		return;
	}
	f->have_verdict = 1;
	f->verdict = verdict ? 1 : 0;
	f->verdict_mode = verdict ? wmode : U2604_FOCUS_WIN_UNKNOWN;
	f->verdict_ms = u2604_focus_now (f);
}

/*
 * Advance an in-flight probe. Call once per daemon loop iteration (and
 * immediately when u2604_focus_probe_fd() reports readable).
 * Returns 1 if a probe completed on this call.
 */
static inline int
u2604_focus_service (u2604_focus *f)
{
	int verdict = -1;
	int status = U2604_FOCUS_PROBE_NONE;

	if (!f->in_flight || !f->be.poll)
		return 0;
	if (!f->be.poll (f->be.ctx, &verdict, &status))
		return 0;

	f->in_flight = 0;
	u2604_focus_commit (f, verdict, status);
	return 1;
}

/*
 * The decision. Pure apart from starting/cancelling a probe through the
 * backend, so the tests can drive it with a fake clock and a fake Android.
 *
 * require_fullscreen == 0 (keyboard): unchanged pre-T19 + T19 behaviour.
 * require_fullscreen == 1 (touchpad): grab only on oom_score_adj == 0 *and*
 * a probe-confirmed `mode=fullscreen`; everything else releases and forgets
 * the cached answer.
 */
static inline int
u2604_focus_eval (u2604_focus *f, int oom_score_adj, int screen_on,
                  u2604_focus_result *res)
{
	int64_t now;

	res->fg = 0;
	res->mode = U2604_FOCUS_MODE_OFF;
	res->status = f->last_status;
	res->oom = oom_score_adj;
	res->window_mode = U2604_FOCUS_WIN_UNKNOWN;
	res->reason = "unknown";

	/* I1 - screen off always releases, before anything else is looked at. */
	if (!screen_on) {
		u2604_focus_cancel (f);
		u2604_focus_forget (f);
		f->last_mode = U2604_FOCUS_MODE_OFF;
		res->reason = "screen off";
		return 0;
	}

	/* I2 - no process (or an unreadable oom_score_adj): not foreground. */
	if (oom_score_adj < 0) {
		u2604_focus_cancel (f);
		u2604_focus_forget (f);
		f->last_mode = U2604_FOCUS_MODE_OFF;
		res->reason = "anland not running";
		return 0;
	}

	/*
	 * 1. Full-screen fast path - exactly the pre-T19 test, no extra work.
	 *    Only valid while the windowing mode does not matter: on HyperOS a
	 *    *focused Freeform window* also reads oom_score_adj 0, so for a
	 *    fullscreen-only daemon that number on its own proves nothing.
	 */
	if (!f->require_fullscreen && oom_score_adj == f->oom_fast) {
		u2604_focus_cancel (f);
		u2604_focus_forget (f);
		f->last_mode = U2604_FOCUS_MODE_FULLSCREEN;
		res->mode = U2604_FOCUS_MODE_FULLSCREEN;
		res->fg = 1;
		res->reason = "fullscreen oom_score_adj=0";
		return 1;
	}

	/*
	 * 2. require_fullscreen: any oom_score_adj other than 0 - including the
	 *    perceptible 101/102 HyperOS uses for a small window - is a hard
	 *    release, with no probe at all. It must also drop the cached
	 *    verdict: "fullscreen" from before the app went to the background
	 *    may never be reused when it returns as a small window.
	 */
	if (f->require_fullscreen && oom_score_adj != f->oom_fast) {
		int band = (oom_score_adj >= f->oom_lo &&
		            oom_score_adj <= f->oom_hi);

		u2604_focus_cancel (f);
		u2604_focus_forget (f);
		f->last_mode = band ? U2604_FOCUS_MODE_FREEFORM
		                    : U2604_FOCUS_MODE_BACKGROUND;
		res->mode = f->last_mode;
		res->reason = band
			? "small window (oom>0): grab is fullscreen-only"
			: "background oom_score_adj";
		return 0;
	}

	/* I3 - background / cached / empty process: not the focused app. */
	if (!f->require_fullscreen &&
	    (oom_score_adj < f->oom_lo || oom_score_adj > f->oom_hi)) {
		u2604_focus_cancel (f);
		u2604_focus_forget (f);
		f->last_mode = U2604_FOCUS_MODE_BACKGROUND;
		res->mode = U2604_FOCUS_MODE_BACKGROUND;
		res->reason = "background oom_score_adj";
		return 0;
	}

	/* 3. Probe path: oom==0 with the windowing mode still to be confirmed. */
	res->mode = U2604_FOCUS_MODE_FREEFORM;
	f->last_mode = U2604_FOCUS_MODE_FREEFORM;

	if (!f->enable || !f->be.poll) {
		res->reason = "freeform probe disabled";
		return 0;
	}

	now = u2604_focus_now (f);

	if (f->have_verdict && now - f->verdict_ms <= u2604_focus_cache_ms (f)) {
		res->fg = u2604_focus_effective (f);
		res->status = f->last_status;
		res->window_mode = f->verdict_mode;
		if (res->fg) {
			u2604_focus_mark_fullscreen (f, res);
			res->reason = f->require_fullscreen
				? "fullscreen confirmed (cached)"
				: "freeform focused (cached)";
		} else if (f->require_fullscreen && f->verdict) {
			res->reason = "focused, window not fullscreen (cached)";
		} else {
			res->reason = "freeform focus elsewhere (cached)";
		}
		return res->fg;
	}

	if (f->in_flight) {
		/* A probe that never comes back must not pin the grab. */
		if (now - f->in_flight_since > f->timeout_ms + f->ttl_ms) {
			u2604_focus_cancel (f);
			u2604_focus_forget (f);
			res->reason = "probe wedged";
			return 0;
		}
		res->fg = u2604_focus_effective (f);
		res->window_mode = f->verdict_mode;
		if (res->fg)
			u2604_focus_mark_fullscreen (f, res);
		res->reason = "probe in flight";
		return res->fg;
	}

	if (f->attempted && now - f->last_attempt_ms < f->interval_ms) {
		res->fg = u2604_focus_effective (f);
		res->window_mode = f->verdict_mode;
		if (res->fg)
			u2604_focus_mark_fullscreen (f, res);
		res->reason = "probe throttled";
		return res->fg;
	}

	/* Nothing trustworthy on record: start a probe, and hold the grab only
	 * if a previous probe still vouches for it. On the first tick after
	 * oom_score_adj becomes 0 there is no such answer yet, so this is the
	 * fail-safe release the fullscreen-only mode requires. */
	f->attempted = 1;
	f->last_attempt_ms = now;
	f->n_probes++;

	if (f->be.start (f->be.ctx, f->timeout_ms) < 0) {
		u2604_focus_forget (f);
		f->last_status = U2604_FOCUS_PROBE_FAILED;
		f->n_failed++;
		res->status = f->last_status;
		res->reason = "probe failed to start";
		return 0;
	}

	f->in_flight = 1;
	f->in_flight_since = now;
	res->fg = u2604_focus_effective (f);
	res->window_mode = f->verdict_mode;
	if (res->fg)
		u2604_focus_mark_fullscreen (f, res);
	res->reason = "probe started";
	return res->fg;
}

/*
 * Blocking convenience wrapper: start a probe and wait for it. Not used by the
 * daemons (they poll), but it keeps the CLI/test paths honest and gives the
 * transport a deterministic entry point.
 */
static inline int
u2604_focus_probe_sync (u2604_focus *f, int *status_out)
{
	int verdict = -1;
	int status = U2604_FOCUS_PROBE_NONE;

	if (!f->be.start || !f->be.poll)
		return -1;
	if (f->be.start (f->be.ctx, f->timeout_ms) < 0) {
		if (status_out)
			*status_out = U2604_FOCUS_PROBE_FAILED;
		return -1;
	}
	f->in_flight = 1;
	while (!f->be.poll (f->be.ctx, &verdict, &status))
		;
	f->in_flight = 0;
	u2604_focus_commit (f, verdict, status);
	if (status_out)
		*status_out = status;
	return verdict;
}

/*
 * One-shot diagnostic, for `--probe-focus` on the device.
 *
 * Runs the probe exactly as the daemon would and prints what it saw: the
 * command, the outcome, the raw focus value it parsed, the byte count and -
 * because the touchpad daemon only ever grabs a fullscreen window - the
 * windowing mode of the focused task plus the resulting grab/release
 * decision. This is how an operator confirms, on the real HyperOS build and
 * without touching the foreground, that the `* Task{` format still matches.
 *
 * Returns the verdict (1 focused, 0 not, -1 unknown).
 */
static inline int
u2604_focus_report (u2604_focus_dumpsys *d, u2604_focus *f, FILE *out)
{
	int status = U2604_FOCUS_PROBE_NONE;
	int verdict;
	int parsed;
	int win = U2604_FOCUS_WIN_UNKNOWN;
	char detail[256];
	char task[512];
	int i;
	int saved_cache_disable = d->cache_disable;

	/* the diagnostic always runs a real probe; never let the cache answer
	 * it or have the diagnostic overwrite the shared entry. */
	d->cache_disable = 1;
	verdict = u2604_focus_probe_sync (f, &status);
	d->cache_disable = saved_cache_disable;

	fprintf (out, "package: %s\n", d->package);
	fprintf (out, "command: %s", d->exe[0] ? d->exe : "(unresolved)");
	for (i = 1; i < U2604_FOCUS_ARGV_MAX && d->argv[i]; i++)
		fprintf (out, " %s", d->argv[i]);
	fprintf (out, "\n");
	fprintf (out, "timeout: %d ms\n", f->timeout_ms);
	fprintf (out, "require_fullscreen: %d\n", f->require_fullscreen);
	fprintf (out, "status:  %s\n", u2604_focus_probe_name (status));
	fprintf (out, "verdict: %d (%s)\n", verdict,
	         verdict > 0 ? "com.anland.consumer HAS the focus" :
	         verdict == 0 ? "focus is elsewhere" : "unknown -> the daemon releases");

	if (d->len) {
		parsed = u2604_focus_parse_full (d->buf, d->len, d->package,
		                                 detail, sizeof (detail), &win);
		fprintf (out, "dump:    %lu bytes read\n", (unsigned long) d->len);
		fprintf (out, "parsed:  %s\n", u2604_focus_probe_name (parsed));
		fprintf (out, "focus:   %s\n", detail[0] ? detail : "(empty)");
		fprintf (out, "window_mode: %s\n",
		         u2604_focus_window_mode_name (win));
		if (verdict > 0 &&
		    u2604_focus_task_window_mode (d->buf, d->len, d->package,
		                                  task, sizeof (task)) !=
		    U2604_FOCUS_WIN_UNKNOWN)
			fprintf (out, "task:    %s\n", task);
		/*
		 * What the daemon would do with this answer, which is not the
		 * same question as "does Anland have the focus": a small window
		 * has the focus and must still be released.
		 */
		if (f->require_fullscreen) {
			int grab = verdict > 0 &&
			           win == U2604_FOCUS_WIN_FULLSCREEN;

			fprintf (out, "decision: %s (require_fullscreen=1, window_mode=%s)\n",
			         grab ? "GRAB" : "RELEASE",
			         u2604_focus_window_mode_name (win));
		} else {
			fprintf (out, "decision: %s (require_fullscreen=0)\n",
			         verdict > 0 ? "GRAB" : "RELEASE");
		}
	} else {
		fprintf (out, "dump:    0 bytes read (the probe produced no output)\n");
		fprintf (out, "window_mode: %s\n",
		         u2604_focus_window_mode_name (win));
		fprintf (out, "decision: RELEASE (no answer => fail-safe)\n");
	}
	return verdict;
}

#endif /* U2604_FOCUS_H */

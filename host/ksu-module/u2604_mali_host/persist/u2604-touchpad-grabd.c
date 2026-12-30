/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-touchpad-grabd - Android host-side exclusive grab daemon for the
 * magnetic keyboard touchpad ("Xiaomi Touch", normally /dev/input/event10).
 *
 * The touchpad is grabbed with EVIOCGRAB *only* while all of the following hold:
 *
 *     grab enabled (touchpad-grab on)   AND
 *     a container bridge client is connected on touchpad.sock  AND
 *     com.anland.consumer has the input focus  AND
 *     the screen is on (panel0-backlight brightness > 0)  AND
 *     *** the focused window is really FULLSCREEN ***
 *
 * FULLSCREEN-ONLY (T19-FS)
 * ------------------------
 * Unlike the keyboard daemon, this daemon may never grab in a HyperOS small
 * window: once EVIOCGRAB is held, HyperOS stops seeing the touchpad, so the
 * pointer cannot be moved out of the window to click another app or a title
 * bar - the pointer is pinned. oom_score_adj is not enough to tell the two
 * cases apart, because HyperOS parks *both* a fullscreen Anland and a focused
 * Freeform Anland at 0 (and a non-focused small window at 101/102). So:
 *
 *     oom_score_adj != 0            -> release, no probe at all
 *     oom_score_adj == 0            -> ask `dumpsys window displays`
 *     probe says mode=fullscreen    -> grab
 *     anything else / no answer yet -> release (fail-safe, never lock first)
 *
 * u2604_focus.h does the work (the same module u2604-kbd-grabd uses, with
 * require_fullscreen=1 here and 0 there, so the keyboard behaviour is
 * untouched). As soon as any condition drops the fd is revoked atomically with
 * EVIOCREVOKE (falling back to EVIOCGRAB,0) and closed, so the touchpad is
 * handed straight back to HyperOS. The host never reads from the grabbed fd -
 * the container owns reading through the SCM_RIGHTS-transferred descriptor.
 *
 * 3-FINGER NOTE: the transferred fd is the same open file description
 * libinput reads in the container, so reading it here would steal events from
 * libinput. Instead the host asks the kernel for the current key bitmap with
 * EVIOCGKEY (non-destructive) on each environment tick and skips /proc scans
 * and the expensive `dumpsys window displays` focus probe while a touch is in
 * progress. That keeps the host loop out of the way during a gesture without
 * ever touching the evdev event queue.
 *
 * Sockets (both inside /data/local/tmp/mb-sock-ubuntu2604, bind-mounted into
 * the ubuntu2604 container as /opt/mb-sock):
 *   touchpad.sock      AF_UNIX SOCK_SEQPACKET, struct u2604_grab_msg datagrams
 *                      (GRAB additionally carries the evdev fd via SCM_RIGHTS)
 *   touchpad-ctl.sock  AF_UNIX SOCK_STREAM, text line protocol: on/off/status
 */

#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>

#include "u2604_tp_proto.h"
#include "u2604_tp_mt.h"
#include "u2604_focus.h"

#ifndef EVIOCREVOKE
#define EVIOCREVOKE _IOW('E', 0x91, int)
#endif

#ifndef INPUT_PROP_POINTER
#define INPUT_PROP_POINTER 0x00
#endif
#ifndef INPUT_PROP_DIRECT
#define INPUT_PROP_DIRECT 0x01
#endif

#define GRAB_IDLE_TIMEOUT_MS 300
#define GRAB_DRAIN_MAX_READS 64
#define TP_BUSY_MAX_MS      1200
#define ACTIVE_TICK_MS     100
#define BACKGROUND_TICK_MS 250
#define MISSING_POLL_MS    500
#define SCREEN_OFF_TICK_MS 1000
#define NO_CLIENT_CTL_TICK_MS 1000
#define ANLAND_SCAN_MS     2000
#define DISCOVER_RETRY_MS  2000
#define ANLAND_FULL_SCAN_MS 60000
#define ANLAND_SCAN_WINDOW  64
#define ANLAND_PID_CACHE   4096
#define ANLAND_CACHE_BASE_MS 30000
#define MAX_EVDEV          64
#define MAX_CTL_CONNS      8
#define CTL_CONN_TIMEOUT_S 3
#define ANLAND_CMDLINE     "com.anland.consumer"
#define BACKLIGHT_PATH     "/sys/class/backlight/panel0-backlight/brightness"

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static volatile sig_atomic_t g_stop;

/* True while a finger is on the touchpad (sampled via EVIOCGKEY). */
static int g_tp_busy;
/* Monotonic start of the current continuous busy deferral (0 = not busy). */
static int64_t g_tp_busy_since_ms;
/* Monotonic timestamp of the last periodic environment refresh. */
static int64_t g_last_env_ms;

static const char *g_data_sock = U2604_TP_HOST_SOCK_HOST;
static const char *g_ctl_sock  = U2604_TP_CTL_SOCK_HOST;
static const char *g_log_path;
static const char *g_pidfile;
static const char *g_backlight_path = BACKLIGHT_PATH;

static int g_enabled = 1;
/* Bounded neutral-state wait before EVIOCGRAB (0 = not waiting). */
static int64_t g_grab_wait_ms;
static int g_grab_wait_logged;
static int g_listen_fd = -1;
static int g_ctl_fd    = -1;
static int g_client_fd = -1;

/* Monotonic rate-limit state for the two expensive scans. */
static int64_t g_last_scan_ms;
static int64_t g_last_disc_ms;
static pid_t g_last_seen_pid;
static int64_t g_last_full_scan_ms;

/*
 * Cache of /proc/<pid> entries already checked and found NOT to be Anland.
 * See the identical block in u2604-kbd-grabd.c for the rationale.
 */
struct pid_cache_ent {
	pid_t pid;
	int64_t checked_ms;
	unsigned char seen;
};
static struct pid_cache_ent g_pid_cache[ANLAND_PID_CACHE];

/* discovered device */
static char g_dev_path[64];
static char g_dev_name[64];
static int  g_dev_found;

/* currently grabbed fd (host side) */
static int g_ev_fd = -1;
/*
 * Private evdev fd opened from the same node for EVIOCGKEY touch-activity
 * queries only. It must NEVER be the grabbed fd or a dup() of it: the grabbed
 * fd is SCM_RIGHTS-shared with libinput in the container, and on this kernel
 * EVIOCGKEY on that shared evdev_client drops pending EV_KEY events
 * (BTN_TOUCH/BTN_TOOL_*), which breaks 1-finger pointer/tap and 2-finger
 * scroll. A separately opened fd has its own evdev_client.
 */
static int g_key_fd = -1;

/* environment observation */
static pid_t g_anland_pid;
static int   g_anland_fg;
static int   g_screen_on = 1;
static int   g_anland_oom = -1;      /* last oom_score_adj, -1 = unknown */
static int   g_focus_mode = U2604_FOCUS_MODE_OFF;
static int   g_focus_status = U2604_FOCUS_PROBE_NONE;
static int   g_focus_window_mode = U2604_FOCUS_WIN_UNKNOWN;
static int   g_focus_logged_mode = -1;

/* Focus resolution (T19): fast path + small-window dumpsys probe. */
static u2604_focus         g_focus;
static u2604_focus_dumpsys g_focus_probe;

struct ctl_conn {
	int fd;
	time_t deadline;
};
static struct ctl_conn g_ctl_conns[MAX_CTL_CONNS];

/* ------------------------------------------------------------------ */
/* Logging                                                             */
/* ------------------------------------------------------------------ */

static void logmsg(const char *fmt, ...)
{
	char buf[1024];
	struct timespec ts;
	struct tm tm;
	va_list ap;
	int n;

	clock_gettime(CLOCK_REALTIME, &ts);
	localtime_r(&ts.tv_sec, &tm);

	n = snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03ld ",
		     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
		     tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec / 1000000L);
	if (n < 0)
		return;
	va_start(ap, fmt);
	vsnprintf(buf + n, sizeof(buf) - (size_t)n, fmt, ap);
	va_end(ap);

	fprintf(stderr, "%s\n", buf);

	if (g_log_path) {
		FILE *f = fopen(g_log_path, "a");
		if (f) {
			fprintf(f, "%s\n", buf);
			fclose(f);
		}
	}
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int read_int_file(const char *path, int *out)
{
	char buf[64];
	ssize_t n;
	int fd = open(path, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	*out = atoi(buf);
	return 0;
}

static void set_cloexec_nonblock(int fd)
{
	int fl = fcntl(fd, F_GETFL, 0);
	if (fl >= 0)
		(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	fl = fcntl(fd, F_GETFD, 0);
	if (fl >= 0)
		(void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
}

static int64_t mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
 * Non-destructive touch activity query. EVIOCGKEY reads the kernel key state
 * of the input device (dev->key, device-global) without consuming events.
 * Callers must pass g_key_fd (a private open of the node), never g_ev_fd:
 * g_ev_fd is shared with libinput via SCM_RIGHTS and EVIOCGKEY on that shared
 * evdev_client drops pending key events from libinput's queue on this kernel.
 */
static int tp_touch_active_ioctl(int fd)
{
	unsigned long keys[(KEY_MAX / (8 * sizeof(unsigned long))) + 2];
	int any;

	if (fd < 0)
		return 0;
	memset(keys, 0, sizeof(keys));
	if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0)
		return 0;

#define KEY_BIT_SET(code) \
	(((keys[(code) / (8 * sizeof(unsigned long))] >> \
	   ((code) % (8 * sizeof(unsigned long)))) & 1UL) != 0)
	any = KEY_BIT_SET(BTN_TOUCH) || KEY_BIT_SET(BTN_TOOL_FINGER) ||
	      KEY_BIT_SET(BTN_TOOL_DOUBLETAP) ||
	      KEY_BIT_SET(BTN_TOOL_TRIPLETAP) ||
	      KEY_BIT_SET(BTN_TOOL_QUADTAP) ||
	      KEY_BIT_SET(BTN_TOOL_QUINTTAP);
#undef KEY_BIT_SET
	return any;
}

/*
 * Neutral-state query for the grab gate: 0 = idle (no touch, no tool, no
 * clickpad button, no active MT slot), otherwise U2604_TP_BUSY_* bits.
 * `fd` MUST be a private evdev fd opened from the same node (never the
 * SCM_RIGHTS fd libinput will read).
 */
static int tp_grab_state_ioctl(int fd)
{
	struct input_absinfo ai;
	int slots = U2604_TP_MT_MAX_SLOTS;

	if (fd < 0)
		return U2604_TP_BUSY_ERR;
	memset(&ai, 0, sizeof(ai));
	if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &ai) == 0 && ai.maximum >= 0)
		slots = ai.maximum + 1;
	return u2604_tp_mt_busy_ioctl(fd, slots);
}

/*
 * Discard any events that arrived on the freshly opened/grabbed fd between
 * open() and the SCM_RIGHTS handoff. Bounded (never spins): the fd is still
 * ours here, libinput has not touched it yet. Events queued in that window
 * would otherwise be replayed to libevdev AFTER its state snapshot and
 * could re-seed a stale touch / fake-finger frame.
 */
static int tp_drain_evdev_fd(int fd)
{
	struct input_event ev[32];
	int total = 0;
	int i;

	if (fd < 0)
		return 0;
	for (i = 0; i < GRAB_DRAIN_MAX_READS; i++) {
		ssize_t n = read(fd, ev, sizeof(ev));

		if (n <= 0)
			break;
		total += (int)(n / (ssize_t)sizeof(struct input_event));
		if (n < (ssize_t)sizeof(ev))
			break;
	}
	return total;
}

static int should_scan_anland(int64_t now_ms, int64_t last_ms, int force)
{
	if (force || last_ms == 0)
		return 1;
	return now_ms - last_ms >= ANLAND_SCAN_MS;
}

static int should_discover(int64_t now_ms, int64_t last_ms, int missing,
			   int force)
{
	if (!missing)
		return 0;
	if (force || last_ms == 0)
		return 1;
	return now_ms - last_ms >= DISCOVER_RETRY_MS;
}

/*
 * The whole idle-cost policy in one pure function (also exercised by the
 * host-idle-opt-stage unit test).  -1 means block forever in poll().
 */
static int compute_poll_timeout(int has_client, int n_ctl, int screen_on,
				pid_t anland_pid, int oom, int missing_dev,
				int probe_in_flight)
{
	if (!has_client)
		return n_ctl > 0 ? NO_CLIENT_CTL_TICK_MS : -1;
	if (!screen_on)
		return SCREEN_OFF_TICK_MS;
	if (anland_pid <= 0)
		return MISSING_POLL_MS;
	if (probe_in_flight)
		return ACTIVE_TICK_MS;
	if (oom < 0 || oom > 250)
		return BACKGROUND_TICK_MS;
	if (missing_dev)
		return MISSING_POLL_MS;
	return ACTIVE_TICK_MS;
}

static int has_ctl_conn(void)
{
	int j;

	for (j = 0; j < MAX_CTL_CONNS; j++)
		if (g_ctl_conns[j].fd >= 0)
			return 1;
	return 0;
}

/*
 * No container bridge attached: drop every piece of environment state and
 * cancel any in-flight dumpsys probe, so the main loop can block in poll()
 * with zero wakeups and zero syscalls until a client or a ctl connection
 * arrives.
 */
static void reset_for_no_client(void)
{
	u2604_focus_cancel(&g_focus);
	u2604_focus_forget(&g_focus);
	g_anland_pid = 0;
	g_anland_fg = 0;
	g_anland_oom = -1;
	g_focus_mode = U2604_FOCUS_MODE_OFF;
	g_focus_status = U2604_FOCUS_PROBE_NONE;
	g_focus_window_mode = U2604_FOCUS_WIN_UNKNOWN;
	g_focus_logged_mode = -1;
	g_tp_busy = 0;
	g_tp_busy_since_ms = 0;
	g_last_env_ms = 0;
	g_grab_wait_ms = 0;
	g_grab_wait_logged = 0;
}

/* ------------------------------------------------------------------ */
/* Device discovery                                                    */
/* ------------------------------------------------------------------ */

/*
 * Returns 1 when the device at `path` is the magnetic keyboard touchpad.
 * Never matches a touchscreen: INPUT_PROP_DIRECT is an unconditional veto.
 */
static int probe_device(const char *path, char *name_out, size_t name_len)
{
	unsigned long propbits[(INPUT_PROP_MAX / (8 * sizeof(unsigned long))) + 2];
	unsigned long absbits[(ABS_MAX / (8 * sizeof(unsigned long))) + 2];
	unsigned long keybits[(KEY_MAX / (8 * sizeof(unsigned long))) + 2];
	char name[256];
	int fd;
	int is_pointer, is_direct, has_mt_slot, has_tool_finger;

	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return 0;

	memset(name, 0, sizeof(name));
	if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) < 0) {
		close(fd);
		return 0;
	}

	memset(propbits, 0, sizeof(propbits));
	memset(absbits, 0, sizeof(absbits));
	memset(keybits, 0, sizeof(keybits));

	if (ioctl(fd, EVIOCGPROP(sizeof(propbits)), propbits) < 0)
		memset(propbits, 0, sizeof(propbits));
	if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) < 0)
		memset(absbits, 0, sizeof(absbits));
	if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) < 0)
		memset(keybits, 0, sizeof(keybits));

	close(fd);

#define BIT_TEST(arr, bit) \
	(((arr)[(bit) / (8 * sizeof(unsigned long))] >> ((bit) % (8 * sizeof(unsigned long)))) & 1UL)

	is_pointer      = (int)BIT_TEST(propbits, INPUT_PROP_POINTER);
	is_direct       = (int)BIT_TEST(propbits, INPUT_PROP_DIRECT);
	has_mt_slot     = (int)BIT_TEST(absbits, ABS_MT_SLOT);
	has_tool_finger = (int)BIT_TEST(keybits, BTN_TOOL_FINGER);
#undef BIT_TEST

	/* Hard safety rule: a touchscreen (goodix_ts etc.) is never a candidate. */
	if (is_direct)
		return 0;

	if (strcmp(name, U2604_TP_DEV_NAME) == 0) {
		if (name_len > 0) {
			size_t n = strnlen(name, name_len - 1);

			memcpy(name_out, name, n);
			name_out[n] = '\0';
		}
		return 1;
	}

	if (is_pointer && has_mt_slot && has_tool_finger) {
		if (name_len > 0) {
			size_t n = strnlen(name, name_len - 1);

			memcpy(name_out, name, n);
			name_out[n] = '\0';
		}
		return 1;
	}

	return 0;
}

static int discover_device(void)
{
	char path[64];
	char name[64];
	int i;

	for (i = 0; i < MAX_EVDEV; i++) {
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		if (access(path, F_OK) != 0)
			continue;
		name[0] = '\0';
		if (!probe_device(path, name, sizeof(name)))
			continue;

		if (strcmp(g_dev_path, path) != 0 || strcmp(g_dev_name, name) != 0) {
			snprintf(g_dev_path, sizeof(g_dev_path), "%s", path);
			snprintf(g_dev_name, sizeof(g_dev_name), "%s", name);
			logmsg("discovered touchpad: %s (%s)", g_dev_path, g_dev_name);
		}
		g_dev_found = 1;
		return 1;
	}

	if (g_dev_found) {
		logmsg("touchpad disappeared from /dev/input (was %s)", g_dev_path);
		g_dev_found = 0;
		g_dev_path[0] = '\0';
		g_dev_name[0] = '\0';
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Foreground / screen state                                           */
/* ------------------------------------------------------------------ */

static int cmdline_is_anland(pid_t pid)
{
	char path[64];
	char buf[256];
	ssize_t n;
	int fd;

	snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';

	return strncmp(buf, ANLAND_CMDLINE, strlen(ANLAND_CMDLINE)) == 0;
}

static int pid_cache_fresh(pid_t pid, int64_t now)
{
	unsigned idx;
	unsigned probes;

	idx = (unsigned)pid % ANLAND_PID_CACHE;
	for (probes = 0; probes < ANLAND_PID_CACHE; probes++) {
		struct pid_cache_ent *e = &g_pid_cache[idx];

		if (e->pid == 0)
			return 0;
		if (e->pid != pid) {
			idx = (idx + 1) % ANLAND_PID_CACHE;
			continue;
		}
		e->seen = 1;
		if (now >= e->checked_ms &&
		    now - e->checked_ms <
			    ANLAND_CACHE_BASE_MS + (int64_t)(pid % 30000))
			return 1;
		return 0;
	}
	return 0;
}

static void pid_cache_store(pid_t pid, int64_t now)
{
	unsigned idx;
	unsigned probes;

	idx = (unsigned)pid % ANLAND_PID_CACHE;
	for (probes = 0; probes < ANLAND_PID_CACHE; probes++) {
		struct pid_cache_ent *e = &g_pid_cache[idx];

		if (e->pid == pid) {
			e->checked_ms = now;
			e->seen = 1;
			return;
		}
		if (e->pid == 0) {
			e->pid = pid;
			e->checked_ms = now;
			e->seen = 1;
			return;
		}
		idx = (idx + 1) % ANLAND_PID_CACHE;
	}
	/* Table full (short-lived pid churn): reset and retry once. */
	memset(g_pid_cache, 0, sizeof(g_pid_cache));
	g_pid_cache[idx].pid = pid;
	g_pid_cache[idx].checked_ms = now;
	g_pid_cache[idx].seen = 1;
}

static void pid_cache_prune(void)
{
	int i;

	for (i = 0; i < ANLAND_PID_CACHE; i++) {
		if (g_pid_cache[i].pid != 0 && !g_pid_cache[i].seen)
			g_pid_cache[i].pid = 0;
		g_pid_cache[i].seen = 0;
	}
}

static pid_t read_last_pid(void)
{
	char buf[128];
	char *tok = NULL;
	char *p;
	ssize_t n;
	int fd = open("/proc/loadavg", O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';

	/* "... 2/9813 11299" -> last token is the kernel's last allocated pid. */
	for (p = buf; *p != '\0'; ) {
		while (*p == ' ' || *p == '\t' || *p == '\n')
			p++;
		if (*p == '\0')
			break;
		tok = p;
		while (*p != '\0' && *p != ' ' && *p != '\t' && *p != '\n')
			p++;
	}
	if (!tok)
		return 0;
	return (pid_t)strtol(tok, NULL, 10);
}

static pid_t scan_anland_pid_full(void)
{
	DIR *d = opendir("/proc");
	struct dirent *de;
	pid_t best = 0;
	int64_t now;
	int i;

	if (!d)
		return 0;

	now = mono_ms();
	for (i = 0; i < ANLAND_PID_CACHE; i++)
		g_pid_cache[i].seen = 0;

	while ((de = readdir(d)) != NULL) {
		char *end = NULL;
		long v;
		pid_t pid;

		if (de->d_name[0] < '0' || de->d_name[0] > '9')
			continue;
		v = strtol(de->d_name, &end, 10);
		if (!end || *end != '\0' || v <= 0)
			continue;
		pid = (pid_t)v;
		if (pid_cache_fresh(pid, now))
			continue;
		if (cmdline_is_anland(pid)) {
			/* Keep the lowest pid (the long-lived main process). */
			if (best == 0 || pid < best)
				best = pid;
		} else {
			pid_cache_store(pid, now);
		}
	}
	closedir(d);
	pid_cache_prune();
	return best;
}

/*
 * See the identical helper in u2604-kbd-grabd.c: steady state probes only the
 * newest ANLAND_SCAN_WINDOW pids (a newly started Anland is always among
 * them), with a full readdir fallback every ANLAND_FULL_SCAN_MS / on wrap.
 */
static pid_t scan_anland_pid(int force_full)
{
	pid_t last = read_last_pid();
	pid_t best = 0;
	pid_t pid;
	pid_t first;
	int64_t now = mono_ms();

	if (force_full || last <= 0 ||
	    g_last_seen_pid == 0 ||
	    now - g_last_full_scan_ms >= ANLAND_FULL_SCAN_MS ||
	    last < g_last_seen_pid) {
		best = scan_anland_pid_full();
		g_last_full_scan_ms = now;
	} else {
		first = last - ANLAND_SCAN_WINDOW + 1;
		if (first < 1)
			first = 1;
		for (pid = first; pid <= last; pid++) {
			if (cmdline_is_anland(pid)) {
				if (best == 0 || pid < best)
					best = pid;
			}
		}
		/*
		 * Container boot or rapid Android service spawns can advance
		 * last_pid by more than ANLAND_SCAN_WINDOW in a single 2 s tick
		 * right after Anland launches, pushing Anland out of the 64-PID
		 * tail. Match u2604-kbd-grabd: fall back to a cached full scan
		 * immediately instead of leaving the touchpad ungrabbed for up
		 * to 60 s waiting for ANLAND_FULL_SCAN_MS.
		 */
		if (best == 0) {
			best = scan_anland_pid_full();
			g_last_full_scan_ms = now;
		}
	}
	if (last > 0)
		g_last_seen_pid = last;
	return best;
}

static void update_anland(int force_scan)
{
	int oom;

	if (g_anland_pid > 0 && !cmdline_is_anland(g_anland_pid)) {
		logmsg("anland pid %d went away", (int)g_anland_pid);
		g_anland_pid = 0;
		g_anland_fg = 0;
	}

	if (g_anland_pid <= 0) {
		int64_t now = mono_ms();

		if (should_scan_anland(now, g_last_scan_ms, force_scan)) {
			pid_t p;

			g_last_scan_ms = now;
			p = scan_anland_pid(force_scan);
			if (p != g_anland_pid) {
				g_anland_pid = p;
				if (p > 0)
					logmsg("anland pid = %d", (int)p);
				else
					logmsg("anland not running");
			}
		}
	}

	if (g_anland_pid > 0) {
		char path[64];
		snprintf(path, sizeof(path), "/proc/%d/oom_score_adj", (int)g_anland_pid);
		if (read_int_file(path, &oom) != 0)
			oom = -1;   /* unreadable: treat as "not running" */
	} else {
		oom = -1;
	}

	{
		u2604_focus_result fr;
		int fg = u2604_focus_eval(&g_focus, oom, g_screen_on, &fr);

		g_anland_oom = oom;
		g_focus_mode = fr.mode;
		g_focus_status = fr.status;
		g_focus_window_mode = fr.window_mode;
		if (fr.mode != g_focus_logged_mode ||
		    (fr.mode == U2604_FOCUS_MODE_FREEFORM &&
		     fg != g_anland_fg)) {
			logmsg("focus: mode=%s window=%s oom=%d fg=%d (%s)",
			       u2604_focus_mode_name(fr.mode),
			       u2604_focus_window_mode_name(fr.window_mode),
			       oom, fg, fr.reason ? fr.reason : "?");
			g_focus_logged_mode = fr.mode;
		}
		g_anland_fg = fg;
	}
}

static void update_screen(void)
{
	int b;

	if (read_int_file(g_backlight_path, &b) == 0)
		g_screen_on = (b > 0);
	else
		g_screen_on = 1; /* backlight node unavailable: assume on */
}

/* ------------------------------------------------------------------ */
/* Grab / ungrab                                                       */
/* ------------------------------------------------------------------ */

static int send_msg_with_fd(int sock, struct u2604_grab_msg *m, int fd)
{
	struct msghdr msg;
	struct iovec iov;
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct cmsghdr *cm;
	ssize_t n;

	memset(&msg, 0, sizeof(msg));
	memset(cbuf, 0, sizeof(cbuf));

	iov.iov_base = m;
	iov.iov_len = sizeof(*m);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;

	if (fd >= 0) {
		msg.msg_control = cbuf;
		msg.msg_controllen = sizeof(cbuf);
		cm = CMSG_FIRSTHDR(&msg);
		cm->cmsg_level = SOL_SOCKET;
		cm->cmsg_type = SCM_RIGHTS;
		cm->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cm), &fd, sizeof(int));
	}

	n = sendmsg(sock, &msg, MSG_NOSIGNAL);
	if (n < 0)
		return -1;
	return (n == (ssize_t)sizeof(*m)) ? 0 : -1;
}

static int allow_nonroot_test(void)
{
	const char *e = getenv("U2604_ALLOW_NONROOT_TEST");

	return e && strcmp(e, "1") == 0;
}

static int peer_uid_allowed(int fd, uid_t *uid_out)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return 0;
	if (cred.pid <= 0)
		return 0;
	if (uid_out)
		*uid_out = cred.uid;
	if (allow_nonroot_test())
		return 1;
	return cred.uid == 0;
}

static void send_ungrab(void)
{
	struct u2604_grab_msg m;

	if (g_client_fd < 0)
		return;

	memset(&m, 0, sizeof(m));
	m.type = U2604_GRAB_MSG_UNGRAB;
	if (g_dev_path[0]) {
		struct stat st;
		if (stat(g_dev_path, &st) == 0) {
			m.major = (uint32_t)major(st.st_rdev);
			m.minor = (uint32_t)minor(st.st_rdev);
		}
	}
	snprintf(m.dev_path, sizeof(m.dev_path), "%s", g_dev_path);
	snprintf(m.dev_name, sizeof(m.dev_name), "%s", g_dev_name);

	if (send_msg_with_fd(g_client_fd, &m, -1) < 0) {
		/* The client going away first is normal, not an error worth noise. */
		if (errno != EPIPE && errno != ECONNRESET)
			logmsg("UNGRAB send failed: %s", strerror(errno));
	} else {
		logmsg("sent UNGRAB to container");
	}
}

static void do_ungrab(const char *why)
{
	int had = (g_ev_fd >= 0);

	if (g_key_fd >= 0) {
		close(g_key_fd);
		g_key_fd = -1;
	}
	if (g_ev_fd >= 0) {
		if (ioctl(g_ev_fd, EVIOCREVOKE, 0) < 0) {
			int e = errno;
			logmsg("EVIOCREVOKE failed (%s); falling back to EVIOCGRAB,0",
			       strerror(e));
			if (ioctl(g_ev_fd, EVIOCGRAB, 0) < 0)
				logmsg("EVIOCGRAB,0 also failed: %s", strerror(errno));
			else
				logmsg("released grab via EVIOCGRAB,0");
		} else {
			logmsg("revoked grab via EVIOCREVOKE");
		}
		close(g_ev_fd);
		g_ev_fd = -1;
	}

	send_ungrab();

	if (had)
		logmsg("UNGRABBED %s (%s)", g_dev_path, why);
}

static void try_grab(void)
{
	struct u2604_grab_msg m;
	struct stat st;
	int fd, probe, busy, decision, drained;
	int64_t now;

	if (g_ev_fd >= 0 || !g_dev_found)
		return;

	/*
	 * Neutral-state gate (stop->start phantom-finger fix).
	 *
	 * A fresh grab must never be handed to libinput while a finger or the
	 * clickpad button is still down (e.g. the user tapped the touchpad to
	 * click "start" / switch to Anland right as the container comes up).
	 * libevdev snapshots EVIOCGKEY / EVIOCGMTSLOTS at open() and libinput
	 * seeds its fake-finger state from BTN_TOOL_FINGER (this touchpad runs
	 * with pressure axes disabled by its libinput quirk, so tap counting
	 * is fake-touch driven); a mid-touch snapshot leaves a phantom finger
	 * that turns the next 1-finger tap into a 2-finger tap (BTN_RIGHT).
	 *
	 * Wait non-blocking (main-loop ticks) for a neutral sample; bounded by
	 * GRAB_IDLE_TIMEOUT_MS so a stuck device can never pin the grab.
	 */
	probe = open(g_dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (probe < 0) {
		logmsg("open(%s) failed: %s", g_dev_path, strerror(errno));
		return;
	}
	now = mono_ms();
	busy = tp_grab_state_ioctl(probe);
	if (g_grab_wait_ms == 0)
		g_grab_wait_ms = now;
	decision = u2604_tp_busy_wait_decision(busy, now - g_grab_wait_ms,
					       GRAB_IDLE_TIMEOUT_MS);
	if (decision == 1) {
		if (!g_grab_wait_logged) {
			logmsg("grab deferred: touchpad busy (state=0x%x), waiting for neutral",
			       busy);
			g_grab_wait_logged = 1;
		}
		close(probe);
		return;
	}
	if (decision == 2)
		logmsg("grab idle-wait timed out after %lldms (state=0x%x); proceeding",
		       (long long)(now - g_grab_wait_ms), busy);
	else if (g_grab_wait_logged)
		logmsg("touchpad neutral after %lldms idle wait; grabbing",
		       (long long)(now - g_grab_wait_ms));
	g_grab_wait_ms = 0;
	g_grab_wait_logged = 0;

	fd = open(g_dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		logmsg("open(%s) failed: %s", g_dev_path, strerror(errno));
		close(probe);
		return;
	}

	if (fstat(fd, &st) < 0 || !S_ISCHR(st.st_mode)) {
		logmsg("fstat(%s) failed / not a char device", g_dev_path);
		close(fd);
		close(probe);
		return;
	}

	if (ioctl(fd, EVIOCGRAB, 1) < 0) {
		logmsg("EVIOCGRAB(1) on %s failed: %s", g_dev_path, strerror(errno));
		close(fd);
		close(probe);
		return;
	}

	/*
	 * Drop anything queued on the fd between open() and the handoff so
	 * libevdev never replays a stale pre-grab frame after its snapshot.
	 */
	drained = tp_drain_evdev_fd(fd);
	if (drained > 0)
		logmsg("drained %d pre-grab evdev event(s) before SCM_RIGHTS handoff",
		       drained);

	memset(&m, 0, sizeof(m));
	m.type = U2604_GRAB_MSG_GRAB;
	m.major = (uint32_t)major(st.st_rdev);
	m.minor = (uint32_t)minor(st.st_rdev);
	snprintf(m.dev_path, sizeof(m.dev_path), "%s", g_dev_path);
	snprintf(m.dev_name, sizeof(m.dev_name), "%s", g_dev_name);

	/* The private probe fd becomes the EVIOCGKEY touch-gate fd. */
	if (g_key_fd >= 0)
		close(g_key_fd);
	g_key_fd = probe;

	if (send_msg_with_fd(g_client_fd, &m, fd) < 0) {
		logmsg("GRAB send failed: %s; releasing", strerror(errno));
		if (g_key_fd >= 0) {
			close(g_key_fd);
			g_key_fd = -1;
		}
		if (ioctl(fd, EVIOCREVOKE, 0) < 0)
			(void)ioctl(fd, EVIOCGRAB, 0);
		close(fd);
		return;
	}

	g_ev_fd = fd;
	logmsg("GRABBED %s (%s) rdev=%u:%u -> container (state=0x%x drained=%d)",
	       g_dev_path, g_dev_name, m.major, m.minor, busy, drained);
}

/* ------------------------------------------------------------------ */
/* Control socket                                                      */
/* ------------------------------------------------------------------ */

static void status_line(char *buf, size_t len, const char *prefix)
{
	snprintf(buf, len,
		 "%senabled=%d grabbed=%d client_connected=%d anland_fg=%d "
		 "screen_on=%d anland_pid=%d device=%s (%s)"
		 " focus=%s window_mode=%s oom=%d probe=%s probes=%lu "
		 "require_fullscreen=%d\n",
		 prefix,
		 g_enabled,
		 g_ev_fd >= 0 ? 1 : 0,
		 g_client_fd >= 0 ? 1 : 0,
		 g_anland_fg,
		 g_screen_on,
		 (int)g_anland_pid,
		 g_dev_path[0] ? g_dev_path : "(none)",
		 g_dev_name[0] ? g_dev_name : "none",
		 u2604_focus_mode_name(g_focus_mode),
		 u2604_focus_window_mode_name(g_focus_window_mode),
		 g_anland_oom,
		 u2604_focus_probe_name(g_focus_status),
		 g_focus.n_probes,
		 g_focus.require_fullscreen);
}

static void handle_ctl_line(int fd, char *line)
{
	char reply[512];
	char *p = line;
	size_t n;

	while (*p == ' ' || *p == '\t')
		p++;
	n = strlen(p);
	while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' ||
			 p[n - 1] == ' ' || p[n - 1] == '\t'))
		p[--n] = '\0';

	if (strcmp(p, "on") == 0) {
		g_enabled = 1;
		logmsg("ctl: on");
		/* Grab happens on the next tick (or immediately if conditions hold). */
		if (g_client_fd >= 0 && g_anland_fg && g_screen_on && g_ev_fd < 0)
			try_grab();
		status_line(reply, sizeof(reply), "OK ");
	} else if (strcmp(p, "off") == 0) {
		g_enabled = 0;
		logmsg("ctl: off");
		do_ungrab("ctl off");
		status_line(reply, sizeof(reply), "OK ");
	} else if (strcmp(p, "status") == 0) {
		/*
		 * Never poll sysfs in the main loop without a client; a status
		 * query is the one place where reading the backlight once is
		 * both cheap and useful.
		 */
		if (g_client_fd < 0)
			update_screen();
		status_line(reply, sizeof(reply), "");
	} else if (p[0] == '\0') {
		return; /* nothing to answer yet */
	} else {
		snprintf(reply, sizeof(reply), "ERR unknown command '%s'\n", p);
	}

	(void)send(fd, reply, strlen(reply), MSG_NOSIGNAL);
}

/* ------------------------------------------------------------------ */
/* Socket setup                                                        */
/* ------------------------------------------------------------------ */

static int make_unix_socket(const char *path, int type, int backlog)
{
	struct sockaddr_un addr;
	int fd;

	if (!path || strlen(path) >= sizeof(addr.sun_path)) {
		logmsg("socket path too long: %s", path ? path : "(null)");
		return -1;
	}

	unlink(path);

	fd = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		logmsg("socket(%s) failed: %s", path, strerror(errno));
		return -1;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		logmsg("bind(%s) failed: %s", path, strerror(errno));
		close(fd);
		return -1;
	}
	(void)chmod(path, 0600);

	/*
	 * SOCK_SEQPACKET is connection-oriented (connect/accept), so it needs
	 * listen() just like SOCK_STREAM. Without it connect() gets ECONNREFUSED.
	 */
	if (listen(fd, backlog) < 0) {
		logmsg("listen(%s) failed: %s", path, strerror(errno));
		close(fd);
		unlink(path);
		return -1;
	}

	set_cloexec_nonblock(fd);
	logmsg("listening on %s", path);
	return fd;
}

/* ------------------------------------------------------------------ */
/* Main loop                                                           */
/* ------------------------------------------------------------------ */

static void write_pidfile(void)
{
	if (!g_pidfile)
		return;
	FILE *f = fopen(g_pidfile, "w");
	if (!f)
		return;
	fprintf(f, "%d\n", (int)getpid());
	fclose(f);
}

static void on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void usage(void)
{
	fprintf(stderr,
		"usage: u2604-touchpad-grabd [--socket PATH] [--ctl PATH]\n"
		"                             [--log PATH] [--pidfile PATH]\n"
		"                             [--enabled 0|1] [--probe-focus]\n");
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	struct pollfd pfds[5 + MAX_CTL_CONNS];
	int probe_only = 0;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc)
			g_data_sock = argv[++i];
		else if (strcmp(argv[i], "--ctl") == 0 && i + 1 < argc)
			g_ctl_sock = argv[++i];
		else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc)
			g_log_path = argv[++i];
		else if (strcmp(argv[i], "--pidfile") == 0 && i + 1 < argc)
			g_pidfile = argv[++i];
		else if (strcmp(argv[i], "--enabled") == 0 && i + 1 < argc)
			g_enabled = atoi(argv[++i]) ? 1 : 0;
		else if (strcmp(argv[i], "--probe-focus") == 0)
			probe_only = 1;
		else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
			usage();
			return 0;
		} else {
			usage();
			return 2;
		}
	}

	{
		const char *bp = getenv("U2604_BACKLIGHT_PATH");

		if (bp && *bp)
			g_backlight_path = bp;
	}
	/*
	 * T62: both grab daemons share the focus probe cache so only one
	 * `dumpsys window displays` (WMS lock) runs per interval.  The default
	 * location is $RUN_DIR/focus.cache; the supervisor passes our --log
	 * file inside $RUN_DIR, so derive the directory from it when the
	 * operator did not set U2604_FOCUS_CACHE_PATH explicitly.
	 */
	if (!getenv("U2604_FOCUS_CACHE_PATH") && g_log_path) {
		const char *sl = strrchr(g_log_path, '/');

		if (sl && sl != g_log_path) {
			char cpath[256];
			size_t dl = (size_t)(sl - g_log_path);

			if (dl + sizeof("/focus.cache") <= sizeof(cpath)) {
				memcpy(cpath, g_log_path, dl);
				memcpy(cpath + dl, "/focus.cache",
				       sizeof("/focus.cache"));
				(void)setenv("U2604_FOCUS_CACHE_PATH", cpath, 1);
			}
		}
	}

	for (i = 0; i < MAX_CTL_CONNS; i++)
		g_ctl_conns[i].fd = -1;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGHUP, SIG_IGN);

	/*
	 * T19-FS focus resolution. The touchpad is fullscreen-only: a grab in a
	 * HyperOS small window pins the pointer inside that window, so the
	 * daemon's built-in default is require_fullscreen=1.
	 * U2604_FOCUS_REQUIRE_FULLSCREEN=0|1 still overrides it for an operator,
	 * and the keyboard daemon keeps the default at 0 (100% T19 behaviour).
	 */
	u2604_focus_init(&g_focus, ANLAND_CMDLINE);
	u2604_focus_default_fullscreen(&g_focus, 1);
	u2604_focus_dumpsys_init(&g_focus_probe, g_focus.package,
				 U2604_FOCUS_CMD_DEFAULT);
	/* The early stop has to wait for the `* Task{` block as well. */
	u2604_focus_dumpsys_require_fullscreen(&g_focus_probe,
					       g_focus.require_fullscreen);
	{
		u2604_focus_backend be;
		u2604_focus_dumpsys_ops(&be, &g_focus_probe);
		u2604_focus_set_backend(&g_focus, &be);
	}

	if (probe_only) {
		/* One-shot: run the small-window probe now and print what it
		 * saw. Exit 0 = focused, 1 = focus elsewhere, 2 = unknown. */
		int v = u2604_focus_report(&g_focus_probe, &g_focus, stdout);
		return v > 0 ? 0 : (v == 0 ? 1 : 2);
	}

	write_pidfile();
	logmsg("u2604-touchpad-grabd starting (enabled=%d data=%s ctl=%s)",
	       g_enabled, g_data_sock, g_ctl_sock);
	logmsg("focus: package=%s interval=%dms timeout=%dms ttl=%dms band=%d..%d%s",
	       g_focus.package, g_focus.interval_ms, g_focus.timeout_ms,
	       g_focus.ttl_ms, g_focus.oom_lo, g_focus.oom_hi,
	       g_focus.enable ? "" : " (probe disabled)");
	logmsg("focus: require_fullscreen=%d (grab only when oom=0 and the focused task is mode=fullscreen)",
	       g_focus.require_fullscreen);

	g_listen_fd = make_unix_socket(g_data_sock, SOCK_SEQPACKET, 1);
	if (g_listen_fd < 0)
		return 1;
	(void)chmod(g_data_sock, 0600);
	g_ctl_fd = make_unix_socket(g_ctl_sock, SOCK_STREAM, 8);
	if (g_ctl_fd < 0) {
		close(g_listen_fd);
		unlink(g_data_sock);
		return 1;
	}
	(void)chmod(g_ctl_sock, 0600);

	while (!g_stop) {
		int nfds = 0;
		int rc;
		int timeout_ms;
		int idx_listen, idx_ctl, idx_client, idx_ev;
		int ctl_start;
		int j;

		if (g_client_fd < 0)
			reset_for_no_client();

		memset(pfds, 0, sizeof(pfds));

		idx_listen = nfds;
		pfds[nfds].fd = g_listen_fd;
		pfds[nfds].events = POLLIN;
		nfds++;

		idx_ctl = nfds;
		pfds[nfds].fd = g_ctl_fd;
		pfds[nfds].events = POLLIN;
		nfds++;

		idx_client = nfds;
		pfds[nfds].fd = g_client_fd;
		pfds[nfds].events = POLLIN | POLLRDHUP;
		nfds++;

		idx_ev = nfds;
		pfds[nfds].fd = g_ev_fd;
		/*
		 * Do NOT request POLLIN here: this fd shares its evdev_client
		 * with libinput in the container, so reading it would steal
		 * events. POLLERR/POLLHUP are reported regardless of events.
		 */
		pfds[nfds].events = 0;
		nfds++;

		ctl_start = nfds;
		for (j = 0; j < MAX_CTL_CONNS; j++) {
			pfds[nfds].fd = g_ctl_conns[j].fd;
			pfds[nfds].events = POLLIN;
			nfds++;
		}

		/* The small-window focus probe's pipe, -1 when idle (poll
		 * ignores negative descriptors, so this slot is always safe). */
		pfds[nfds].fd = u2604_focus_probe_fd(&g_focus);
		pfds[nfds].events = POLLIN;
		nfds++;

		timeout_ms = compute_poll_timeout(
			g_client_fd >= 0, has_ctl_conn(), g_screen_on,
			g_anland_pid, g_anland_oom, !g_dev_found,
			g_focus.in_flight);
		rc = poll(pfds, (nfds_t)nfds, timeout_ms);
		if (rc < 0 && errno != EINTR) {
			logmsg("poll failed: %s", strerror(errno));
			break;
		}
		if (g_stop)
			break;

		/* ---- finish a small-window focus probe if it has an answer --- */
		if (g_client_fd >= 0 && g_screen_on)
			(void)u2604_focus_service(&g_focus);

		/* ---- data listener: a container bridge wants to connect ---- */
		if (pfds[idx_listen].revents & POLLIN) {
			int fd = accept(g_listen_fd, NULL, NULL);
			if (fd >= 0) {
				uid_t peer_uid = (uid_t)-1;

				if (!peer_uid_allowed(fd, &peer_uid)) {
					logmsg("rejected container client from uid %u",
					       (unsigned)peer_uid);
					close(fd);
					goto skip_tp_data_accept;
				}
				set_cloexec_nonblock(fd);
				if (g_client_fd >= 0) {
					logmsg("new container client replaces stale client");
					do_ungrab("client replaced");
					close(g_client_fd);
				}
				g_client_fd = fd;
				logmsg("container client connected (fd=%d)", fd);
				/*
				 * Refresh immediately on connect: while no
				 * bridge was attached the loop never touched
				 * sysfs, /proc or /dev/input.
				 */
				update_screen();
				update_anland(1);
				discover_device();
				g_last_disc_ms = mono_ms();
				g_last_env_ms = mono_ms();
			}
skip_tp_data_accept:
			;
		}

		/* ---- control listener ---- */
		if (pfds[idx_ctl].revents & POLLIN) {
			int fd = accept(g_ctl_fd, NULL, NULL);
			if (fd >= 0) {
				uid_t peer_uid = (uid_t)-1;
				int slot = -1;

				if (!peer_uid_allowed(fd, &peer_uid)) {
					logmsg("rejected ctl connection from uid %u",
					       (unsigned)peer_uid);
					close(fd);
					goto skip_tp_ctl_accept;
				}
				set_cloexec_nonblock(fd);
				for (j = 0; j < MAX_CTL_CONNS; j++) {
					if (g_ctl_conns[j].fd < 0) {
						slot = j;
						break;
					}
				}
				if (slot < 0) {
					/* no room: drop the oldest */
					close(g_ctl_conns[0].fd);
					g_ctl_conns[0].fd = -1;
					slot = 0;
				}
				g_ctl_conns[slot].fd = fd;
				g_ctl_conns[slot].deadline = time(NULL) + CTL_CONN_TIMEOUT_S;
			}
skip_tp_ctl_accept:
			;
		}

		/* ---- control connections ---- */
		for (j = 0; j < MAX_CTL_CONNS; j++) {
			struct ctl_conn *c = &g_ctl_conns[j];
			short rev;

			if (c->fd < 0)
				continue;
			/* Ignore revents for a slot whose fd was recycled. */
			if (pfds[ctl_start + j].fd != c->fd)
				continue;
			rev = pfds[ctl_start + j].revents;

			if (rev & (POLLIN | POLLHUP | POLLERR)) {
				char line[256];
				ssize_t n = recv(c->fd, line, sizeof(line) - 1, 0);
				if (n > 0) {
					line[n] = '\0';
					handle_ctl_line(c->fd, line);
					close(c->fd);
					c->fd = -1;
					continue;
				}
				if (n == 0 || (rev & (POLLHUP | POLLERR))) {
					close(c->fd);
					c->fd = -1;
					continue;
				}
			}

			if (time(NULL) > c->deadline) {
				close(c->fd);
				c->fd = -1;
			}
		}

		/* ---- container client hangup ---- */
		if (g_client_fd >= 0 && pfds[idx_client].fd == g_client_fd) {
			short rev = pfds[idx_client].revents;
			if (rev & (POLLHUP | POLLERR | POLLRDHUP | POLLNVAL)) {
				logmsg("container client disconnected");
				do_ungrab("client gone");
				close(g_client_fd);
				g_client_fd = -1;
				g_last_scan_ms = 0;
				g_last_disc_ms = 0;
				g_last_env_ms = 0;
				g_tp_busy = 0;
				g_tp_busy_since_ms = 0;
				reset_for_no_client();
			} else if (rev & POLLIN) {
				/* Container is not expected to send anything. Drain it. */
				char junk[128];
				ssize_t n = recv(g_client_fd, junk, sizeof(junk), 0);
				if (n == 0) {
					logmsg("container client closed");
					do_ungrab("client gone");
					close(g_client_fd);
					g_client_fd = -1;
					g_last_scan_ms = 0;
					g_last_disc_ms = 0;
					g_last_env_ms = 0;
					g_tp_busy = 0;
					g_tp_busy_since_ms = 0;
					reset_for_no_client();
				}
			}
		}

		/* ---- grabbed fd error / hangup (keyboard detached) ---- */
		if (g_ev_fd >= 0 && pfds[idx_ev].fd == g_ev_fd) {
			short rev = pfds[idx_ev].revents;
			if (rev & (POLLERR | POLLHUP | POLLNVAL)) {
				logmsg("grabbed fd reported error/hangup (keyboard detached?)");
				do_ungrab("evdev hangup");
				g_dev_found = 0;
				g_dev_path[0] = '\0';
				g_dev_name[0] = '\0';
				/* POLLHUP/POLLERR: rescan immediately, then
				 * fall back to the 2 s retry cadence. */
				discover_device();
				g_last_disc_ms = mono_ms();
			}
		}

		/* ---- periodic environment refresh ---- */
		if (g_client_fd >= 0) {
			int64_t env_now = mono_ms();
			int env_due = g_last_env_ms == 0 ||
				      env_now - g_last_env_ms >= ACTIVE_TICK_MS;

			if (env_due) {
				g_last_env_ms = env_now;
				/* Screen first: "screen off" overrides everything. */
				update_screen();
				if (!g_screen_on) {
					/* Screen off: no anland scan, no device scan,
					 * no dumpsys probe - only the 1 Hz backlight
					 * read above. */
					u2604_focus_cancel(&g_focus);
					u2604_focus_forget(&g_focus);
					g_anland_fg = 0;
					g_anland_oom = -1;
					g_focus_mode = U2604_FOCUS_MODE_OFF;
					g_focus_status = U2604_FOCUS_PROBE_NONE;
					g_focus_window_mode = U2604_FOCUS_WIN_UNKNOWN;
					g_tp_busy = 0;
					g_tp_busy_since_ms = 0;
					if (g_focus_logged_mode !=
					    U2604_FOCUS_MODE_OFF) {
						logmsg("focus: mode=off window=unknown oom=-1 fg=0 (screen off)");
						g_focus_logged_mode =
							U2604_FOCUS_MODE_OFF;
					}
				} else {
					int force_disc = 0;

					/*
					 * Mid-gesture stall avoidance: EVIOCGKEY
					 * reports whether a finger is down
					 * without reading the shared evdev
					 * queue. While touching, keep the grab
					 * decision on the cached fullscreen
					 * verdict and skip /proc scans and the
					 * `dumpsys window displays` focus
					 * probe that would otherwise spawn
					 * every U2604_FOCUS_INTERVAL_MS during
					 * a 3-finger swipe.
					 */
					if (g_key_fd >= 0)
						g_tp_busy =
							tp_touch_active_ioctl(g_key_fd);
					else
						g_tp_busy = 0;
					if (g_tp_busy) {
						if (g_tp_busy_since_ms == 0) {
							g_tp_busy_since_ms = env_now;
						} else if (env_now - g_tp_busy_since_ms >=
							   TP_BUSY_MAX_MS) {
							/* Bounded deferral: a stuck
							 * touch/button must never pin
							 * focus checks forever. */
							logmsg("touchpad busy > %dms; refreshing focus",
							       TP_BUSY_MAX_MS);
							g_tp_busy = 0;
							g_tp_busy_since_ms = 0;
						}
					} else {
						g_tp_busy_since_ms = 0;
					}
					if (!g_tp_busy)
						update_anland(0);

					if (g_ev_fd >= 0) {
						struct stat st;
						if (stat(g_dev_path, &st) < 0) {
							logmsg("device node %s vanished",
							       g_dev_path);
							do_ungrab("device vanished");
							g_dev_found = 0;
							g_dev_path[0] = '\0';
							g_dev_name[0] = '\0';
							force_disc = 1;
						}
					}

					if (force_disc) {
						discover_device();
						g_last_disc_ms = mono_ms();
					} else if (!g_dev_found || g_ev_fd < 0) {
						int64_t now = mono_ms();
						if (should_discover(now,
								    g_last_disc_ms, 1,
								    0)) {
							discover_device();
							g_last_disc_ms = now;
						}
					}
				}

				{
					int want = g_enabled && g_client_fd >= 0 &&
						   g_anland_fg && g_screen_on;

					if (want && g_ev_fd < 0)
						try_grab();
					else if (!want && g_ev_fd >= 0) {
						const char *why =
							!g_enabled ? "disabled" :
							g_client_fd < 0 ? "no client" :
							!g_anland_fg ? "anland not foreground" :
								       "screen off";
						do_ungrab(why);
					}
				}
			}
		} else {
			reset_for_no_client();
		}
	}

	logmsg("shutting down");
	u2604_focus_shutdown(&g_focus);
	do_ungrab("daemon exit");
	if (g_client_fd >= 0) {
		close(g_client_fd);
		g_client_fd = -1;
	}
	for (i = 0; i < MAX_CTL_CONNS; i++) {
		if (g_ctl_conns[i].fd >= 0) {
			close(g_ctl_conns[i].fd);
			g_ctl_conns[i].fd = -1;
		}
	}
	if (g_listen_fd >= 0) {
		close(g_listen_fd);
		unlink(g_data_sock);
	}
	if (g_ctl_fd >= 0) {
		close(g_ctl_fd);
		unlink(g_ctl_sock);
	}
	if (g_pidfile)
		unlink(g_pidfile);
	return 0;
}

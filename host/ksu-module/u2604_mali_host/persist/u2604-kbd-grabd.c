/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * u2604-kbd-grabd - Android host-side exclusive grab daemon for the Xiaomi
 * magnetic keyboard ("Xiaomi Keyboard" + "Xiaomi Consumer").
 *
 * Modelled one-for-one on u2604-touchpad-grabd, with two additions:
 *
 *   * two devices instead of one (both HID collections of the keyboard), and
 *   * a /dev/uinput passthrough device, because once both collections are
 *     grabbed HyperOS sees NO keyboard at all - so the keys that must stay
 *     HyperOS functions are re-injected through a virtual device the host owns.
 *     Since T15 those are the *bare* F-row keys the container cannot implement
 *     (F1 brightness-, F2 brightness+, F3 mic mute, F5 XiaoAi, F6 DND); see
 *     u2604_kbd_map.h, which is the only place that decision is written down.
 *
 * The grab is held *only* while every one of these holds:
 *
 *     enabled (kbd-grab on)                       AND
 *     a container bridge client is connected      AND
 *     com.anland.consumer has the input focus     AND
 *     the screen is on
 *
 * "has the input focus" is answered by u2604_focus.h (T19). Full screen is the
 * old, unchanged test - oom_score_adj == 0 - and costs nothing extra. In a
 * HyperOS Freeform / small window the app is merely *perceptible*
 * (oom_score_adj 101/102), so that band triggers a rate-limited, hard-timed
 * `dumpsys window displays` probe whose mCurrentFocus decides. Any doubt -
 * probe failure, timeout, unparseable output - releases the grab.
 *
 * The moment any of them drops, both fds are revoked atomically with
 * EVIOCREVOKE (falling back to EVIOCGRAB,0), RELEASE_ALL is sent to the
 * container so nothing stays stuck, and the keyboard is HyperOS's again.
 *
 * Sockets (inside /data/local/tmp/mb-sock-ubuntu2604, bind-mounted into the
 * ubuntu2604 container as /opt/mb-sock):
 *   kbd.sock      AF_UNIX SOCK_SEQPACKET, struct u2604_kbd_msg datagrams
 *                 (GRAB carries the evdev fd via SCM_RIGHTS;
 *                  HOST_KEY comes back the other way)
 *   kbd-ctl.sock  AF_UNIX SOCK_STREAM, text line protocol: on/off/status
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
#include <linux/uinput.h>

#include "u2604_kbd_proto.h"
#include "u2604_kbd_map.h"
#include "u2604_focus.h"

#ifndef EVIOCREVOKE
#define EVIOCREVOKE _IOW('E', 0x91, int)
#endif

#ifndef INPUT_PROP_DIRECT
#define INPUT_PROP_DIRECT 0x01
#endif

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
#define UINPUT_PATH        "/dev/uinput"
#define UINPUT_DEV_NAME    "u2604-kbd-hyperos"

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

static volatile sig_atomic_t g_stop;

static const char *g_data_sock = U2604_KBD_HOST_SOCK_HOST;
static const char *g_ctl_sock  = U2604_KBD_CTL_SOCK_HOST;
static const char *g_log_path;
static const char *g_pidfile;
static const char *g_backlight_path = BACKLIGHT_PATH;

static int g_enabled = 1;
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
 * Scanning every cmdline in /proc costs ~23 KiB of rchar per pass; doing that
 * once per 2 s still adds up over a day. New PIDs are always checked (so an
 * Anland start is seen within 2 s); known non-Anland PIDs are rechecked only
 * after a staggered 30-60 s TTL, which keeps the average read rate far below
 * 1 KiB/s while still catching PID reuse / exec within a minute.
 */
struct pid_cache_ent {
	pid_t pid;
	int64_t checked_ms;
	unsigned char seen;
};
static struct pid_cache_ent g_pid_cache[ANLAND_PID_CACHE];

/* Per-slot state: the two keyboard HID collections. */
struct kbd_slot {
	const char *want_name;   /* exact EVIOCGNAME match */
	char  path[64];          /* /dev/input/eventN */
	char  name[64];
	int   found;
	int   ev_fd;             /* currently grabbed host-side fd, -1 if none */
	int   grab_fail_logged;  /* rate-limit for EVIOCGRAB errors */
};

static struct kbd_slot g_slots[U2604_KBD_DEVS_MAX] = {
	{ .want_name = U2604_KBD_DEV_KBD,  .ev_fd = -1 },
	{ .want_name = U2604_KBD_DEV_CONS, .ev_fd = -1 },
};

/* uinput passthrough device for the HyperOS-routed keys. */
static int g_uinput_fd = -1;
static char g_uinput_devnode[64];   /* /dev/input/eventN of our own device */
static unsigned long g_uinput_injected;  /* counter, for status/tests */

/* environment observation */
static pid_t g_anland_pid;
static int   g_anland_fg;
static int   g_screen_on = 1;
static int   g_anland_oom = -1;      /* last oom_score_adj, -1 = unknown */
static int   g_focus_mode = U2604_FOCUS_MODE_OFF;
static int   g_focus_status = U2604_FOCUS_PROBE_NONE;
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

static int any_slot_missing(void)
{
	int s;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++)
		if (!g_slots[s].found)
			return 1;
	return 0;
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
	g_focus_logged_mode = -1;
}

/* ------------------------------------------------------------------ */
/* uinput passthrough device                                           */
/* ------------------------------------------------------------------ */

/*
 * Creates a minimal virtual keyboard carrying exactly the codes some rule in
 * u2604_kbd_map.h routes to HyperOS - since T15 the bare F-row keys F1
 * (brightness down), F2 (brightness up), F3 (mic mute), F5 (XiaoAi) and F6
 * (DND). Nothing else is advertised, so this device can never become a
 * general-purpose keyboard injection path.
 *
 * The capability set is *derived* from the same table the whitelist uses
 * (u2604_kbd_hyperos_codes()), so the device can only ever advertise codes
 * u2604_kbd_hyperos_code_allowed() would also accept. If a future edit changes
 * a route, both converge automatically - there is no second list to forget.
 *
 * The device identity deliberately copies the real "Xiaomi Keyboard"
 * (bus 0x0006 / vendor 0x15d9 / product 0x00a3). HyperOS's XiaoAi shortcut is
 * dispatched by the Xiaomi framework, which only reacts to that identity: an
 * otherwise identical uinput device with a made-up vendor/product delivered
 * KEY_F24 to InputReader but never reached the XiaoAi handler, which is exactly
 * the "Fn+F5 does nothing" symptom. F23 (DND) is handled by AOSP notification
 * policy and does not care, which is why only F5 looked broken.
 */
static int uinput_create(void)
{
	struct uinput_setup setup;
	struct uinput_abs_setup abs_dummy;
	uint16_t codes[U2604_KBD_MAX_HYPEROS];
	unsigned n_codes;
	char node[64];
	int fd, i;
	unsigned r;

	if (g_uinput_fd >= 0)
		return 0;

	fd = open(UINPUT_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		logmsg("open(%s) failed: %s", UINPUT_PATH, strerror(errno));
		return -1;
	}

	if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
	    ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
		logmsg("UI_SET_EVBIT failed: %s", strerror(errno));
		close(fd);
		return -1;
	}

	/* Advertise exactly the HyperOS-routed codes from the map table. */
	n_codes = u2604_kbd_hyperos_codes(codes, U2604_KBD_MAX_HYPEROS);
	for (r = 0; r < n_codes; r++) {
		if (ioctl(fd, UI_SET_KEYBIT, codes[r]) < 0) {
			logmsg("UI_SET_KEYBIT(%u) failed: %s",
			       codes[r], strerror(errno));
			close(fd);
			return -1;
		}
	}

	/* No ABS axes; keep the struct zeroed apart from the name. */
	(void)abs_dummy;
	memset(&setup, 0, sizeof(setup));
	/* bus 0x0006 = BUS_VIRTUAL, which is what the real Xiaomi Keyboard
	 * reports too (dumpsys input: bus=0x0006, vendor=0x15d9,
	 * product=0x00a3). Only vendor/product had to be corrected. */
	setup.id.bustype = BUS_VIRTUAL;
	setup.id.vendor  = U2604_KBD_UINPUT_VENDOR;
	setup.id.product = U2604_KBD_UINPUT_PRODUCT;
	setup.id.version = 0x0000;
	snprintf(setup.name, sizeof(setup.name), "%s", UINPUT_DEV_NAME);

	if (ioctl(fd, UI_DEV_SETUP, &setup) < 0) {
		logmsg("UI_DEV_SETUP failed: %s", strerror(errno));
		close(fd);
		return -1;
	}
	if (ioctl(fd, UI_DEV_CREATE) < 0) {
		logmsg("UI_DEV_CREATE failed: %s", strerror(errno));
		close(fd);
		return -1;
	}

	g_uinput_fd = fd;
	g_uinput_devnode[0] = '\0';

	/* Resolve our own /dev/input/eventN so status/tests can read it back. */
	for (i = 0; i < MAX_EVDEV; i++) {
		char name[256];

		snprintf(node, sizeof(node), "/dev/input/event%d", i);
		int t = open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (t < 0)
			continue;
		memset(name, 0, sizeof(name));
		if (ioctl(t, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
		    strcmp(name, UINPUT_DEV_NAME) == 0) {
			snprintf(g_uinput_devnode, sizeof(g_uinput_devnode),
				 "%s", node);
			close(t);
			break;
		}
		close(t);
	}

	logmsg("uinput passthrough created: %s node=%s (vendor=%04x product=%04x)",
	       UINPUT_DEV_NAME,
	       g_uinput_devnode[0] ? g_uinput_devnode : "(not yet enumerated)",
	       U2604_KBD_UINPUT_VENDOR, U2604_KBD_UINPUT_PRODUCT);
	return 0;
}

static void uinput_destroy(void)
{
	if (g_uinput_fd < 0)
		return;
	if (ioctl(g_uinput_fd, UI_DEV_DESTROY) < 0)
		logmsg("UI_DEV_DESTROY failed: %s", strerror(errno));
	close(g_uinput_fd);
	g_uinput_fd = -1;
	logmsg("uinput passthrough destroyed");
}

/*
 * Emit one key edge (KEY + SYN) on the passthrough device.
 *
 * `value` is forwarded verbatim (1 = down, 0 = up): the daemon must never
 * synthesise the opposite edge itself. Pairing is the bridge's job, because only
 * the bridge knows whether the physical key is still held; a daemon that
 * auto-released would break every held HyperOS key, and one that auto-tapped
 * would emit a spurious edge on the release.
 */
static int uinput_emit(uint32_t code, uint32_t value)
{
	struct input_event ev[2];
	int n = 0;

	if (g_uinput_fd < 0)
		return -1;

	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_KEY;
	ev[0].code = (uint16_t)code;
	ev[0].value = (int32_t)value;
	ev[1].type = EV_SYN;
	ev[1].code = SYN_REPORT;
	ev[1].value = 0;
	n = (int)sizeof(struct input_event) * 2;

	if (write(g_uinput_fd, ev, (size_t)n) != n) {
		logmsg("uinput write failed: %s", strerror(errno));
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Device discovery                                                    */
/* ------------------------------------------------------------------ */

static int name_is_forbidden(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(u2604_kbd_forbidden_names) /
			sizeof(u2604_kbd_forbidden_names[0]); i++) {
		const char *f = u2604_kbd_forbidden_names[i];
		if (strncmp(name, f, strlen(f)) == 0)
			return 1;
	}
	return 0;
}

/*
 * Reads EVIOCGNAME and rejects anything that is not one of the two exact names
 * we were told to grab. A touchscreen (INPUT_PROP_DIRECT) is an unconditional
 * veto, and our own uinput device is excluded by name.
 */
static int probe_device(const char *path, char *name_out, size_t name_len)
{
	unsigned long propbits[(INPUT_PROP_MAX / (8 * sizeof(unsigned long))) + 2];
	char name[256];
	int fd;
	int is_direct;
	size_t i;

	fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return 0;

	memset(name, 0, sizeof(name));
	if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) < 0) {
		close(fd);
		return 0;
	}

	memset(propbits, 0, sizeof(propbits));
	if (ioctl(fd, EVIOCGPROP(sizeof(propbits)), propbits) < 0)
		memset(propbits, 0, sizeof(propbits));
	close(fd);

#define BIT_TEST(arr, bit) \
	(((arr)[(bit) / (8 * sizeof(unsigned long))] >> ((bit) % (8 * sizeof(unsigned long)))) & 1UL)
	is_direct = (int)BIT_TEST(propbits, INPUT_PROP_DIRECT);
#undef BIT_TEST

	if (is_direct)
		return 0;
	if (name_is_forbidden(name))
		return 0;
	if (strcmp(name, UINPUT_DEV_NAME) == 0)
		return 0;

	for (i = 0; i < U2604_KBD_DEVS_MAX; i++) {
		if (strcmp(name, g_slots[i].want_name) == 0) {
			snprintf(name_out, name_len, "%s", name);
			return 1;
		}
	}
	return 0;
}

static void discover_devices(void)
{
	char path[64];
	char name[64];
	int i, s;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
		if (g_slots[s].found)
			continue;
		for (i = 0; i < MAX_EVDEV; i++) {
			snprintf(path, sizeof(path), "/dev/input/event%d", i);
			if (access(path, F_OK) != 0)
				continue;
			name[0] = '\0';
			if (!probe_device(path, name, sizeof(name)))
				continue;
			if (strcmp(name, g_slots[s].want_name) != 0)
				continue;

			snprintf(g_slots[s].path, sizeof(g_slots[s].path), "%s", path);
			snprintf(g_slots[s].name, sizeof(g_slots[s].name), "%s", name);
			g_slots[s].found = 1;
			g_slots[s].grab_fail_logged = 0;
			logmsg("discovered slot%d: %s (%s)", s, path, name);
			break;
		}
	}
}

/* Drop a slot's discovery record when its node vanished. */
static void forget_slot(int s, const char *why)
{
	if (!g_slots[s].found)
		return;
	logmsg("slot%d lost %s (%s)", s, g_slots[s].path, why);
	g_slots[s].found = 0;
	g_slots[s].path[0] = '\0';
	g_slots[s].name[0] = '\0';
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
 * Full /proc readdir costs ~8 ms of kernel time (829 entries on this tablet).
 * Doing that five times a second is what made the old daemon burn 30% CPU.
 *
 * Steady state therefore only probes the newest ANLAND_SCAN_WINDOW pids the
 * kernel has allocated (the last field of /proc/loadavg is the highest pid in
 * use).  A freshly started com.anland.consumer always has one of the highest
 * pids, so it is found on the very next 2 s tick; the opens are one syscall
 * each and most fail with ENOENT before any read, so rchar stays at a few
 * bytes per second.  A full readdir runs every ANLAND_FULL_SCAN_MS to catch
 * anything that fell out of the window (and on pid wrap / first use).
 */
static pid_t scan_anland_pid(void)
{
	pid_t last = read_last_pid();
	pid_t best = 0;
	pid_t pid;
	pid_t first;
	int64_t now = mono_ms();

	if (last <= 0 ||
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
			p = scan_anland_pid();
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
		snprintf(path, sizeof(path), "/proc/%d/oom_score_adj",
			 (int)g_anland_pid);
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
		if (fr.mode != g_focus_logged_mode ||
		    (fr.mode == U2604_FOCUS_MODE_FREEFORM &&
		     fg != g_anland_fg)) {
			logmsg("focus: mode=%s oom=%d fg=%d (%s)",
			       u2604_focus_mode_name(fr.mode), oom, fg,
			       fr.reason ? fr.reason : "?");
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

static int send_msg_with_fd(int sock, const struct u2604_kbd_msg *m, int fd)
{
	struct msghdr msg;
	struct iovec iov;
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct cmsghdr *cm;
	ssize_t n;

	memset(&msg, 0, sizeof(msg));
	memset(cbuf, 0, sizeof(cbuf));

	iov.iov_base = (void *)m;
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

static void fill_dev_fields(struct u2604_kbd_msg *m, int s)
{
	m->slot = (uint32_t)s;
	if (g_slots[s].path[0]) {
		struct stat st;
		if (stat(g_slots[s].path, &st) == 0) {
			m->major = (uint32_t)major(st.st_rdev);
			m->minor = (uint32_t)minor(st.st_rdev);
		}
	}
	snprintf(m->dev_path, sizeof(m->dev_path), "%s", g_slots[s].path);
	snprintf(m->dev_name, sizeof(m->dev_name), "%s", g_slots[s].name);
}

static void send_ungrab(int s)
{
	struct u2604_kbd_msg m;

	if (g_client_fd < 0)
		return;

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_UNGRAB;
	fill_dev_fields(&m, s);

	if (send_msg_with_fd(g_client_fd, &m, -1) < 0) {
		if (errno != EPIPE && errno != ECONNRESET)
			logmsg("slot%d UNGRAB send failed: %s", s, strerror(errno));
	} else {
		logmsg("slot%d sent UNGRAB to container", s);
	}
}

static void send_release_all(void)
{
	struct u2604_kbd_msg m;

	if (g_client_fd < 0)
		return;

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_RELEASE_ALL;

	if (send_msg_with_fd(g_client_fd, &m, -1) < 0) {
		if (errno != EPIPE && errno != ECONNRESET)
			logmsg("RELEASE_ALL send failed: %s", strerror(errno));
	} else {
		logmsg("sent RELEASE_ALL to container");
	}
}

static void slot_release(int s, const char *why)
{
	int had = (g_slots[s].ev_fd >= 0);

	if (g_slots[s].ev_fd >= 0) {
		if (ioctl(g_slots[s].ev_fd, EVIOCREVOKE, 0) < 0) {
			int e = errno;
			logmsg("slot%d EVIOCREVOKE failed (%s); falling back to EVIOCGRAB,0",
			       s, strerror(e));
			if (ioctl(g_slots[s].ev_fd, EVIOCGRAB, 0) < 0)
				logmsg("slot%d EVIOCGRAB,0 also failed: %s",
				       s, strerror(errno));
			else
				logmsg("slot%d released grab via EVIOCGRAB,0", s);
		} else {
			logmsg("slot%d revoked grab via EVIOCREVOKE", s);
		}
		close(g_slots[s].ev_fd);
		g_slots[s].ev_fd = -1;
	}

	send_ungrab(s);

	if (had)
		logmsg("UNGRABBED slot%d %s (%s)", s, g_slots[s].path, why);
}

static void do_ungrab_all(const char *why)
{
	int s;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++)
		slot_release(s, why);
	/* Belt and braces: even if a slot was already released, make sure the
	 * container has dropped every key it thinks is held. */
	send_release_all();
}

static void slot_try_grab(int s)
{
	struct u2604_kbd_msg m;
	struct stat st;
	int fd;

	if (g_slots[s].ev_fd >= 0 || !g_slots[s].found)
		return;

	fd = open(g_slots[s].path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		if (!g_slots[s].grab_fail_logged)
			logmsg("slot%d open(%s) failed: %s", s, g_slots[s].path,
			       strerror(errno));
		g_slots[s].grab_fail_logged = 1;
		return;
	}

	if (fstat(fd, &st) < 0 || !S_ISCHR(st.st_mode)) {
		logmsg("slot%d fstat(%s) failed / not a char device", s,
		       g_slots[s].path);
		close(fd);
		return;
	}

	if (ioctl(fd, EVIOCGRAB, 1) < 0) {
		if (!g_slots[s].grab_fail_logged)
			logmsg("slot%d EVIOCGRAB(1) on %s failed: %s", s,
			       g_slots[s].path, strerror(errno));
		g_slots[s].grab_fail_logged = 1;
		close(fd);
		return;
	}

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_GRAB;
	fill_dev_fields(&m, s);

	if (send_msg_with_fd(g_client_fd, &m, fd) < 0) {
		logmsg("slot%d GRAB send failed: %s; releasing", s,
		       strerror(errno));
		if (ioctl(fd, EVIOCREVOKE, 0) < 0)
			(void)ioctl(fd, EVIOCGRAB, 0);
		close(fd);
		return;
	}

	g_slots[s].ev_fd = fd;
	g_slots[s].grab_fail_logged = 0;
	logmsg("GRABBED slot%d %s (%s) rdev=%u:%u -> container",
	       s, g_slots[s].path, g_slots[s].name, m.major, m.minor);
}

/* ------------------------------------------------------------------ */
/* Container -> host requests                                          */
/* ------------------------------------------------------------------ */

static void handle_client_message(const struct u2604_kbd_msg *m)
{
	switch (m->type) {
	case U2604_KBD_MSG_HOST_KEY:
		if (m->code >= KEY_CNT) {
			logmsg("HOST_KEY with out-of-range code %u ignored", m->code);
			return;
		}
		if (!u2604_kbd_hyperos_code_allowed((uint16_t)m->code)) {
			/* Only the codes the map routes to HyperOS may ever be
			 * injected - the same set this daemon advertises on
			 * its uinput device. Anything else is a protocol
			 * error, not a feature. */
			logmsg("HOST_KEY code %u rejected (not a HyperOS-routed code)",
			       m->code);
			return;
		}
		if (uinput_create() < 0) {
			logmsg("HOST_KEY dropped: no uinput device");
			return;
		}
		if (uinput_emit(m->code, m->value ? 1u : 0u) == 0) {
			g_uinput_injected++;
			logmsg("uinput inject code %u value=%u", m->code,
			       m->value ? 1u : 0u);
		}
		break;
	default:
		logmsg("unexpected message type %u from container", m->type);
		break;
	}
}

/* ------------------------------------------------------------------ */
/* Control socket                                                      */
/* ------------------------------------------------------------------ */

static void status_line(char *buf, size_t len, const char *prefix)
{
	int s;
	int grabbed = 1;
	int found = 0;
	size_t off;
	int n;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
		if (g_slots[s].found)
			found = 1;
		if (g_slots[s].ev_fd < 0)
			grabbed = 0;
	}

	n = snprintf(buf, len,
		     "%senabled=%d grabbed=%d client_connected=%d anland_fg=%d "
		     "screen_on=%d anland_pid=%d found=%d",
		     prefix,
		     g_enabled,
		     (grabbed && found) ? 1 : 0,
		     g_client_fd >= 0 ? 1 : 0,
		     g_anland_fg,
		     g_screen_on,
		     (int)g_anland_pid,
		     found);
	if (n < 0 || (size_t)n >= len)
		return;
	off = (size_t)n;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
		const char *st = g_slots[s].ev_fd >= 0 ? "grabbed" :
				 g_slots[s].found ? "idle" : "absent";
		n = snprintf(buf + off, len - off, " %s=%s:%s(%s)",
			     s == U2604_KBD_SLOT_KBD ? "kbd" : "consumer",
			     st,
			     g_slots[s].path[0] ? g_slots[s].path : "-",
			     g_slots[s].name[0] ? g_slots[s].name : "-");
		if (n < 0 || (size_t)n >= len - off)
			return;
		off += (size_t)n;
	}

	n = snprintf(buf + off, len - off,
		     " uinput=%s node=%s injected=%lu"
		     " focus=%s oom=%d probe=%s probes=%lu",
		     g_uinput_fd >= 0 ? "ok" : "none",
		     g_uinput_devnode[0] ? g_uinput_devnode : "-",
		     g_uinput_injected,
		     u2604_focus_mode_name(g_focus_mode),
		     g_anland_oom,
		     u2604_focus_probe_name(g_focus_status),
		     g_focus.n_probes);
	if (n < 0 || (size_t)n >= len - off)
		return;
	snprintf(buf + off + (size_t)n, len - off - (size_t)n, "\n");
}

static void handle_ctl_line(int fd, char *line)
{
	char reply[768];
	char *p = line;
	size_t n;
	int s;

	while (*p == ' ' || *p == '\t')
		p++;
	n = strlen(p);
	while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' ||
			 p[n - 1] == ' ' || p[n - 1] == '\t'))
		p[--n] = '\0';

	if (strcmp(p, "on") == 0) {
		g_enabled = 1;
		logmsg("ctl: on");
		if (g_client_fd >= 0 && g_anland_fg && g_screen_on) {
			for (s = 0; s < U2604_KBD_DEVS_MAX; s++)
				slot_try_grab(s);
		}
		status_line(reply, sizeof(reply), "OK ");
	} else if (strcmp(p, "off") == 0) {
		g_enabled = 0;
		logmsg("ctl: off");
		do_ungrab_all("ctl off");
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
	(void)chmod(path, 0666);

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
		"usage: u2604-kbd-grabd [--socket PATH] [--ctl PATH]\n"
		"                       [--log PATH] [--pidfile PATH]\n"
		"                       [--enabled 0|1] [--no-uinput]\n"
		"                       [--dump-map] [--probe-focus]\n");
}

/*
 * Print the routing table and the derived HyperOS capability set, then exit.
 *
 * This exists so the host binary can be checked against u2604_kbd_map.h on the
 * device without a keyboard attached and without grabbing anything: what it
 * prints is by construction the same list uinput_create() advertises and the
 * same list handle_client_message() accepts.
 */
static int dump_map(void)
{
	unsigned i, n;
	uint16_t codes[U2604_KBD_MAX_HYPEROS];

	printf("bare F-row (Fn NOT held) - hardware shortcut codes:\n");
	for (i = 0; i < U2604_KBD_N_BARE; i++)
		printf("  in=%3u out=%3u route=%-7s phys=F%-2u %s\n",
		       u2604_kbd_rules_bare[i].in_code,
		       u2604_kbd_rules_bare[i].out_code,
		       u2604_kbd_route_name(u2604_kbd_rules_bare[i].route),
		       (unsigned)u2604_kbd_rules_bare[i].phys + 1u,
		       u2604_kbd_rules_bare[i].label);

	printf("Fn+F-row (Fn held) - plain F-keys, passed through:\n");
	for (i = 0; i < U2604_KBD_N_FN; i++)
		printf("  in=%3u out=%3u route=%-7s phys=F%-2u %s\n",
		       u2604_kbd_rules_fn[i].in_code,
		       u2604_kbd_rules_fn[i].out_code,
		       u2604_kbd_route_name(u2604_kbd_rules_fn[i].route),
		       (unsigned)u2604_kbd_rules_fn[i].phys + 1u,
		       u2604_kbd_rules_fn[i].label);

	n = u2604_kbd_hyperos_codes(codes, U2604_KBD_MAX_HYPEROS);
	printf("uinput capability set (%u codes, identical to the HOST_KEY "
	       "whitelist):\n", n);
	for (i = 0; i < n; i++)
		printf("  %u%s", codes[i], i + 1 == n ? "\n" : " ");
	return 0;
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	/* listen + ctl + client + one per device slot + control connections */
	struct pollfd pfds[4 + U2604_KBD_DEVS_MAX + MAX_CTL_CONNS];
	int no_uinput = 0;
	int probe_only = 0;
	int i, s;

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
		else if (strcmp(argv[i], "--no-uinput") == 0)
			no_uinput = 1;
		else if (strcmp(argv[i], "--dump-map") == 0)
			return dump_map();
		else if (strcmp(argv[i], "--probe-focus") == 0)
			probe_only = 1;
		else if (strcmp(argv[i], "--help") == 0 ||
			 strcmp(argv[i], "-h") == 0) {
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

	for (i = 0; i < MAX_CTL_CONNS; i++)
		g_ctl_conns[i].fd = -1;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	/* T19 focus resolution: full-screen fast path + small-window probe. */
	u2604_focus_init(&g_focus, ANLAND_CMDLINE);
	u2604_focus_dumpsys_init(&g_focus_probe, g_focus.package,
				 U2604_FOCUS_CMD_DEFAULT);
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
	logmsg("u2604-kbd-grabd starting (enabled=%d data=%s ctl=%s)",
	       g_enabled, g_data_sock, g_ctl_sock);
	logmsg("focus: package=%s interval=%dms timeout=%dms ttl=%dms band=%d..%d%s",
	       g_focus.package, g_focus.interval_ms, g_focus.timeout_ms,
	       g_focus.ttl_ms, g_focus.oom_lo, g_focus.oom_hi,
	       g_focus.enable ? "" : " (probe disabled)");

	g_listen_fd = make_unix_socket(g_data_sock, SOCK_SEQPACKET, 1);
	if (g_listen_fd < 0)
		return 1;
	g_ctl_fd = make_unix_socket(g_ctl_sock, SOCK_STREAM, 8);
	if (g_ctl_fd < 0) {
		close(g_listen_fd);
		unlink(g_data_sock);
		return 1;
	}

	/* The passthrough device is created eagerly so HyperOS already knows the
	 * node before the first HyperOS-routed key arrives (a device created
	 * lazily can miss the very first key). */
	if (!no_uinput)
		(void)uinput_create();

	while (!g_stop) {
		int nfds = 0;
		int rc;
		int timeout_ms;
		int idx_listen, idx_ctl, idx_client;
		int ev_start;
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

		ev_start = nfds;
		for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
			pfds[nfds].fd = g_slots[s].ev_fd;
			pfds[nfds].events = 0; /* POLLERR/POLLHUP always reported */
			nfds++;
		}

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
			g_anland_pid, g_anland_oom, any_slot_missing(),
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
				set_cloexec_nonblock(fd);
				if (g_client_fd >= 0) {
					logmsg("new container client replaces stale client");
					do_ungrab_all("client replaced");
					close(g_client_fd);
				}
				g_client_fd = fd;
				logmsg("container client connected (fd=%d)", fd);
				/*
				 * The idle loop did not touch sysfs, /proc or
				 * /dev/input while no bridge was attached.
				 * Refresh everything once right now so the
				 * connection is seamless.
				 */
				update_screen();
				update_anland(1);
				discover_devices();
				g_last_disc_ms = mono_ms();
			}
		}

		/* ---- control listener ---- */
		if (pfds[idx_ctl].revents & POLLIN) {
			int fd = accept(g_ctl_fd, NULL, NULL);
			if (fd >= 0) {
				int slot = -1;
				set_cloexec_nonblock(fd);
				for (j = 0; j < MAX_CTL_CONNS; j++) {
					if (g_ctl_conns[j].fd < 0) {
						slot = j;
						break;
					}
				}
				if (slot < 0) {
					close(g_ctl_conns[0].fd);
					g_ctl_conns[0].fd = -1;
					slot = 0;
				}
				g_ctl_conns[slot].fd = fd;
				g_ctl_conns[slot].deadline =
					time(NULL) + CTL_CONN_TIMEOUT_S;
			}
		}

		/* ---- control connections ---- */
		for (j = 0; j < MAX_CTL_CONNS; j++) {
			struct ctl_conn *c = &g_ctl_conns[j];
			short rev;

			if (c->fd < 0)
				continue;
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

		/* ---- container client traffic / hangup ---- */
		if (g_client_fd >= 0 && pfds[idx_client].fd == g_client_fd) {
			short rev = pfds[idx_client].revents;

			if (rev & (POLLHUP | POLLERR | POLLRDHUP | POLLNVAL)) {
				logmsg("container client disconnected");
				do_ungrab_all("client gone");
				close(g_client_fd);
				g_client_fd = -1;
				g_last_scan_ms = 0;
				g_last_disc_ms = 0;
				reset_for_no_client();
			} else if (rev & POLLIN) {
				struct u2604_kbd_msg m;
				char cbuf[CMSG_SPACE(sizeof(int))];
				struct msghdr msg;
				struct iovec iov;
				struct cmsghdr *cm;
				ssize_t n;

				memset(&msg, 0, sizeof(msg));
				memset(cbuf, 0, sizeof(cbuf));
				memset(&m, 0, sizeof(m));
				iov.iov_base = &m;
				iov.iov_len = sizeof(m);
				msg.msg_iov = &iov;
				msg.msg_iovlen = 1;
				msg.msg_control = cbuf;
				msg.msg_controllen = sizeof(cbuf);

				n = recvmsg(g_client_fd, &msg, 0);
				if (n == 0) {
					logmsg("container client closed");
					do_ungrab_all("client gone");
					close(g_client_fd);
					g_client_fd = -1;
					g_last_scan_ms = 0;
					g_last_disc_ms = 0;
					reset_for_no_client();
				} else if (n == (ssize_t)sizeof(m)) {
					for (cm = CMSG_FIRSTHDR(&msg); cm;
					     cm = CMSG_NXTHDR(&msg, cm)) {
						if (cm->cmsg_level == SOL_SOCKET &&
						    cm->cmsg_type == SCM_RIGHTS &&
						    cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
							int xfd = -1;
							memcpy(&xfd, CMSG_DATA(cm),
							       sizeof(int));
							if (xfd >= 0)
								close(xfd);
						}
					}
					handle_client_message(&m);
				} else if (n < 0) {
					if (errno != EAGAIN && errno != EWOULDBLOCK &&
					    errno != EINTR)
						logmsg("recvmsg(client) failed: %s",
						       strerror(errno));
				}
			}
		}

		/* ---- grabbed fd error / hangup (keyboard detached) ---- */
		for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
			if (g_slots[s].ev_fd < 0)
				continue;
			if (pfds[ev_start + s].fd != g_slots[s].ev_fd)
				continue;
			if (pfds[ev_start + s].revents &
			    (POLLERR | POLLHUP | POLLNVAL)) {
				logmsg("slot%d grabbed fd error/hangup (keyboard detached?)", s);
				slot_release(s, "evdev hangup");
				forget_slot(s, "evdev hangup");
				/* POLLHUP/POLLERR: rescan immediately, then
				 * fall back to the 2 s retry cadence. */
				discover_devices();
				g_last_disc_ms = mono_ms();
			}
		}

		/* ---- periodic environment refresh ---- */
		if (g_client_fd >= 0) {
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
				if (g_focus_logged_mode !=
				    U2604_FOCUS_MODE_OFF) {
					logmsg("focus: mode=off oom=-1 fg=0 (screen off)");
					g_focus_logged_mode =
						U2604_FOCUS_MODE_OFF;
				}
			} else {
				int force_disc = 0;

				update_anland(0);

				for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
					struct stat st;
					if (g_slots[s].ev_fd >= 0 &&
					    stat(g_slots[s].path, &st) < 0) {
						logmsg("slot%d device node %s vanished",
						       s, g_slots[s].path);
						slot_release(s,
							     "device vanished");
						forget_slot(s,
							    "device vanished");
						force_disc = 1;
					}
				}

				if (force_disc) {
					discover_devices();
					g_last_disc_ms = mono_ms();
				} else if (any_slot_missing()) {
					int64_t now = mono_ms();
					if (should_discover(now,
							    g_last_disc_ms, 1,
							    0)) {
						discover_devices();
						g_last_disc_ms = now;
					}
				}
			}

			{
				int want = g_enabled && g_client_fd >= 0 &&
					   g_anland_fg && g_screen_on;
				int any_grabbed = 0;

				for (s = 0; s < U2604_KBD_DEVS_MAX; s++)
					if (g_slots[s].ev_fd >= 0)
						any_grabbed = 1;

				if (want) {
					for (s = 0; s < U2604_KBD_DEVS_MAX;
					     s++)
						slot_try_grab(s);
				} else if (any_grabbed) {
					const char *why =
						!g_enabled    ? "disabled" :
						g_client_fd < 0 ? "no client" :
						!g_anland_fg ? "anland not foreground" :
							       "screen off";
					do_ungrab_all(why);
				}
			}
		} else {
			reset_for_no_client();
		}
	}

	logmsg("shutting down");
	u2604_focus_shutdown(&g_focus);
	do_ungrab_all("daemon exit");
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
	uinput_destroy();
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

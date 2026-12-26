/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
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
 *                  HOST_KEY and SET_LED come back the other way)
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
#include <sys/wait.h>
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
/* Xiaomi/Nanosic keyboard MCU needs a short quiet window after KEY_CAPSLOCK
 * release before it accepts the new HID LED output report. */
#define CAPSLOCK_LED_SETTLE_MS 30
/*
 * Xiaomi Nanosic keyboard cover physical Caps Lock LED path.
 *
 * Verified from live HyperOS /system_ext/framework/miui-services.jar
 * (CapsLockLightFeature + IICCommandMaker + IICProtocolDispatcher) and
 * /vendor/lib/modules/nanosic_driver.ko, and confirmed on hardware:
 *   - EV_LED/LED_CAPSL on /dev/input/event8 only updates Linux's software
 *     input_dev LED bit; it does NOT reach the keyboard MCU.
 *   - HyperOS sends a 68-byte IICCommandMaker frame (AA 42 32 00 4E 31 80 38
 *     2E 01 <value> <sum> 00...) through the keyboardnanoapp AIDL HAL, which
 *     writes bytes [2..67] (66 bytes) to /dev/nanodev0.
 *   - The kernel's Nanosic_chardev_fops_write() forwards exactly 66-byte
 *     writes to Nanosic_i2c_write(); the MCU ACKs with a 0x2E echo.
 *   - CapsLockLightFeature values: 0xFC = off, 0xFD = on (protocol cmd 0x2E).
 * The guard below only enables this for the Nanosic virtual HID keyboard
 * (name "Xiaomi Keyboard", HID 0006:15d9:00a3) so normal USB/BT keyboards
 * continue to use standard EV_LED/LED_CAPSL only.
 */
#define NANOSIC_NANODEV_PATH      "/dev/nanodev0"
#define NANOSIC_INPUT_SYSFS_ROOT  "/sys/class/input"
#define NANOSIC_HID_VENDOR        0x15d9
#define NANOSIC_HID_PRODUCT       0x00a3
#define NANOSIC_HID_BUSTYPE       0x0006
#define NANOSIC_CMD_LEN           66
#define NANOSIC_CMD_CAPSLOCK      0x2E
#define NANOSIC_VAL_CAPSLOCK_OFF  0xFC
#define NANOSIC_VAL_CAPSLOCK_ON   0xFD

/*
 * Bidirectional Caps Lock sync with HyperOS.
 *
 * HyperOS keeps the authoritative Caps Lock state of the Xiaomi Keyboard in
 * its InputReader KeyboardInputMapper MetaState: bit 0x00100000 =
 * META_CAPS_LOCK_ON.  `dumpsys input` prints it in the
 *   Device <id>: Xiaomi Keyboard
 * section (one MetaState line per associated KeyboardInputMapper; they track
 * together, and any one carrying 0x00100000 means Caps Lock is ON).
 *
 * We only ever read it at the exact focus grab/ungrab transition, never while
 * idle, and bound the subprocess with a short poll deadline so a wedged
 * dumpsys can never stall the daemon.  U2604_HYPEROS_CAPS_FILE /
 * U2604_HYPEROS_CAPS_CMD / U2604_HYPEROS_CAPS_TIMEOUT_MS exist for unit tests.
 *
 * Toggling HyperOS's real state (Container -> HyperOS, on leaving Anland
 * while the screen is on) is done by writing one KEY_CAPSLOCK press+release to
 * the now-ungrabbed /dev/input/eventN node.  This kernel's evdev write injects
 * the key into input core exactly like a physical Caps Lock press: Android's
 * Xiaomi Keyboard MetaState flips 0 <-> 0x00100000 deterministically, which
 * also fixes HyperOS typing case.  It is only ever done AFTER EVIOCREVOKE and
 * close, so Android receives it and the container never sees it.
 */
#define HYPEROS_DEVICE_NAME       "Xiaomi Keyboard"
#define HYPEROS_META_CAPS_LOCK_ON 0x00100000UL
#define HYPEROS_CAPS_TIMEOUT_MS   1000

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
	int   writable;          /* ev_fd opened O_RDWR (false = sysfs LED fallback) */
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
static unsigned char g_uinput_held[KEY_CNT]; /* keys currently down on uinput */

/*
 * Caps Lock LED state for the Xiaomi Keyboard collection (slot 0).
 * g_ubuntu_capslock is the latest state requested by the container; it is
 * cached across focus changes so a re-grab or keyboard hotplug immediately
 * restores it (and is cleared from hardware on every ungrab).
 */
static int g_ubuntu_capslock;       /* requested by Ubuntu: 0 or 1 */
static int g_hw_capslock = -1;      /* last state applied to the LED (-1 unknown) */
static int g_led_warned;            /* rate-limit for LED apply errors */
static int g_android_capslock = -1; /* cached HyperOS MetaState (0/1/-1 unknown) */
static unsigned long g_hyperos_caps_reads;
static unsigned long g_hyperos_caps_toggles;
static unsigned long g_sync_to_container;
/*
 * The Xiaomi keyboard firmware shows a brighter LED while Caps Lock is
 * physically held and only settles the host LED state on release; HID LED
 * output reports sent during the hold (or in the first few ms after release)
 * are ignored/overridden.  The container bridge relays the raw KEY_CAPSLOCK
 * down/up edges; any requested LED change is deferred until release + settle.
 */
static int g_capslock_key_held;
static int64_t g_capslock_settle_until_ms;
static int g_caps_led_pending;
static int64_t g_caps_led_due_ms = -1;
static int g_caps_led_defer_logged;

/* Focus transition state for the bidirectional Caps Lock sync. */
static int g_prev_want;
static int g_enter_sync_pending;
static int g_enter_caps_read_done;
static int g_enter_android_caps = -1;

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

/*
 * Pure policy: only a focus exit while the screen is on (and the daemon is
 * enabled with a live container bridge) may sync Container -> HyperOS.
 * Screen off / sleep / kbd-grab off / client gone / shutdown must never touch
 * HyperOS's Caps Lock state.
 */
static int focus_exit_should_sync(int screen_on, int anland_fg, int enabled,
				  int has_client)
{
	return screen_on && !anland_fg && enabled && has_client;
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
	g_capslock_key_held = 0;
	g_capslock_settle_until_ms = 0;
	g_caps_led_pending = 0;
	g_caps_led_due_ms = -1;
	g_caps_led_defer_logged = 0;
	g_prev_want = 0;
	g_enter_sync_pending = 0;
	g_enter_caps_read_done = 0;
	g_enter_android_caps = -1;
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
	memset(g_uinput_held, 0, sizeof(g_uinput_held));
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
	if (code < KEY_CNT && (value == 0 || value == 1))
		g_uinput_held[code] = (unsigned char)value;
	return 0;
}

/*
 * Release every HyperOS-routed key still held on our uinput device.  Needed
 * when the container client disconnects mid-press: the bridge normally sends
 * the matching value=0, but a crash/SIGKILL leaves the press injected into
 * HyperOS forever (stuck modifier / shortcut key).
 */
static void uinput_release_held(void)
{
	unsigned code;
	int released = 0;

	for (code = 0; code < KEY_CNT; code++) {
		if (!g_uinput_held[code])
			continue;
		g_uinput_held[code] = 0;
		if (g_uinput_fd >= 0 && uinput_emit(code, 0) == 0) {
			released++;
			logmsg("uinput released held key %u", code);
		}
	}
	if (released)
		logmsg("uinput released %d held key(s)", released);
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
			if (name_len > 0) {
				size_t n = strnlen(name, name_len - 1);

				memcpy(name_out, name, n);
				name_out[n] = '\0';
			}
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

/*
 * /proc/<tid> for non-leader threads also exposes the process cmdline, so a
 * scan over numeric /proc entries can otherwise match a random worker thread
 * (e.g. hwuiTask0) instead of the main process.  Only accept thread-group
 * leaders: Tgid in /proc/<pid>/status must equal pid.
 */
static int pid_is_group_leader(pid_t pid)
{
	char path[64];
	char buf[512];
	char *p, *end = NULL;
	ssize_t n;
	long tgid;
	int fd;

	snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	p = strstr(buf, "Tgid:");
	if (!p)
		return 0;
	p += 5;
	while (*p == ' ' || *p == '\t')
		p++;
	tgid = strtol(p, &end, 10);
	if (end == p)
		return 0;
	return tgid == (long)pid;
}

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

	if (strncmp(buf, ANLAND_CMDLINE, strlen(ANLAND_CMDLINE)) != 0)
		return 0;
	return pid_is_group_leader(pid);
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
		 * The foreground Anland process may have been allocated well
		 * before the current 64-PID tail (after a container restart it
		 * can be hundreds of PIDs behind), so an empty incremental
		 * scan must fall back to a full scan immediately instead of
		 * waiting up to 60 s for ANLAND_FULL_SCAN_MS.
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

/* ------------------------------------------------------------------ */
/* Hardware Caps Lock LED on "Xiaomi Keyboard"                         */
/* ------------------------------------------------------------------ */
/*
 * Caps Lock LED has two layers:
 *   1. Standard Linux input LED state: EV_LED/LED_CAPSL + SYN written to the
 *      grabbed evdev node (or sysfs brightness fallback when O_RDWR fails).
 *      This is all a normal USB/BT keyboard needs.
 *   2. Physical LED on the Xiaomi Nanosic keyboard cover: the MCU ignores
 *      EV_LED; it requires the verified 66-byte /dev/nanodev0 I2C command
 *      (see the NANOSIC_* comment above).  This is sent only when the
 *      Nanosic HID identity guard matches, never for other keyboards.
 */
static void led_fill_caps_event(struct input_event ev[2], int on)
{
	memset(ev, 0, sizeof(struct input_event) * 2);
	ev[0].type = EV_LED;
	ev[0].code = LED_CAPSL;
	ev[0].value = on ? 1 : 0;
	ev[1].type = EV_SYN;
	ev[1].code = SYN_REPORT;
	ev[1].value = 0;
}

static int led_write_evdev_fd(int fd, int on)
{
	struct input_event ev[2];
	ssize_t n;

	if (fd < 0) {
		errno = EBADF;
		return -1;
	}
	led_fill_caps_event(ev, on);
	do {
		n = write(fd, ev, sizeof(ev));
	} while (n < 0 && errno == EINTR);
	if (n == (ssize_t)sizeof(ev))
		return 0;
	if (n >= 0)
		errno = EIO;
	return -1;
}

static int read_trimmed_file(const char *path, char *buf, size_t len)
{
	ssize_t n;
	int fd;

	if (len == 0)
		return -1;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = '\0';
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
			 buf[n - 1] == ' ' || buf[n - 1] == '\t'))
		buf[--n] = '\0';
	return 0;
}

/*
 * Strict identity guard for the Xiaomi Nanosic keyboard cover.
 *
 * The cover's virtual HID keyboard is "Xiaomi Keyboard" with input id
 * bustype=0006 (BUS_VIRTUAL), vendor=15d9, product=00a3.  A USB or Bluetooth
 * keyboard has a different bustype and vendor/product, so it can never match
 * even if its name were spoofed.  U2604_INPUT_SYSFS_ROOT overrides the sysfs
 * root for unit tests only.
 */
static int led_nanosic_is_supported(void)
{
	int s = U2604_KBD_SLOT_KBD;
	const char *root = getenv("U2604_INPUT_SYSFS_ROOT");
	const char *base;
	char path[512];
	char buf[64];
	char *end;
	long vendor, product, bustype;

	if (!g_slots[s].found ||
	    strcmp(g_slots[s].name, U2604_KBD_DEV_KBD) != 0 ||
	    !g_slots[s].path[0])
		return 0;
	base = strrchr(g_slots[s].path, '/');
	base = base ? base + 1 : g_slots[s].path;
	if (!root || !*root)
		root = NANOSIC_INPUT_SYSFS_ROOT;

	snprintf(path, sizeof(path), "%s/%s/device/id/vendor", root, base);
	if (read_trimmed_file(path, buf, sizeof(buf)) != 0)
		return 0;
	vendor = strtol(buf, &end, 16);
	if (end == buf)
		return 0;

	snprintf(path, sizeof(path), "%s/%s/device/id/product", root, base);
	if (read_trimmed_file(path, buf, sizeof(buf)) != 0)
		return 0;
	product = strtol(buf, &end, 16);
	if (end == buf)
		return 0;

	snprintf(path, sizeof(path), "%s/%s/device/id/bustype", root, base);
	if (read_trimmed_file(path, buf, sizeof(buf)) != 0)
		return 0;
	bustype = strtol(buf, &end, 16);
	if (end == buf)
		return 0;

	return vendor == NANOSIC_HID_VENDOR &&
	       product == NANOSIC_HID_PRODUCT &&
	       bustype == NANOSIC_HID_BUSTYPE;
}

/*
 * Send the exact verified HyperOS CapsLock LED frame to /dev/nanodev0.
 *
 * The 68-byte IICCommandMaker long frame is
 *   AA 42 32 00 4E 31 80 38 2E 01 <value> <sum> 00..00
 * with sum = sum(bytes[4..10]) & 0xff.  The HAL strips AA 42 and writes the
 * remaining 66 bytes to /dev/nanodev0; the kernel's Nanosic_chardev_fops_write
 * requires a 66-byte write to call Nanosic_i2c_write().  We therefore write
 * bytes [2..67] directly, identical to the HAL write.  No arbitrary bytes can
 * be sent: only value 0xFC (off) or 0xFD (on) with the fixed header/checksum.
 */
static int led_nanosic_write(int on)
{
	const char *path = getenv("U2604_NANODEV_PATH");
	unsigned char pkt[NANOSIC_CMD_LEN];
	unsigned int sum = 0;
	ssize_t n;
	int fd, i, saved_errno;

	if (!path || !*path)
		path = NANOSIC_NANODEV_PATH;
	memset(pkt, 0, sizeof(pkt));
	pkt[0] = 0x32;
	pkt[1] = 0x00;
	pkt[2] = 0x4E;
	pkt[3] = 0x31;
	pkt[4] = 0x80;
	pkt[5] = 0x38;
	pkt[6] = NANOSIC_CMD_CAPSLOCK;
	pkt[7] = 0x01;
	pkt[8] = on ? NANOSIC_VAL_CAPSLOCK_ON : NANOSIC_VAL_CAPSLOCK_OFF;
	for (i = 2; i <= 8; i++)
		sum += pkt[i];
	pkt[9] = (unsigned char)(sum & 0xFF);

	fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return -1;
	do {
		n = write(fd, pkt, sizeof(pkt));
	} while (n < 0 && errno == EINTR);
	saved_errno = errno;
	close(fd);
	if (n == (ssize_t)sizeof(pkt))
		return 0;
	errno = n < 0 ? saved_errno : EIO;
	return -1;
}

/*
 * Locate the sysfs LED for the "Xiaomi Keyboard" input device.  The LED name
 * (input8::capslock on this tablet) follows the input device index, not the
 * event index, so resolve it by matching device/name instead of hard-coding.
 * U2604_LED_SYSFS_DIR overrides the /sys/class/leds root for unit tests.
 */
static int led_sysfs_resolve(char *path, size_t len)
{
	const char *root = getenv("U2604_LED_SYSFS_DIR");
	const char *want = g_slots[U2604_KBD_SLOT_KBD].name[0] ?
			   g_slots[U2604_KBD_SLOT_KBD].name : U2604_KBD_DEV_KBD;
	DIR *d;
	struct dirent *de;

	if (!root || !*root)
		root = "/sys/class/leds";
	d = opendir(root);
	if (!d)
		return -1;
	while ((de = readdir(d)) != NULL) {
		char name_path[512];
		char bright_path[512];
		char name[128];

		if (!strstr(de->d_name, "::capslock"))
			continue;
		snprintf(name_path, sizeof(name_path), "%s/%s/device/name",
			 root, de->d_name);
		if (read_trimmed_file(name_path, name, sizeof(name)) != 0 ||
		    strcmp(name, want) != 0)
			continue;
		snprintf(bright_path, sizeof(bright_path),
			 "%s/%s/brightness", root, de->d_name);
		closedir(d);
		snprintf(path, len, "%s", bright_path);
		return 0;
	}
	closedir(d);
	return -1;
}

static int led_write_sysfs(int on)
{
	char path[512];
	char buf[8];
	size_t len;
	ssize_t n;
	int fd;

	if (led_sysfs_resolve(path, sizeof(path)) != 0) {
		errno = ENOENT;
		return -1;
	}
	fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	len = (size_t)snprintf(buf, sizeof(buf), "%d\n", on ? 1 : 0);
	do {
		n = write(fd, buf, len);
	} while (n < 0 && errno == EINTR);
	close(fd);
	if (n != (ssize_t)len) {
		if (n >= 0)
			errno = EIO;
		return -1;
	}
	return 0;
}

static int led_apply_capslock(int on, const char *why)
{
	int s = U2604_KBD_SLOT_KBD;
	int rc = -1;
	int prev = g_hw_capslock;
	int saved_errno = 0;
	const char *via = "evdev";
	int nano;
	int nano_ok = 1;

	on = on ? 1 : 0;
	if (g_slots[s].ev_fd < 0)
		return -1;

	if (g_slots[s].writable) {
		if (led_write_evdev_fd(g_slots[s].ev_fd, on) == 0)
			rc = 0;
		else
			saved_errno = errno;
	}
	if (rc < 0) {
		via = "sysfs";
		if (led_write_sysfs(on) == 0)
			rc = 0;
		else if (!saved_errno)
			saved_errno = errno;
	}
	nano = led_nanosic_is_supported();
	if (nano && led_nanosic_write(on) != 0) {
		nano_ok = 0;
		if (!saved_errno)
			saved_errno = errno;
	}
	if (rc < 0 || !nano_ok) {
		if (!g_led_warned) {
			logmsg("LED capslock=%d apply failed (%s): %s", on, why,
			       strerror(saved_errno ? saved_errno : errno));
			g_led_warned = 1;
		}
		return -1;
	}
	g_led_warned = 0;
	g_hw_capslock = on;
	if (prev != on)
		logmsg("LED capslock=%d applied via %s%s (%s)", on, via,
		       nano ? "+nanosic" : "", why);
	return 0;
}

/*
 * Apply a Caps Lock LED state request, deferring it while the physical key is
 * held or the post-release MCU settle window is still open.  The pending
 * state is always re-read from g_ubuntu_capslock when the timer fires, so a
 * burst of presses can never apply a stale intermediate state.
 */
static int led_request_capslock(int on, const char *why)
{
	int s = U2604_KBD_SLOT_KBD;
	int64_t now;

	on = on ? 1 : 0;
	if (g_slots[s].ev_fd < 0) {
		g_caps_led_pending = 0;
		g_caps_led_due_ms = -1;
		g_caps_led_defer_logged = 0;
		return -1;
	}
	now = mono_ms();
	if (g_capslock_key_held || now < g_capslock_settle_until_ms) {
		g_caps_led_pending = 1;
		g_caps_led_due_ms = g_capslock_key_held ?
				    -1 : g_capslock_settle_until_ms;
		if (!g_caps_led_defer_logged) {
			logmsg("LED capslock=%d deferred (%s; %s)", on, why,
			       g_capslock_key_held ? "capslock key held" :
			       "post-release settle");
			g_caps_led_defer_logged = 1;
		}
		return 0;
	}
	g_caps_led_pending = 0;
	g_caps_led_due_ms = -1;
	g_caps_led_defer_logged = 0;
	return led_apply_capslock(on, why);
}

static void handle_capslock_key_state(int down)
{
	int s = U2604_KBD_SLOT_KBD;

	if (down) {
		if (!g_capslock_key_held)
			logmsg("CapsLock key down (LED writes deferred)");
		g_capslock_key_held = 1;
		g_caps_led_due_ms = -1; /* keep pending, hold the timer */
		return;
	}
	if (g_capslock_key_held)
		logmsg("CapsLock key up (LED settle %dms)",
		       CAPSLOCK_LED_SETTLE_MS);
	g_capslock_key_held = 0;
	g_capslock_settle_until_ms = mono_ms() + CAPSLOCK_LED_SETTLE_MS;
	if (g_slots[s].ev_fd >= 0 &&
	    (g_caps_led_pending ||
	     g_ubuntu_capslock != g_hw_capslock)) {
		g_caps_led_pending = 1;
		g_caps_led_due_ms = g_capslock_settle_until_ms;
	}
}

static void led_service_pending(void)
{
	int s = U2604_KBD_SLOT_KBD;

	if (!g_caps_led_pending || g_capslock_key_held)
		return;
	if (g_caps_led_due_ms >= 0 && mono_ms() < g_caps_led_due_ms)
		return;
	g_caps_led_pending = 0;
	g_caps_led_due_ms = -1;
	g_caps_led_defer_logged = 0;
	if (g_slots[s].ev_fd >= 0)
		(void)led_apply_capslock(g_ubuntu_capslock,
					 "post-release settle");
}

/* Keep poll() from sleeping past a pending LED settle deadline. */
static int led_timer_timeout_ms(int timeout_ms)
{
	int64_t now, delta;

	if (!g_caps_led_pending || g_capslock_key_held ||
	    g_caps_led_due_ms < 0)
		return timeout_ms;
	now = mono_ms();
	delta = g_caps_led_due_ms - now;
	if (delta < 0)
		delta = 0;
	if (delta > 60000)
		delta = 60000;
	if (timeout_ms < 0 || delta < timeout_ms)
		return (int)delta;
	return timeout_ms;
}

/*
 * The LED belongs to the host's grabbed fd: clear it before EVIOCREVOKE so
 * returning to HyperOS never leaves Caps Lock lit from the Ubuntu session.
 */
static void led_clear_on_release(int s, const char *why)
{
	int nano, nano_ok = 1;
	int cleared = 0;
	int saved_errno = 0;
	const char *via = NULL;

	if (s != U2604_KBD_SLOT_KBD || g_slots[s].ev_fd < 0)
		return;
	if (g_hw_capslock == 0)
		return;
	if (g_slots[s].writable &&
	    led_write_evdev_fd(g_slots[s].ev_fd, 0) == 0) {
		cleared = 1;
		via = "evdev";
	} else if (led_write_sysfs(0) == 0) {
		cleared = 1;
		via = "sysfs";
	} else {
		saved_errno = errno;
	}
	nano = led_nanosic_is_supported();
	if (nano && led_nanosic_write(0) != 0) {
		nano_ok = 0;
		if (!saved_errno)
			saved_errno = errno;
	}
	if (cleared && nano_ok) {
		g_hw_capslock = 0;
		logmsg("LED capslock=0 cleared via %s%s (%s)", via,
		       nano ? "+nanosic" : "", why);
	} else {
		g_hw_capslock = -1;
		logmsg("LED capslock=0 clear failed (%s): %s", why,
		       strerror(saved_errno ? saved_errno : EIO));
	}
}

/*
 * Apply the Caps Lock LED after the grab has been released (focus exit).
 * Unlike led_apply_capslock() this works with slot ev_fd == -1 by opening the
 * device node only for the EV_LED write, then closing it.  The Nanosic MCU
 * frame is still written to /dev/nanodev0 under the same strict HID guard.
 * The physical LED is NEVER unconditionally cleared to 0 on focus exit: it is
 * set to the state HyperOS just inherited from the container.
 */
static int led_apply_capslock_released(int on, const char *why)
{
	int s = U2604_KBD_SLOT_KBD;
	int rc = -1;
	int saved_errno = 0;
	int prev = g_hw_capslock;
	const char *via = "evdev";
	int nano;
	int nano_ok = 1;
	int fd;

	on = on ? 1 : 0;
	if (g_slots[s].ev_fd >= 0)
		return led_apply_capslock(on, why);
	if (!g_slots[s].path[0]) {
		errno = ENOENT;
		return -1;
	}

	/*
	 * O_APPEND is a no-op for evdev character nodes; it lets the unit
	 * test capture the EV_LED write after the toggle write in a regular
	 * file without losing either sequence.
	 */
	fd = open(g_slots[s].path,
		  O_RDWR | O_NONBLOCK | O_APPEND | O_CLOEXEC);
	if (fd >= 0) {
		if (led_write_evdev_fd(fd, on) == 0)
			rc = 0;
		else
			saved_errno = errno;
		close(fd);
	} else {
		saved_errno = errno;
	}
	if (rc < 0) {
		via = "sysfs";
		if (led_write_sysfs(on) == 0)
			rc = 0;
		else if (!saved_errno)
			saved_errno = errno;
	}
	nano = led_nanosic_is_supported();
	if (nano && led_nanosic_write(on) != 0) {
		nano_ok = 0;
		if (!saved_errno)
			saved_errno = errno;
	}
	if (rc < 0 || !nano_ok) {
		if (!g_led_warned) {
			logmsg("LED capslock=%d apply failed (%s): %s", on, why,
			       strerror(saved_errno ? saved_errno : errno));
			g_led_warned = 1;
		}
		return -1;
	}
	g_led_warned = 0;
	g_hw_capslock = on;
	if (prev != on)
		logmsg("LED capslock=%d applied via %s%s (%s)", on, via,
		       nano ? "+nanosic" : "", why);
	else
		logmsg("LED capslock=%d confirmed via %s%s (%s)", on, via,
		       nano ? "+nanosic" : "", why);
	return 0;
}

/* ------------------------------------------------------------------ */
/* HyperOS Caps Lock state read / toggle (focus transitions only)     */
/* ------------------------------------------------------------------ */

struct hyperos_caps_parser {
	int found;
	int in_section;
	int caps_on;
	int meta_lines;
	char partial[512];
	size_t partial_len;
};

static void hyperos_caps_parse_line(struct hyperos_caps_parser *p,
				    const char *line)
{
	static const char suffix[] = ": " HYPEROS_DEVICE_NAME;
	size_t len = strlen(line);
	const char *m;
	unsigned long v;

	while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
			   line[len - 1] == ' ' || line[len - 1] == '\t'))
		len--;

	if (len >= 9 && strncmp(line, "  Device ", 9) == 0) {
		p->in_section = 0;
		if (len >= sizeof(suffix) - 1 &&
		    strncmp(line + len - (sizeof(suffix) - 1),
			    suffix, sizeof(suffix) - 1) == 0) {
			p->in_section = 1;
			p->found = 1;
		}
	}
	if (!p->in_section)
		return;

	m = strstr(line, "MetaState:");
	if (!m)
		return;
	m += strlen("MetaState:");
	while (*m == ' ' || *m == '\t')
		m++;
	v = strtoul(m, NULL, 0);
	p->meta_lines++;
	if (v & HYPEROS_META_CAPS_LOCK_ON)
		p->caps_on = 1;
}

static void hyperos_caps_parse_chunk(struct hyperos_caps_parser *p,
				     const char *data, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		char c = data[i];

		if (c == '\n') {
			p->partial[p->partial_len] = '\0';
			hyperos_caps_parse_line(p, p->partial);
			p->partial_len = 0;
		} else if (p->partial_len + 1 < sizeof(p->partial)) {
			p->partial[p->partial_len++] = c;
		}
		/* Overlong lines cannot be Device headers or MetaState lines;
		 * keep the buffer full and drop the rest until '\n'. */
	}
}

/*
 * Parse a dumpsys-input stream from fd with a hard deadline.
 * Returns 0/1 (caps off/on), -1 (parse/read error / device not found),
 * -2 (deadline exceeded).
 */
static int hyperos_caps_parse_fd(int fd, int timeout_ms)
{
	struct hyperos_caps_parser p;
	char buf[4096];
	int64_t deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : 1);

	memset(&p, 0, sizeof(p));
	for (;;) {
		struct pollfd pfd;
		int remain = (int)(deadline - mono_ms());
		int pr;
		ssize_t n;

		if (remain <= 0)
			return -2;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		pr = poll(&pfd, 1, remain);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (pr == 0)
			return -2;
		n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN ||
			    errno == EWOULDBLOCK)
				continue;
			return -1;
		}
		if (n == 0)
			break;
		hyperos_caps_parse_chunk(&p, buf, (size_t)n);
	}
	if (p.partial_len > 0) {
		p.partial[p.partial_len] = '\0';
		hyperos_caps_parse_line(&p, p.partial);
	}
	if (!p.found)
		return -1;
	return p.caps_on ? 1 : 0;
}

/*
 * Read HyperOS's authoritative Caps Lock state from `dumpsys input`.
 * Bounded, fork+exec+pipe+poll, no shell, no blocking wait on a wedged child.
 * Returns 0/1 or -1 on any failure (caller must not toggle on failure).
 */
static int hyperos_caps_query(void)
{
	const char *file = getenv("U2604_HYPEROS_CAPS_FILE");
	const char *cmd = getenv("U2604_HYPEROS_CAPS_CMD");
	const char *tmo_s = getenv("U2604_HYPEROS_CAPS_TIMEOUT_MS");
	int timeout_ms = HYPEROS_CAPS_TIMEOUT_MS;
	int pfd[2];
	pid_t pid;
	int rc;
	int st = 0;
	int done = 0;
	int spins;

	if (tmo_s && *tmo_s) {
		int t = atoi(tmo_s);
		if (t > 0)
			timeout_ms = t;
	}
	g_hyperos_caps_reads++;

	if (file && *file) {
		int fd = open(file, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

		if (fd < 0) {
			logmsg("HyperOS caps read open(%s) failed: %s", file,
			       strerror(errno));
			return -1;
		}
		rc = hyperos_caps_parse_fd(fd, timeout_ms);
		close(fd);
		if (rc == -2) {
			logmsg("HyperOS caps read timed out (%s)", file);
			return -1;
		}
		if (rc < 0) {
			logmsg("HyperOS caps read failed (%s): no %s MetaState",
			       file, HYPEROS_DEVICE_NAME);
			return -1;
		}
		return rc;
	}

	if (!cmd || !*cmd)
		cmd = "dumpsys";
	if (pipe(pfd) < 0) {
		logmsg("HyperOS caps read pipe failed: %s", strerror(errno));
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		logmsg("HyperOS caps read fork failed: %s", strerror(errno));
		close(pfd[0]);
		close(pfd[1]);
		return -1;
	}
	if (pid == 0) {
		int devnull;

		close(pfd[0]);
		if (dup2(pfd[1], STDOUT_FILENO) < 0)
			_exit(127);
		close(pfd[1]);
		devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
		if (devnull >= 0) {
			(void)dup2(devnull, STDERR_FILENO);
			if (devnull > 2)
				close(devnull);
		}
		execlp(cmd, cmd, "input", (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	rc = hyperos_caps_parse_fd(pfd[0], timeout_ms);
	close(pfd[0]);

	if (rc == -2)
		(void)kill(pid, SIGKILL);
	else {
		for (spins = 0; spins < 50; spins++) {
			pid_t r = waitpid(pid, &st, WNOHANG);

			if (r == pid || (r < 0 && errno == ECHILD)) {
				done = 1;
				break;
			}
			usleep(1000);
		}
		if (!done)
			(void)kill(pid, SIGKILL);
	}
	if (!done) {
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
	}
	if (rc == -2) {
		logmsg("HyperOS caps read timed out after %d ms", timeout_ms);
		return -1;
	}
	if (rc < 0) {
		logmsg("HyperOS caps read failed: no %s MetaState",
		       HYPEROS_DEVICE_NAME);
		return -1;
	}
	return rc;
}

/*
 * Toggle HyperOS's real Caps Lock state by writing one KEY_CAPSLOCK
 * press+release to the now-ungrabbed Xiaomi Keyboard evdev node.  Verified on
 * this tablet: Android's MetaState flips 0 <-> 0x00100000 deterministically.
 */
static int hyperos_caps_toggle_once(const char *path)
{
	struct input_event ev[4];
	ssize_t n;
	int fd;

	if (!path || !*path)
		return -1;
	fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		logmsg("HyperOS caps toggle open(%s) failed: %s", path,
		       strerror(errno));
		return -1;
	}
	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_KEY;
	ev[0].code = KEY_CAPSLOCK;
	ev[0].value = 1;
	ev[1].type = EV_SYN;
	ev[1].code = SYN_REPORT;
	ev[2].type = EV_KEY;
	ev[2].code = KEY_CAPSLOCK;
	ev[2].value = 0;
	ev[3].type = EV_SYN;
	ev[3].code = SYN_REPORT;
	do {
		n = write(fd, ev, sizeof(ev));
	} while (n < 0 && errno == EINTR);
	if (n != (ssize_t)sizeof(ev)) {
		logmsg("HyperOS caps toggle write(%s) failed: %s", path,
		       n < 0 ? strerror(errno) : "short write");
		close(fd);
		return -1;
	}
	close(fd);
	g_hyperos_caps_toggles++;
	return 0;
}

/*
 * Container -> HyperOS sync, run once after the grab has been released on a
 * focus exit while the screen is on.  Reads HyperOS's real state, toggles it
 * once if it differs from Ubuntu's cached state, and then forces the physical
 * LED to Ubuntu's state (never an unconditional clear to 0).
 */
static void focus_exit_sync_hyperos(void)
{
	int s = U2604_KBD_SLOT_KBD;
	int ac;

	if (!g_slots[s].found) {
		logmsg("caps sync (container->HyperOS): Xiaomi Keyboard absent");
		return;
	}
	ac = hyperos_caps_query();
	if (ac < 0) {
		logmsg("caps sync (container->HyperOS): HyperOS read failed; "
		       "no toggle, Ubuntu=%d", g_ubuntu_capslock);
	} else {
		g_android_capslock = ac;
		if (ac != g_ubuntu_capslock) {
			if (hyperos_caps_toggle_once(g_slots[s].path) == 0) {
				g_android_capslock = g_ubuntu_capslock;
				logmsg("caps sync (container->HyperOS): toggled "
				       "HyperOS %d -> %d (Ubuntu)", ac,
				       g_ubuntu_capslock);
			} else {
				logmsg("caps sync (container->HyperOS): toggle "
				       "failed; HyperOS stays %d, Ubuntu=%d",
				       ac, g_ubuntu_capslock);
			}
		} else {
			logmsg("caps sync (container->HyperOS): already equal "
			       "(%d)", ac);
		}
	}
	(void)led_apply_capslock_released(g_ubuntu_capslock, "focus exit");
}

static int send_msg_with_fd(int sock, struct u2604_kbd_msg *m, int fd)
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

static void close_all_cmsg_fds(struct msghdr *msg)
{
	struct cmsghdr *cm;

	if (!msg || !msg->msg_control)
		return;
	for (cm = CMSG_FIRSTHDR(msg); cm; cm = CMSG_NXTHDR(msg, cm)) {
		size_t nfds, i;
		unsigned char *data;

		if (cm->cmsg_level != SOL_SOCKET ||
		    cm->cmsg_type != SCM_RIGHTS)
			continue;
		if (cm->cmsg_len < CMSG_LEN(0))
			continue;
		nfds = (size_t)(cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		data = (unsigned char *)CMSG_DATA(cm);
		for (i = 0; i < nfds; i++) {
			int xfd = -1;

			memcpy(&xfd, data + i * sizeof(int), sizeof(int));
			if (xfd >= 0)
				close(xfd);
		}
	}
}

static int allow_nonroot_test(void)
{
	const char *e = getenv("U2604_ALLOW_NONROOT_TEST");

	return e && strcmp(e, "1") == 0;
}

/*
 * Rejection log throttle: a misbehaving local client that keeps reconnecting
 * must never be able to flood the log file (the pre-fix daemon wrote 575k
 * lines / 37 MB in two minutes).  At most one line every 5 s, plus a short
 * accept backoff so the listener cannot be spun at full speed either.
 */
#define PEER_REJECT_LOG_INTERVAL_MS 5000
#define PEER_REJECT_BACKOFF_US      50000
static int64_t g_last_peer_reject_log_ms = -1;

static int should_log_peer_reject(int64_t now_ms, int64_t last_ms)
{
	if (last_ms < 0)
		return 1;
	return now_ms - last_ms >= PEER_REJECT_LOG_INTERVAL_MS;
}

static void reject_peer(const char *what, uid_t uid)
{
	int64_t now = mono_ms();

	if (should_log_peer_reject(now, g_last_peer_reject_log_ms)) {
		g_last_peer_reject_log_ms = now;
		logmsg("rejected %s connection from uid %u", what, (unsigned)uid);
	}
	usleep(PEER_REJECT_BACKOFF_US);
}

/*
 * Container-side consumers: mutter and the GNOME extension run as uid 1000;
 * root is also allowed.  Android third-party apps (uid >= 10000) and the adb
 * shell (uid 2000) are rejected.  A SO_PEERCRED pid <= 0 means the peer is
 * already gone or the credential is unusable, so it is rejected too.
 */
static int peer_uid_allowed(int fd, uid_t *uid_out)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return 0;
	if (uid_out)
		*uid_out = cred.uid;
	if (cred.pid <= 0)
		return 0;
	if (allow_nonroot_test())
		return 1;
	return cred.uid == 0 || cred.uid == 1000;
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

static void send_sync_capslock(int desired)
{
	struct u2604_kbd_msg m;

	if (g_client_fd < 0)
		return;
	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_SYNC_CAPSLOCK;
	m.slot = U2604_KBD_SLOT_KBD;
	m.value = desired ? 1u : 0u;
	if (send_msg_with_fd(g_client_fd, &m, -1) < 0) {
		logmsg("SYNC_CAPSLOCK(%d) send failed: %s", desired,
		       strerror(errno));
	} else {
		g_sync_to_container++;
		logmsg("sent SYNC_CAPSLOCK(%d) to container", desired);
	}
}

static void slot_release_ex(int s, const char *why, int clear_led)
{
	int had = (g_slots[s].ev_fd >= 0);

	if (s == U2604_KBD_SLOT_KBD) {
		g_capslock_key_held = 0;
		g_capslock_settle_until_ms = 0;
		g_caps_led_pending = 0;
		g_caps_led_due_ms = -1;
		g_caps_led_defer_logged = 0;
	}
	if (s == U2604_KBD_SLOT_KBD && clear_led)
		led_clear_on_release(s, why);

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
		g_slots[s].writable = 0;
	}

	send_ungrab(s);

	if (had)
		logmsg("UNGRABBED slot%d %s (%s)", s, g_slots[s].path, why);
}

static void slot_release(int s, const char *why)
{
	slot_release_ex(s, why, 1);
}

static void do_ungrab_all(const char *why)
{
	int s;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++)
		slot_release(s, why);
	uinput_release_held();
	/* Belt and braces: even if a slot was already released, make sure the
	 * container has dropped every key it thinks is held. */
	send_release_all();
}

/*
 * Focus exit (Anland -> HyperOS) while the screen is on: release the grab
 * FIRST so Android can receive events, then sync HyperOS's real Caps Lock
 * state + physical LED to Ubuntu's cached state.  Unlike do_ungrab_all() this
 * never clears the LED to 0 on the way out.
 */
static void do_ungrab_all_focus_exit(const char *why)
{
	int s;

	for (s = 0; s < U2604_KBD_DEVS_MAX; s++)
		slot_release_ex(s, why, 0);
	uinput_release_held();
	send_release_all();
	focus_exit_sync_hyperos();
}

static void slot_try_grab(int s)
{
	struct u2604_kbd_msg m;
	struct stat st;
	int fd;
	int writable = 1;

	if (g_slots[s].ev_fd >= 0 || !g_slots[s].found)
		return;

	/*
	 * O_RDWR is required to write EV_LED/LED_CAPSL on the grabbed node for
	 * the Caps Lock LED.  If it is ever refused, keep the grab working
	 * read-only and let the LED path fall back to sysfs.
	 */
	fd = open(g_slots[s].path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		int rw_errno = errno;
		writable = 0;
		fd = open(g_slots[s].path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0)
			logmsg("slot%d %s opened O_RDONLY (O_RDWR: %s); LED uses sysfs fallback",
			       s, g_slots[s].path, strerror(rw_errno));
	}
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
	g_slots[s].writable = writable;
	g_slots[s].grab_fail_logged = 0;
	logmsg("GRABBED slot%d %s (%s) rdev=%u:%u -> container",
	       s, g_slots[s].path, g_slots[s].name, m.major, m.minor);

	/* Restore the container's Caps Lock LED state on every grab,
	 * including a hotplug re-grab while Anland stays foreground. */
	if (s == U2604_KBD_SLOT_KBD) {
		g_capslock_key_held = 0;
		g_capslock_settle_until_ms = 0;
		g_caps_led_pending = 0;
		g_caps_led_due_ms = -1;
		g_caps_led_defer_logged = 0;
		g_hw_capslock = -1; /* force-sync actual hardware on every grab */
		/*
		 * On a focus entry the authoritative LED state comes from
		 * focus_enter_sync_hyperos() (read before the grab); do not
		 * briefly flash the stale cached container state first.
		 * Hotplug re-grabs while Anland stays foreground have no
		 * pending entry sync and keep restoring the cached state.
		 */
		if (!g_enter_sync_pending)
			(void)led_apply_capslock(g_ubuntu_capslock, "grab");
	}
}

/*
 * HyperOS -> Container sync, run once after the keyboard has just been grabbed
 * on a focus entry.  `android_caps` was read BEFORE the grab (0/1, or -1 if
 * the bounded read failed).  If it differs from Ubuntu's cached XKB state we
 * ask the bridge to inject one synthetic KEY_CAPSLOCK tap into mutter; if it
 * already matches we do zero toggles and only force-sync the physical LED.
 */
static void focus_enter_sync_hyperos(int android_caps)
{
	if (android_caps < 0) {
		logmsg("caps sync (HyperOS->container): HyperOS read failed; "
		       "no toggle, Ubuntu=%d", g_ubuntu_capslock);
		if (g_slots[U2604_KBD_SLOT_KBD].ev_fd >= 0)
			(void)led_apply_capslock(g_ubuntu_capslock,
						 "focus enter fallback");
		return;
	}
	g_android_capslock = android_caps;
	if (android_caps != g_ubuntu_capslock) {
		logmsg("caps sync (HyperOS->container): HyperOS=%d != Ubuntu=%d; "
		       "syncing container", android_caps, g_ubuntu_capslock);
		send_sync_capslock(android_caps);
		if (g_slots[U2604_KBD_SLOT_KBD].ev_fd >= 0)
			(void)led_apply_capslock(android_caps,
						 "focus enter sync");
	} else {
		logmsg("caps sync (HyperOS->container): already equal (%d); "
		       "LED force-synced", android_caps);
		if (g_slots[U2604_KBD_SLOT_KBD].ev_fd >= 0)
			(void)led_apply_capslock(g_ubuntu_capslock,
						 "focus enter equal");
	}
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
	case U2604_KBD_MSG_SET_LED:
		if (m->code != U2604_KBD_LED_CAPSLOCK) {
			logmsg("SET_LED with unknown LED id %u ignored", m->code);
			return;
		}
		{
			int v = m->value ? 1 : 0;

			if (g_ubuntu_capslock != v) {
				g_ubuntu_capslock = v;
				logmsg("SET_LED capslock=%d from container", v);
			}
			(void)led_request_capslock(v, "container set-led");
		}
		break;
	case U2604_KBD_MSG_CAPSLOCK_KEY:
		if (m->code != KEY_CAPSLOCK) {
			logmsg("CAPSLOCK_KEY with unexpected code %u ignored",
			       m->code);
			return;
		}
		handle_capslock_key_state(m->value ? 1 : 0);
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
		     " focus=%s oom=%d probe=%s probes=%lu"
		     " capslock=%d led=%d android_caps=%d"
		     " caps_reads=%lu caps_toggles=%lu sync_to_container=%lu",
		     g_uinput_fd >= 0 ? "ok" : "none",
		     g_uinput_devnode[0] ? g_uinput_devnode : "-",
		     g_uinput_injected,
		     u2604_focus_mode_name(g_focus_mode),
		     g_anland_oom,
		     u2604_focus_probe_name(g_focus_status),
		     g_focus.n_probes,
		     g_ubuntu_capslock,
		     g_hw_capslock,
		     g_android_capslock,
		     g_hyperos_caps_reads,
		     g_hyperos_caps_toggles,
		     g_sync_to_container);
	if (n < 0 || (size_t)n >= len - off)
		return;
	snprintf(buf + off + (size_t)n, len - off - (size_t)n, "\n");
}

static void handle_ctl_line(int fd, char *line)
{
	char reply[768];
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
		/* The main loop performs the grab on its next pass so the
		 * focus-entry HyperOS Caps Lock sync runs first (read before
		 * grab, then grab, then sync). */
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
	} else if (strncmp(p, "set-led ", 8) == 0) {
		char *arg = p + 8;
		char *val = strchr(arg, ' ');
		int v = -1;

		if (val) {
			*val++ = '\0';
			while (*val == ' ' || *val == '\t')
				val++;
			if (strcmp(arg, "capslock") == 0) {
				if (strcmp(val, "1") == 0 ||
				    strcmp(val, "on") == 0)
					v = 1;
				else if (strcmp(val, "0") == 0 ||
					 strcmp(val, "off") == 0)
					v = 0;
			}
		}
		if (v < 0) {
			snprintf(reply, sizeof(reply),
				 "ERR usage: set-led capslock 0|1\n");
		} else {
			if (g_ubuntu_capslock != v) {
				g_ubuntu_capslock = v;
				logmsg("ctl: set-led capslock=%d", v);
			}
			(void)led_request_capslock(v, "ctl set-led");
			status_line(reply, sizeof(reply), "OK ");
		}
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
	(void)chmod(path, 0600);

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
	(void)chmod(g_data_sock, 0600);
	g_ctl_fd = make_unix_socket(g_ctl_sock, SOCK_STREAM, 8);
	if (g_ctl_fd < 0) {
		close(g_listen_fd);
		unlink(g_data_sock);
		return 1;
	}
	(void)chmod(g_ctl_sock, 0600);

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
		if (g_client_fd >= 0)
			timeout_ms = led_timer_timeout_ms(timeout_ms);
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
					reject_peer("container client", peer_uid);
					close(fd);
					goto skip_data_accept;
				}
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
skip_data_accept:
			;
		}

		/* ---- control listener ---- */
		if (pfds[idx_ctl].revents & POLLIN) {
			int fd = accept(g_ctl_fd, NULL, NULL);
			if (fd >= 0) {
				uid_t peer_uid = (uid_t)-1;
				int slot = -1;

				if (!peer_uid_allowed(fd, &peer_uid)) {
					reject_peer("ctl", peer_uid);
					close(fd);
					goto skip_ctl_accept;
				}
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
skip_ctl_accept:
			;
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
				char cbuf[CMSG_SPACE(sizeof(int) * 16)];
				struct msghdr msg;
				struct iovec iov;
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
					close_all_cmsg_fds(&msg);
					logmsg("container client closed");
					do_ungrab_all("client gone");
					close(g_client_fd);
					g_client_fd = -1;
					g_last_scan_ms = 0;
					g_last_disc_ms = 0;
					reset_for_no_client();
				} else if (n == (ssize_t)sizeof(m)) {
					close_all_cmsg_fds(&msg);
					handle_client_message(&m);
				} else if (n < 0) {
					close_all_cmsg_fds(&msg);
					if (errno != EAGAIN && errno != EWOULDBLOCK &&
					    errno != EINTR)
						logmsg("recvmsg(client) failed: %s",
						       strerror(errno));
				} else {
					close_all_cmsg_fds(&msg);
					logmsg("short message from container client (%zd bytes)",
					       n);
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

		if (g_client_fd >= 0)
			led_service_pending();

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

				/*
				 * Focus transitions are the ONLY places the
				 * HyperOS Caps Lock state is read or synced.
				 * Steady state stays untouched (T34).
				 */
				if (want && !g_prev_want) {
					g_enter_sync_pending = 1;
					g_enter_caps_read_done = 0;
					g_enter_android_caps = -1;
					logmsg("focus transition: entering Anland "
					       "(screen_on=%d)", g_screen_on);
				}
				if (!want) {
					g_enter_sync_pending = 0;
					g_enter_caps_read_done = 0;
					g_enter_android_caps = -1;
				}

				if (want) {
					/*
					 * Entering/focusing Anland: read
					 * HyperOS's Caps Lock state BEFORE
					 * grabbing, then grab, then sync
					 * Ubuntu's XKB state to it.
					 */
					if (g_enter_sync_pending &&
					    !g_enter_caps_read_done &&
					    g_slots[U2604_KBD_SLOT_KBD].ev_fd < 0 &&
					    g_slots[U2604_KBD_SLOT_KBD].found) {
						g_enter_android_caps =
							hyperos_caps_query();
						g_enter_caps_read_done = 1;
					}
					for (s = 0; s < U2604_KBD_DEVS_MAX;
					     s++)
						slot_try_grab(s);
					if (g_enter_sync_pending &&
					    g_slots[U2604_KBD_SLOT_KBD].ev_fd >= 0) {
						if (!g_enter_caps_read_done) {
							g_enter_android_caps =
								hyperos_caps_query();
							g_enter_caps_read_done = 1;
						}
						focus_enter_sync_hyperos(
							g_enter_android_caps);
						g_enter_sync_pending = 0;
						g_enter_caps_read_done = 0;
						g_enter_android_caps = -1;
					}
				} else if (any_grabbed) {
					const char *why =
						!g_enabled    ? "disabled" :
						g_client_fd < 0 ? "no client" :
						!g_anland_fg ? "anland not foreground" :
							       "screen off";
					int focus_exit = focus_exit_should_sync(
						g_screen_on, g_anland_fg,
						g_enabled, g_client_fd >= 0);

					if (focus_exit) {
						logmsg("focus transition: "
						       "leaving Anland; syncing "
						       "HyperOS Caps Lock");
						do_ungrab_all_focus_exit(why);
					} else {
						/*
						 * Screen off / disabled /
						 * no client / non-focus
						 * hangup: never touch
						 * HyperOS's caps state.
						 */
						do_ungrab_all(why);
					}
				}
				g_prev_want = want;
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

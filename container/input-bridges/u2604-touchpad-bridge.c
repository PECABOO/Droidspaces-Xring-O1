/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-touchpad-bridge - container-side touchpad bridge for ubuntu2604.
 *
 * Receives an EVIOCGRAB'd evdev fd from the Android host daemon
 * (`u2604-touchpad-grabd`) over /opt/mb-sock/touchpad.sock via SCM_RIGHTS,
 * feeds it to libinput through a custom `libinput_interface` (the fd is handed
 * over as-is, never reopened), translates every pointer / button /
 * finger-scroll / swipe / pinch / hold event into a fixed-size
 * `struct u2604_tp_event`, and streams those to mutter on
 * /run/u2604-touchpad-mutter.sock.
 *
 * SAFETY RULE (stage 1): this process only holds a connection to the host
 * daemon while at least one consumer is connected to the mutter socket. If the
 * consumer (gnome-shell / mutter, or a test client) goes away we drop the host
 * connection immediately, which makes the host revoke the grab and hand the
 * touchpad straight back to HyperOS. The user is never stranded.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <libinput.h>
#include <libudev.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "u2604_tp_proto.h"
#include "u2604_tp_xlate.h"
#include "u2604_tp_mt.h"
#include "u2604_tp_3fg.h"

#define MAX_CONSUMERS 4
#define CONFIG_PATH   "/etc/ubuntu2604-touchpad.conf"

/* Defaults, overridable from CONFIG_PATH. */
static int   cfg_tap_enabled     = 1;
static int   cfg_tap_drag        = 1;
static int   cfg_natural_scroll  = 1;
static int   cfg_dwt             = 0;
static double cfg_accel_speed    = 0.2;
/*
 * Geometry-derived swipe scaling (3-finger audit):
 *
 * The Xiaomi Touch panel reports raw ABS_MT_POSITION_X/Y over 0..3683 x
 * 0..2175 (true hardware resolution 33x37 units/mm -> 111.6x58.8mm). The
 * desktop is 3200x2136 @ 2x HiDPI = 1600x1068 logical px; workspace
 * baseDistance is 1600 + 100*2 = 1800 logical px, overview distance is
 * screen_height = 1068 logical px. GNOME Shell's TouchpadSwipeGesture
 * divides deltas by its fixed 400 (horizontal) / 300 (vertical) base, so the
 * bridge converts raw centroid deltas to those units:
 *
 *     units_x = raw_dx * (400 * GAIN * sensitivity_x) / raw_max_x
 *     units_y = raw_dy * (300 * GAIN * sensitivity_y) / raw_max_y
 *
 * GAIN=2.5 shrinks GNOME's hard-coded 16-unit activation deadzone from
 * 4.5mm to 1.78mm; the extension multiplies by touchpad-speed=0.4 so the
 * net drag is 1:1 (full touchpad travel == 1 full workspace/overview).
 * Legacy SWIPE_SCALE_X/Y values were calibrated for libinput's 1000dpi
 * normalized units after the resolution override (and 5.24 was 35x too
 * sensitive); they are accepted but ignored with a warning.
 */
static double cfg_sensitivity_x = 1.0;
static double cfg_sensitivity_y = 1.0;
static double cfg_legacy_scale  = -1.0;
/*
 * Per-event tracing is off by default: every logmsg() does a fprintf() plus an
 * fflush() on stderr, i.e. a synchronous write() per touchpad frame (~125 Hz).
 * That is enough to stall the event loop and make 3-finger swipes feel sticky.
 * Set DEBUG=1 in CONFIG_PATH to get it back.
 */
static int    cfg_debug          = 0;
/*
 * 0 = leave the kernel resolution alone (old behaviour). Overridable with
 * SIZE_OVERRIDE=0/1 in CONFIG_PATH for A/B testing without a rebuild.
 */
static int    cfg_size_override  = 1;

static volatile sig_atomic_t g_stop;

/*
 * Debug/validation overrides. Unset in production, so the service behaves
 * exactly as specified; set them to exercise the translation layer against a
 * local (uinput) device instead of the host-grabbed one.
 *   U2604_TP_MUTTER_SOCK  alternate consumer socket path
 *   U2604_TP_LOCAL_DEV    attach this evdev node directly, skip the host
 */
static const char *g_mutter_sock = U2604_TP_MUTTER_SOCK;
static const char *g_local_dev;

static int g_listen_fd = -1;      /* consumer socket */
static int g_consumers[MAX_CONSUMERS];
static int g_n_consumers;

static int g_host_fd = -1;        /* /opt/mb-sock/touchpad.sock */

static struct libinput *g_li;
static struct libinput_device *g_li_dev;
/*
 * Set when libinput reported DEVICE_REMOVED for g_li_dev. The host revokes the
 * evdev fd with EVIOCREVOKE before it sends UNGRAB, so libinput usually notices
 * the removal first; calling libinput_path_remove_device() on a device libinput
 * has already dropped crashes.
 */
static int g_dev_removed;
static int g_released;

/*
 * Kernel absinfo resolution as it was before override_abs_resolution() ran,
 * so teardown can put the device back exactly as we found it. Zero means
 * "nothing to restore".
 */
static int g_saved_res[4];

/* The evdev fd handed to us by the host, owned by libinput after add_device. */
static int g_ev_fd = -1;
static int g_ev_fd_handed_over;

static char g_dev_path[128];
static unsigned g_major, g_minor;

/*
 * Raw 3-finger path (Stage B-PC): g_mt_fd is a PRIVATE evdev fd opened from
 * g_dev_path (never a dup of the host/libinput fd), used for ioctl-only MT
 * sampling (EVIOCGMTSLOTS / EVIOCGKEY). See shared/u2604_tp_mt.h.
 *
 * Why private: dup() would share the evdev_client with libinput. On this
 * kernel EVIOCGKEY on an evdev_client that is also read by libinput drops
 * pending EV_KEY events (BTN_TOUCH / BTN_TOOL_*) from the shared client
 * queue; libinput then loses touch begin/end state and emits no 1-finger
 * pointer motion, tap/click or 2-finger scroll, while EVIOCGMTSLOTS-based
 * 3-finger swipes keep working. A separately opened fd has its own
 * evdev_client and the same ioctls are harmless (verified empirically).
 */
static int g_mt_fd = -1;
static int g_mt_slots = 0;
static int g_raw_ok = 0;
static double g_raw_max_x = U2604_TP_RAW_DEFAULT_MAX_X;
static double g_raw_max_y = U2604_TP_RAW_DEFAULT_MAX_Y;
static double g_hw_res_x = 33.0;
static double g_hw_res_y = 37.0;
static double g_eff_res_x = 54.0;
static double g_eff_res_y = 60.0;
static struct u2604_tp_mt_state g_mt_state;
static struct u2604_tp_3fg_state g_3fg_state;
static struct u2604_tp_3fg_config g_3fg_cfg;
static uint64_t g_lib_last_motion_us;

/* ------------------------------------------------------------------ */
/* Logging                                                             */
/* ------------------------------------------------------------------ */

static void logmsg(const char *fmt, ...)
{
	va_list ap;
	char buf[1024];

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "u2604-touchpad-bridge: %s\n", buf);
	fflush(stderr);
}

static int allow_nonroot_test(void)
{
	const char *e = getenv("U2604_ALLOW_NONROOT_TEST");

	return e && strcmp(e, "1") == 0;
}

/* mutter runs as uid 1000 and root is also allowed; reject other local users
 * (a non-root local user could otherwise eavesdrop on touchpad input). */
static int peer_uid_allowed(int fd, uid_t *uid_out)
{
	struct ucred cred;
	socklen_t len = sizeof(cred);

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0)
		return 0;
	if (uid_out)
		*uid_out = cred.uid;
	if (allow_nonroot_test())
		return 1;
	return cred.uid == 0 || cred.uid == 1000;
}

static void restrict_sock_perms(const char *path)
{
	if (chmod(path, 0660) < 0)
		logmsg("chmod 0660 %s: %s", path, strerror(errno));
	if (geteuid() == 0) {
		if (chown(path, 0, 1000) < 0)
			logmsg("chown 0:1000 %s: %s", path, strerror(errno));
	}
}

/* ------------------------------------------------------------------ */
/* Geometry-derived scaling (3-finger audit)                            */
/* ------------------------------------------------------------------ */

static uint64_t mono_now_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000ull +
	       (uint64_t)(ts.tv_nsec / 1000L);
}

static int64_t mono_ms(void)
{
	return (int64_t)(mono_now_us() / 1000ull);
}

static double geometry_raw_to_units_x(double raw_dx)
{
	double gain = g_3fg_cfg.gain > 0.0 ? g_3fg_cfg.gain
					   : U2604_TP_DEFAULT_GAIN;
	double max_x = g_raw_max_x > 1.0
			       ? g_raw_max_x
			       : (double)U2604_TP_RAW_DEFAULT_MAX_X;
	double sens = cfg_sensitivity_x > 0.0 ? cfg_sensitivity_x : 1.0;

	return raw_dx * (U2604_TP_GNOME_BASE_W * gain * sens / max_x);
}

static double geometry_raw_to_units_y(double raw_dy)
{
	double gain = g_3fg_cfg.gain > 0.0 ? g_3fg_cfg.gain
					   : U2604_TP_DEFAULT_GAIN;
	double max_y = g_raw_max_y > 1.0
			       ? g_raw_max_y
			       : (double)U2604_TP_RAW_DEFAULT_MAX_Y;
	double sens = cfg_sensitivity_y > 0.0 ? cfg_sensitivity_y : 1.0;

	return raw_dy * (U2604_TP_GNOME_BASE_H * gain * sens / max_y);
}

/*
 * libinput gesture deltas are normalized to 1000 dpi (39.37 units/mm on the
 * *reported* resolution). Convert back to raw MT units using the effective
 * (post-override) resolution and then apply the same geometry mapping as the
 * raw MT path. This keeps the libinput fallback numerically identical to the
 * raw path even if SIZE_OVERRIDE=0/1 changes the reported resolution.
 */
static double geometry_libinput_to_units_x(double norm_dx)
{
	double res = g_eff_res_x > 0.0 ? g_eff_res_x
				       : (g_hw_res_x > 0.0 ? g_hw_res_x : 33.0);
	double raw_eq = norm_dx * (25.4 * res / 1000.0);

	return geometry_raw_to_units_x(raw_eq);
}

static double geometry_libinput_to_units_y(double norm_dy)
{
	double res = g_eff_res_y > 0.0 ? g_eff_res_y
				       : (g_hw_res_y > 0.0 ? g_hw_res_y : 37.0);
	double raw_eq = norm_dy * (25.4 * res / 1000.0);

	return geometry_raw_to_units_y(raw_eq);
}

static void init_3fg_config(void)
{
	u2604_tp_3fg_default_config(&g_3fg_cfg);
	g_3fg_cfg.raw_max_x = g_raw_max_x;
	g_3fg_cfg.raw_max_y = g_raw_max_y;
	g_3fg_cfg.sensitivity_x = cfg_sensitivity_x;
	g_3fg_cfg.sensitivity_y = cfg_sensitivity_y;
}

/* ------------------------------------------------------------------ */
/* Config                                                              */
/* ------------------------------------------------------------------ */

static void load_config(void)
{
	FILE *f = fopen(CONFIG_PATH, "r");
	char line[256];

	if (!f) {
		logmsg("no %s, using defaults", CONFIG_PATH);
		return;
	}

	while (fgets(line, sizeof(line), f)) {
		char *p = line;
		char *eq;
		char *v;

		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '#' || *p == '\n' || *p == '\0')
			continue;
		eq = strchr(p, '=');
		if (!eq)
			continue;
		*eq = '\0';
		v = eq + 1;
		while (*v == ' ' || *v == '\t' || *v == '"')
			v++;
		{
			size_t n = strlen(v);
			while (n > 0 && (v[n - 1] == '\n' || v[n - 1] == '\r' ||
					 v[n - 1] == ' ' || v[n - 1] == '"'))
				v[--n] = '\0';
		}
		{
			char *k = p;
			size_t n = strlen(k);
			while (n > 0 && (k[n - 1] == ' ' || k[n - 1] == '\t'))
				k[--n] = '\0';
		}

		if (strcmp(p, "TAP_ENABLED") == 0)
			cfg_tap_enabled = atoi(v) ? 1 : 0;
		else if (strcmp(p, "TAP_DRAG") == 0)
			cfg_tap_drag = atoi(v) ? 1 : 0;
		else if (strcmp(p, "NATURAL_SCROLL") == 0)
			cfg_natural_scroll = atoi(v) ? 1 : 0;
		else if (strcmp(p, "DISABLE_WHILE_TYPING") == 0)
			cfg_dwt = atoi(v) ? 1 : 0;
		else if (strcmp(p, "ACCEL_SPEED") == 0)
			cfg_accel_speed = atof(v);
		else if (strcmp(p, "SWIPE_SCALE") == 0) {
			double s = atof(v);
			if (s >= 0.2 && s <= 8.0)
				cfg_legacy_scale = s;
		} else if (strcmp(p, "SWIPE_SCALE_X") == 0) {
			double s = atof(v);
			if (s >= 0.2 && s <= 8.0 && cfg_legacy_scale < 0.0)
				cfg_legacy_scale = s;
		} else if (strcmp(p, "SWIPE_SCALE_Y") == 0) {
			double s = atof(v);
			if (s >= 0.2 && s <= 8.0 && cfg_legacy_scale < 0.0)
				cfg_legacy_scale = s;
		} else if (strcmp(p, "SENSITIVITY") == 0) {
			double s = atof(v);
			if (s >= 0.2 && s <= 8.0) {
				cfg_sensitivity_x = s;
				cfg_sensitivity_y = s;
			}
		} else if (strcmp(p, "SENSITIVITY_X") == 0) {
			double s = atof(v);
			if (s >= 0.2 && s <= 8.0)
				cfg_sensitivity_x = s;
		} else if (strcmp(p, "SENSITIVITY_Y") == 0) {
			double s = atof(v);
			if (s >= 0.2 && s <= 8.0)
				cfg_sensitivity_y = s;
		} else if (strcmp(p, "DEBUG") == 0) {
			cfg_debug = atoi(v) ? 1 : 0;
		} else if (strcmp(p, "SIZE_OVERRIDE") == 0) {
			cfg_size_override = atoi(v) ? 1 : 0;
		}
	}
	fclose(f);
	logmsg("config: tap=%d tapdrag=%d naturalscroll=%d dwt=%d accel=%.3f "
	       "raw_sensitivity=%.2fx%.2f debug=%d size_override=%d",
	       cfg_tap_enabled, cfg_tap_drag, cfg_natural_scroll, cfg_dwt,
	       cfg_accel_speed, cfg_sensitivity_x, cfg_sensitivity_y, cfg_debug,
	       cfg_size_override);
	if (cfg_legacy_scale >= 0.0)
		logmsg("config: legacy SWIPE_SCALE=%.2f ignored; raw geometry "
		       "scaling active (tune extension touchpad-speed or "
		       "SENSITIVITY_X/Y)",
		       cfg_legacy_scale);
}

/* ------------------------------------------------------------------ */
/* Consumer fan-out                                                    */
/* ------------------------------------------------------------------ */

static void consumer_drop(int idx, const char *why)
{
	int last;

	if (idx < 0 || idx >= g_n_consumers)
		return;
	logmsg("consumer %d disconnected (%s)", idx, why);
	close(g_consumers[idx]);
	g_consumers[idx] = -1;

	/* Compact the array; never leave a closed descriptor number behind. */
	last = g_n_consumers - 1;
	if (idx != last) {
		g_consumers[idx] = g_consumers[last];
		g_consumers[last] = -1;
	}
	g_n_consumers--;
}

static void emit_event(const struct u2604_tp_event *ev)
{
	int i;

	for (i = g_n_consumers - 1; i >= 0; i--) {
		ssize_t n = send(g_consumers[i], ev, sizeof(*ev), MSG_NOSIGNAL);
		if (n != (ssize_t)sizeof(*ev))
			consumer_drop(i, n < 0 ? strerror(errno) : "short write");
	}
}

static void emit_simple(uint32_t type)
{
	struct u2604_tp_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.magic = U2604_TP_MAGIC;
	ev.type = type;
	ev.time_us = (uint64_t)time(NULL) * 1000000ull;
	logmsg("emitting %s to %d consumer(s)",
	       type == TP_EV_RELEASE_ALL ? "TP_EV_RELEASE_ALL" : "event",
	       g_n_consumers);
	emit_event(&ev);
}

/* ------------------------------------------------------------------ */
/* Raw MT 3-finger gesture path                                         */
/* ------------------------------------------------------------------ */

static void emit_raw_swipe(uint32_t phase, uint32_t fingers, uint64_t time_us,
			   double dx, double dy)
{
	struct u2604_tp_event ev;

	memset(&ev, 0, sizeof(ev));
	ev.magic = U2604_TP_MAGIC;
	ev.type = TP_EV_SWIPE;
	ev.time_us = time_us;
	ev.code = phase;
	ev.value = fingers;
	if (phase == TP_PHASE_UPDATE) {
		ev.dx = dx;
		ev.dy = dy;
		ev.dx_unaccel = dx;
		ev.dy_unaccel = dy;
	}
	emit_event(&ev);
}

static void raw_disable(const char *why)
{
	if (!g_raw_ok)
		return;
	logmsg("raw MT sampler disabled (%s); falling back to libinput", why);
	if (g_3fg_state.active)
		emit_raw_swipe(TP_PHASE_CANCEL, g_3fg_state.gesture_fingers,
			       mono_now_us(), 0.0, 0.0);
	u2604_tp_3fg_init(&g_3fg_state);
	g_raw_ok = 0;
}

static void reset_raw_gesture_state(void)
{
	u2604_tp_3fg_init(&g_3fg_state);
	u2604_tp_mt_init(&g_mt_state, g_mt_slots > 0 ? g_mt_slots : 1);
	g_lib_last_motion_us = 0;
}

/*
 * Sample the kernel MT slot table on every libinput wakeup (which coincides
 * with a raw evdev frame). No extra timer, no evdev read.
 */
static void sample_raw_mt(void)
{
	struct u2604_tp_mt_snapshot snap;
	struct u2604_tp_frame frame;
	struct u2604_tp_3fg_batch batch;
	uint64_t now;
	uint32_t i;

	if (!g_raw_ok || g_mt_fd < 0 || g_mt_slots < 1)
		return;
	if (u2604_tp_mt_read_ioctl(g_mt_fd, &snap, g_mt_slots) < 0) {
		raw_disable("EVIOCGMTSLOTS failed");
		return;
	}
	now = mono_now_us();
	u2604_tp_mt_sample(&g_mt_state, &snap, now, &frame);
	u2604_tp_3fg_feed(&g_3fg_state, &g_3fg_cfg, &frame, &batch);
	for (i = 0; i < batch.count; i++)
		emit_event(&batch.ev[i]);
}

/* ------------------------------------------------------------------ */
/* libinput interface: hand the received fd straight through            */
/* ------------------------------------------------------------------ */

static int li_open_restricted(const char *path, int flags, void *user_data)
{
	(void)user_data;

	/*
	 * Validation mode: there is no host fd, so open the node normally. This
	 * branch is unreachable in the shipped service (g_local_dev is only set
	 * from U2604_TP_LOCAL_DEV).
	 */
	if (g_local_dev && g_ev_fd < 0) {
		int fd = open(path, flags | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			logmsg("local open_restricted(%s): %s", path,
			       strerror(errno));
		return fd;
	}

	if (g_ev_fd < 0) {
		logmsg("open_restricted(%s) but no fd from host", path);
		return -1;
	}
	if (g_ev_fd_handed_over) {
		logmsg("open_restricted(%s) called twice; refusing", path);
		return -1;
	}
	g_ev_fd_handed_over = 1;
	logmsg("handing evdev fd %d to libinput for %s", g_ev_fd, path);
	return g_ev_fd;
}

static void li_close_restricted(int fd, void *user_data)
{
	(void)user_data;
	logmsg("libinput closed evdev fd %d", fd);
	if (fd == g_ev_fd) {
		g_ev_fd = -1;
		g_ev_fd_handed_over = 0;
	}
	close(fd);
}

static const struct libinput_interface g_li_iface = {
	.open_restricted  = li_open_restricted,
	.close_restricted = li_close_restricted,
};

/* ------------------------------------------------------------------ */
/* libinput device configuration                                       */
/* ------------------------------------------------------------------ */

static void configure_device(struct libinput_device *dev)
{
	int tap_fingers;
	uint32_t methods;

	tap_fingers = libinput_device_config_tap_get_finger_count(dev);
	if (tap_fingers > 0) {
		enum libinput_config_status st;

		st = libinput_device_config_tap_set_enabled(
			dev, cfg_tap_enabled ? LIBINPUT_CONFIG_TAP_ENABLED
					     : LIBINPUT_CONFIG_TAP_DISABLED);
		logmsg("  tap: fingers=%d enable=%s (%s)", tap_fingers,
		       cfg_tap_enabled ? "on" : "off",
		       libinput_config_status_to_str(st));

		if (cfg_tap_enabled) {
			st = libinput_device_config_tap_set_drag_enabled(
				dev, cfg_tap_drag ? LIBINPUT_CONFIG_DRAG_ENABLED
						  : LIBINPUT_CONFIG_DRAG_DISABLED);
			logmsg("  tap-drag: %s (%s)", cfg_tap_drag ? "on" : "off",
			       libinput_config_status_to_str(st));

			st = libinput_device_config_tap_set_button_map(
				dev, LIBINPUT_CONFIG_TAP_MAP_LRM);
			logmsg("  tap map: LRM (%s)",
			       libinput_config_status_to_str(st));
		}
	} else {
		logmsg("  tap: not supported by this device");
	}

	if (libinput_device_config_scroll_get_methods(dev) &
	    LIBINPUT_CONFIG_SCROLL_2FG) {
		enum libinput_config_status st =
			libinput_device_config_scroll_set_method(
				dev, LIBINPUT_CONFIG_SCROLL_2FG);
		logmsg("  scroll method: 2FG (%s)",
		       libinput_config_status_to_str(st));
	} else {
		logmsg("  scroll method: 2FG NOT available");
	}

	if (libinput_device_config_scroll_set_natural_scroll_enabled(
		    dev, cfg_natural_scroll ? 1 : 0) ==
	    LIBINPUT_CONFIG_STATUS_SUCCESS) {
		logmsg("  natural scroll: %s",
		       cfg_natural_scroll ? "on" : "off");
	} else {
		logmsg("  natural scroll: unsupported");
	}

	methods = libinput_device_config_click_get_methods(dev);
	if (methods & LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER) {
		enum libinput_config_status st =
			libinput_device_config_click_set_method(
				dev, LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER);
		logmsg("  click method: clickfinger (%s)",
		       libinput_config_status_to_str(st));
	} else {
		logmsg("  click method: clickfinger NOT available (methods=0x%x)",
		       methods);
	}

	if (libinput_device_config_accel_is_available(dev)) {
		enum libinput_config_status st =
			libinput_device_config_accel_set_speed(dev,
							      cfg_accel_speed);
		logmsg("  accel speed: %.3f (%s)", cfg_accel_speed,
		       libinput_config_status_to_str(st));
	} else {
		logmsg("  accel: not available");
	}

	if (libinput_device_config_dwt_is_available(dev)) {
		enum libinput_config_status st =
			libinput_device_config_dwt_set_enabled(
				dev, cfg_dwt ? LIBINPUT_CONFIG_DWT_ENABLED
					     : LIBINPUT_CONFIG_DWT_DISABLED);
		logmsg("  disable-while-typing: %s (%s)",
		       cfg_dwt ? "on" : "off",
		       libinput_config_status_to_str(st));
	} else {
		logmsg("  disable-while-typing: not available");
	}
}

/* ------------------------------------------------------------------ */
/* Reported physical size                                              */
/* ------------------------------------------------------------------ */

/*
 * The Xiaomi Touch panel advertises ABS_MT_POSITION_X/Y with a kernel
 * resolution of 33x37 units/mm over 0..3683 x 0..2175, i.e. libinput derives
 * a size of 111.6 x 58.8 mm. That is not the size of the usable surface and
 * it crosses two of libinput's hard-coded thresholds, which is what makes
 * 3-finger workspace swipes fail on this keyboard:
 *
 *   1. height >= 50mm  -> tp_init_thumb() enables thumb detection at all
 *      (src/evdev-mt-touchpad-thumb.c). lower_thumb_line then sits at
 *      0.92 * height = 54.1mm, i.e. raw Y 2001. With three fingers spread
 *      wide, the bottom-most one is often below that line and further than
 *      SCROLL_MM_Y (25mm) from its neighbour; tp_thumb_update_multifinger()
 *      then calls tp_thumb_suppress() on it. libinput drops to two active
 *      touches and the 3-finger swipe silently becomes a 2-finger scroll.
 *
 *   2. The jump detector in tp_detect_jumps() (src/evdev-mt-touchpad.c)
 *      flags a single frame as a "Touch jump" once the motion exceeds 20mm,
 *      and every finger delta is converted through this same resolution.
 *      A fast swipe therefore discards frames, so SwipeTracker sees almost
 *      no movement and the switch is dropped.
 *
 * Both are pure functions of the derived mm size, so reporting the size of
 * the actual usable surface fixes them at the source, without patching
 * libinput and without changing the pointer response: the pointer filter is
 * driven by device->dpi (evdev_init_accel), never by the mm size, and the
 * gesture deltas we forward are normalised, so ACCEL_SPEED and the user's
 * SWIPE_SCALE_X/Y keep meaning exactly what they meant before.
 *
 * AttrSizeHint in local-overrides.quirks cannot do this: evdev_fix_abs_resolution()
 * returns early whenever the kernel supplies a resolution, so the attribute is
 * silently inert for this device (verified: size stayed 112x59mm). Overriding
 * the absinfo resolution is therefore the only supported lever.
 *
 * 54 x 60 units/mm over the same ranges gives 68.2 x 36.2 mm: below both the
 * 70mm width (edge palm zones) and the 50mm height (thumb detection)
 * thresholds, and a 20mm jump budget that a real fast swipe stays inside.
 */
#define U2604_TP_TARGET_W_MM 68
#define U2604_TP_TARGET_H_MM 36


static int read_absinfo(int fd, int code, struct input_absinfo *ai)
{
	memset(ai, 0, sizeof(*ai));
	if (ioctl(fd, EVIOCGABS(code), ai) < 0) {
		logmsg("EVIOCGABS(%d): %s", code, strerror(errno));
		return -1;
	}
	return 0;
}

/*
 * Scale one axis pair to `target_mm` and write it back. `saved` receives the
 * kernel's original resolution so teardown can undo it.
 *
 * Both the single-touch (ABS_X/ABS_Y) and the MT (ABS_MT_POSITION_X/Y) pairs
 * have to be rewritten, because libinput reads them for different things:
 * evdev_device_get_size() takes ABS_X/ABS_Y, while every unit->mm conversion
 * (thumb lines, edge zones, the jump threshold) goes through
 * device->abs.absinfo_x/y, which evdev_extract_abs_axes() points at
 * ABS_MT_POSITION_X/Y. Overriding only one pair leaves the other in charge of
 * half the behaviour.
 */
static int override_axis_pair(int fd, int code, int target_mm,
			      const char *label, int *saved)
{
	struct input_absinfo ai;
	int want;

	*saved = 0;
	if (read_absinfo(fd, code, &ai) < 0)
		return -1;
	if (ai.maximum <= 0) {
		logmsg("  size override: %s has unusable range 0..%d", label,
		       ai.maximum);
		return -1;
	}

	*saved = ai.resolution;
	want = (int)((double)ai.maximum / target_mm + 0.5);
	if (want <= 0) {
		logmsg("  size override: %s computed a bad resolution %d", label,
		       want);
		return -1;
	}
	if (want == ai.resolution)
		return 0;

	ai.resolution = want;
	if (ioctl(fd, EVIOCSABS(code), &ai) < 0) {
		logmsg("  size override: EVIOCSABS(%s=%d): %s", label, code,
		       strerror(errno));
		*saved = 0;
		return -1;
	}
	return 1;
}

static int restore_axis_pair(int fd, int code, const char *label, int saved)
{
	struct input_absinfo ai;

	if (fd < 0 || saved == 0)
		return 0;
	if (read_absinfo(fd, code, &ai) < 0)
		return -1;
	if (ai.resolution == saved)
		return 0;
	ai.resolution = saved;
	if (ioctl(fd, EVIOCSABS(code), &ai) < 0) {
		logmsg("restore EVIOCSABS(%s): %s", label, strerror(errno));
		return -1;
	}
	return 0;
}

/*
 * Rewrite the resolution of all four position axes so libinput derives
 * U2604_TP_TARGET_*_MM. The kernel stores absinfo per device (not per open
 * file), so this is visible to every reader of the node and must be undone on
 * teardown.
 */
static int override_abs_resolution(int fd, int target_w_mm, int target_h_mm,
				   int saved[4])
{
	struct input_absinfo before;
	double w_before = 0.0, h_before = 0.0;
	int changed = 0;

	saved[0] = saved[1] = saved[2] = saved[3] = 0;

	if (read_absinfo(fd, ABS_X, &before) == 0 && before.resolution)
		w_before = (double)before.maximum / before.resolution;
	if (read_absinfo(fd, ABS_Y, &before) == 0 && before.resolution)
		h_before = (double)before.maximum / before.resolution;

	if (override_axis_pair(fd, ABS_X, target_w_mm, "ABS_X",
			       &saved[0]) > 0)
		changed = 1;
	if (override_axis_pair(fd, ABS_Y, target_h_mm, "ABS_Y",
			       &saved[1]) > 0)
		changed = 1;
	if (override_axis_pair(fd, ABS_MT_POSITION_X, target_w_mm,
			       "ABS_MT_POSITION_X", &saved[2]) > 0)
		changed = 1;
	if (override_axis_pair(fd, ABS_MT_POSITION_Y, target_h_mm,
			       "ABS_MT_POSITION_Y", &saved[3]) > 0)
		changed = 1;

	if (changed) {
		double w_after = 0.0, h_after = 0.0;

		if (read_absinfo(fd, ABS_X, &before) == 0 && before.resolution)
			w_after = (double)before.maximum / before.resolution;
		if (read_absinfo(fd, ABS_Y, &before) == 0 && before.resolution)
			h_after = (double)before.maximum / before.resolution;
		logmsg("  size override: %.1fx%.1fmm -> %.1fx%.1fmm",
		       w_before, h_before, w_after, h_after);
	} else {
		logmsg("  size override: already at the target size");
	}
	return changed;
}

static int restore_abs_resolution(int fd, const int saved[4])
{
	if (fd < 0)
		return -1;
	if (!saved[0] && !saved[1] && !saved[2] && !saved[3])
		return 0;
	if (restore_axis_pair(fd, ABS_X, "ABS_X", saved[0]) != 0)
		return -1;
	if (restore_axis_pair(fd, ABS_Y, "ABS_Y", saved[1]) != 0)
		return -1;
	if (restore_axis_pair(fd, ABS_MT_POSITION_X, "ABS_MT_POSITION_X",
			      saved[2]) != 0)
		return -1;
	if (restore_axis_pair(fd, ABS_MT_POSITION_Y, "ABS_MT_POSITION_Y",
			      saved[3]) != 0)
		return -1;
	logmsg("  size override: restored kernel resolution %d/%d/%d/%d",
	       saved[0], saved[1], saved[2], saved[3]);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Raw MT sampler setup                                                 */
/* ------------------------------------------------------------------ */

static void close_raw_sampler(void)
{
	if (g_mt_fd >= 0) {
		close(g_mt_fd);
		g_mt_fd = -1;
	}
	g_raw_ok = 0;
	g_mt_slots = 0;
	reset_raw_gesture_state();
}

/*
 * Called before override_abs_resolution() so the original kernel resolution
 * (33x37 units/mm -> true 111.6x58.8mm panel) and raw MT range are captured.
 *
 * Opens its OWN evdev fd from g_dev_path. Never dup() the host/libinput fd:
 * EVIOCGKEY on a shared evdev_client drops pending EV_KEY events for
 * libinput on this kernel (killing 1fg pointer/click and 2fg scroll).
 */
static void setup_raw_sampler_pre(void)
{
	struct input_absinfo ai;
	int rfd;

	if (g_mt_fd >= 0) {
		close(g_mt_fd);
		g_mt_fd = -1;
	}
	g_mt_slots = 0;
	g_raw_ok = 0;
	g_raw_max_x = (double)U2604_TP_RAW_DEFAULT_MAX_X;
	g_raw_max_y = (double)U2604_TP_RAW_DEFAULT_MAX_Y;
	g_hw_res_x = 33.0;
	g_hw_res_y = 37.0;
	g_eff_res_x = 54.0;
	g_eff_res_y = 60.0;

	if (!g_dev_path[0]) {
		logmsg("raw MT sampler unavailable (no device path); "
		       "using libinput gesture fallback");
		init_3fg_config();
		return;
	}
	rfd = open(g_dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (rfd < 0) {
		logmsg("raw MT sampler: open(%s) failed: %s; "
		       "using libinput gesture fallback",
		       g_dev_path, strerror(errno));
		init_3fg_config();
		return;
	}
	g_mt_fd = rfd;

	if (read_absinfo(rfd, ABS_MT_POSITION_X, &ai) == 0 && ai.maximum > 0) {
		g_raw_max_x = (double)ai.maximum;
		if (ai.resolution > 0)
			g_hw_res_x = (double)ai.resolution;
	}
	if (read_absinfo(rfd, ABS_MT_POSITION_Y, &ai) == 0 && ai.maximum > 0) {
		g_raw_max_y = (double)ai.maximum;
		if (ai.resolution > 0)
			g_hw_res_y = (double)ai.resolution;
	}
	if (read_absinfo(rfd, ABS_MT_SLOT, &ai) == 0 && ai.maximum >= 0) {
		int slots = ai.maximum + 1;

		if (slots > U2604_TP_MT_MAX_SLOTS)
			slots = U2604_TP_MT_MAX_SLOTS;
		g_mt_slots = slots;
	}
	init_3fg_config();
}

static void setup_raw_sampler_post(int fd)
{
	struct input_absinfo ai;

	if (read_absinfo(fd, ABS_MT_POSITION_X, &ai) == 0 &&
	    ai.resolution > 0)
		g_eff_res_x = (double)ai.resolution;
	if (read_absinfo(fd, ABS_MT_POSITION_Y, &ai) == 0 &&
	    ai.resolution > 0)
		g_eff_res_y = (double)ai.resolution;
	init_3fg_config();
	u2604_tp_3fg_init(&g_3fg_state);
	u2604_tp_mt_init(&g_mt_state, g_mt_slots > 0 ? g_mt_slots : 1);
	g_lib_last_motion_us = 0;

	if (g_mt_fd < 0 || g_mt_slots < 1) {
		logmsg("raw MT sampler unavailable (mt_fd=%d slots=%d); "
		       "using libinput gesture fallback",
		       g_mt_fd, g_mt_slots);
		g_raw_ok = 0;
		return;
	}
	{
		struct u2604_tp_mt_snapshot snap;

		if (u2604_tp_mt_read_ioctl(g_mt_fd, &snap, g_mt_slots) < 0) {
			logmsg("raw MT sampler EVIOCGMTSLOTS probe failed; "
			       "using libinput gesture fallback");
			g_raw_ok = 0;
			return;
		}
	}
	g_raw_ok = 1;
	logmsg("raw MT sampler ready: slots=%d range=%.0fx%.0f "
	       "true=%.1fx%.1fmm eff_res=%.1fx%.1f units/raw=(%.5f,%.5f) "
	       "logical_px_per_raw=(%.5f,%.5f)",
	       g_mt_slots, g_raw_max_x, g_raw_max_y,
	       g_raw_max_x / (g_hw_res_x > 0 ? g_hw_res_x : 33.0),
	       g_raw_max_y / (g_hw_res_y > 0 ? g_hw_res_y : 37.0),
	       g_eff_res_x, g_eff_res_y,
	       geometry_raw_to_units_x(1.0), geometry_raw_to_units_y(1.0),
	       1800.0 / g_raw_max_x, 1068.0 / g_raw_max_y);
}

/* ------------------------------------------------------------------ */
/* Device node + udev database preparation                             */
/* ------------------------------------------------------------------ */

static void prepare_device_node(const struct u2604_grab_msg *m)
{
	struct stat st;
	dev_t rdev = makedev(m->major, m->minor);
	char udata[128];
	FILE *f;

	if (mkdir("/dev/input", 0755) < 0 && errno != EEXIST)
		logmsg("mkdir /dev/input: %s", strerror(errno));

	if (stat(m->dev_path, &st) == 0) {
		if (!S_ISCHR(st.st_mode) || st.st_rdev != rdev) {
			logmsg("%s has wrong rdev %u:%u, recreating", m->dev_path,
			       (unsigned)major(st.st_rdev),
			       (unsigned)minor(st.st_rdev));
			if (unlink(m->dev_path) < 0)
				logmsg("unlink %s: %s", m->dev_path,
				       strerror(errno));
		}
	}

	if (stat(m->dev_path, &st) < 0) {
		if (mknod(m->dev_path, S_IFCHR | 0600, rdev) < 0) {
			logmsg("mknod %s (%u:%u): %s", m->dev_path, m->major,
			       m->minor, strerror(errno));
			return;
		}
		logmsg("created %s as char %u:%u", m->dev_path, m->major,
		       m->minor);
	} else {
		logmsg("%s already present with rdev %u:%u", m->dev_path, m->major,
		       m->minor);
	}

	if (chmod(m->dev_path, 0600) < 0)
		logmsg("chmod %s: %s", m->dev_path, strerror(errno));

	if (mkdir("/run/udev/data", 0755) < 0 && errno != EEXIST)
		logmsg("mkdir /run/udev/data: %s", strerror(errno));

	snprintf(udata, sizeof(udata), "/run/udev/data/c%u:%u", m->major,
		 m->minor);
	f = fopen(udata, "w");
	if (!f) {
		logmsg("cannot write %s: %s", udata, strerror(errno));
		return;
	}
	fprintf(f,
		"S:input/%s\n"
		"I:%ld\n"
		"E:ID_INPUT=1\n"
		"E:ID_INPUT_TOUCHPAD=1\n"
		"E:ID_INPUT_WIDTH_MM=112\n"
		"E:ID_INPUT_HEIGHT_MM=59\n",
		strrchr(m->dev_path, '/') ? strrchr(m->dev_path, '/') + 1
					  : m->dev_path,
		(long)time(NULL));
	fclose(f);
	logmsg("wrote udev data %s (ID_INPUT_TOUCHPAD=1)", udata);
}

/* ------------------------------------------------------------------ */
/* Host connection lifecycle                                           */
/* ------------------------------------------------------------------ */

static void host_disconnect(const char *why)
{
	if (g_host_fd < 0)
		return;
	logmsg("disconnecting from host touchpad.sock (%s)", why);
	close(g_host_fd);
	g_host_fd = -1;
}

static int host_connect(void)
{
	struct sockaddr_un addr;
	int fd;

	if (g_host_fd >= 0)
		return 0;

	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		logmsg("socket(touchpad.sock): %s", strerror(errno));
		return -1;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", U2604_TP_HOST_SOCK);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1; /* caller retries silently */
	}

	g_host_fd = fd;
	logmsg("connected to host %s", U2604_TP_HOST_SOCK);
	return 0;
}

static void teardown_libinput(const char *why)
{
	logmsg("tearing down libinput device (%s)", why);

	/* Tell mutter to release everything it thinks is held (once per attach). */
	if (g_n_consumers > 0 && !g_released) {
		emit_simple(TP_EV_RELEASE_ALL);
		g_released = 1;
	}
	close_raw_sampler();

	/*
	 * Put the kernel's own resolution back BEFORE the device is removed.
	 * The absinfo lives on the kernel device (not on our open file), and
	 * libinput_path_remove_device()/libinput_unref() call close_restricted()
	 * which clears g_ev_fd: restoring afterwards (as this code used to)
	 * silently did nothing and leaked the 54/60 override across every
	 * container stop, so a stop->start session saw "already at the target
	 * size" and different kernel state than a direct restart.
	 */
	if (g_saved_res[0] || g_saved_res[1] || g_saved_res[2] || g_saved_res[3]) {
		int restored = -1;

		if (g_ev_fd >= 0)
			restored = restore_abs_resolution(g_ev_fd, g_saved_res);
		if (restored != 0 && g_dev_path[0]) {
			int tfd = open(g_dev_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);

			if (tfd < 0) {
				logmsg("  size override: cannot reopen %s to restore: %s",
				       g_dev_path, strerror(errno));
			} else {
				(void)restore_abs_resolution(tfd, g_saved_res);
				close(tfd);
			}
		}
	}
	memset(g_saved_res, 0, sizeof(g_saved_res));

	if (g_li_dev && !g_dev_removed) {
		libinput_path_remove_device(g_li_dev);
	} else if (g_li_dev) {
		logmsg("device already removed by libinput; skipping path_remove");
	}
	g_li_dev = NULL;
	g_dev_removed = 0;

	if (g_li) {
		libinput_unref(g_li);
		g_li = NULL;
	}

	if (g_ev_fd >= 0) {
		logmsg("closing leftover evdev fd %d", g_ev_fd);
		close(g_ev_fd);
		g_ev_fd = -1;
		g_ev_fd_handed_over = 0;
	}

	/*
	 * Remove the node we created. Leaving a stale /dev/input/eventN behind
	 * would point at a device we no longer own, and anything scanning
	 * /dev/input could then open the real panel without a grab.
	 */
	if (g_dev_path[0] && !g_local_dev) {
		if (unlink(g_dev_path) == 0)
			logmsg("removed %s", g_dev_path);
		else if (errno != ENOENT)
			logmsg("unlink %s: %s", g_dev_path, strerror(errno));

		/* Drop the udev record so no later scan sees a phantom touchpad. */
		{
			struct stat st;
			if (stat(g_dev_path, &st) < 0) {
				char udata[128];
				snprintf(udata, sizeof(udata),
					 "/run/udev/data/c%u:%u", g_major, g_minor);
				if (unlink(udata) == 0)
					logmsg("removed udev data %s", udata);
			}
		}
	}
	g_dev_path[0] = '\0';
}

#define ATTACH_IDLE_TIMEOUT_MS 300
#define ATTACH_DRAIN_MAX_READS 64

/*
 * Discard events queued on the host fd before libinput owns it. Safe here:
 * the fd is still ours (libinput has not been given it yet). Bounded.
 */
static int drain_evdev_fd(int fd)
{
	struct input_event ev[32];
	int total = 0;
	int i;

	if (fd < 0)
		return 0;
	for (i = 0; i < ATTACH_DRAIN_MAX_READS; i++) {
		ssize_t n = read(fd, ev, sizeof(ev));

		if (n <= 0)
			break;
		total += (int)(n / (ssize_t)sizeof(struct input_event));
		if (n < (ssize_t)sizeof(ev))
			break;
	}
	return total;
}

/*
 * Attach gate (stop->start phantom-finger fix).
 *
 * A fresh libinput device snapshots the kernel state at open (libevdev
 * EVIOCGKEY + EVIOCGMTSLOTS) and libinput's tp_init_slots() seeds
 * tp->fake_touches from BTN_TOOL_FINGER. This touchpad runs in fake-touch
 * mode (local-overrides.quirks disables ABS_PRESSURE/ABS_MT_PRESSURE/
 * ABS_MT_DISTANCE), so attaching while a finger/button is still down (or
 * with a stale frame still queued on the fd) leaves libinput with a phantom
 * finger: the next 1-finger tap counts 2 fingers and libinput emits BTN_RIGHT
 * (2-finger tap) while a physical clickpad click still resolves to BTN_LEFT
 * (clickfinger distance-collapses the stale phantom to 1 finger).
 *
 * So wait (bounded) for a neutral sample using the PRIVATE raw sampler fd
 * and drain the host fd right before libinput takes it. Never hangs: the
 * bounded timeout falls back to attaching (libinput still drains + syncs).
 */
static void attach_gate_wait_neutral_and_drain(int timeout_ms)
{
	int64_t start = mono_ms();
	int busy = U2604_TP_BUSY_ERR;
	int drained = 0;

	for (;;) {
		int64_t waited;
		int decision;

		if (g_mt_fd >= 0 && g_mt_slots > 0)
			busy = u2604_tp_mt_busy_ioctl(g_mt_fd, g_mt_slots);
		else
			busy = 0;
		drained += drain_evdev_fd(g_ev_fd);
		waited = mono_ms() - start;
		decision = u2604_tp_busy_wait_decision(busy, waited, timeout_ms);
		if (decision == 0 || decision == 2) {
			if (decision == 2)
				logmsg("grab attach gate: touchpad still busy after %lldms (state=0x%x); attaching drained stream",
				       (long long)waited, busy);
			break;
		}
		usleep(2000);
	}
	logmsg("grab attach gate: state=0x%x drained=%d waited=%lldms (%s)",
	       busy, drained, (long long)(mono_ms() - start),
	       busy ? "fallback" : "neutral");
}

static void handle_grab(const struct u2604_grab_msg *m, int fd)
{
	char name[128];
	double w = 0, h = 0;

	logmsg("GRAB received: %s (%s) rdev=%u:%u fd=%d", m->dev_path, m->dev_name,
	       m->major, m->minor, fd);

	if (g_li) {
		logmsg("GRAB while a device is already attached; tearing down first");
		teardown_libinput("re-GRAB");
	}

	snprintf(g_dev_path, sizeof(g_dev_path), "%s", m->dev_path);
	g_major = m->major;
	g_minor = m->minor;
	g_ev_fd = fd;
	g_ev_fd_handed_over = 0;
	g_dev_removed = 0;
	g_released = 0;
	memset(g_saved_res, 0, sizeof(g_saved_res));

	prepare_device_node(m);

	/*
	 * Capture raw MT geometry on a private fd (never the shared libinput
	 * fd) before the size override touches the absinfo.
	 */
	setup_raw_sampler_pre();

	/*
	 * Never hand a mid-touch / busy stream to libinput: wait for a
	 * neutral sample on the private raw sampler fd and drain the host fd.
	 */
	attach_gate_wait_neutral_and_drain(ATTACH_IDLE_TIMEOUT_MS);

	/*
	 * Must happen before libinput sees the device: libinput reads the
	 * absinfo once, at add_device time, and derives the mm size (and with
	 * it thumb detection and the jump threshold) from it.
	 */
	if (cfg_size_override)
		(void)override_abs_resolution(g_ev_fd, U2604_TP_TARGET_W_MM,
					      U2604_TP_TARGET_H_MM,
					      g_saved_res);

	/* Final drain immediately before libinput snapshots the fd. */
	{
		int late = drain_evdev_fd(g_ev_fd);

		if (late > 0)
			logmsg("grab attach gate: drained %d late pre-attach event(s)",
			       late);
	}

	g_li = libinput_path_create_context(&g_li_iface, NULL);
	if (!g_li) {
		logmsg("libinput_path_create_context failed");
		/* Restore the kernel absinfo and drop the node/udev record too;
		 * the old path leaked both on every failed reconnect. */
		teardown_libinput("libinput create failed");
		return;
	}

	g_li_dev = libinput_path_add_device(g_li, g_dev_path);
	if (!g_li_dev) {
		logmsg("libinput_path_add_device(%s) FAILED", g_dev_path);
		teardown_libinput("libinput add failed");
		return;
	}

	snprintf(name, sizeof(name), "%s", libinput_device_get_name(g_li_dev));
	libinput_device_get_size(g_li_dev, &w, &h);

	logmsg("libinput added %s: name=\"%s\" size=%.1fx%.1fmm "
	       "CAP_POINTER=%d CAP_GESTURE=%d CAP_TOUCH=%d CAP_KEYBOARD=%d CAP_SWITCH=%d",
	       g_dev_path, name, w, h,
	       libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_POINTER),
	       libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_GESTURE),
	       libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_TOUCH),
	       libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_KEYBOARD),
	       libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_SWITCH));

	if (!libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_POINTER))
		logmsg("WARNING: device has no CAP_POINTER - pointer events will not arrive");
	if (!libinput_device_has_capability(g_li_dev, LIBINPUT_DEVICE_CAP_GESTURE))
		logmsg("WARNING: device has no CAP_GESTURE - gestures will not arrive");

	configure_device(g_li_dev);
	if (g_mt_fd >= 0)
		setup_raw_sampler_post(g_mt_fd);
	else
		logmsg("raw MT sampler unavailable; using libinput gesture fallback");
	logmsg("device configured");
}

/*
 * Validation path: attach a device node directly, without the host daemon.
 * Only reachable when U2604_TP_LOCAL_DEV is set, so the shipped service never
 * takes this branch.
 */
static void attach_local_device(void)
{
	struct libinput_device *dev;
	struct stat st;
	char name[128];
	double w = 0, h = 0;

	if (stat(g_local_dev, &st) < 0) {
		logmsg("local dev %s: %s", g_local_dev, strerror(errno));
		return;
	}

	snprintf(g_dev_path, sizeof(g_dev_path), "%s", g_local_dev);
	g_ev_fd_handed_over = 1; /* libinput opens the node itself here */
	memset(g_saved_res, 0, sizeof(g_saved_res));
	setup_raw_sampler_pre();

	/*
	 * Validation path gets the same size treatment as production, so a
	 * bench run against a uinput clone behaves like the real panel.
	 */
	if (cfg_size_override) {
		int tfd = open(g_dev_path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (tfd < 0) {
			logmsg("local dev %s: %s", g_dev_path, strerror(errno));
		} else {
			(void)override_abs_resolution(tfd,
						      U2604_TP_TARGET_W_MM,
						      U2604_TP_TARGET_H_MM,
						      g_saved_res);
			close(tfd);
		}
	}

	g_li = libinput_path_create_context(&g_li_iface, NULL);
	if (!g_li) {
		logmsg("libinput_path_create_context failed");
		teardown_libinput("local libinput create failed");
		return;
	}
	dev = libinput_path_add_device(g_li, g_dev_path);
	if (!dev) {
		logmsg("libinput_path_add_device(%s) FAILED", g_dev_path);
		teardown_libinput("local libinput add failed");
		return;
	}
	g_li_dev = dev;

	snprintf(name, sizeof(name), "%s", libinput_device_get_name(dev));
	libinput_device_get_size(dev, &w, &h);
	logmsg("LOCAL device %s: name=\"%s\" size=%.1fx%.1fmm "
	       "CAP_POINTER=%d CAP_GESTURE=%d",
	       g_dev_path, name, w, h,
	       libinput_device_has_capability(dev, LIBINPUT_DEVICE_CAP_POINTER),
	       libinput_device_has_capability(dev, LIBINPUT_DEVICE_CAP_GESTURE));
	configure_device(dev);
	if (g_mt_fd >= 0)
		setup_raw_sampler_post(g_mt_fd);
	logmsg("local device configured");
}

static void handle_ungrab(void)
{
	logmsg("UNGRAB received from host");
	teardown_libinput("host UNGRAB");
}

static void host_readable(void)
{
	struct u2604_grab_msg m;
	char cbuf[CMSG_SPACE(sizeof(int) * 16)];
	struct msghdr msg;
	struct iovec iov;
	struct cmsghdr *cm;
	ssize_t n;
	int fd = -1;

	memset(&msg, 0, sizeof(msg));
	memset(cbuf, 0, sizeof(cbuf));
	iov.iov_base = &m;
	iov.iov_len = sizeof(m);
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = cbuf;
	msg.msg_controllen = sizeof(cbuf);

	n = recvmsg(g_host_fd, &msg, 0);
	if (n < 0) {
		if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
			return;
		logmsg("recvmsg(host) failed: %s", strerror(errno));
		host_disconnect("recv error");
		teardown_libinput("host error");
		return;
	}
	/* Always drain SCM_RIGHTS fds, even on a short/unknown datagram, so an
	 * unusable message cannot leak the received descriptor. */
	for (cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
		size_t nfds, k;
		unsigned char *data;

		if (cm->cmsg_level != SOL_SOCKET ||
		    cm->cmsg_type != SCM_RIGHTS ||
		    cm->cmsg_len < CMSG_LEN(0))
			continue;
		nfds = (size_t)(cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		data = (unsigned char *)CMSG_DATA(cm);
		for (k = 0; k < nfds; k++) {
			int xfd = -1;

			memcpy(&xfd, data + k * sizeof(int), sizeof(int));
			if (xfd < 0)
				continue;
			if (fd < 0)
				fd = xfd;
			else
				close(xfd);
		}
	}
	if (n == 0) {
		if (fd >= 0)
			close(fd);
		host_disconnect("host closed");
		teardown_libinput("host closed");
		return;
	}
	if (n != (ssize_t)sizeof(m)) {
		if (fd >= 0)
			close(fd);
		logmsg("short message from host (%zd bytes)", n);
		return;
	}

	switch (m.type) {
	case U2604_GRAB_MSG_GRAB:
		if (fd < 0) {
			logmsg("GRAB message without an fd; ignoring");
			return;
		}
		handle_grab(&m, fd);
		break;

	case U2604_GRAB_MSG_UNGRAB:
		if (fd >= 0)
			close(fd);
		handle_ungrab();
		break;

	default:
		logmsg("unknown message type %u from host", m.type);
		if (fd >= 0)
			close(fd);
		break;
	}
}

/* ------------------------------------------------------------------ */
/* libinput event translation                                          */
/* ------------------------------------------------------------------ */

/*
 * libinput has no generic timestamp accessor: each event subclass carries its
 * own. Translate to the microseconds we put on the wire.
 */
static uint64_t ev_time_us(struct libinput_event *ev)
{
	switch (libinput_event_get_type(ev)) {
	case LIBINPUT_EVENT_POINTER_MOTION:
	case LIBINPUT_EVENT_POINTER_MOTION_ABSOLUTE:
	case LIBINPUT_EVENT_POINTER_BUTTON:
	case LIBINPUT_EVENT_POINTER_SCROLL_FINGER:
	case LIBINPUT_EVENT_POINTER_SCROLL_CONTINUOUS:
	case LIBINPUT_EVENT_POINTER_SCROLL_WHEEL:
		return (uint64_t)libinput_event_pointer_get_time_usec(
			libinput_event_get_pointer_event(ev));
	case LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN:
	case LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE:
	case LIBINPUT_EVENT_GESTURE_SWIPE_END:
	case LIBINPUT_EVENT_GESTURE_PINCH_BEGIN:
	case LIBINPUT_EVENT_GESTURE_PINCH_UPDATE:
	case LIBINPUT_EVENT_GESTURE_PINCH_END:
	case LIBINPUT_EVENT_GESTURE_HOLD_BEGIN:
	case LIBINPUT_EVENT_GESTURE_HOLD_END:
		return (uint64_t)libinput_event_gesture_get_time_usec(
			libinput_event_get_gesture_event(ev));
	default:
		break;
	}
	return (uint64_t)time(NULL) * 1000000ull;
}

static void base_event(struct libinput_event *ev, struct u2604_tp_event *out,
		       uint32_t type)
{
	memset(out, 0, sizeof(*out));
	out->magic = U2604_TP_MAGIC;
	out->type = type;
	out->time_us = ev_time_us(ev);
}

static void handle_pointer_motion(struct libinput_event *ev)
{
	struct libinput_event_pointer *pe =
		libinput_event_get_pointer_event(ev);
	struct u2604_tp_event out;

	u2604_tp_xlate_motion(&out, ev_time_us(ev),
			      libinput_event_pointer_get_dx(pe),
			      libinput_event_pointer_get_dy(pe),
			      libinput_event_pointer_get_dx_unaccelerated(pe),
			      libinput_event_pointer_get_dy_unaccelerated(pe));
	emit_event(&out);
}

static void handle_pointer_button(struct libinput_event *ev)
{
	struct libinput_event_pointer *pe =
		libinput_event_get_pointer_event(ev);
	struct u2604_tp_event out;

	u2604_tp_xlate_button(&out, ev_time_us(ev),
			      libinput_event_pointer_get_button(pe),
			      libinput_event_pointer_get_button_state(pe) ==
				      LIBINPUT_BUTTON_STATE_PRESSED);
	if (cfg_debug)
		logmsg("button %u %s", out.code, out.value ? "down" : "up");
	emit_event(&out);
}

static void handle_pointer_scroll_finger(struct libinput_event *ev)
{
	struct libinput_event_pointer *pe =
		libinput_event_get_pointer_event(ev);
	struct u2604_tp_event out;
	double h = 0.0, v = 0.0;
	int has_h, has_v;

	/*
	 * While the raw sampler sees 3+ fingers (or our 3-finger gesture is
	 * active), libinput is still mid-transition out of 2-finger scroll
	 * (its 100ms finger-switch debounce). Drop those stale scroll events
	 * instead of letting them fight the workspace swipe.
	 */
	if (u2604_tp_scroll_suppressed(g_raw_ok, g_mt_state.prev_fingers,
				       g_3fg_state.active))
		return;

	has_h = libinput_event_pointer_has_axis(
		pe, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL);
	has_v = libinput_event_pointer_has_axis(
		pe, LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL);

	if (has_h)
		h = libinput_event_pointer_get_scroll_value(
			pe, LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL);
	if (has_v)
		v = libinput_event_pointer_get_scroll_value(
			pe, LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL);

	u2604_tp_xlate_scroll_finger(&out, ev_time_us(ev), has_h, h,
				     has_v, v);
	emit_event(&out);
}

static uint32_t gesture_phase(struct libinput_event *ev, uint32_t phase)
{
	struct libinput_event_gesture *ge =
		libinput_event_get_gesture_event(ev);
	int cancelled = 0;

	/* Only END carries the cancelled bit; querying it on BEGIN/UPDATE
	 * events logs a libinput "invalid event type" client bug. */
	if (phase == TP_PHASE_END)
		cancelled = libinput_event_gesture_get_cancelled(ge);
	return u2604_tp_gesture_phase(phase, cancelled);
}

/*
 * Anchor a late END/CANCEL to the last nonzero motion frame. libinput's
 * 100ms finger-switch debounce can delay END past SwipeTracker's 150ms
 * velocity window; clamping keeps the flick momentum intact.
 */
static uint64_t clamp_swipe_end_time(uint64_t t)
{
	uint64_t tail = g_3fg_cfg.end_tail_clamp_us;

	if (tail == 0)
		tail = U2604_TP_DEFAULT_END_TAIL_US;
	if (g_lib_last_motion_us != 0) {
		if (t > g_lib_last_motion_us + tail)
			t = g_lib_last_motion_us + tail;
		if (t < g_lib_last_motion_us)
			t = g_lib_last_motion_us;
	}
	return t;
}

static void handle_gesture_swipe(struct libinput_event *ev, uint32_t phase)
{
	struct libinput_event_gesture *ge =
		libinput_event_get_gesture_event(ev);
	struct u2604_tp_event out;
	uint64_t t = ev_time_us(ev);

	/* Raw MT 3-finger path owns all 3+ finger swipes when available. */
	if (g_raw_ok)
		return;

	base_event(ev, &out, TP_EV_SWIPE);
	out.code = gesture_phase(ev, phase);
	out.value = (uint32_t)libinput_event_gesture_get_finger_count(ge);
	if (phase == TP_PHASE_UPDATE) {
		out.dx = geometry_libinput_to_units_x(
			libinput_event_gesture_get_dx(ge));
		out.dy = geometry_libinput_to_units_y(
			libinput_event_gesture_get_dy(ge));
		out.dx_unaccel = geometry_libinput_to_units_x(
			libinput_event_gesture_get_dx_unaccelerated(ge));
		out.dy_unaccel = geometry_libinput_to_units_y(
			libinput_event_gesture_get_dy_unaccelerated(ge));
		if (out.dx == 0.0 && out.dy == 0.0 &&
		    out.dx_unaccel == 0.0 && out.dy_unaccel == 0.0)
			return;
		g_lib_last_motion_us = t;
	} else if (phase == TP_PHASE_BEGIN) {
		g_lib_last_motion_us = 0;
	} else {
		out.time_us = clamp_swipe_end_time(t);
		g_lib_last_motion_us = 0;
	}
	if (cfg_debug)
		logmsg("swipe phase=%u fingers=%u dx=%.2f dy=%.2f", out.code,
		       out.value, out.dx, out.dy);
	emit_event(&out);
}

/*
 * libinput classifies any multi-finger drag on a touchpad as PINCH, so a plain
 * 3-finger sideways swipe arrives as GESTURE_PINCH_*. Re-type 3+ finger pinches
 * as swipes so mutter's SwipeTracker sees them; 2-finger pinch stays a pinch so
 * browser / image zoom keeps working.
 */
static void handle_gesture_pinch(struct libinput_event *ev, uint32_t phase)
{
	struct libinput_event_gesture *ge =
		libinput_event_get_gesture_event(ev);
	struct u2604_tp_event out;
	uint32_t fingers = (uint32_t)libinput_event_gesture_get_finger_count(ge);
	int as_swipe = fingers >= 3;
	uint64_t t = ev_time_us(ev);

	/* Raw MT path already emitted the 3-finger swipe/cancel. */
	if (as_swipe && g_raw_ok)
		return;

	base_event(ev, &out, as_swipe ? TP_EV_SWIPE : TP_EV_PINCH);
	out.code = gesture_phase(ev, phase);
	out.value = fingers;
	if (phase == TP_PHASE_UPDATE) {
		out.dx = libinput_event_gesture_get_dx(ge);
		out.dy = libinput_event_gesture_get_dy(ge);
		out.dx_unaccel = libinput_event_gesture_get_dx_unaccelerated(ge);
		out.dy_unaccel = libinput_event_gesture_get_dy_unaccelerated(ge);
		if (as_swipe) {
			out.dx = geometry_libinput_to_units_x(out.dx);
			out.dy = geometry_libinput_to_units_y(out.dy);
			out.dx_unaccel =
				geometry_libinput_to_units_x(out.dx_unaccel);
			out.dy_unaccel =
				geometry_libinput_to_units_y(out.dy_unaccel);
			if (out.dx == 0.0 && out.dy == 0.0 &&
			    out.dx_unaccel == 0.0 &&
			    out.dy_unaccel == 0.0)
				return;
			g_lib_last_motion_us = t;
		}
		out.scale = libinput_event_gesture_get_scale(ge);
		out.angle_delta = libinput_event_gesture_get_angle_delta(ge);
	} else {
		out.scale = libinput_event_gesture_get_scale(ge);
		if (as_swipe) {
			if (phase == TP_PHASE_BEGIN) {
				g_lib_last_motion_us = 0;
			} else {
				out.time_us = clamp_swipe_end_time(t);
				g_lib_last_motion_us = 0;
			}
		}
	}
	if (cfg_debug)
		logmsg("%s phase=%u fingers=%u scale=%.3f angle=%.2f dx=%.2f",
		       as_swipe ? "pinch->swipe" : "pinch", out.code, out.value,
		       out.scale, out.angle_delta, out.dx);
	emit_event(&out);
}

static void handle_gesture_hold(struct libinput_event *ev, uint32_t phase)
{
	struct libinput_event_gesture *ge =
		libinput_event_get_gesture_event(ev);
	struct u2604_tp_event out;

	base_event(ev, &out, TP_EV_HOLD);
	out.code = gesture_phase(ev, phase);
	out.value = (uint32_t)libinput_event_gesture_get_finger_count(ge);
	if (g_raw_ok && out.value >= 3)
		return;
	if (cfg_debug)
		logmsg("hold phase=%u fingers=%u", out.code, out.value);
	emit_event(&out);
}

static void dispatch_libinput(void)
{
	struct libinput_event *ev;

	libinput_dispatch(g_li);

	while ((ev = libinput_get_event(g_li)) != NULL) {
		enum libinput_event_type t = libinput_event_get_type(ev);

		switch (t) {
		case LIBINPUT_EVENT_POINTER_MOTION:
			handle_pointer_motion(ev);
			break;
		case LIBINPUT_EVENT_POINTER_MOTION_ABSOLUTE:
			break;
		case LIBINPUT_EVENT_POINTER_BUTTON:
			handle_pointer_button(ev);
			break;
		case LIBINPUT_EVENT_POINTER_SCROLL_FINGER:
			handle_pointer_scroll_finger(ev);
			break;
		case LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN:
			handle_gesture_swipe(ev, TP_PHASE_BEGIN);
			break;
		case LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE:
			handle_gesture_swipe(ev, TP_PHASE_UPDATE);
			break;
		case LIBINPUT_EVENT_GESTURE_SWIPE_END:
			handle_gesture_swipe(ev, TP_PHASE_END);
			break;
		case LIBINPUT_EVENT_GESTURE_PINCH_BEGIN:
			handle_gesture_pinch(ev, TP_PHASE_BEGIN);
			break;
		case LIBINPUT_EVENT_GESTURE_PINCH_UPDATE:
			handle_gesture_pinch(ev, TP_PHASE_UPDATE);
			break;
		case LIBINPUT_EVENT_GESTURE_PINCH_END:
			handle_gesture_pinch(ev, TP_PHASE_END);
			break;
		case LIBINPUT_EVENT_GESTURE_HOLD_BEGIN:
			handle_gesture_hold(ev, TP_PHASE_BEGIN);
			break;
		case LIBINPUT_EVENT_GESTURE_HOLD_END:
			handle_gesture_hold(ev, TP_PHASE_END);
			break;
		case LIBINPUT_EVENT_DEVICE_REMOVED:
			logmsg("libinput reports device removed");
			g_dev_removed = 1;
			break;
		default:
			break;
		}

		libinput_event_destroy(ev);
	}

	/*
	 * The device went away underneath us (host revoked the fd). Finish the
	 * teardown here, where nothing else is walking the libinput objects.
	 */
	if (g_dev_removed)
		teardown_libinput("libinput DEVICE_REMOVED");
}

/* ------------------------------------------------------------------ */
/* Socket setup                                                        */
/* ------------------------------------------------------------------ */

static int make_listener(void)
{
	struct sockaddr_un addr;
	int fd;

	unlink(g_mutter_sock);

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		logmsg("socket(mutter): %s", strerror(errno));
		return -1;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_mutter_sock);

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		logmsg("bind(%s): %s", g_mutter_sock, strerror(errno));
		close(fd);
		return -1;
	}
	restrict_sock_perms(g_mutter_sock);
	if (listen(fd, 8) < 0) {
		logmsg("listen(mutter): %s", strerror(errno));
		close(fd);
		return -1;
	}

	{
		int fl = fcntl(fd, F_GETFL, 0);
		if (fl >= 0)
			(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	}
	logmsg("listening on %s (0660)", g_mutter_sock);
	return fd;
}

static void on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void usage(void)
{
	fprintf(stderr, "usage: u2604-touchpad-bridge [--help]\n");
}

int main(int argc, char **argv)
{
	struct sigaction sa;
	int i;
	int host_retry = 0;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0 ||
		    strcmp(argv[i], "-h") == 0) {
			usage();
			return 0;
		}
		usage();
		return 2;
	}

	for (i = 0; i < MAX_CONSUMERS; i++)
		g_consumers[i] = -1;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	{
		const char *e = getenv("U2604_TP_MUTTER_SOCK");
		if (e && *e)
			g_mutter_sock = e;
		e = getenv("U2604_TP_LOCAL_DEV");
		if (e && *e)
			g_local_dev = e;
	}

	logmsg("starting (mutter=%s host=%s)", g_mutter_sock,
	       U2604_TP_HOST_SOCK);
	if (g_local_dev)
		logmsg("VALIDATION MODE: local device %s, host daemon unused",
		       g_local_dev);

	load_config();
	init_3fg_config();
	u2604_tp_3fg_init(&g_3fg_state);
	u2604_tp_mt_init(&g_mt_state, 1);

	g_listen_fd = make_listener();
	if (g_listen_fd < 0)
		return 1;

	if (g_local_dev)
		attach_local_device();

	while (!g_stop) {
		struct pollfd pfds[3 + MAX_CONSUMERS];
		int nfds = 0;
		int idx_listen, idx_host, idx_li, cons_start;
		int rc, j;

		memset(pfds, 0, sizeof(pfds));

		idx_listen = nfds;
		pfds[nfds].fd = g_listen_fd;
		pfds[nfds].events = POLLIN;
		nfds++;

		idx_host = nfds;
		pfds[nfds].fd = g_host_fd;
		pfds[nfds].events = POLLIN;
		nfds++;

		idx_li = nfds;
		pfds[nfds].fd = g_li ? libinput_get_fd(g_li) : -1;
		pfds[nfds].events = POLLIN;
		nfds++;

		cons_start = nfds;
		for (j = 0; j < MAX_CONSUMERS; j++) {
			pfds[nfds].fd = g_consumers[j];
			pfds[nfds].events = 0; /* only care about HUP/ERR */
			nfds++;
		}

		rc = poll(pfds, (nfds_t)nfds, 200);
		if (rc < 0 && errno != EINTR) {
			logmsg("poll failed: %s", strerror(errno));
			break;
		}

		/* ---- new consumer on the mutter socket ---- */
		if (pfds[idx_listen].revents & POLLIN) {
			int fd = accept(g_listen_fd, NULL, NULL);
			if (fd >= 0) {
				uid_t peer_uid = (uid_t)-1;

				if (!peer_uid_allowed(fd, &peer_uid)) {
					logmsg("rejected consumer from uid %u",
					       (unsigned)peer_uid);
					close(fd);
				} else {
					int fl = fcntl(fd, F_GETFL, 0);
					if (fl >= 0)
						(void)fcntl(fd, F_SETFL,
							    fl | O_NONBLOCK);
					fl = fcntl(fd, F_GETFD, 0);
					if (fl >= 0)
						(void)fcntl(fd, F_SETFD,
							    fl | FD_CLOEXEC);
					if (g_n_consumers < MAX_CONSUMERS) {
						g_consumers[g_n_consumers++] = fd;
						logmsg("consumer connected (n=%d)",
						       g_n_consumers);
					} else {
						logmsg("too many consumers; rejecting");
						close(fd);
					}
				}
			}
		}

		/* ---- consumer hangups ---- */
		/*
		 * Walk backwards so a compaction never invalidates an index we
		 * have not inspected yet, and only trust revents when the pollfd
		 * still refers to the descriptor currently in that slot (a closed
		 * fd number can be recycled by accept() and would otherwise look
		 * like POLLNVAL for a brand-new consumer).
		 */
		for (j = g_n_consumers - 1; j >= 0; j--) {
			short rev;

			if (pfds[cons_start + j].fd != g_consumers[j])
				continue;
			rev = pfds[cons_start + j].revents;
			if (rev & (POLLHUP | POLLERR | POLLNVAL))
				consumer_drop(j, "hangup");
		}

		/* ---- host messages ---- */
		if (g_host_fd >= 0 &&
		    (pfds[idx_host].revents & (POLLIN | POLLHUP | POLLERR))) {
			if (pfds[idx_host].revents & (POLLHUP | POLLERR)) {
				host_disconnect("hangup");
				teardown_libinput("host hangup");
			} else {
				host_readable();
			}
		}

		/* ---- libinput ---- */
		if (g_li && (pfds[idx_li].revents & (POLLIN | POLLERR))) {
			/*
			 * Sample the kernel MT table first: libinput's wakeup
			 * coincides with a raw evdev frame, and sampling before
			 * dispatch means our 3-finger SWIPE BEGIN/UPDATE and
			 * finger-count suppression are in effect for the high
			 * level libinput events of the same frame.
			 */
			sample_raw_mt();
			dispatch_libinput();
		}

		/*
		 * SAFETY: only stay connected to the host while a consumer is
		 * present. No consumer -> drop the host link -> host revokes the
		 * grab -> touchpad is back on HyperOS.
		 */
		if (g_n_consumers == 0 && g_host_fd >= 0) {
			host_disconnect("no consumer");
			teardown_libinput("no consumer");
		}

		/* (Re)connect to the host lazily while a consumer exists. */
		if (!g_local_dev && g_n_consumers > 0 && g_host_fd < 0) {
			if (host_retry == 0) {
				if (host_connect() < 0)
					host_retry = 5; /* ~1s backoff */
			}
			if (host_retry > 0)
				host_retry--;
		}
	}

	logmsg("shutting down");
	teardown_libinput("service exit");
	host_disconnect("service exit");
	for (i = 0; i < g_n_consumers; i++) {
		if (g_consumers[i] >= 0)
			close(g_consumers[i]);
	}
	if (g_listen_fd >= 0) {
		close(g_listen_fd);
		unlink(g_mutter_sock);
	}
	return 0;
}

/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_kbd_proto.h - shared protocol for the u2604 Xiaomi-keyboard exclusive
 * grab + WIN/F1-F12 bidirectional remap stack.
 *
 * Three parties:
 *
 *   host      /data/adb/u2604-mali-host/u2604-kbd-grabd
 *             owns EVIOCGRAB on "Xiaomi Keyboard" + "Xiaomi Consumer", owns the
 *             /dev/uinput passthrough device used to hand the HyperOS-routed
 *             bare F-row keys (brightness, mic mute, XiaoAi, DND) back to
 *             HyperOS.
 *
 *   container /usr/local/bin/u2604-kbd-bridge
 *             reads the grabbed evdev fds, applies the Fn / F-row routing table
 *             and streams KEY / RELEASE_ALL records to mutter.
 *
 *   mutter    libmutter-18.so.0.0.0 (anland backend)
 *             injects the records into the Clutter seat as real key events.
 *
 * Two wire formats:
 *
 *  1. host <-> container, AF_UNIX SOCK_SEQPACKET on
 *     /data/local/tmp/mb-sock-ubuntu2604/kbd.sock
 *       (bind-mounted into the container as /opt/mb-sock/kbd.sock)
 *     One fixed-size `struct u2604_kbd_msg` per datagram.
 *       GRAB        host -> container, carries exactly one evdev fd (SCM_RIGHTS)
 *       UNGRAB      host -> container, no fd
 *       RELEASE_ALL host -> container, no fd (belt-and-braces unstuck)
 *       HOST_KEY    container -> host, ask the daemon to inject code/value
 *                   on its uinput device so HyperOS sees the original key
 *       SET_LED     container -> host, code=LED id, value=0|1
 *       CAPSLOCK_KEY container -> host, physical Caps Lock press/release edge
 *       SYNC_CAPSLOCK host -> container, value = desired Ubuntu Caps Lock
 *                   state (0|1) to inherit from HyperOS on focus entry
 *
 *  2. container -> mutter, AF_UNIX SOCK_STREAM on /run/u2604-kbd-mutter.sock
 *     Fixed-size `struct u2604_kbd_event` records, no framing header.
 */

#ifndef U2604_KBD_PROTO_H
#define U2604_KBD_PROTO_H

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

/* Container-side paths. */
/*
 * The mutter-facing socket lives in the session runtime directory, not /run:
 * the bridge is a systemd *user* service (it must run as the same user as
 * gnome-shell), and a user service cannot create sockets in /run. Both sides
 * resolve this identically - see u2604_kbd_mutter_sock_path().
 */
#define U2604_KBD_MUTTER_SOCK   "/run/u2604-kbd-mutter.sock"
#define U2604_KBD_MUTTER_SOCK_NAME "u2604-kbd-mutter.sock"
#define U2604_KBD_HOST_SOCK     "/opt/mb-sock/kbd.sock"
#define U2604_KBD_CTL_SOCK      "/opt/mb-sock/kbd-ctl.sock"
/*
 * Container-local control socket for the GNOME Shell Caps Lock LED hook.
 * u2604-kbd-bridge listens here (as uid 1000, in $XDG_RUNTIME_DIR) and relays
 * the exact Caps Lock state to the host daemon over kbd.sock.
 */
#define U2604_KBD_CAPS_SOCK      "/run/u2604-kbd-caps.sock"
#define U2604_KBD_CAPS_SOCK_NAME "u2604-kbd-caps.sock"

/* Host-side equivalents (same directory, bind-mounted). */
#define U2604_KBD_HOST_SOCK_HOST "/data/local/tmp/mb-sock-ubuntu2604/kbd.sock"
#define U2604_KBD_CTL_SOCK_HOST  "/data/local/tmp/mb-sock-ubuntu2604/kbd-ctl.sock"
#define U2604_KBD_SOCK_DIR_HOST  "/data/local/tmp/mb-sock-ubuntu2604"

/* ------------------------------------------------------------------ */
/* The only two devices this stack is ever allowed to grab             */
/* ------------------------------------------------------------------ */

#define U2604_KBD_DEV_KBD   "Xiaomi Keyboard"   /* 15d9:00a3, currently event8  */
#define U2604_KBD_DEV_CONS  "Xiaomi Consumer"   /* 15d9:00a4, currently event11 */
#define U2604_KBD_DEVS_MAX  2

/*
 * Identity of the host daemon's uinput passthrough device.
 *
 * These are the *real* "Xiaomi Keyboard" values, measured from
 * `dumpsys input` on this tablet (Identifier: bus=0x0006, vendor=0x15d9,
 * product=0x00a3, version=0x0000). They are not decoration: HyperOS dispatches
 * the XiaoAi shortcut from the Xiaomi framework, which keys off this identity.
 * With the old made-up 0x2604:0x0001 the KEY_F24 event reached InputReader but
 * never reached the XiaoAi handler, so the XiaoAi key silently did nothing
 * while DND (F23, handled by AOSP notification policy) worked. Since T15 the
 * XiaoAi key is the *bare* F5 (Fn not held).
 */
#define U2604_KBD_UINPUT_VENDOR  0x15d9
#define U2604_KBD_UINPUT_PRODUCT 0x00a3

/* Slots (also the index used in status output). */
#define U2604_KBD_SLOT_KBD   0
#define U2604_KBD_SLOT_CONS  1

/*
 * Hard veto list: names that must never be opened for grabbing, even if a
 * future firmware made one of them look like a keyboard. Matched as a prefix
 * so "goodix_ts,PenM80p" is covered by "goodix_ts".
 */
static const char *const u2604_kbd_forbidden_names[] = {
	"pwrkey",
	"volumeup",
	"volumedown",
	"goodix_ts",
	"Xiaomi Touch",
	"Xiaomi Mouse",
	"Focus Pen",
	"Xiaomi Focus Pen",
	"uinput-xiaomi",
	"uinput_nav",
	"fshaptic",
	"Headset",
	"xiaomi-hall",
};

/* ------------------------------------------------------------------ */
/* 1. Host <-> container control messages                              */
/* ------------------------------------------------------------------ */

#define U2604_KBD_MSG_GRAB        1u /* host -> container, + 1 fd via SCM_RIGHTS */
#define U2604_KBD_MSG_UNGRAB      2u /* host -> container, no fd */
#define U2604_KBD_MSG_RELEASE_ALL 3u /* host -> container, no fd */
#define U2604_KBD_MSG_HOST_KEY    4u /* container -> host, code/value to inject */
#define U2604_KBD_MSG_SET_LED     5u /* container -> host, code=LED id, value=0|1 */
/*
 * Container -> host: physical Caps Lock key press/release observed on the
 * grabbed keyboard evdev fd (code=KEY_CAPSLOCK, value=1 down / 0 up).
 * The host daemon defers EV_LED writes until the key is released + a short
 * MCU settle window, because the Xiaomi keyboard firmware ignores/overrides
 * HID LED reports that arrive while Caps Lock is physically held.
 */
#define U2604_KBD_MSG_CAPSLOCK_KEY 6u
/*
 * Host -> container: on entering/focusing Anland, the host read HyperOS's
 * authoritative Caps Lock state (Xiaomi Keyboard MetaState bit 0x00100000).
 * If it differs from Ubuntu's current XKB Caps Lock state, the bridge injects
 * one synthetic KEY_CAPSLOCK tap into mutter so Ubuntu inherits HyperOS's
 * state and the GNOME extension confirms the new state back to the host.
 * value carries the desired state: 0 = off, 1 = on.
 */
#define U2604_KBD_MSG_SYNC_CAPSLOCK 7u

/* LED ids carried in struct u2604_kbd_msg.code for U2604_KBD_MSG_SET_LED. */
#define U2604_KBD_LED_CAPSLOCK    1u

struct u2604_kbd_msg {
	uint32_t type;              /* U2604_KBD_MSG_* */
	uint32_t slot;              /* U2604_KBD_SLOT_* */
	uint32_t major;             /* st_rdev major of the evdev node */
	uint32_t minor;             /* st_rdev minor of the evdev node */
	uint32_t code;              /* HOST_KEY: linux key code */
	uint32_t value;             /* HOST_KEY: 1 = down, 0 = up */
	char     dev_path[64];      /* e.g. "/dev/input/event8" (host view) */
	char     dev_name[64];      /* e.g. "Xiaomi Keyboard" */
};

/* ------------------------------------------------------------------ */
/* 2. Container -> mutter events                                       */
/* ------------------------------------------------------------------ */

#define U2604_KBD_MAGIC 0x554b4244u /* "UKBD" */

enum u2604_kbd_ev_type {
	KBD_EV_KEY         = 1, /* code = linux key code, value = 1 down / 0 up */
	KBD_EV_RELEASE_ALL = 2, /* release every key this channel still holds */
};

struct u2604_kbd_event {
	uint32_t magic;       /* U2604_KBD_MAGIC */
	uint32_t type;        /* enum u2604_kbd_ev_type */
	uint64_t time_us;     /* informational; mutter re-stamps with its own clock */
	uint32_t code;        /* linux key code */
	uint32_t value;       /* 1 = pressed, 0 = released */
};

/*
 * Resolve the mutter-facing socket path.
 *
 * The bridge runs as a systemd user service so that it is the same user as
 * gnome-shell, which means it cannot create sockets in /run. Both the bridge
 * and mutter therefore resolve the path the same way, in this order:
 *
 *   1. $U2604_KBD_MUTTER_SOCK, if set (explicit override, used by the tests)
 *   2. $XDG_RUNTIME_DIR/u2604-kbd-mutter.sock  (the normal case: /run/user/1000)
 *   3. /run/u2604-kbd-mutter.sock              (last resort, e.g. root shell)
 *
 * Mutter resolves the same value because the session exports
 * XDG_RUNTIME_DIR into the environment it inherits. Returns a pointer to
 * `buf`, which the caller owns.
 */
static inline const char *
u2604_kbd_mutter_sock_path (char *buf, size_t len)
{
	const char *env;

	env = getenv ("U2604_KBD_MUTTER_SOCK");
	if (env && *env)
		{
			snprintf (buf, len, "%s", env);
			return buf;
		}

	env = getenv ("XDG_RUNTIME_DIR");
	if (env && *env)
		{
			snprintf (buf, len, "%s/%s", env, U2604_KBD_MUTTER_SOCK_NAME);
			return buf;
		}

	snprintf (buf, len, "%s", U2604_KBD_MUTTER_SOCK);
	return buf;
}

/*
 * Resolve the container-local Caps Lock state socket path. Both the bridge
 * (which binds it) and the GNOME Shell extension (which connects to it) run as
 * the same desktop user, so $XDG_RUNTIME_DIR is the natural location:
 *
 *   1. $U2604_KBD_CAPS_SOCK, if set (explicit override, used by the tests)
 *   2. $XDG_RUNTIME_DIR/u2604-kbd-caps.sock  (normal case: /run/user/1000)
 *   3. /run/u2604-kbd-caps.sock              (last resort)
 */
static inline const char *
u2604_kbd_caps_sock_path (char *buf, size_t len)
{
	const char *env;

	env = getenv ("U2604_KBD_CAPS_SOCK");
	if (env && *env)
		{
			snprintf (buf, len, "%s", env);
			return buf;
		}

	env = getenv ("XDG_RUNTIME_DIR");
	if (env && *env)
		{
			snprintf (buf, len, "%s/%s", env, U2604_KBD_CAPS_SOCK_NAME);
			return buf;
		}

	snprintf (buf, len, "%s", U2604_KBD_CAPS_SOCK);
	return buf;
}

#endif /* U2604_KBD_PROTO_H */

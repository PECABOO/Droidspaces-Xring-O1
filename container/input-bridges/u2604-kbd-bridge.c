/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-kbd-bridge - container-side bridge for the u2604 Xiaomi-keyboard
 * exclusive grab + WIN/F1-F12 bidirectional remap.
 *
 * Receives the EVIOCGRAB'd evdev fds of "Xiaomi Keyboard" and "Xiaomi Consumer"
 * from the Android host daemon (u2604-kbd-grabd) over /opt/mb-sock/kbd.sock via
 * SCM_RIGHTS, runs every key through the frozen remap table in
 * u2604_kbd_map.h / u2604_kbd_state.h, and streams KBD_EV_KEY and
 * KBD_EV_RELEASE_ALL records to mutter on /run/u2604-kbd-mutter.sock.
 *
 * Two devices, one logical keyboard
 * --------------------------------
 * The firmware splits the keyboard across two HID collections: the bare
 * brightness/media/volume codes and the Fn-layer plain F-row arrive on
 * "Xiaomi Consumer", while F20/SYSRQ/F23/F24, the whole alphanumeric block,
 * the modifiers and WIN arrive on "Xiaomi Keyboard". Both are grabbed and fed
 * through the same state machine, so the remap sees one uninterrupted stream
 * and a modifier held on one collection correctly modifies a key from the other.
 *
 * SAFETY RULES (mirrors the touchpad bridge exactly)
 * --------------------------------------------------
 *  1. The host link is only held while at least one consumer is connected to
 *     the mutter socket. If gnome-shell/mutter goes away we drop the host
 *     connection immediately, which makes the host revoke both grabs and hand
 *     the keyboard straight back to HyperOS.
 *  2. On every teardown path (UNGRAB, RELEASE_ALL, consumer loss, service
 *     exit) every key this channel still believes is held is released into
 *     mutter and into HyperOS, so no modifier can stay stuck on either side.
 *  3. The five keys the container cannot implement (bare F1 brightness-,
 *     F2 brightness+, F3 mic mute, F5 XiaoAi, F6 DND) are never sent to
 *     Ubuntu. They are re-injected into HyperOS through the host's /dev/uinput
 *     device, with a watchdog that force-releases a held HyperOS key after
 *     U2604_KBD_HYPEROS_HOLD_MAX_MS.
 *
 * T15 note: the Fn layers are inverted. With Fn held the firmware reports plain
 * KEY_F1..KEY_F12 and those are passed straight into Ubuntu; with Fn up it
 * reports the shortcut codes and the five HyperOS-owned ones go back to the
 * host. Every rule in the table is code identity, so the bridge never rewrites
 * a code - it only decides the route.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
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

#include "u2604_kbd_proto.h"
#include "u2604_kbd_state.h"

#define MAX_CONSUMERS 4
#define MAX_CAPS_CONNS 4

/* A HyperOS key held longer than this is force-released: HyperOS has no
 * RELEASE_ALL of its own, so a lost release edge would otherwise stick. */
#define U2604_KBD_HYPEROS_HOLD_MAX_MS 1500

#define U2604_KBD_CONFIG "/etc/ubuntu2604-kbd.conf"

static volatile sig_atomic_t g_stop;

/*
 * Debug/validation overrides. Unset in production.
 *   U2604_KBD_MUTTER_SOCK   alternate consumer socket path
 *   U2604_KBD_HOST_SOCK     alternate host daemon socket path
 */
static char g_mutter_sock_buf[256];
static const char *g_mutter_sock = U2604_KBD_MUTTER_SOCK;
static const char *g_host_sock   = U2604_KBD_HOST_SOCK;

static char g_caps_sock_buf[256];
static const char *g_caps_sock = U2604_KBD_CAPS_SOCK;

static int g_listen_fd = -1;
static int g_consumers[MAX_CONSUMERS];
static int g_n_consumers;

static int g_host_fd = -1;

/*
 * Caps Lock LED state reported by the GNOME Shell extension (event-driven
 * Clutter.Keymap state-changed) and relayed to the host daemon as SET_LED.
 * g_capslock is cached across host disconnects so reconnects immediately
 * restore it; g_caps_known stays 0 until the extension has reported once.
 */
static int g_capslock;
static int g_caps_known;
static int g_caps_sent = -1;
/*
 * Loop-suppression flag for host->container Caps Lock sync.  When a
 * U2604_KBD_MSG_SYNC_CAPSLOCK request injects a synthetic KEY_CAPSLOCK tap
 * into mutter we optimistically adopt the desired state and forward it to the
 * host as SET_LED.  The extension's asynchronous state-changed echo with the
 * same state is then absorbed here instead of being bounced back as another
 * SET_LED; a mismatching echo is still adopted so reality always wins.
 */
static int g_caps_sync_echo_pending;
static int g_caps_listen_fd = -1;
/* Physical Caps Lock key state seen on the grabbed slot0 evdev fd. */
static int g_capslock_key_held;

struct caps_conn {
	int fd;
	char buf[128];
	size_t len;
};
static struct caps_conn g_caps_conns[MAX_CAPS_CONNS];

/* Per-slot evdev fds handed over by the host. */
static int g_ev_fd[U2604_KBD_DEVS_MAX] = { -1, -1 };
static char g_ev_path[U2604_KBD_DEVS_MAX][64];
static char g_ev_name[U2604_KBD_DEVS_MAX][64];

/* The shared state machine. */
static u2604_kbd_state g_st;

/* When each HyperOS key went down, for the stuck-key watchdog. */
static int64_t g_hyperos_down_at[KEY_CNT];

static int g_debug;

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

	fprintf(stderr, "u2604-kbd-bridge: %s\n", buf);
}

static int64_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int allow_nonroot_test(void)
{
	const char *e = getenv("U2604_ALLOW_NONROOT_TEST");

	return e && strcmp(e, "1") == 0;
}

/* Container-side consumers: mutter and the GNOME extension run as uid 1000;
 * root is also allowed.  Any other local uid is rejected. */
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
/* Caps Lock LED state relay (GNOME Shell -> host daemon)              */
/* ------------------------------------------------------------------ */

static void caps_conn_close(int idx)
{
	if (idx < 0 || idx >= MAX_CAPS_CONNS)
		return;
	if (g_caps_conns[idx].fd >= 0)
		close(g_caps_conns[idx].fd);
	g_caps_conns[idx].fd = -1;
	g_caps_conns[idx].len = 0;
}

static void caps_send_to_host(void)
{
	struct u2604_kbd_msg m;

	if (g_host_fd < 0 || !g_caps_known)
		return;
	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_SET_LED;
	m.code = U2604_KBD_LED_CAPSLOCK;
	m.value = g_capslock ? 1u : 0u;
	if (send(g_host_fd, &m, sizeof(m), MSG_NOSIGNAL) != (ssize_t)sizeof(m)) {
		logmsg("SET_LED(%d) send failed: %s", g_capslock, strerror(errno));
		return;
	}
	g_caps_sent = g_capslock;
	logmsg("SET_LED capslock=%d -> host", g_capslock);
}

/*
 * Relay the physical Caps Lock key down/up edge to the host daemon so it can
 * defer EV_LED writes until the key is released (and the MCU has settled).
 * Must be sent before feeding the event into the remap/state machine: mutter
 * may react to the press and send CAPSLOCK back over the caps socket, and the
 * host must already know the key is held before that SET_LED arrives.
 */
static void caps_lock_key_send(int held)
{
	struct u2604_kbd_msg m;

	if (g_host_fd < 0)
		return;
	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_CAPSLOCK_KEY;
	m.slot = U2604_KBD_SLOT_KBD;
	m.code = KEY_CAPSLOCK;
	m.value = held ? 1u : 0u;
	if (send(g_host_fd, &m, sizeof(m), MSG_NOSIGNAL) !=
	    (ssize_t)sizeof(m)) {
		logmsg("CAPSLOCK_KEY(%d) send failed: %s", held,
		       strerror(errno));
		return;
	}
	logmsg("CapsLock key %s -> host", held ? "down" : "up");
}

static void caps_lock_key_reset(const char *why)
{
	int was_held = g_capslock_key_held;

	g_capslock_key_held = 0;
	if (!was_held)
		return;
	if (g_host_fd >= 0)
		caps_lock_key_send(0);
	logmsg("CapsLock key held state reset (%s)", why);
}

static void caps_state_update(int v)
{
	v = v ? 1 : 0;
	if (g_caps_sync_echo_pending) {
		g_caps_sync_echo_pending = 0;
		if (v == g_capslock) {
			g_caps_known = 1;
			logmsg("CapsLock sync confirmed by GNOME: %d", v);
			return; /* optimistic SET_LED already sent */
		}
		logmsg("CapsLock sync mismatch: GNOME reports %d (expected %d)",
		       v, g_capslock);
	}
	g_caps_known = 1;
	if (g_capslock != v) {
		g_capslock = v;
		logmsg("CapsLock state from GNOME: %d", v);
	}
	caps_send_to_host();
}

static int caps_parse_line(char *line)
{
	char *p = line;
	size_t n;

	while (*p == ' ' || *p == '\t')
		p++;
	n = strlen(p);
	while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' ||
			 p[n - 1] == ' ' || p[n - 1] == '\t'))
		p[--n] = '\0';
	if (strncmp(p, "CAPSLOCK", 8) == 0) {
		p += 8;
		while (*p == ' ' || *p == '\t')
			p++;
		/* Also accept "CAPSLOCK=1" / "CAPSLOCK: 1". */
		if (*p == '=' || *p == ':')
			p++;
		while (*p == ' ' || *p == '\t')
			p++;
	}
	if (strcmp(p, "1") == 0 || strcmp(p, "on") == 0 ||
	    strcmp(p, "true") == 0)
		return 1;
	if (strcmp(p, "0") == 0 || strcmp(p, "off") == 0 ||
	    strcmp(p, "false") == 0)
		return 0;
	return -1;
}

static void caps_conn_readable(int idx)
{
	struct caps_conn *c = &g_caps_conns[idx];
	char chunk[96];
	ssize_t n;

	n = recv(c->fd, chunk, sizeof(chunk), 0);
	if (n > 0) {
		size_t room = sizeof(c->buf) - 1 - c->len;
		size_t take = (size_t)n < room ? (size_t)n : room;

		if (take > 0) {
			memcpy(c->buf + c->len, chunk, take);
			c->len += take;
			c->buf[c->len] = '\0';
		}
		/* Keep the connection open: the GNOME Shell extension holds one
		 * persistent socket and sends a new line on every state change.
		 * It detects bridge EOF/restart and reconnects with the true
		 * current state, so steady state has zero syscalls and no
		 * reconnect churn. */
		while (c->len > 0) {
			char *nl = strchr(c->buf, '\n');
			char reply[64];
			int v;

			if (!nl && c->len < sizeof(c->buf) - 1)
				break;
			if (nl) {
				*nl = '\0';
			}
			v = caps_parse_line(c->buf);
			if (v >= 0) {
				snprintf(reply, sizeof(reply),
					 "OK capslock=%d\n", v);
				(void)send(c->fd, reply, strlen(reply),
					   MSG_NOSIGNAL);
				caps_state_update(v);
			} else {
				const char *err = "ERR usage: CAPSLOCK 0|1\n";
				(void)send(c->fd, err, strlen(err),
					   MSG_NOSIGNAL);
				logmsg("invalid capsock line ignored");
			}
			if (nl) {
				size_t used = (size_t)(nl - c->buf) + 1;
				size_t rest = c->len - used;

				memmove(c->buf, nl + 1, rest);
				c->len = rest;
				c->buf[rest] = '\0';
			} else {
				c->len = 0;
				c->buf[0] = '\0';
			}
		}
	} else if (n == 0) {
		if (c->len > 0) {
			int v = caps_parse_line(c->buf);
			if (v >= 0)
				caps_state_update(v);
		}
		caps_conn_close(idx);
	} else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
		caps_conn_close(idx);
	}
}

/* ------------------------------------------------------------------ */
/* Consumer (mutter) socket                                            */
/* ------------------------------------------------------------------ */

static void consumer_drop(int idx, const char *why)
{
	int last;

	if (idx < 0 || idx >= g_n_consumers)
		return;

	logmsg("consumer %d disconnected (%s)", idx, why);
	close(g_consumers[idx]);
	g_consumers[idx] = -1;

	last = g_n_consumers - 1;
	if (idx != last) {
		g_consumers[idx] = g_consumers[last];
		g_consumers[last] = -1;
	}
	g_n_consumers--;
}

static void emit_event(const struct u2604_kbd_event *ev)
{
	int i;

	for (i = g_n_consumers - 1; i >= 0; i--) {
		ssize_t n = send(g_consumers[i], ev, sizeof(*ev), MSG_NOSIGNAL);
		if (n != (ssize_t)sizeof(*ev))
			consumer_drop(i, n < 0 ? strerror(errno) : "short write");
	}
}

/* ------------------------------------------------------------------ */
/* Sinks for the state machine                                         */
/* ------------------------------------------------------------------ */

static void ubuntu_sink(void *user, uint16_t code, uint32_t value)
{
	struct u2604_kbd_event ev;

	(void)user;

	memset(&ev, 0, sizeof(ev));
	ev.magic = U2604_KBD_MAGIC;
	ev.time_us = (uint64_t)now_ms() * 1000ull;

	/* 0xFFFF is the state machine's "RELEASE_ALL" sentinel. */
	if (code == 0xFFFFu) {
		ev.type = KBD_EV_RELEASE_ALL;
		emit_event(&ev);
		return;
	}

	ev.type = KBD_EV_KEY;
	ev.code = code;
	ev.value = value ? 1u : 0u;
	emit_event(&ev);
}

static void hyperos_sink(void *user, uint16_t code, uint32_t value)
{
	struct u2604_kbd_msg m;

	(void)user;

	/* Timestamp bookkeeping lives here, next to the only code that changes
	 * the HyperOS-side held set, so the two can never drift apart. */
	if (code < KEY_CNT)
		g_hyperos_down_at[code] = value ? now_ms() : 0;

	if (g_host_fd < 0)
		return;

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_HOST_KEY;
	m.code = code;
	m.value = value ? 1u : 0u;

	if (send(g_host_fd, &m, sizeof(m), MSG_NOSIGNAL) != (ssize_t)sizeof(m))
		logmsg("HOST_KEY(%u,%u) send failed: %s", code, value,
		       strerror(errno));
	else if (value)
		logmsg("HyperOS passthrough: KEY_%u down", code);
}

/*
 * Host -> container Caps Lock sync (HyperOS -> Ubuntu).
 *
 * On focus entry the host reads HyperOS's real Caps Lock MetaState and sends
 * the desired state here if it differs from Ubuntu's XKB state.  We inject
 * exactly one synthetic KEY_CAPSLOCK press+release into mutter, the same
 * event stream a physical Caps Lock press produces.  This is deliberately
 * NOT fed through u2604_kbd_state and never emits U2604_KBD_MSG_CAPSLOCK_KEY
 * back to the host, so there is no feedback loop.  The optimistic cache update
 * keeps the host LED in lock-step immediately; the extension's state-changed
 * echo is matched by g_caps_sync_echo_pending in caps_state_update().
 */
static void ubuntu_caps_inject_tap(void)
{
	struct u2604_kbd_event ev;
	uint64_t t = (uint64_t)now_ms() * 1000ull;

	memset(&ev, 0, sizeof(ev));
	ev.magic = U2604_KBD_MAGIC;
	ev.type = KBD_EV_KEY;
	ev.time_us = t;
	ev.code = KEY_CAPSLOCK;
	ev.value = 1;
	emit_event(&ev);
	ev.value = 0;
	emit_event(&ev);
}

static void sync_capslock_from_host(int desired)
{
	desired = desired ? 1 : 0;
	if (!g_caps_known) {
		logmsg("SYNC_CAPSLOCK(%d) ignored: GNOME Caps Lock state unknown",
		       desired);
		return;
	}
	if (g_capslock == desired) {
		logmsg("SYNC_CAPSLOCK(%d): Ubuntu already matches (no toggle)",
		       desired);
		caps_send_to_host();
		return;
	}
	if (g_n_consumers <= 0) {
		logmsg("SYNC_CAPSLOCK(%d): no mutter consumer; cannot toggle",
		       desired);
		return;
	}
	logmsg("SYNC_CAPSLOCK(%d): Ubuntu was %d, injecting KEY_CAPSLOCK tap",
	       desired, g_capslock);
	g_caps_sync_echo_pending = 1;
	ubuntu_caps_inject_tap();
	g_capslock = desired;
	g_caps_known = 1;
	caps_send_to_host();
}

/* ------------------------------------------------------------------ */
/* Host connection lifecycle                                           */
/* ------------------------------------------------------------------ */

static void close_ev_fds(const char *why)
{
	int s;

	caps_lock_key_reset(why);
	for (s = 0; s < U2604_KBD_DEVS_MAX; s++) {
		if (g_ev_fd[s] >= 0) {
			logmsg("closing slot%d evdev fd (%s)", s, why);
			close(g_ev_fd[s]);
			g_ev_fd[s] = -1;
		}
	}
}

/*
 * Drop one grabbed device and release exactly what it was holding.
 *
 * A HID collection can detach on its own - the magnetic keyboard is two
 * collections and the kernel can tear one down before the other. Releasing only
 * that slot's keys is the difference between "one collection went away" and "a
 * modifier is stuck down until the whole keyboard is unplugged": the shared
 * sent_down[]/hyperos_down[] sets would otherwise keep a key down for as long as
 * the *surviving* collection holds the grab.
 */
static void drop_slot(int slot, const char *why)
{
	if (slot < 0 || slot >= U2604_KBD_DEVS_MAX)
		return;
	if (slot == U2604_KBD_SLOT_KBD)
		caps_lock_key_reset(why);
	if (g_ev_fd[slot] >= 0) {
		close(g_ev_fd[slot]);
		g_ev_fd[slot] = -1;
	}
	logmsg("slot%d dropped (%s); releasing its keys", slot, why);
	u2604_kbd_state_release_slot(&g_st, (uint8_t)slot, why);

	/* If that was the last grabbed device, nothing can deliver a release any
	 * more, so clear the whole state (including the RELEASE_ALL record). */
	if (g_ev_fd[0] < 0 && g_ev_fd[1] < 0)
		u2604_kbd_state_release_all(&g_st, why);
}

static void teardown_all(const char *why)
{
	logmsg("teardown (%s)", why);
	close_ev_fds(why);
	u2604_kbd_state_release_all(&g_st, why);
}

static void host_disconnect(const char *why)
{
	if (g_host_fd < 0)
		return;
	logmsg("disconnecting from host kbd.sock (%s)", why);
	close(g_host_fd);
	g_host_fd = -1;
	g_caps_sent = -1;
}

static int host_connect(void)
{
	struct sockaddr_un addr;
	int fd;

	if (g_host_fd >= 0)
		return 0;

	fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		logmsg("socket(kbd.sock): %s", strerror(errno));
		return -1;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_host_sock);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1; /* caller retries silently */
	}

	g_host_fd = fd;
	logmsg("connected to host %s", g_host_sock);
	/* Replay the cached Caps Lock state immediately on every reconnect,
	 * so a host daemon restart or re-grab cannot leave the LED stale. */
	if (g_caps_known)
		caps_send_to_host();
	if (g_capslock_key_held)
		caps_lock_key_send(1);
	return 0;
}

static void handle_host_msg(const struct u2604_kbd_msg *m, int fd)
{
	switch (m->type) {
	case U2604_KBD_MSG_GRAB:
		if (fd < 0) {
			logmsg("GRAB without an fd; ignoring");
			return;
		}
		if (m->slot >= U2604_KBD_DEVS_MAX) {
			logmsg("GRAB for out-of-range slot %u; closing fd", m->slot);
			close(fd);
			return;
		}
		if (g_ev_fd[m->slot] >= 0) {
			logmsg("slot%u re-GRAB; closing previous fd", m->slot);
			if (m->slot == U2604_KBD_SLOT_KBD)
				caps_lock_key_reset("re-GRAB");
			close(g_ev_fd[m->slot]);
			g_ev_fd[m->slot] = -1;
			/* The old fd can no longer deliver the releases for
			 * whatever it was holding, so undo them now. */
			u2604_kbd_state_release_slot(&g_st, (uint8_t)m->slot,
						     "re-GRAB");
		}
		{
			int fl = fcntl(fd, F_GETFL, 0);
			if (fl >= 0)
				(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
			fl = fcntl(fd, F_GETFD, 0);
			if (fl >= 0)
				(void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
		}
		g_ev_fd[m->slot] = fd;
		snprintf(g_ev_path[m->slot], sizeof(g_ev_path[m->slot]), "%s",
			 m->dev_path);
		snprintf(g_ev_name[m->slot], sizeof(g_ev_name[m->slot]), "%s",
			 m->dev_name);
		logmsg("GRAB slot%u %s (%s) rdev=%u:%u fd=%d", m->slot,
		       m->dev_path, m->dev_name, m->major, m->minor, fd);
		break;

	case U2604_KBD_MSG_UNGRAB:
		if (fd >= 0)
			close(fd);
		if (m->slot < U2604_KBD_DEVS_MAX && g_ev_fd[m->slot] >= 0) {
			if (m->slot == U2604_KBD_SLOT_KBD)
				caps_lock_key_reset("host UNGRAB");
			close(g_ev_fd[m->slot]);
			g_ev_fd[m->slot] = -1;
			/* Release only this collection's keys: the other one may
			 * still be grabbed and still legitimately holding some. */
			logmsg("UNGRAB slot%u from host", m->slot);
			u2604_kbd_state_release_slot(&g_st, (uint8_t)m->slot,
						     "host UNGRAB");
		} else {
			logmsg("UNGRAB slot%u from host (was not grabbed)",
			       m->slot);
		}
		/* Only clear the whole state when nothing is left grabbed. */
		if (g_ev_fd[0] < 0 && g_ev_fd[1] < 0)
			u2604_kbd_state_release_all(&g_st, "host UNGRAB");
		break;

	case U2604_KBD_MSG_RELEASE_ALL:
		if (fd >= 0)
			close(fd);
		u2604_kbd_state_release_all(&g_st, "host RELEASE_ALL");
		break;

	case U2604_KBD_MSG_SYNC_CAPSLOCK:
		if (fd >= 0)
			close(fd);
		sync_capslock_from_host(m->value ? 1 : 0);
		break;

	default:
		logmsg("unknown message type %u from host", m->type);
		if (fd >= 0)
			close(fd);
		break;
	}
}

static void host_readable(void)
{
	struct u2604_kbd_msg m;
	char cbuf[CMSG_SPACE(sizeof(int) * 16)];
	struct msghdr msg;
	struct iovec iov;
	struct cmsghdr *cm;
	ssize_t n;
	int fd = -1;

	memset(&msg, 0, sizeof(msg));
	memset(cbuf, 0, sizeof(cbuf));
	memset(&m, 0, sizeof(m));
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
		teardown_all("host error");
		return;
	}
	/* Drain every SCM_RIGHTS fd even for short messages (a short datagram
	 * must not leak the received descriptor). */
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
		teardown_all("host closed");
		return;
	}
	if (n != (ssize_t)sizeof(m)) {
		if (fd >= 0)
			close(fd);
		logmsg("short message from host (%zd bytes)", n);
		return;
	}

	handle_host_msg(&m, fd);
}

/* ------------------------------------------------------------------ */
/* evdev reading                                                       */
/* ------------------------------------------------------------------ */

static void read_evdev(int slot)
{
	struct input_event evs[64];
	ssize_t n;
	size_t i, count;

	for (;;) {
		n = read(g_ev_fd[slot], evs, sizeof(evs));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return;
			/* EACCES/ENODEV after EVIOCREVOKE is the normal
			 * "host took it back" path, not an error. */
			logmsg("slot%d read failed (%s); dropping fd", slot,
			       strerror(errno));
			drop_slot(slot, "read error");
			return;
		}
		if (n == 0)
			return;
		if (n % (ssize_t)sizeof(struct input_event) != 0) {
			logmsg("slot%d short evdev read (%zd bytes)", slot, n);
			return;
		}

		count = (size_t)n / sizeof(struct input_event);
		for (i = 0; i < count; i++) {
			if (evs[i].type != EV_KEY)
				continue;
			if (slot == U2604_KBD_SLOT_KBD &&
			    evs[i].code == KEY_CAPSLOCK) {
				int held = evs[i].value != 0;

				if (held != g_capslock_key_held) {
					g_capslock_key_held = held;
					caps_lock_key_send(held);
				}
			}
			u2604_kbd_state_feed_slot(&g_st, evs[i].code,
						  (uint32_t)evs[i].value,
						  (uint8_t)slot);
			if (g_debug && evs[i].value != 2)
				logmsg("ev slot%d code=%u value=%d",
				       slot, evs[i].code, evs[i].value);
		}
	}
}

/* Force-release a HyperOS key whose release edge never arrived. */
static void expire_hyperos_holds(void)
{
	int64_t t = now_ms();
	uint32_t code;

	for (code = 0; code < KEY_CNT; code++) {
		int64_t down_at;

		if (!g_st.hyperos_down[code])
			continue;
		if (t - g_hyperos_down_at[code] < U2604_KBD_HYPEROS_HOLD_MAX_MS)
			continue;
		down_at = g_hyperos_down_at[code];
		g_st.hyperos_down[code] = 0;
		hyperos_sink(NULL, (uint16_t)code, 0);
		logmsg("HyperOS KEY_%u force-released after %lld ms", code,
		       (long long)(t - down_at));
	}
}

/* ------------------------------------------------------------------ */
/* Listener                                                            */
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
		logmsg("bind(mutter): %s", strerror(errno));
		close(fd);
		return -1;
	}
	restrict_sock_perms(g_mutter_sock);

	if (listen(fd, 8) < 0) {
		logmsg("listen(mutter): %s", strerror(errno));
		close(fd);
		unlink(g_mutter_sock);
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

static int make_caps_listener(void)
{
	struct sockaddr_un addr;
	int fd;

	unlink(g_caps_sock);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		logmsg("socket(caps): %s; Caps Lock LED relay disabled",
		       strerror(errno));
		return -1;
	}
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_caps_sock);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		logmsg("bind(caps %s): %s; Caps Lock LED relay disabled",
		       g_caps_sock, strerror(errno));
		close(fd);
		return -1;
	}
	restrict_sock_perms(g_caps_sock);
	if (listen(fd, 8) < 0) {
		logmsg("listen(caps): %s; Caps Lock LED relay disabled",
		       strerror(errno));
		close(fd);
		unlink(g_caps_sock);
		return -1;
	}
	{
		int fl = fcntl(fd, F_GETFL, 0);
		if (fl >= 0)
			(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	}
	logmsg("listening on %s (0660)", g_caps_sock);
	return fd;
}

/* ------------------------------------------------------------------ */
/* Config                                                              */
/* ------------------------------------------------------------------ */

static void load_config(void)
{
	FILE *f = fopen(U2604_KBD_CONFIG, "r");
	char line[256];

	if (!f)
		return;

	while (fgets(line, sizeof(line), f)) {
		char *eq, *k, *v;
		size_t n;

		if (line[0] == '#' || line[0] == '\n')
			continue;
		eq = strchr(line, '=');
		if (!eq)
			continue;
		*eq = '\0';
		k = line;
		v = eq + 1;
		n = strlen(v);
		while (n > 0 && (v[n - 1] == '\n' || v[n - 1] == '\r'))
			v[--n] = '\0';
		if (strcmp(k, "DEBUG") == 0)
			g_debug = atoi(v);
	}
	fclose(f);
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

static void on_signal(int sig)
{
	(void)sig;
	g_stop = 1;
}

static void usage(void)
{
	fprintf(stderr, "usage: u2604-kbd-bridge [--help]\n");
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
	for (i = 0; i < MAX_CAPS_CONNS; i++) {
		g_caps_conns[i].fd = -1;
		g_caps_conns[i].len = 0;
	}

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	/* Resolves $U2604_KBD_MUTTER_SOCK, else $XDG_RUNTIME_DIR/..., else /run/...
	 * - the identical rule mutter applies, so the two can never disagree. */
	g_mutter_sock = u2604_kbd_mutter_sock_path(g_mutter_sock_buf,
						  sizeof(g_mutter_sock_buf));
	g_caps_sock = u2604_kbd_caps_sock_path(g_caps_sock_buf,
					       sizeof(g_caps_sock_buf));
	{
		const char *e = getenv("U2604_KBD_HOST_SOCK");
		if (e && *e)
			g_host_sock = e;
	}

	logmsg("starting (mutter=%s host=%s caps=%s)", g_mutter_sock,
	       g_host_sock, g_caps_sock);
	{
		uint16_t codes[U2604_KBD_MAX_HYPEROS];
		unsigned n = u2604_kbd_hyperos_codes(codes,
						     U2604_KBD_MAX_HYPEROS);
		unsigned ci;

		logmsg("remap table: %zu bare F-row rules + %zu Fn rules, "
		       "%zu total, %u routed to HyperOS",
		       U2604_KBD_N_BARE, U2604_KBD_N_FN, U2604_KBD_N_TOTAL, n);
		for (ci = 0; ci < n; ci++)
			logmsg("  HyperOS-routed code %u", codes[ci]);
	}

	load_config();
	u2604_kbd_state_init(&g_st, ubuntu_sink, hyperos_sink, NULL);

	g_listen_fd = make_listener();
	if (g_listen_fd < 0)
		return 1;
	g_caps_listen_fd = make_caps_listener();

	while (!g_stop) {
		struct pollfd pfds[5 + U2604_KBD_DEVS_MAX + MAX_CONSUMERS +
				   MAX_CAPS_CONNS];
		int nfds = 0;
		int idx_listen, idx_host, idx_caps;
		int ev_start, cons_start, caps_start;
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

		idx_caps = nfds;
		pfds[nfds].fd = g_caps_listen_fd;
		pfds[nfds].events = POLLIN;
		nfds++;

		ev_start = nfds;
		for (j = 0; j < U2604_KBD_DEVS_MAX; j++) {
			pfds[nfds].fd = g_ev_fd[j];
			pfds[nfds].events = POLLIN;
			nfds++;
		}

		cons_start = nfds;
		for (j = 0; j < MAX_CONSUMERS; j++) {
			pfds[nfds].fd = g_consumers[j];
			pfds[nfds].events = 0; /* only care about HUP/ERR */
			nfds++;
		}

		caps_start = nfds;
		for (j = 0; j < MAX_CAPS_CONNS; j++) {
			pfds[nfds].fd = g_caps_conns[j].fd;
			pfds[nfds].events = POLLIN;
			nfds++;
		}

		rc = poll(pfds, (nfds_t)nfds, 100);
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
		for (j = g_n_consumers - 1; j >= 0; j--) {
			short rev;

			if (pfds[cons_start + j].fd != g_consumers[j])
				continue;
			rev = pfds[cons_start + j].revents;
			if (rev & (POLLHUP | POLLERR | POLLNVAL))
				consumer_drop(j, "hangup");
		}

		/* ---- Caps Lock state socket (GNOME Shell extension) ---- */
		if (g_caps_listen_fd >= 0 &&
		    (pfds[idx_caps].revents & POLLIN)) {
			for (;;) {
				int fd = accept(g_caps_listen_fd, NULL, NULL);
				int slot = -1;

				if (fd < 0)
					break;
				{
					uid_t peer_uid = (uid_t)-1;

					if (!peer_uid_allowed(fd, &peer_uid)) {
						logmsg("rejected caps client from uid %u",
						       (unsigned)peer_uid);
						close(fd);
						continue;
					}
				}
				{
					int fl = fcntl(fd, F_GETFL, 0);
					if (fl >= 0)
						(void)fcntl(fd, F_SETFL,
							    fl | O_NONBLOCK);
					fl = fcntl(fd, F_GETFD, 0);
					if (fl >= 0)
						(void)fcntl(fd, F_SETFD,
							    fl | FD_CLOEXEC);
				}
				for (j = 0; j < MAX_CAPS_CONNS; j++) {
					if (g_caps_conns[j].fd < 0) {
						slot = j;
						break;
					}
				}
				if (slot < 0) {
					close(fd);
					continue;
				}
				g_caps_conns[slot].fd = fd;
				g_caps_conns[slot].len = 0;
			}
		}
		for (j = 0; j < MAX_CAPS_CONNS; j++) {
			struct caps_conn *c = &g_caps_conns[j];
			short rev;

			if (c->fd < 0)
				continue;
			if (pfds[caps_start + j].fd != c->fd)
				continue;
			rev = pfds[caps_start + j].revents;
			if (rev & (POLLIN | POLLHUP | POLLERR | POLLNVAL))
				caps_conn_readable(j);
		}

		/* ---- host messages ---- */
		if (g_host_fd >= 0 &&
		    (pfds[idx_host].revents & (POLLIN | POLLHUP | POLLERR))) {
			if (pfds[idx_host].revents & (POLLHUP | POLLERR)) {
				host_disconnect("hangup");
				teardown_all("host hangup");
			} else {
				host_readable();
			}
		}

		/* ---- grabbed evdev fds ---- */
		for (j = 0; j < U2604_KBD_DEVS_MAX; j++) {
			short rev;

			if (g_ev_fd[j] < 0)
				continue;
			if (pfds[ev_start + j].fd != g_ev_fd[j])
				continue;
			rev = pfds[ev_start + j].revents;
			if (rev & POLLIN) {
				read_evdev(j);
				continue;
			}
			/* HUP/ERR without data: the collection went away. Drop it
			 * and release what it held; read_evdev() would only have
			 * discovered the same thing one syscall later. */
			if (rev & (POLLHUP | POLLERR | POLLNVAL))
				drop_slot(j, "evdev hangup");
		}

		expire_hyperos_holds();

		/*
		 * SAFETY: only stay connected to the host while a consumer is
		 * present. No consumer -> drop the host link -> host revokes
		 * both grabs -> keyboard is HyperOS's again.
		 */
		if (g_n_consumers == 0 && g_host_fd >= 0) {
			host_disconnect("no consumer");
			teardown_all("no consumer");
		}

		/* (Re)connect to the host lazily while a consumer exists. */
		if (g_n_consumers > 0 && g_host_fd < 0) {
			if (host_retry == 0) {
				if (host_connect() < 0)
					host_retry = 5; /* ~0.5s backoff */
			}
			if (host_retry > 0)
				host_retry--;
		}
	}

	logmsg("shutting down (ubuntu_edges=%lu hyperos_taps=%lu release_all=%lu "
	       "unmapped=%lu counterpart_adopts=%lu autorepeat_ignored=%lu "
	       "duplicate_presses=%lu)",
	       g_st.n_ubuntu_edges, g_st.n_hyperos_taps, g_st.n_release_all,
	       g_st.n_unmapped_presses, g_st.n_counterpart_adopts,
	       g_st.n_ignored_autorepeat, g_st.n_duplicate_presses);
	teardown_all("service exit");
	host_disconnect("service exit");
	for (i = 0; i < g_n_consumers; i++) {
		if (g_consumers[i] >= 0)
			close(g_consumers[i]);
	}
	for (i = 0; i < MAX_CAPS_CONNS; i++)
		caps_conn_close(i);
	if (g_caps_listen_fd >= 0) {
		close(g_caps_listen_fd);
		unlink(g_caps_sock);
		g_caps_listen_fd = -1;
	}
	if (g_listen_fd >= 0) {
		close(g_listen_fd);
		unlink(g_mutter_sock);
	}
	return 0;
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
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

static int g_listen_fd = -1;
static int g_consumers[MAX_CONSUMERS];
static int g_n_consumers;

static int g_host_fd = -1;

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

/* ------------------------------------------------------------------ */
/* Host connection lifecycle                                           */
/* ------------------------------------------------------------------ */

static void close_ev_fds(const char *why)
{
	int s;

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
	char cbuf[CMSG_SPACE(sizeof(int))];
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
	if (n == 0) {
		host_disconnect("host closed");
		teardown_all("host closed");
		return;
	}
	if (n != (ssize_t)sizeof(m)) {
		logmsg("short message from host (%zd bytes)", n);
		return;
	}

	for (cm = CMSG_FIRSTHDR(&msg); cm; cm = CMSG_NXTHDR(&msg, cm)) {
		if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
		    cm->cmsg_len >= CMSG_LEN(sizeof(int))) {
			memcpy(&fd, CMSG_DATA(cm), sizeof(int));
			break;
		}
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
		if (!g_st.hyperos_down[code])
			continue;
		if (t - g_hyperos_down_at[code] < U2604_KBD_HYPEROS_HOLD_MAX_MS)
			continue;
		g_st.hyperos_down[code] = 0;
		hyperos_sink(NULL, (uint16_t)code, 0);
		logmsg("HyperOS KEY_%u force-released after %lld ms", code,
		       (long long)(t - g_hyperos_down_at[code]));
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
	(void)chmod(g_mutter_sock, 0666);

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
	logmsg("listening on %s (0666)", g_mutter_sock);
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
	{
		const char *e = getenv("U2604_KBD_HOST_SOCK");
		if (e && *e)
			g_host_sock = e;
	}

	logmsg("starting (mutter=%s host=%s)", g_mutter_sock, g_host_sock);
	{
		uint16_t codes[U2604_KBD_MAX_HYPEROS];
		unsigned n = u2604_kbd_hyperos_codes(codes,
						     U2604_KBD_MAX_HYPEROS);
		unsigned i;

		logmsg("remap table: %zu bare F-row rules + %zu Fn rules, "
		       "%zu total, %u routed to HyperOS",
		       U2604_KBD_N_BARE, U2604_KBD_N_FN, U2604_KBD_N_TOTAL, n);
		for (i = 0; i < n; i++)
			logmsg("  HyperOS-routed code %u", codes[i]);
	}

	load_config();
	u2604_kbd_state_init(&g_st, ubuntu_sink, hyperos_sink, NULL);

	g_listen_fd = make_listener();
	if (g_listen_fd < 0)
		return 1;

	while (!g_stop) {
		struct pollfd pfds[3 + U2604_KBD_DEVS_MAX + MAX_CONSUMERS];
		int nfds = 0;
		int idx_listen, idx_host;
		int ev_start, cons_start;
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

		rc = poll(pfds, (nfds_t)nfds, 100);
		if (rc < 0 && errno != EINTR) {
			logmsg("poll failed: %s", strerror(errno));
			break;
		}

		/* ---- new consumer on the mutter socket ---- */
		if (pfds[idx_listen].revents & POLLIN) {
			int fd = accept(g_listen_fd, NULL, NULL);
			if (fd >= 0) {
				int fl = fcntl(fd, F_GETFL, 0);
				if (fl >= 0)
					(void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
				fl = fcntl(fd, F_GETFD, 0);
				if (fl >= 0)
					(void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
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

		/* ---- consumer hangups ---- */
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
	if (g_listen_fd >= 0) {
		close(g_listen_fd);
		unlink(g_mutter_sock);
	}
	return 0;
}

/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-kbd-itest - end-to-end integration test of u2604-kbd-bridge.
 *
 * The unit test (u2604-kbd-selftest) proves the routing decision is right. This
 * proves the *plumbing* around it is right, by running the real shipping
 * u2604-kbd-bridge as a child process and talking to it over real AF_UNIX
 * sockets:
 *
 *   test (acting as host daemon)  --kbd.sock (SEQPACKET + SCM_RIGHTS)-->  bridge
 *   bridge --kbd-mutter.sock (STREAM)-->  test (acting as mutter)
 *
 * Every part of the production path is exercised for real:
 *   * the SOCK_SEQPACKET datagram framing and the SCM_RIGHTS fd handoff
 *   * the GRAB / UNGRAB / RELEASE_ALL host messages
 *   * the fixed-size struct u2604_kbd_event stream to mutter
 *   * the HOST_KEY message travelling back for the HyperOS-routed keys
 *   * the bridge's own consumer-presence safety rule
 *
 * T15 semantics: with Fn held the firmware reports plain KEY_F1..KEY_F12 and
 * every one must reach mutter untouched; with Fn up it reports the shortcut
 * codes and exactly five of them (F1 brightness-, F2 brightness+, F3 mic mute,
 * F5 XiaoAi, F6 DND) must travel back to the host as HOST_KEY while the bare
 * screenshot key (F4 = KEY_SYSRQ) and the media/volume block go to mutter.
 *
 * The "grabbed device" is a pipe rather than an evdev node, because a container
 * has no /dev/uinput and the live keyboard must not be disturbed. The bridge
 * only ever read()s the fd and parses struct input_event out of it, so a pipe
 * carrying those bytes exercises exactly the same code as a real evdev node.
 *
 * Isolation: everything lives under a private temp dir and the bridge is given
 * U2604_KBD_MUTTER_SOCK / U2604_KBD_HOST_SOCK overrides, so the live session's
 * sockets and the live grab are never touched.
 *
 * Usage: u2604-kbd-itest [path-to-u2604-kbd-bridge]
 *        (default /usr/local/bin/u2604-kbd-bridge; also honours
 *         $U2604_KBD_BRIDGE_BIN, which is how the host build is tested
 *         without installing it)
 * Exit 0 = pass.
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
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "u2604_kbd_proto.h"
#include "u2604_kbd_map.h"

static int g_fail;
static int g_checks;

#define CHECK(cond, ...)                                                    \
	do {                                                                \
		g_checks++;                                                 \
		if (!(cond)) {                                              \
			g_fail++;                                           \
			printf("  FAIL %s:%d: ", __FILE__, __LINE__);       \
			printf(__VA_ARGS__);                                \
			printf("\n");                                       \
		}                                                           \
	} while (0)

static char g_dir[128];
static char g_host_path[192];
static char g_mutter_path[192];

/* ------------------------------------------------------------------ */

static void die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fprintf(stderr, "\n");
	exit(2);
}

/*
 * Fill an AF_UNIX address from `path`, refusing a path that does not fit.
 *
 * sun_path is 108 bytes; a silently truncated path would name a socket nobody
 * can find, which is indistinguishable from "the bridge never connected". The
 * copy is explicit rather than an snprintf("%s") so the compiler can see the
 * bound and -Wformat-truncation stays quiet.
 */
static void fill_addr(struct sockaddr_un *addr, const char *path)
{
	size_t n = strlen(path);

	if (n >= sizeof(addr->sun_path))
		die("socket path too long (%zu >= %zu): %s", n,
		    sizeof(addr->sun_path), path);

	memset(addr, 0, sizeof(*addr));
	addr->sun_family = AF_UNIX;
	memcpy(addr->sun_path, path, n);
}

/*
 * Bind an AF_UNIX listener at `path`.
 */
static int make_listener(const char *path, int type, int backlog)
{
	struct sockaddr_un addr;
	int fd;

	unlink(path);
	fd = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
	if (fd < 0)
		die("socket(%s): %s", path, strerror(errno));

	fill_addr(&addr, path);

	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
		die("bind(%s): %s", path, strerror(errno));
	(void)chmod(path, 0666);
	if (listen(fd, backlog) < 0)
		die("listen(%s): %s", path, strerror(errno));
	return fd;
}

static int accept_timeout(int lfd, int ms)
{
	struct pollfd p;
	int rc;

	p.fd = lfd;
	p.events = POLLIN;
	rc = poll(&p, 1, ms);
	if (rc <= 0)
		return -1;
	return accept(lfd, NULL, NULL);
}

/* Read exactly n bytes, or fail. */
static int read_full(int fd, void *buf, size_t n, int ms)
{
	size_t got = 0;

	while (got < n) {
		struct pollfd p;
		ssize_t r;

		p.fd = fd;
		p.events = POLLIN;
		if (poll(&p, 1, ms) <= 0)
			return -1;
		r = read(fd, (char *)buf + got, n - got);
		if (r <= 0)
			return -1;
		got += (size_t)r;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* Fake host -> bridge                                                 */
/* ------------------------------------------------------------------ */

static int send_msg_fd(int sock, const struct u2604_kbd_msg *m, int fd)
{
	struct msghdr msg;
	struct iovec iov;
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct cmsghdr *cm;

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
	return sendmsg(sock, &msg, MSG_NOSIGNAL) == (ssize_t)sizeof(*m) ? 0 : -1;
}

static int send_simple(int sock, uint32_t type, uint32_t slot)
{
	struct u2604_kbd_msg m;

	memset(&m, 0, sizeof(m));
	m.type = type;
	m.slot = slot;
	return send_msg_fd(sock, &m, -1);
}

/* Write one evdev key event pair (KEY + SYN) into the fake device. */
static int push_key(int wfd, uint16_t code, int32_t value)
{
	struct input_event ev[2];

	memset(ev, 0, sizeof(ev));
	ev[0].type = EV_KEY;
	ev[0].code = code;
	ev[0].value = value;
	ev[1].type = EV_SYN;
	ev[1].code = SYN_REPORT;
	ev[1].value = 0;

	return write(wfd, ev, sizeof(ev)) == (ssize_t)sizeof(ev) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* Fake mutter consumer                                                */
/* ------------------------------------------------------------------ */

struct got {
	struct u2604_kbd_event ev[256];
	int n;
};

static int drain_mutter(int fd, struct got *g)
{
	for (;;) {
		struct pollfd p;
		ssize_t r;

		p.fd = fd;
		p.events = POLLIN;
		if (poll(&p, 1, 0) <= 0)
			return 0;
		if (g->n >= (int)(sizeof(g->ev) / sizeof(g->ev[0])))
			return 0;
		r = read(fd, &g->ev[g->n], sizeof(g->ev[0]));
		if (r != (ssize_t)sizeof(g->ev[0]))
			return -1;
		g->n++;
	}
}

/* Wait until at least n records have arrived, or time out. */
static void wait_n(int fd, struct got *g, int n, int ms)
{
	int waited = 0;

	while (g->n < n && waited < ms) {
		drain_mutter(fd, g);
		if (g->n >= n)
			return;
		usleep(5000);
		waited += 5;
	}
}

/*
 * Is `code` one the table sends back to HyperOS? Derived from the shipping
 * header, so a route change can never leave a stale expectation behind.
 */
static int routed_to_hyperos(uint16_t code)
{
	return u2604_kbd_hyperos_code_allowed(code);
}

static const char *kname(uint16_t c)
{
	static char b[24];

	switch (c) {
	case KEY_F1: return "F1";
	case KEY_F2: return "F2";
	case KEY_F3: return "F3";
	case KEY_F4: return "F4";
	case KEY_F5: return "F5";
	case KEY_F6: return "F6";
	case KEY_F7: return "F7";
	case KEY_F8: return "F8";
	case KEY_F9: return "F9";
	case KEY_F10: return "F10";
	case KEY_F11: return "F11";
	case KEY_F12: return "F12";
	case KEY_BRIGHTNESSDOWN: return "BRIGHTDOWN";
	case KEY_BRIGHTNESSUP: return "BRIGHTUP";
	case KEY_F20: return "F20";
	case KEY_SYSRQ: return "SYSRQ";
	case KEY_F23: return "F23";
	case KEY_F24: return "F24";
	case KEY_PREVIOUSSONG: return "PREV";
	case KEY_PLAYPAUSE: return "PLAYPAUSE";
	case KEY_NEXTSONG: return "NEXT";
	case KEY_MUTE: return "MUTE";
	case KEY_VOLUMEDOWN: return "VOLDOWN";
	case KEY_VOLUMEUP: return "VOLUP";
	case KEY_LEFTMETA: return "META";
	case KEY_LEFTCTRL: return "CTRL";
	case KEY_A: return "A";
	case KEY_SPACE: return "SPACE";
	default:
		snprintf(b, sizeof(b), "code%u", c);
		return b;
	}
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv)
{
	const char *bridge_bin = "/usr/local/bin/u2604-kbd-bridge";
	int host_lfd;
	int host_conn = -1, mutter_conn = -1;
	int pipefd[2];
	pid_t child;
	struct got g;
	int i;

	if (argc > 2) {
		fprintf(stderr, "usage: u2604-kbd-itest [bridge-binary]\n");
		return 2;
	}
	if (argc == 2)
		bridge_bin = argv[1];
	else {
		const char *e = getenv("U2604_KBD_BRIDGE_BIN");

		if (e && *e)
			bridge_bin = e;
	}
	if (access(bridge_bin, X_OK) != 0) {
		fprintf(stderr, "u2604-kbd-itest: cannot execute %s: %s\n",
			bridge_bin, strerror(errno));
		return 2;
	}

	signal(SIGPIPE, SIG_IGN);

	snprintf(g_dir, sizeof(g_dir), "/tmp/u2604-kbd-itest-%d", (int)getpid());
	if (mkdir(g_dir, 0755) < 0 && errno != EEXIST)
		die("mkdir(%s): %s", g_dir, strerror(errno));
	snprintf(g_host_path, sizeof(g_host_path), "%s/kbd.sock", g_dir);
	snprintf(g_mutter_path, sizeof(g_mutter_path), "%s/mutter.sock", g_dir);

	printf("u2604-kbd-itest: end-to-end through the real u2604-kbd-bridge\n");
	printf("  bridge      : %s\n", bridge_bin);
	printf("  host sock   : %s\n", g_host_path);
	printf("  mutter sock : %s\n\n", g_mutter_path);

	/*
	 * Socket directions, which are the opposite of each other:
	 *   host   : the test LISTENS and the bridge CONNECTS (bridge is the client)
	 *   mutter : the bridge LISTENS and the test CONNECTS (bridge is the server)
	 * The mutter socket must therefore not be pre-created here - the bridge
	 * unlinks and rebinds it on startup, which would orphan our listener.
	 */
	host_lfd = make_listener(g_host_path, SOCK_SEQPACKET, 1);

	if (pipe(pipefd) < 0)
		die("pipe: %s", strerror(errno));
	(void)fcntl(pipefd[0], F_SETFL, O_NONBLOCK);

	/* ---- launch the real shipping bridge ---- */
	child = fork();
	if (child < 0)
		die("fork: %s", strerror(errno));
	if (child == 0) {
		setenv("U2604_KBD_HOST_SOCK", g_host_path, 1);
		setenv("U2604_KBD_MUTTER_SOCK", g_mutter_path, 1);
		execl(bridge_bin, "u2604-kbd-bridge", (char *)NULL);
		_exit(127);
	}

	/*
	 * Order matters and is itself the safety rule under test: the bridge only
	 * opens the host link while a mutter consumer is attached. So the consumer
	 * must come first, and the host connection appearing *because of it* is
	 * the proof that the rule is implemented.
	 */
	printf("[1] no consumer yet: bridge must not open the host link\n");
	usleep(300000);
	{
		struct pollfd p = { .fd = host_lfd, .events = POLLIN };
		CHECK(poll(&p, 1, 0) == 0,
		      "bridge opened the host link with no consumer attached "
		      "- it would grab the keyboard with nothing to deliver to");
	}

	/* ---- attach as the mutter consumer (we are the client here) ---- */
	{
		int tries;

		for (tries = 0; tries < 100 && mutter_conn < 0; tries++) {
			struct sockaddr_un addr;
			int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

			if (fd >= 0) {
				memset(&addr, 0, sizeof(addr));
				addr.sun_family = AF_UNIX;
				memcpy(addr.sun_path, g_mutter_path,
				       strlen(g_mutter_path));
				if (connect(fd, (struct sockaddr *)&addr,
					    sizeof(addr)) == 0)
					mutter_conn = fd;
				else
					close(fd);
			}
			if (mutter_conn < 0)
				usleep(50000);
		}
	}
	CHECK(mutter_conn >= 0, "could not connect to the bridge's mutter socket");
	if (mutter_conn < 0) {
		kill(child, SIGKILL);
		return 1;
	}
	printf("[2] connected to the bridge as the mutter consumer\n");

	/* ---- now, and only now, the bridge connects to us as its host ---- */
	host_conn = accept_timeout(host_lfd, 5000);
	CHECK(host_conn >= 0,
	      "bridge did not open the host link after a consumer attached");
	if (host_conn < 0) {
		kill(child, SIGKILL);
		return 1;
	}
	printf("[3] consumer present -> bridge opened the host link\n");

	/* ---- hand over the fake grabbed device (SCM_RIGHTS) ---- */
	{
		struct u2604_kbd_msg m;

		memset(&m, 0, sizeof(m));
		m.type = U2604_KBD_MSG_GRAB;
		m.slot = U2604_KBD_SLOT_KBD;
		snprintf(m.dev_path, sizeof(m.dev_path), "(itest pipe)");
		snprintf(m.dev_name, sizeof(m.dev_name), U2604_KBD_DEV_KBD);
		CHECK(send_msg_fd(host_conn, &m, pipefd[0]) == 0,
		      "GRAB with SCM_RIGHTS fd failed");
	}
	printf("[4] GRAB + SCM_RIGHTS fd handed to the bridge\n");
	usleep(200000);

	/* ============================================================ */
	/* Group A: bare F-row over the real wire - split by route       */
	/* ============================================================ */
	printf("\n[A] bare F-row: 5 keys back to HyperOS, 7 into Ubuntu\n");
	{
		static const uint16_t hw[12] = {
			KEY_BRIGHTNESSDOWN, KEY_BRIGHTNESSUP, KEY_F20, KEY_SYSRQ,
			KEY_F24, KEY_F23, KEY_PREVIOUSSONG, KEY_PLAYPAUSE,
			KEY_NEXTSONG, KEY_MUTE, KEY_VOLUMEDOWN, KEY_VOLUMEUP,
		};

		for (i = 0; i < 12; i++) {
			int hyperos = routed_to_hyperos(hw[i]);

			memset(&g, 0, sizeof(g));
			drain_mutter(mutter_conn, &g);
			memset(&g, 0, sizeof(g));

			push_key(pipefd[1], hw[i], 1);
			push_key(pipefd[1], hw[i], 0);

			if (hyperos) {
				struct u2604_kbd_msg m1, m2;

				CHECK(read_full(host_conn, &m1, sizeof(m1), 1000) == 0,
				      "bare F%d (%s): no HOST_KEY down arrived",
				      i + 1, kname(hw[i]));
				CHECK(read_full(host_conn, &m2, sizeof(m2), 1000) == 0,
				      "bare F%d (%s): no HOST_KEY up arrived",
				      i + 1, kname(hw[i]));
				CHECK(m1.type == U2604_KBD_MSG_HOST_KEY &&
				      m1.code == hw[i] && m1.value == 1,
				      "bare F%d: HOST_KEY down was type=%u code=%u "
				      "val=%u, wanted %s/1", i + 1, m1.type,
				      m1.code, m1.value, kname(hw[i]));
				CHECK(m2.type == U2604_KBD_MSG_HOST_KEY &&
				      m2.code == hw[i] && m2.value == 0,
				      "bare F%d: HOST_KEY up was code=%u val=%u",
				      i + 1, m2.code, m2.value);

				usleep(100000);
				memset(&g, 0, sizeof(g));
				drain_mutter(mutter_conn, &g);
				CHECK(g.n == 0,
				      "bare F%d (%s) leaked %d record(s) to mutter",
				      i + 1, kname(hw[i]), g.n);
			} else {
				wait_n(mutter_conn, &g, 2, 1000);
				CHECK(g.n == 2,
				      "bare F%d (%s): expected 2 mutter records, "
				      "got %d", i + 1, kname(hw[i]), g.n);
				if (g.n == 2) {
					CHECK(g.ev[0].magic == U2604_KBD_MAGIC,
					      "bare F%d: bad magic 0x%08x",
					      i + 1, g.ev[0].magic);
					CHECK(g.ev[0].type == KBD_EV_KEY,
					      "bare F%d: expected KBD_EV_KEY",
					      i + 1);
					CHECK(g.ev[0].code == hw[i] &&
					      g.ev[0].value == 1,
					      "bare F%d: press -> %s/%u, wanted %s/1",
					      i + 1, kname(g.ev[0].code),
					      g.ev[0].value, kname(hw[i]));
					CHECK(g.ev[1].code == hw[i] &&
					      g.ev[1].value == 0,
					      "bare F%d: release -> %s/%u, wanted %s/0",
					      i + 1, kname(g.ev[1].code),
					      g.ev[1].value, kname(hw[i]));
				}
				/* Nothing may have gone back to the host. */
				{
					struct pollfd p = { .fd = host_conn,
							    .events = POLLIN };

					CHECK(poll(&p, 1, 0) == 0,
					      "bare F%d (%s) is Ubuntu-routed but "
					      "the bridge sent a HOST_KEY for it",
					      i + 1, kname(hw[i]));
				}
			}
		}
	}

	/* ============================================================ */
	/* Group B: Fn row - every F-key must land in Ubuntu untouched   */
	/* ============================================================ */
	printf("\n[B] Fn+F1..F12: all twelve pass through to Ubuntu\n");
	{
		static const uint16_t in[12] = {
			KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6,
			KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
		};

		for (i = 0; i < 12; i++) {
			struct pollfd p = { .fd = host_conn, .events = POLLIN };

			memset(&g, 0, sizeof(g));
			drain_mutter(mutter_conn, &g);
			memset(&g, 0, sizeof(g));

			push_key(pipefd[1], in[i], 1);
			push_key(pipefd[1], in[i], 0);

			wait_n(mutter_conn, &g, 2, 1000);
			CHECK(g.n == 2,
			      "Fn+%s: expected 2 mutter records, got %d",
			      kname(in[i]), g.n);
			if (g.n == 2) {
				CHECK(g.ev[0].code == in[i] && g.ev[0].value == 1,
				      "Fn+%s: press -> %s, wanted %s",
				      kname(in[i]), kname(g.ev[0].code),
				      kname(in[i]));
				CHECK(g.ev[1].code == in[i] && g.ev[1].value == 0,
				      "Fn+%s: release -> %s, wanted %s",
				      kname(in[i]), kname(g.ev[1].code),
				      kname(in[i]));
			}
			CHECK(poll(&p, 1, 0) == 0,
			      "Fn+%s must not be intercepted: the bridge sent a "
			      "HOST_KEY for an Fn-layer F-key", kname(in[i]));
		}
	}

	/* ============================================================ */
	/* Group C: passthrough + WIN reaches Ubuntu                     */
	/* ============================================================ */
	printf("\n[C] WIN and plain keys pass through untouched\n");
	{
		static const uint16_t keys[] = {
			KEY_LEFTMETA, KEY_A, KEY_SPACE, KEY_LEFTCTRL,
			KEY_1, KEY_ENTER, KEY_ESC, KEY_TAB,
		};
		unsigned k;

		for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
			memset(&g, 0, sizeof(g));
			drain_mutter(mutter_conn, &g);
			memset(&g, 0, sizeof(g));

			push_key(pipefd[1], keys[k], 1);
			push_key(pipefd[1], keys[k], 0);
			wait_n(mutter_conn, &g, 2, 1000);

			CHECK(g.n == 2, "passthrough %s: expected 2 records, got %d",
			      kname(keys[k]), g.n);
			if (g.n == 2) {
				CHECK(g.ev[0].code == keys[k] && g.ev[0].value == 1,
				      "passthrough %s altered to %s on press",
				      kname(keys[k]), kname(g.ev[0].code));
				CHECK(g.ev[1].code == keys[k] && g.ev[1].value == 0,
				      "passthrough %s altered to %s on release",
				      kname(keys[k]), kname(g.ev[1].code));
			}
		}
	}

	/* ============================================================ */
	/* Group D: RELEASE_ALL from the host unsticks everything        */
	/* ============================================================ */
	printf("\n[D] host RELEASE_ALL unsticks a held chord\n");
	{
		memset(&g, 0, sizeof(g));
		drain_mutter(mutter_conn, &g);
		memset(&g, 0, sizeof(g));

		/* Hold CTRL + META + a HyperOS-routed key across both sides.
		 * KEY_F24 is bare F5 (XiaoAi) - HyperOS-routed by the table. */
		push_key(pipefd[1], KEY_LEFTCTRL, 1);
		push_key(pipefd[1], KEY_LEFTMETA, 1);
		push_key(pipefd[1], KEY_F24, 1);
		wait_n(mutter_conn, &g, 2, 1000);

		CHECK(g.n == 2, "chord: expected 2 mutter presses, got %d", g.n);
		{
			struct u2604_kbd_msg hm;

			CHECK(read_full(host_conn, &hm, sizeof(hm), 1000) == 0,
			      "chord: bare F5 HOST_KEY down missing");
			CHECK(hm.code == KEY_F24 && hm.value == 1,
			      "chord: HOST_KEY should be F24 down");
		}

		memset(&g, 0, sizeof(g));
		CHECK(send_simple(host_conn, U2604_KBD_MSG_RELEASE_ALL, 0) == 0,
		      "sending RELEASE_ALL failed");
		wait_n(mutter_conn, &g, 3, 1500);   /* 2 releases + RELEASE_ALL */

		CHECK(g.n >= 2, "RELEASE_ALL: expected the 2 held keys released, got %d",
		      g.n);

		{
			int saw_ctrl = 0, saw_meta = 0, saw_ra = 0, j;

			for (j = 0; j < g.n; j++) {
				if (g.ev[j].type == KBD_EV_RELEASE_ALL)
					saw_ra = 1;
				if (g.ev[j].type == KBD_EV_KEY &&
				    g.ev[j].code == KEY_LEFTCTRL &&
				    g.ev[j].value == 0)
					saw_ctrl = 1;
				if (g.ev[j].type == KBD_EV_KEY &&
				    g.ev[j].code == KEY_LEFTMETA &&
				    g.ev[j].value == 0)
					saw_meta = 1;
			}
			CHECK(saw_ctrl, "RELEASE_ALL did not release CTRL");
			CHECK(saw_meta, "RELEASE_ALL did not release META");
			CHECK(saw_ra, "RELEASE_ALL record itself never arrived");
		}

		/* And the HyperOS side must be released too. */
		{
			struct u2604_kbd_msg hm;

			CHECK(read_full(host_conn, &hm, sizeof(hm), 1000) == 0,
			      "RELEASE_ALL did not release the HyperOS key");
			CHECK(hm.type == U2604_KBD_MSG_HOST_KEY &&
			      hm.code == KEY_F24 && hm.value == 0,
			      "HyperOS release was code=%u val=%u, wanted F24/0",
			      hm.code, hm.value);
		}
	}

	/* ============================================================ */
	/* Group E: one collection detaches, the other keeps the grab    */
	/* ============================================================ */
	printf("\n[E] single-collection UNGRAB releases only that slot's keys\n");
	{
		int pipe2[2];
		int ctrl_down_seen = 0, vol_up_released = 0, j;

		if (pipe(pipe2) < 0)
			die("pipe: %s", strerror(errno));
		(void)fcntl(pipe2[0], F_SETFL, O_NONBLOCK);

		/* Second collection, slot 1. */
		{
			struct u2604_kbd_msg m;

			memset(&m, 0, sizeof(m));
			m.type = U2604_KBD_MSG_GRAB;
			m.slot = U2604_KBD_SLOT_CONS;
			snprintf(m.dev_path, sizeof(m.dev_path),
				 "(itest pipe 2)");
			snprintf(m.dev_name, sizeof(m.dev_name),
				 U2604_KBD_DEV_CONS);
			CHECK(send_msg_fd(host_conn, &m, pipe2[0]) == 0,
			      "second GRAB (slot 1) failed");
		}
		usleep(200000);

		memset(&g, 0, sizeof(g));
		drain_mutter(mutter_conn, &g);
		memset(&g, 0, sizeof(g));

		/* Slot 0 holds META, slot 1 holds the bare volume-up key. */
		push_key(pipefd[1], KEY_LEFTMETA, 1);
		push_key(pipe2[1], KEY_VOLUMEUP, 1);
		wait_n(mutter_conn, &g, 2, 1000);
		CHECK(g.n == 2, "two-collection chord: expected 2 presses, got %d",
		      g.n);

		/* Slot 0 goes away without ever sending META's release. */
		memset(&g, 0, sizeof(g));
		CHECK(send_simple(host_conn, U2604_KBD_MSG_UNGRAB,
				  U2604_KBD_SLOT_KBD) == 0,
		      "UNGRAB slot0 failed");
		wait_n(mutter_conn, &g, 1, 1500);

		for (j = 0; j < g.n; j++) {
			if (g.ev[j].type == KBD_EV_KEY &&
			    g.ev[j].code == KEY_LEFTMETA && g.ev[j].value == 0)
				ctrl_down_seen = 1;
			if (g.ev[j].type == KBD_EV_KEY &&
			    g.ev[j].code == KEY_VOLUMEUP && g.ev[j].value == 0)
				vol_up_released = 1;
		}
		CHECK(ctrl_down_seen,
		      "the detached collection's META was never released - it "
		      "would stay stuck down while the other collection keeps "
		      "the grab alive");
		CHECK(!vol_up_released,
		      "the detached slot's teardown wrongly released VOLUMEUP, "
		      "which the surviving collection still holds");

		/* And the surviving collection's own release must still work. */
		memset(&g, 0, sizeof(g));
		push_key(pipe2[1], KEY_VOLUMEUP, 0);
		wait_n(mutter_conn, &g, 1, 1000);
		{
			int ok = 0;

			for (j = 0; j < g.n; j++)
				if (g.ev[j].type == KBD_EV_KEY &&
				    g.ev[j].code == KEY_VOLUMEUP &&
				    g.ev[j].value == 0)
					ok = 1;
			CHECK(ok, "the surviving collection's release was lost");
		}

		close(pipe2[0]);
		close(pipe2[1]);
	}

	/* ============================================================ */
	/* Group F: consumer loss -> bridge drops the host link          */
	/* ============================================================ */
	printf("\n[F] consumer loss makes the bridge drop the host link\n");
	close(mutter_conn);
	mutter_conn = -1;
	{
		struct pollfd p = { .fd = host_conn, .events = POLLIN };
		int rc = poll(&p, 1, 2000);

		CHECK(rc > 0 && (p.revents & (POLLHUP | POLLERR)),
		      "bridge kept the host link after the consumer went away "
		      "(revents=0x%x) - the keyboard would stay grabbed", p.revents);
	}
	printf("[F] bridge dropped the host link -> host would revoke the grab\n");

	/* ---- shut down cleanly by PID ---- */
	kill(child, SIGTERM);
	{
		int st = 0;
		int waited = 0;

		while (waitpid(child, &st, WNOHANG) == 0 && waited < 3000) {
			usleep(20000);
			waited += 20;
		}
		if (waited >= 3000) {
			kill(child, SIGKILL);
			(void)waitpid(child, &st, 0);
			CHECK(0, "bridge did not exit on SIGTERM");
		} else {
			CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0,
			      "bridge exited abnormally (status=0x%x)", st);
		}
	}

	if (host_conn >= 0)
		close(host_conn);
	close(host_lfd);
	close(pipefd[0]);
	close(pipefd[1]);
	unlink(g_host_path);
	unlink(g_mutter_path);
	rmdir(g_dir);

	printf("\n%d checks, %d failure(s)\n", g_checks, g_fail);
	printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
	return g_fail == 0 ? 0 : 1;
}

/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-kbd-uinput-test - prove the host daemon's /dev/uinput passthrough works.
 *
 * Why this needs its own test
 * ---------------------------
 * The container-side integration test (u2604-kbd-itest, group A) already proves
 * that the real bridge turns every HyperOS-routed key into a HOST_KEY record
 * carrying the right code, and that none of them reaches Ubuntu. What it cannot
 * prove is the far end: that the host daemon turns such a record into a real
 * evdev event on its uinput device, which is what HyperOS actually reads.
 *
 * This program closes that gap. It runs on the Android host, connects to
 * kbd.sock as if it were the container bridge, sends HOST_KEY records, and
 * simultaneously reads /dev/input/eventN of the "u2604-kbd-hyperos" device to
 * confirm the events really appear in the kernel's input stream.
 *
 * Together the two tests cover the whole round trip:
 *   physical key -> bridge remap -> HOST_KEY -> host daemon -> uinput -> HyperOS
 *
 * T15: the HyperOS set is now the *bare* F-row keys the container cannot
 * implement - F1 brightness down, F2 brightness up, F3 mic mute, F5 XiaoAi
 * (F24), F6 DND (F23). The test never hard-codes that list: it derives it from
 * u2604_kbd_map.h, so a future route change is covered automatically, and it
 * additionally asserts that KEY_SYSRQ (bare F4, now Ubuntu's screenshot key) and
 * the whole Fn-held F-row are refused.
 *
 * Two modes
 * ---------
 *   u2604-kbd-uinput-test            full test: needs /dev/uinput and the
 *                                    daemon running (the real proof)
 *   u2604-kbd-uinput-test --table-only
 *                                    no device access at all: checks only that
 *                                    the daemon's compiled whitelist and the
 *                                    map table agree. This is the mode that can
 *                                    run in a build container or CI, and it is
 *                                    what makes the *binary* - not just the
 *                                    header - part of the assertion.
 *
 * Usage: u2604-kbd-uinput-test [--table-only]
 * Exit 0 = pass.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "u2604_kbd_proto.h"
#include "u2604_kbd_map.h"

#define UINPUT_DEV_NAME "u2604-kbd-hyperos"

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

/* The set this build expects the daemon to accept, from the shipping table. */
static uint16_t g_codes[U2604_KBD_MAX_HYPEROS];
static unsigned g_n_codes;

/* Find /dev/input/eventN whose name is our uinput device. */
static int find_uinput_node(char *out, size_t len)
{
	char path[64];
	char name[256];
	int i;

	for (i = 0; i < 64; i++) {
		int fd;

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		memset(name, 0, sizeof(name));
		if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
		    strcmp(name, UINPUT_DEV_NAME) == 0) {
			snprintf(out, len, "%s", path);
			close(fd);
			return 0;
		}
		close(fd);
	}
	return -1;
}

static int send_host_key(int sock, uint32_t code, uint32_t value)
{
	struct u2604_kbd_msg m;

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_HOST_KEY;
	m.code = code;
	m.value = value;

	return send(sock, &m, sizeof(m), MSG_NOSIGNAL) == (ssize_t)sizeof(m) ? 0 : -1;
}

/* Drain the uinput node, collecting the KEY events seen. */
static int collect(int fd, struct input_event *out, int max, int ms)
{
	struct pollfd p;
	int n = 0;
	int waited = 0;

	while (waited < ms && n < max) {
		struct input_event evs[32];
		ssize_t r;
		size_t i, cnt;

		p.fd = fd;
		p.events = POLLIN;
		if (poll(&p, 1, 20) > 0) {
			r = read(fd, evs, sizeof(evs));
			if (r > 0) {
				cnt = (size_t)r / sizeof(struct input_event);
				for (i = 0; i < cnt && n < max; i++) {
					if (evs[i].type != EV_KEY)
						continue;
					out[n++] = evs[i];
				}
			}
		}
		waited += 20;
	}
	return n;
}

/*
 * The part that needs no device: the capability set, the whitelist and the
 * table must be one and the same set.
 */
static void check_table_contract(void)
{
	unsigned i, j;

	printf("[0] table / whitelist / capability-set agreement (no device)\n");

	g_n_codes = u2604_kbd_hyperos_codes(g_codes, U2604_KBD_MAX_HYPEROS);
	CHECK(g_n_codes == 5, "expected 5 HyperOS-routed codes, got %u",
	      g_n_codes);

	for (i = 0; i < g_n_codes; i++) {
		CHECK(u2604_kbd_hyperos_code_allowed(g_codes[i]),
		      "code %u is advertised on uinput but the daemon's "
		      "whitelist rejects it", g_codes[i]);
		printf("      code %-3u allowed\n", g_codes[i]);
		for (j = i + 1; j < g_n_codes; j++)
			CHECK(g_codes[i] != g_codes[j],
			      "code %u appears twice in the capability set",
			      g_codes[i]);
	}

	/* The five keys the user asked to keep on HyperOS. */
	{
		static const uint16_t want[5] = {
			KEY_BRIGHTNESSDOWN, KEY_BRIGHTNESSUP, KEY_F20,
			KEY_F24, KEY_F23,
		};

		for (i = 0; i < 5; i++)
			CHECK(u2604_kbd_hyperos_code_allowed(want[i]),
			      "code %u must be HyperOS-routed (bare F%d)",
			      want[i], i + 1);
	}

	/*
	 * T15: bare F4 is KEY_SYSRQ and now belongs to Ubuntu, so the daemon
	 * must refuse to inject it. If this ever fails, the screenshot key has
	 * silently gone back to HyperOS.
	 */
	CHECK(!u2604_kbd_hyperos_code_allowed(KEY_SYSRQ),
	      "KEY_SYSRQ must NOT be injectable - bare F4 is Ubuntu's "
	      "screenshot key now");
	CHECK(!u2604_kbd_hyperos_code_allowed(KEY_A),
	      "KEY_A must not be in the HyperOS whitelist");

	/* And no Fn-held F-key may be injectable either. */
	for (i = 0; i < U2604_KBD_N_FN; i++) {
		uint16_t c = u2604_kbd_rules_fn[i].in_code;

		CHECK(!u2604_kbd_hyperos_code_allowed(c),
		      "Fn+%u must not be injectable into HyperOS", c);
	}
}

int main(int argc, char **argv)
{
	struct sockaddr_un addr;
	const char *sock_path = U2604_KBD_HOST_SOCK_HOST;
	char node[64];
	int sock, ufd;
	int table_only = 0;
	int i;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--table-only") == 0)
			table_only = 1;
		else {
			fprintf(stderr, "usage: u2604-kbd-uinput-test "
					"[--table-only]\n");
			return 2;
		}
	}

	signal(SIGPIPE, SIG_IGN);

	printf("u2604-kbd-uinput-test: host-side HyperOS passthrough%s\n",
	       table_only ? " (table-only mode)" : "");

	check_table_contract();

	if (table_only) {
		printf("\n%d checks, %d failure(s)\n", g_checks, g_fail);
		printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
		return g_fail == 0 ? 0 : 1;
	}

	if (find_uinput_node(node, sizeof(node)) < 0) {
		printf("  FAIL: no '%s' device in /dev/input - is u2604-kbd-grabd "
		       "running?\n", UINPUT_DEV_NAME);
		return 1;
	}
	printf("  uinput device node: %s\n", node);

	ufd = open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (ufd < 0) {
		printf("  FAIL: open(%s): %s\n", node, strerror(errno));
		return 1;
	}
	/*
	 * Drain anything stale before we start, then settle briefly. The drain must
	 * finish before the first HOST_KEY is sent: the daemon is still starting up
	 * and a write that lands while we are draining is read into `junk` and lost.
	 */
	{
		struct input_event junk[64];
		while (read(ufd, junk, sizeof(junk)) > 0)
			;
	}
	usleep(100000);

	sock = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (sock < 0) {
		printf("  FAIL: socket: %s\n", strerror(errno));
		return 1;
	}
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (strlen(sock_path) >= sizeof(addr.sun_path)) {
		printf("  FAIL: socket path too long: %s\n", sock_path);
		close(sock);
		return 1;
	}
	memcpy(addr.sun_path, sock_path, strlen(sock_path));
	if (connect(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		printf("  FAIL: connect(%s): %s\n", sock_path, strerror(errno));
		close(sock);
		return 1;
	}
	printf("  connected to %s as a stand-in bridge\n", sock_path);
	printf("  NOTE: the real u2604-kbd-bridge must be stopped while this runs,\n"
	       "        otherwise it reconnects and replaces this stand-in client.\n\n");

	/* ---- [1] every HyperOS-routed code must round-trip ---- */
	{
		unsigned c;

		for (c = 0; c < g_n_codes; c++) {
			struct input_event got[32];
			int n;

			printf("\n[1.%u] HOST_KEY code %u down+up -> must appear on %s\n",
			       c + 1, g_codes[c], node);
			CHECK(u2604_kbd_hyperos_code_allowed(g_codes[c]),
			      "code %u is not in the HyperOS whitelist", g_codes[c]);
			CHECK(send_host_key(sock, g_codes[c], 1) == 0,
			      "send code %u down failed", g_codes[c]);
			usleep(80000);
			CHECK(send_host_key(sock, g_codes[c], 0) == 0,
			      "send code %u up failed", g_codes[c]);

			n = collect(ufd, got, 32, 1500);
			CHECK(n >= 2,
			      "code %u: expected 2 key events, got %d", g_codes[c], n);
			if (n >= 2) {
				CHECK(got[0].code == g_codes[c] && got[0].value == 1,
				      "code %u: first event was code=%u value=%d",
				      g_codes[c], got[0].code, got[0].value);
				CHECK(got[1].code == g_codes[c] && got[1].value == 0,
				      "code %u: second event was code=%u value=%d",
				      g_codes[c], got[1].code, got[1].value);
			}
		}
	}

	/*
	 * ---- [2] codes outside the HyperOS set must be refused ----
	 *
	 * This is the guard that keeps the passthrough from becoming a
	 * general-purpose keyboard injection path. KEY_A must never appear, and
	 * neither must KEY_SYSRQ - bare F4 is Ubuntu's screenshot key since T15,
	 * so a HOST_KEY carrying it would silently resurrect the HyperOS
	 * screenshot.
	 */
	{
		static const uint16_t refuse[] = { KEY_A, KEY_SYSRQ, KEY_F1 };
		unsigned c;

		for (c = 0; c < sizeof(refuse) / sizeof(refuse[0]); c++) {
			struct input_event got[32];
			int n;

			printf("\n[2.%u] HOST_KEY code %u -> must be REJECTED\n",
			       c + 1, refuse[c]);
			CHECK(!u2604_kbd_hyperos_code_allowed(refuse[c]),
			      "code %u must not be in the HyperOS whitelist",
			      refuse[c]);
			(void)send_host_key(sock, refuse[c], 1);
			usleep(80000);
			(void)send_host_key(sock, refuse[c], 0);

			n = collect(ufd, got, 32, 800);
			CHECK(n == 0,
			      "daemon injected %d event(s) for code %u - the "
			      "passthrough is not restricted to the HyperOS set",
			      n, refuse[c]);
		}
	}

	/* ---- [3] the passthrough must still work after a rejection ---- */
	{
		struct input_event got[32];
		int n;

		printf("\n[3] code %u again after the rejection -> must still work\n",
		       g_codes[0]);
		CHECK(send_host_key(sock, g_codes[0], 1) == 0,
		      "send code %u down failed", g_codes[0]);
		usleep(60000);
		CHECK(send_host_key(sock, g_codes[0], 0) == 0,
		      "send code %u up failed", g_codes[0]);

		n = collect(ufd, got, 32, 1000);
		CHECK(n >= 2 && got[0].code == g_codes[0] && got[0].value == 1,
		      "code %u stopped working after a rejected code (n=%d)",
		      g_codes[0], n);
	}

	/*
	 * ---- [4] the device identity must match the real Xiaomi Keyboard ----
	 *
	 * HyperOS dispatches the XiaoAi shortcut from the Xiaomi framework, which
	 * keys off vendor/product. If these drift back to a made-up identity the
	 * KEY_F24 event still reaches InputReader but never reaches the handler -
	 * the original "F5 does nothing" bug.
	 */
	{
		struct input_id id;

		memset(&id, 0, sizeof(id));
		printf("\n[4] uinput device identity must be the real Xiaomi Keyboard\n");
		CHECK(ioctl(ufd, EVIOCGID, &id) >= 0,
		      "EVIOCGID failed: %s", strerror(errno));
		printf("      bus=0x%04x vendor=0x%04x product=0x%04x version=0x%04x\n",
		       id.bustype, id.vendor, id.product, id.version);
		CHECK(id.vendor == U2604_KBD_UINPUT_VENDOR,
		      "vendor=0x%04x, wanted 0x%04x", id.vendor,
		      U2604_KBD_UINPUT_VENDOR);
		CHECK(id.product == U2604_KBD_UINPUT_PRODUCT,
		      "product=0x%04x, wanted 0x%04x", id.product,
		      U2604_KBD_UINPUT_PRODUCT);
		CHECK(id.bustype == BUS_VIRTUAL,
		      "bustype=0x%04x, wanted BUS_VIRTUAL 0x%04x",
		      id.bustype, BUS_VIRTUAL);
	}

	close(sock);
	close(ufd);

	printf("\n%d checks, %d failure(s)\n", g_checks, g_fail);
	printf("RESULT: %s\n", g_fail == 0 ? "PASS" : "FAIL");
	return g_fail == 0 ? 0 : 1;
}

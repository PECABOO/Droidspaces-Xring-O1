/*
 * Unit harness for the SO_PEERCRED policy in u2604-kbd-grabd.c.
 *
 * The daemon source is included verbatim with main renamed and getsockopt
 * macro-interposed so the peer UID/PID policy can be exercised for arbitrary
 * credentials without root.  Covers the regression where the daemon rejected
 * the container bridge (uid 1000), plus the reject log throttle that prevents
 * a rejected client from flooding the log file.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

static uid_t g_fake_uid;
static pid_t g_fake_pid = 1234;
static int g_fake_fail;

static int fake_getsockopt(int fd, int level, int optname, void *optval,
			   socklen_t *optlen)
{
	struct ucred *c = optval;

	(void)fd;
	if (g_fake_fail) {
		errno = ENOPROTOOPT;
		return -1;
	}
	if (level != SOL_SOCKET || optname != SO_PEERCRED || !optval ||
	    !optlen || *optlen < (socklen_t)sizeof(*c)) {
		errno = EINVAL;
		return -1;
	}
	c->pid = g_fake_pid;
	c->uid = g_fake_uid;
	c->gid = g_fake_uid;
	*optlen = (socklen_t)sizeof(*c);
	return 0;
}

#define getsockopt fake_getsockopt
#define main u2604_kbd_daemon_main
#include "../host/ksu-module/u2604_mali_host/persist/u2604-kbd-grabd.c"
#undef main
#undef getsockopt

static int pass;
static int fail;

static void check(const char *name, int cond)
{
	if (cond) {
		pass++;
		printf("  ok   %s\n", name);
	} else {
		fail++;
		printf("  FAIL %s\n", name);
	}
}

static void test_peer_policy(void)
{
	uid_t seen = (uid_t)-1;

	printf("== kbd-grabd SO_PEERCRED policy ==\n");
	unsetenv("U2604_ALLOW_NONROOT_TEST");
	g_fake_fail = 0;
	g_fake_pid = 1234;

	g_fake_uid = 0;
	check("uid 0 (root) allowed",
	      peer_uid_allowed(0, &seen) == 1 && seen == 0);
	g_fake_uid = 1000;
	check("uid 1000 (container bridge / desktop) allowed",
	      peer_uid_allowed(0, &seen) == 1 && seen == 1000);
	g_fake_uid = 2000;
	check("uid 2000 (adb shell) rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 2000);
	g_fake_uid = 10256;
	check("uid 10256 (Android app) rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 10256);
	g_fake_uid = 10000;
	check("uid 10000 (Android app) rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 10000);

	/* Unusable credential: pid <= 0 must be rejected even for uid 1000. */
	g_fake_uid = 1000;
	g_fake_pid = 0;
	check("pid 0 credential rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 1000);
	g_fake_pid = -1;
	check("negative pid credential rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 1000);
	g_fake_pid = 1234;

	/* PC test-runner override. */
	g_fake_uid = 10256;
	setenv("U2604_ALLOW_NONROOT_TEST", "1", 1);
	check("U2604_ALLOW_NONROOT_TEST=1 opt-in allowed",
	      peer_uid_allowed(0, &seen) == 1);
	unsetenv("U2604_ALLOW_NONROOT_TEST");

	g_fake_fail = 1;
	check("getsockopt failure rejected", peer_uid_allowed(0, &seen) == 0);
	g_fake_fail = 0;
}

static void test_reject_log_throttle(void)
{
	printf("== reject log throttle ==\n");
	check("first rejection logged",
	      should_log_peer_reject(1000, -1) == 1);
	check("rejection within 5 s suppressed",
	      should_log_peer_reject(1000, 1000) == 0);
	check("rejection at +4999 ms suppressed",
	      should_log_peer_reject(5999, 1000) == 0);
	check("rejection at +5000 ms logged",
	      should_log_peer_reject(6000, 1000) == 1);
	check("rejection after 5 s logged",
	      should_log_peer_reject(9000, 1000) == 1);
}

int main(void)
{
	printf("== u2604-kbd-grabd SO_PEERCRED unit ==\n");
	test_peer_policy();
	test_reject_log_throttle();
	printf("kbd-peer-unit: pass=%d fail=%d\n", pass, fail);
	return fail ? 1 : 0;
}

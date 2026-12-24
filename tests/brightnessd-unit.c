/*
 * ASan/UBSan unit harness for u2604-brightnessd.c static helpers.
 *
 * The daemon source is included verbatim with main renamed and getsockopt
 * macro-interposed so the SO_PEERCRED policy can be exercised for arbitrary
 * peer UIDs without root.  execv is interposed to inject deterministic child
 * output, so run_capture(), vol_query() and handle_client() run their real
 * fork/pipe/poll code paths.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static uid_t g_fake_uid;
static pid_t g_fake_pid = 1234;
static int g_fake_fail;
static int g_exec_dispatch;
static const char *g_raw_output;
static size_t g_raw_len;
static int g_raw_code;
static int g_fake_pct = 50;
static int g_fake_raw = 75;
static int g_fake_volmax = 150;
static const char *g_vol_apply_path;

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
#define main u2604_brightnessd_main
#include "../host/ksu-module/u2604_mali_host/persist/u2604-brightnessd.c"
#undef main
#undef getsockopt

static void child_write(const char *buf, size_t len)
{
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(STDOUT_FILENO, buf + off, len - off);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		off += (size_t)n;
	}
}

int execv(const char *path, char *const argv[])
{
	char buf[256];
	int n;

	if (!g_exec_dispatch) {
		child_write(g_raw_output ? g_raw_output : "", g_raw_len);
		_exit(g_raw_code);
	}

	if (strstr(path, "/cmd")) {
		if (argv[1] && strcmp(argv[1], "display") == 0 &&
		    argv[2] && strcmp(argv[2], "get-brightness") == 0) {
			n = snprintf(buf, sizeof(buf), "%d.000000\n",
				     g_fake_pct);
			child_write(buf, (size_t)n);
			_exit(0);
		}
		if (argv[1] && strcmp(argv[1], "display") == 0 &&
		    argv[2] && strcmp(argv[2], "set-brightness") == 0)
			_exit(0);
		if (argv[1] && strcmp(argv[1], "media_session") == 0) {
			if (argv[5] && strcmp(argv[5], "--set") == 0 &&
			    argv[6] && g_vol_apply_path) {
				int fd = open(g_vol_apply_path,
					      O_WRONLY | O_CREAT | O_TRUNC, 0600);

				if (fd >= 0) {
					(void)!write(fd, argv[6],
						     strlen(argv[6]));
					close(fd);
				}
				_exit(0);
			}
			n = snprintf(buf, sizeof(buf),
				     "[V] volume is %d in range [0..%d]\n",
				     g_fake_raw, g_fake_volmax);
			child_write(buf, (size_t)n);
			_exit(0);
		}
	}
	if (strstr(path, "/settings")) {
		if (argv[1] && strcmp(argv[1], "get") == 0 &&
		    argv[3] && strcmp(argv[3], "screen_brightness_mode") == 0) {
			child_write("0\n", 2);
			_exit(0);
		}
		if (argv[1] && strcmp(argv[1], "get") == 0 &&
		    argv[3] && strcmp(argv[3], "screen_brightness") == 0) {
			child_write("127\n", 4);
			_exit(0);
		}
		_exit(0);
	}
	_exit(0);
}

static int pass, fail;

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

static void test_vol_query(void)
{
	char payload[512];
	size_t pos;
	int raw = -1, max = -1;

	printf("== vol_query parsing (ASan OOB regression) ==\n");
	g_exec_dispatch = 0;
	g_raw_code = 0;
	g_vol_max = 0;

	/* Truncated "[0." at the very end of the 511-byte capture.  The old
	 * comma + 2 read touched out[512] (stack-buffer-overflow). */
	pos = 0;
	memcpy(payload + pos, "volume is 10 in range [0", 24);
	pos += 24;
	memset(payload + pos, 'A', 510 - pos);
	payload[510] = '.';
	payload[511] = '\0';
	g_raw_output = payload;
	g_raw_len = 511;
	raw = max = -1;
	check("truncated trailing '.' does not read past out[]",
	      vol_query(&raw, &max) == 0 && raw == 10 && max == 150);

	/* Single dot followed by NUL (also truncated). */
	g_raw_output = "volume is 10 in range [0.";
	g_raw_len = strlen(g_raw_output);
	raw = max = -1;
	check("truncated 'range [0.' falls back cleanly",
	      vol_query(&raw, &max) == 0 && raw == 10 && max == 150);

	/* Well-formed range still parses both values. */
	g_raw_output = "[V] volume is 75 in range [0..150]\n";
	g_raw_len = strlen(g_raw_output);
	raw = max = -1;
	check("valid range parses volume and max",
	      vol_query(&raw, &max) == 0 && raw == 75 && max == 150);
}

static void test_run_capture(void)
{
	char *argv[] = { (char *)"/system/bin/cmd", (char *)"x", NULL };
	char small[8];
	char *big;
	const size_t big_len = 20000;

	printf("== run_capture drain (SIGPIPE regression) ==\n");
	g_exec_dispatch = 0;
	g_raw_code = 0;
	big = malloc(big_len);
	if (!big) {
		check("malloc big output", 0);
		return;
	}
	memset(big, 'B', big_len);
	g_raw_output = big;
	g_raw_len = big_len;

	check("out=NULL drains child output and exits 0",
	      run_capture(argv, NULL, 0) == 0);
	memset(small, 'Z', sizeof(small));
	check("tiny out buffer drains child output and NUL-terminates",
	      run_capture(argv, small, sizeof(small)) == 0 &&
	      small[7] == '\0' && small[0] == 'B');
	free(big);
	g_raw_output = NULL;
	g_raw_len = 0;
}

static int send_cmd_and_reply(const char *cmd, char *reply, size_t replysz)
{
	int sv[2];
	ssize_t n;
	size_t used = 0;

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
		return -1;
	if (write(sv[1], cmd, strlen(cmd)) < 0) {
		close(sv[0]);
		close(sv[1]);
		return -1;
	}
	handle_client(sv[0]);
	close(sv[0]);
	while (used + 1 < replysz) {
		n = read(sv[1], reply + used, replysz - used - 1);
		if (n <= 0)
			break;
		used += (size_t)n;
	}
	reply[used] = '\0';
	close(sv[1]);
	return 0;
}

static void test_delta_clamp(void)
{
	char reply[128];
	char rawbuf[32];
	char rawpath[] = "/tmp/u2604-brightnessd-raw-XXXXXX";
	int rfd;
	FILE *f;

	printf("== DELTA/VOLDELTA overflow clamps ==\n");
	g_exec_dispatch = 1;
	check("DELTA LONG_MAX clamps to 100 (no UB)",
	      send_cmd_and_reply("DELTA 9223372036854775807\n", reply,
				 sizeof(reply)) == 0 &&
	      strcmp(reply, "OK 100\n") == 0);
	check("DELTA LONG_MIN-ish clamps to 1 (no UB)",
	      send_cmd_and_reply("DELTA -9223372036854775807\n", reply,
				 sizeof(reply)) == 0 &&
	      strcmp(reply, "OK 1\n") == 0);

	rfd = mkstemp(rawpath);
	if (rfd >= 0)
		close(rfd);
	g_vol_apply_path = rawpath;
	check("VOLDELTA INT_MAX clamps to 100% (no UB)",
	      send_cmd_and_reply("VOLDELTA 2147483647\n", reply,
				 sizeof(reply)) == 0 &&
	      strncmp(reply, "OK ", 3) == 0);
	/* verify the applied raw value was the 100% step (150 of 150) */
	f = fopen(rawpath, "r");
	rawbuf[0] = '\0';
	if (f) {
		if (!fgets(rawbuf, sizeof(rawbuf), f))
			rawbuf[0] = '\0';
		fclose(f);
	}
	unlink(rawpath);
	g_vol_apply_path = NULL;
	check("VOLDELTA applied raw=150 (100% of max=150)", strcmp(rawbuf, "150") == 0);
}

static void test_peer_policy(void)
{
	uid_t seen = (uid_t)-1;

	printf("== SO_PEERCRED policy ==\n");
	unsetenv("U2604_ALLOW_NONROOT_TEST");
	g_fake_fail = 0;
	g_fake_pid = 1234;
	g_fake_uid = 10000;
	check("uid 10000 (Android app) rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 10000);
	g_fake_uid = 10256;
	check("uid 10256 (Android app) rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 10256);
	g_fake_uid = 2000;
	check("uid 2000 (adb shell) rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 2000);
	g_fake_uid = 1000;
	check("uid 1000 (container desktop) allowed",
	      peer_uid_allowed(0, &seen) == 1 && seen == 1000);
	g_fake_uid = 0;
	check("uid 0 (root) allowed", peer_uid_allowed(0, &seen) == 1);
	g_fake_uid = 1000;
	g_fake_pid = 0;
	check("pid 0 credential rejected",
	      peer_uid_allowed(0, &seen) == 0 && seen == 1000);
	g_fake_pid = 1234;
	g_fake_uid = 10000;
	setenv("U2604_ALLOW_NONROOT_TEST", "1", 1);
	check("U2604_ALLOW_NONROOT_TEST=1 opt-in allowed",
	      peer_uid_allowed(0, &seen) == 1);
	unsetenv("U2604_ALLOW_NONROOT_TEST");
	g_fake_fail = 1;
	check("getsockopt failure rejected", peer_uid_allowed(0, &seen) == 0);
	g_fake_fail = 0;
}

int main(void)
{
	printf("== u2604-brightnessd ASan/UBSan unit ==\n");
	test_vol_query();
	test_run_capture();
	test_delta_clamp();
	test_peer_policy();
	printf("brightnessd-unit: pass=%d fail=%d\n", pass, fail);
	return fail ? 1 : 0;
}

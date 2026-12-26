/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * kbd-grab - control CLI for the u2604 Xiaomi-keyboard exclusive grab.
 *
 *   kbd-grab on      enable grabbing (host grabs when all conditions hold)
 *   kbd-grab off     disable grabbing and release the keyboard immediately
 *   kbd-grab status  print the host daemon's one-line status
 *
 * Talks to the host daemon's control socket, exposed inside the container as
 * /opt/mb-sock/kbd-ctl.sock (host side:
 * /data/local/tmp/mb-sock-ubuntu2604/kbd-ctl.sock).
 *
 * Deliberately the same shape and the same failure behaviour as touchpad-grab,
 * so the two are used identically.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "u2604_kbd_proto.h"

#define REPLY_TIMEOUT_MS 2000

static const char *ctl_path(void)
{
	const char *env = getenv("U2604_KBD_CTL_SOCK");
	if (env && *env)
		return env;
	return U2604_KBD_CTL_SOCK;
}

static void usage(void)
{
	fprintf(stderr,
		"usage: kbd-grab on|off|status\n"
		"\n"
		"  on      enable keyboard grabbing (host grabs only while a\n"
		"          consumer is connected, anland is foreground, screen on)\n"
		"  off     disable grabbing and release both keyboard devices at once\n"
		"  status  show current grab state\n");
}

int main(int argc, char **argv)
{
	struct sockaddr_un addr;
	struct timeval tv;
	const char *cmd;
	const char *path;
	char line[128];
	char buf[1024];
	size_t total = 0;
	int fd;

	if (argc != 2) {
		usage();
		return 2;
	}
	cmd = argv[1];

	if (strcmp(cmd, "-h") == 0 || strcmp(cmd, "--help") == 0) {
		usage();
		return 0;
	}
	if (strcmp(cmd, "on") != 0 && strcmp(cmd, "off") != 0 &&
	    strcmp(cmd, "status") != 0) {
		fprintf(stderr, "kbd-grab: unknown command '%s'\n\n", cmd);
		usage();
		return 2;
	}

	path = ctl_path();

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		fprintf(stderr, "kbd-grab: socket: %s\n", strerror(errno));
		return 1;
	}

	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "kbd-grab: connect(%s): %s\n", path,
			strerror(errno));
		close(fd);
		return 1;
	}

	tv.tv_sec = REPLY_TIMEOUT_MS / 1000;
	tv.tv_usec = (REPLY_TIMEOUT_MS % 1000) * 1000;
	(void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

	snprintf(line, sizeof(line), "%s\n", cmd);
	if (send(fd, line, strlen(line), MSG_NOSIGNAL) != (ssize_t)strlen(line)) {
		fprintf(stderr, "kbd-grab: send: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	for (;;) {
		ssize_t n = recv(fd, buf + total, sizeof(buf) - 1 - total, 0);
		if (n > 0) {
			total += (size_t)n;
			if (total >= sizeof(buf) - 1)
				break;
			continue;
		}
		if (n == 0)
			break;
		if (errno == EINTR)
			continue;
		break;
	}
	close(fd);

	if (total == 0) {
		fprintf(stderr, "kbd-grab: no reply from daemon at %s\n", path);
		return 1;
	}
	buf[total] = '\0';

	fputs(buf, stdout);

	if (strncmp(buf, "ERR", 3) == 0)
		return 1;
	return 0;
}

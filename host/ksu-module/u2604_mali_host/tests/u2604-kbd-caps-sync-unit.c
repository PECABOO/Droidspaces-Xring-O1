/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-kbd-caps-sync-unit - unit test for the bidirectional Caps Lock sync
 * between HyperOS and the Ubuntu container (u2604-kbd-grabd.c).
 *
 * Includes the real daemon source (main renamed) and exercises the exact
 * static functions used at focus transitions:
 *   - HyperOS MetaState read (`dumpsys input`, Xiaomi Keyboard 0x00100000 bit),
 *     bounded timeout/fork path, section scoping, failure handling;
 *   - Container -> HyperOS exit sync (evdev KEY_CAPSLOCK toggle + Nanosic LED,
 *     never an unconditional clear to 0, never on read failure);
 *   - HyperOS -> Container entry sync (SYNC_CAPSLOCK message + LED);
 *   - already-equal -> zero toggles;
 *   - screen-off / disabled / non-focus ungrab -> zero HyperOS touches and
 *     zero Caps Lock state reads;
 *   - T34 helper still intact.
 *
 * No real input device or root is required: slot0 ev_fd is a SOCK_DGRAM
 * socketpair, the post-release path uses a regular file for the event8 node,
 * nanosic writes go to a temp file, and dumpsys is a fixture file/script.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define main u2604_kbd_daemon_main
#include "../persist/u2604-kbd-grabd.c"
#undef main

static int pass;
static int fail;
static char tmpdir[256];
static char event_path[320];
static char nanodev_path[320];
static char on_file[320];
static char off_file[320];
static char missing_file[320];
static char other_on_file[320];
static char fake_dumpsys[320];
static char hang_dumpsys[320];

#define CHECK(cond, ...)                                                    \
	do {                                                                \
		if (cond) {                                                 \
			pass++;                                             \
			printf("  ok   ");                                  \
			printf(__VA_ARGS__);                                \
			printf("\n");                                       \
		} else {                                                    \
			fail++;                                             \
			printf("  FAIL ");                                  \
			printf(__VA_ARGS__);                                \
			printf("  (%s:%d)\n", __FILE__, __LINE__);          \
		}                                                           \
	} while (0)

static void write_text(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	size_t len = strlen(text);

	if (fd >= 0) {
		ssize_t n = write(fd, text, len);
		(void)n;
		close(fd);
	}
}

static void mkdirs(const char *path)
{
	char buf[512];
	size_t i, n = strlen(path);

	if (n >= sizeof(buf))
		return;
	memcpy(buf, path, n + 1);
	for (i = 1; i < n; i++) {
		if (buf[i] == '/') {
			buf[i] = '\0';
			(void)mkdir(buf, 0755);
			buf[i] = '/';
		}
	}
	(void)mkdir(buf, 0755);
}

static int read_nano(unsigned char *out, size_t len)
{
	int fd = open(nanodev_path, O_RDONLY);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, out, len);
	close(fd);
	return n == (ssize_t)len ? 0 : -1;
}

static int nano_match(int on)
{
	unsigned char pkt[80];
	unsigned char exp[66];
	int i;

	memset(exp, 0, sizeof(exp));
	exp[0] = 0x32; exp[1] = 0x00; exp[2] = 0x4E; exp[3] = 0x31;
	exp[4] = 0x80; exp[5] = 0x38; exp[6] = 0x2E; exp[7] = 0x01;
	exp[8] = on ? 0xFD : 0xFC;
	exp[9] = on ? 0x63 : 0x62;
	(void)i;
	memset(pkt, 0, sizeof(pkt));
	if (read_nano(pkt, sizeof(pkt)) != 0) {
		/* nanodev0 may be shorter (exactly 66 bytes) */
		int fd = open(nanodev_path, O_RDONLY);
		ssize_t n;
		if (fd < 0)
			return 0;
		n = read(fd, pkt, 66);
		close(fd);
		if (n != 66)
			return 0;
	}
	return memcmp(pkt, exp, 66) == 0;
}

static int read_events(struct input_event *evs, int max)
{
	int fd = open(event_path, O_RDONLY);
	ssize_t n;

	if (fd < 0)
		return 0;
	n = read(fd, evs, (size_t)max * sizeof(*evs));
	close(fd);
	if (n < 0 || n % (ssize_t)sizeof(*evs) != 0)
		return 0;
	return (int)(n / (ssize_t)sizeof(*evs));
}

static int count_key(struct input_event *evs, int n, int value)
{
	int i, c = 0;

	for (i = 0; i < n; i++)
		if (evs[i].type == EV_KEY && evs[i].code == KEY_CAPSLOCK &&
		    evs[i].value == value)
			c++;
	return c;
}

static int count_led(struct input_event *evs, int n, int value)
{
	int i, c = 0;

	for (i = 0; i < n; i++)
		if (evs[i].type == EV_LED && evs[i].code == LED_CAPSL &&
		    evs[i].value == value)
			c++;
	return c;
}

static int any_key_events(struct input_event *evs, int n)
{
	int i;

	for (i = 0; i < n; i++)
		if (evs[i].type == EV_KEY)
			return 1;
	return 0;
}

static void reset_state(const char *fixture)
{
	write_text(event_path, "");
	write_text(nanodev_path, "");
	setenv("U2604_HYPEROS_CAPS_FILE", fixture, 1);
	unsetenv("U2604_HYPEROS_CAPS_CMD");
	setenv("U2604_NANODEV_PATH", nanodev_path, 1);
	setenv("U2604_LED_SYSFS_DIR", "/nonexistent-led-root", 1);
	g_slots[0].found = 1;
	g_slots[0].ev_fd = -1;
	g_slots[0].writable = 0;
	{
		size_t plen = strlen(event_path);
		if (plen >= sizeof(g_slots[0].path))
			plen = sizeof(g_slots[0].path) - 1;
		memcpy(g_slots[0].path, event_path, plen);
		g_slots[0].path[plen] = '\0';
	}
	snprintf(g_slots[0].name, sizeof(g_slots[0].name), "%s",
		 U2604_KBD_DEV_KBD);
	g_slots[1].found = 0;
	g_slots[1].ev_fd = -1;
	g_hw_capslock = -1;
	g_led_warned = 0;
	g_capslock_key_held = 0;
	g_capslock_settle_until_ms = 0;
	g_caps_led_pending = 0;
	g_caps_led_due_ms = -1;
	g_caps_led_defer_logged = 0;
}

static int drain_msg(int fd, struct u2604_kbd_msg *m)
{
	ssize_t n = recv(fd, m, sizeof(*m), MSG_DONTWAIT);

	if (n != (ssize_t)sizeof(*m))
		return -1;
	return 0;
}

static int recv_led(int fd, struct input_event ev[2])
{
	ssize_t n;

	memset(ev, 0, sizeof(struct input_event) * 2);
	n = recv(fd, ev, sizeof(struct input_event) * 2, MSG_DONTWAIT);
	if (n != (ssize_t)(sizeof(struct input_event) * 2))
		return -1;
	return ev[0].type == EV_LED && ev[0].code == LED_CAPSL &&
	       ev[1].type == EV_SYN ? ev[0].value : -1;
}

int main(void)
{
	char path[3072], inroot[512], id_dir[2048], evdir[1024], leds[1024];
	struct u2604_kbd_msg m;
	struct input_event evs[32], pair[2];
	int ac, n, sv[2], cs[2], i;
	unsigned long t0, r0, s0;
	int64_t start, elapsed;

	printf("== kbd bidirectional Caps Lock sync unit ==\n");

	snprintf(tmpdir, sizeof(tmpdir), "/tmp/u2604-caps-sync-XXXXXX");
	if (!mkdtemp(tmpdir)) {
		perror("mkdtemp");
		return 2;
	}
	snprintf(event_path, sizeof(event_path), "%s/event8", tmpdir);
	snprintf(nanodev_path, sizeof(nanodev_path), "%s/nanodev0", tmpdir);
	snprintf(on_file, sizeof(on_file), "%s/dumpsys-on.txt", tmpdir);
	snprintf(off_file, sizeof(off_file), "%s/dumpsys-off.txt", tmpdir);
	snprintf(missing_file, sizeof(missing_file), "%s/dumpsys-missing.txt",
		 tmpdir);
	snprintf(other_on_file, sizeof(other_on_file), "%s/dumpsys-other.txt",
		 tmpdir);
	snprintf(fake_dumpsys, sizeof(fake_dumpsys), "%s/fake-dumpsys", tmpdir);
	snprintf(hang_dumpsys, sizeof(hang_dumpsys), "%s/hang-dumpsys", tmpdir);
	write_text(event_path, "");
	write_text(nanodev_path, "");

	write_text(on_file,
		   "  Device 10: Xiaomi Keyboard\n"
		   "    Keyboard Input Mapper:\n"
		   "      MetaState: 0x100000\n"
		   "    Keyboard Input Mapper:\n"
		   "      MetaState: 0x100000\n"
		   "  Device 14: xiaomi keyboard WakeUp\n"
		   "      MetaState: 0x0\n");
	write_text(off_file,
		   "  Device 10: Xiaomi Keyboard\n"
		   "    Keyboard Input Mapper:\n"
		   "      MetaState: 0x0\n"
		   "    Keyboard Input Mapper:\n"
		   "      MetaState: 0x0\n");
	write_text(missing_file,
		   "  Device 14: xiaomi keyboard WakeUp\n"
		   "      MetaState: 0x100000\n");
	write_text(other_on_file,
		   "  Device 9: Other Keyboard\n"
		   "      MetaState: 0x100000\n"
		   "  Device 10: Xiaomi Keyboard\n"
		   "      MetaState: 0x0\n"
		   "  Device 11: Yet Another\n"
		   "      MetaState: 0x100000\n");

	/* fake sysfs identity for the strict Nanosic guard */
	snprintf(inroot, sizeof(inroot), "%s/sysroot", tmpdir);
	snprintf(evdir, sizeof(evdir), "%s/event8", inroot);
	snprintf(id_dir, sizeof(id_dir), "%s/device/id", evdir);
	snprintf(leds, sizeof(leds), "%s/leds", tmpdir);
	mkdirs(id_dir);
	mkdirs(leds);
	snprintf(path, sizeof(path), "%s/vendor", id_dir);
	write_text(path, "15d9\n");
	snprintf(path, sizeof(path), "%s/product", id_dir);
	write_text(path, "00a3\n");
	snprintf(path, sizeof(path), "%s/bustype", id_dir);
	write_text(path, "0006\n");
	setenv("U2604_INPUT_SYSFS_ROOT", inroot, 1);
	setenv("U2604_LED_SYSFS_DIR", leds, 1);

	/* executable dumpsys impersonators */
	{
		char body[512];
		snprintf(body, sizeof(body), "#!/bin/sh\ncat %s\n", on_file);
		write_text(fake_dumpsys, body);
		chmod(fake_dumpsys, 0755);
	}
	write_text(hang_dumpsys, "#!/bin/sh\nexec sleep 5\n");
	chmod(hang_dumpsys, 0755);

	/* ---------- 1. HyperOS MetaState read / parser ---------- */
	reset_state(on_file);
	ac = hyperos_caps_query();
	CHECK(ac == 1, "read: Xiaomi Keyboard MetaState 0x100000 -> ON");
	CHECK(g_hyperos_caps_reads >= 1, "read: increments read counter");

	reset_state(off_file);
	ac = hyperos_caps_query();
	CHECK(ac == 0, "read: Xiaomi Keyboard MetaState 0x0 -> OFF");

	reset_state(other_on_file);
	ac = hyperos_caps_query();
	CHECK(ac == 0, "read: other devices ON but Xiaomi Keyboard OFF -> OFF");

	reset_state(missing_file);
	ac = hyperos_caps_query();
	CHECK(ac < 0, "read: missing Xiaomi Keyboard section -> error (-1)");

	/* fork+exec+poll path with a real executable */
	reset_state(off_file);
	unsetenv("U2604_HYPEROS_CAPS_FILE");
	setenv("U2604_HYPEROS_CAPS_CMD", fake_dumpsys, 1);
	ac = hyperos_caps_query();
	CHECK(ac == 1, "read: fork/exec fake dumpsys reports ON");
	unsetenv("U2604_HYPEROS_CAPS_CMD");

	/* bounded timeout must kill a wedged dumpsys and return -1 fast */
	reset_state(off_file);
	unsetenv("U2604_HYPEROS_CAPS_FILE");
	setenv("U2604_HYPEROS_CAPS_CMD", hang_dumpsys, 1);
	setenv("U2604_HYPEROS_CAPS_TIMEOUT_MS", "150", 1);
	start = mono_ms();
	ac = hyperos_caps_query();
	elapsed = mono_ms() - start;
	CHECK(ac < 0, "read: hanging dumpsys -> failure, no toggle data");
	CHECK(elapsed >= 100 && elapsed < 2000,
	      "read: hanging dumpsys bounded (%lld ms)", (long long)elapsed);
	unsetenv("U2604_HYPEROS_CAPS_CMD");
	unsetenv("U2604_HYPEROS_CAPS_TIMEOUT_MS");

	/* ---------- 2. Container ON -> exit -> HyperOS ON ---------- */
	reset_state(off_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = 0;
	g_hw_capslock = 1;
	t0 = g_hyperos_caps_toggles;
	focus_exit_sync_hyperos();
	n = read_events(evs, 32);
	CHECK(g_hyperos_caps_toggles == t0 + 1,
	      "exit ON/OFF: exactly one HyperOS KEY_CAPSLOCK toggle");
	CHECK(count_key(evs, n, 1) == 1 && count_key(evs, n, 0) == 1,
	      "exit ON/OFF: evdev write is one press+release tap");
	CHECK(count_led(evs, n, 1) == 1 && count_led(evs, n, 0) == 0,
	      "exit ON/OFF: LED set to 1 (not cleared to 0)");
	CHECK(g_android_capslock == 1, "exit ON/OFF: HyperOS cache now ON");
	CHECK(g_hw_capslock == 1, "exit ON/OFF: hw LED state ON");
	CHECK(nano_match(1), "exit ON/OFF: Nanosic frame FD 63 (ON)");

	/* ---------- 3. Container OFF -> exit -> HyperOS OFF ---------- */
	reset_state(on_file);
	g_ubuntu_capslock = 0;
	g_android_capslock = 1;
	g_hw_capslock = 0;
	t0 = g_hyperos_caps_toggles;
	focus_exit_sync_hyperos();
	n = read_events(evs, 32);
	CHECK(g_hyperos_caps_toggles == t0 + 1,
	      "exit OFF/ON: exactly one HyperOS KEY_CAPSLOCK toggle");
	CHECK(count_key(evs, n, 1) == 1 && count_key(evs, n, 0) == 1,
	      "exit OFF/ON: evdev write is one press+release tap");
	CHECK(count_led(evs, n, 0) == 1 && count_led(evs, n, 1) == 0,
	      "exit OFF/ON: LED set to 0");
	CHECK(g_android_capslock == 0, "exit OFF/ON: HyperOS cache now OFF");
	CHECK(g_hw_capslock == 0, "exit OFF/ON: hw LED state OFF");
	CHECK(nano_match(0), "exit OFF/ON: Nanosic frame FC 62 (OFF)");

	/* ---------- 4. Already equal on exit -> zero toggles ---------- */
	reset_state(on_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = 1;
	g_hw_capslock = 0; /* force LED confirmation even when state equal */
	t0 = g_hyperos_caps_toggles;
	focus_exit_sync_hyperos();
	n = read_events(evs, 32);
	CHECK(g_hyperos_caps_toggles == t0,
	      "exit ON/ON equal: zero HyperOS toggles");
	CHECK(!any_key_events(evs, n),
	      "exit ON/ON equal: no KEY_CAPSLOCK written to evdev");
	CHECK(count_led(evs, n, 1) == 1,
	      "exit ON/ON equal: Nanosic/EV_LED forced to 1");
	CHECK(nano_match(1), "exit ON/ON equal: Nanosic frame FD 63");
	CHECK(g_android_capslock == 1 && g_hw_capslock == 1,
	      "exit ON/ON equal: caches remain 1");

	reset_state(off_file);
	g_ubuntu_capslock = 0;
	g_android_capslock = 0;
	g_hw_capslock = 1;
	t0 = g_hyperos_caps_toggles;
	focus_exit_sync_hyperos();
	n = read_events(evs, 32);
	CHECK(g_hyperos_caps_toggles == t0,
	      "exit OFF/OFF equal: zero HyperOS toggles");
	CHECK(!any_key_events(evs, n),
	      "exit OFF/OFF equal: no KEY_CAPSLOCK written to evdev");
	CHECK(count_led(evs, n, 0) == 1,
	      "exit OFF/OFF equal: LED forced to 0");
	CHECK(nano_match(0), "exit OFF/OFF equal: Nanosic frame FC 62");
	CHECK(g_android_capslock == 0 && g_hw_capslock == 0,
	      "exit OFF/OFF equal: caches remain 0");

	/* ---------- 5. Exit read failure never toggles ---------- */
	reset_state(missing_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = -1;
	g_hw_capslock = 1;
	t0 = g_hyperos_caps_toggles;
	focus_exit_sync_hyperos();
	n = read_events(evs, 32);
	CHECK(g_hyperos_caps_toggles == t0,
	      "exit read failure: zero HyperOS toggles");
	CHECK(!any_key_events(evs, n),
	      "exit read failure: no KEY_CAPSLOCK written");
	CHECK(g_android_capslock == -1,
	      "exit read failure: HyperOS cache left unknown");
	CHECK(count_led(evs, n, 1) == 1 && nano_match(1),
	      "exit read failure: LED keeps Ubuntu state (ON)");
	CHECK(g_slots[0].ev_fd == -1 && g_hw_capslock == 1,
	      "exit read failure: hw state stays ON");

	/* ---------- 6. HyperOS ON -> enter -> Container ON ---------- */
	reset_state(on_file);
	g_ubuntu_capslock = 0;
	g_android_capslock = -1;
	g_hw_capslock = -1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0,
	      "enter ON/OFF: fake evdev socketpair");
	g_slots[0].ev_fd = sv[0];
	g_slots[0].writable = 1;
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cs) == 0,
	      "enter ON/OFF: fake host socketpair");
	g_client_fd = cs[0];
	r0 = g_hyperos_caps_reads;
	s0 = g_sync_to_container;
	t0 = g_hyperos_caps_toggles;
	ac = hyperos_caps_query();
	CHECK(g_hyperos_caps_reads == r0 + 1, "enter ON/OFF: read counted");
	focus_enter_sync_hyperos(ac);
	CHECK(drain_msg(cs[1], &m) == 0 &&
	      m.type == U2604_KBD_MSG_SYNC_CAPSLOCK && m.slot == 0 &&
	      m.value == 1,
	      "enter ON/OFF: host sent SYNC_CAPSLOCK(1) to container");
	CHECK(drain_msg(cs[1], &m) < 0,
	      "enter ON/OFF: only one SYNC message (no CAPSLOCK_KEY echo)");
	CHECK(g_sync_to_container == s0 + 1,
	      "enter ON/OFF: sync-to-container counter incremented");
	CHECK(g_hyperos_caps_toggles == t0,
	      "enter ON/OFF: zero evdev KEY toggles into HyperOS");
	CHECK(g_android_capslock == 1,
	      "enter ON/OFF: HyperOS cache updated to 1");
	CHECK(recv_led(sv[1], pair) == 1,
	      "enter ON/OFF: LED pinned to HyperOS state 1");
	CHECK(nano_match(1), "enter ON/OFF: Nanosic frame FD 63");
	/* Bridge optimistic SET_LED confirms and updates g_ubuntu_capslock */
	{
		struct u2604_kbd_msg sm;
		memset(&sm, 0, sizeof(sm));
		sm.type = U2604_KBD_MSG_SET_LED;
		sm.code = U2604_KBD_LED_CAPSLOCK;
		sm.value = 1;
		handle_client_message(&sm);
		CHECK(g_ubuntu_capslock == 1,
		      "enter ON/OFF: container state confirmed to 1");
		CHECK(recv_led(sv[1], pair) == 1 &&
		      nano_match(1),
		      "enter ON/OFF: LED re-applied 1 on SET_LED");
	}
	close(cs[0]); close(cs[1]); close(sv[0]); close(sv[1]);
	g_client_fd = -1;

	/* ---------- 7. HyperOS OFF -> enter -> Container OFF ---------- */
	reset_state(off_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = -1;
	g_hw_capslock = -1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0,
	      "enter OFF/ON: fake evdev socketpair");
	g_slots[0].ev_fd = sv[0];
	g_slots[0].writable = 1;
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cs) == 0,
	      "enter OFF/ON: fake host socketpair");
	g_client_fd = cs[0];
	s0 = g_sync_to_container;
	t0 = g_hyperos_caps_toggles;
	ac = hyperos_caps_query();
	focus_enter_sync_hyperos(ac);
	CHECK(drain_msg(cs[1], &m) == 0 &&
	      m.type == U2604_KBD_MSG_SYNC_CAPSLOCK && m.value == 0,
	      "enter OFF/ON: host sent SYNC_CAPSLOCK(0) to container");
	CHECK(drain_msg(cs[1], &m) < 0,
	      "enter OFF/ON: only one SYNC message");
	CHECK(g_sync_to_container == s0 + 1 &&
	      g_hyperos_caps_toggles == t0,
	      "enter OFF/ON: one sync message, zero evdev toggles");
	CHECK(g_android_capslock == 0,
	      "enter OFF/ON: HyperOS cache updated to 0");
	CHECK(recv_led(sv[1], pair) == 0 && nano_match(0),
	      "enter OFF/ON: LED set to 0 and Nanosic frame FC 62");
	{
		struct u2604_kbd_msg sm;
		memset(&sm, 0, sizeof(sm));
		sm.type = U2604_KBD_MSG_SET_LED;
		sm.code = U2604_KBD_LED_CAPSLOCK;
		sm.value = 0;
		handle_client_message(&sm);
		CHECK(g_ubuntu_capslock == 0,
		      "enter OFF/ON: container state confirmed to 0");
		(void)recv_led(sv[1], pair);
	}
	close(cs[0]); close(cs[1]); close(sv[0]); close(sv[1]);
	g_client_fd = -1;

	/* ---------- 8. Already equal on enter -> zero sync/toggles ---------- */
	reset_state(on_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = 1;
	g_hw_capslock = -1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0,
	      "enter equal ON: fake evdev socketpair");
	g_slots[0].ev_fd = sv[0];
	g_slots[0].writable = 1;
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cs) == 0,
	      "enter equal ON: fake host socketpair");
	g_client_fd = cs[0];
	s0 = g_sync_to_container;
	t0 = g_hyperos_caps_toggles;
	ac = hyperos_caps_query();
	focus_enter_sync_hyperos(ac);
	CHECK(drain_msg(cs[1], &m) < 0,
	      "enter equal ON: zero SYNC_CAPSLOCK messages");
	CHECK(g_sync_to_container == s0 &&
	      g_hyperos_caps_toggles == t0,
	      "enter equal ON: zero sync messages / zero toggles");
	CHECK(recv_led(sv[1], pair) == 1 && nano_match(1),
	      "enter equal ON: LED force-synced to 1 (FD 63)");
	CHECK(g_ubuntu_capslock == 1 && g_hw_capslock == 1,
	      "enter equal ON: state caches both 1");
	close(cs[0]); close(cs[1]); close(sv[0]); close(sv[1]);
	g_client_fd = -1;

	reset_state(off_file);
	g_ubuntu_capslock = 0;
	g_android_capslock = 0;
	g_hw_capslock = -1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0,
	      "enter equal OFF: fake evdev socketpair");
	g_slots[0].ev_fd = sv[0];
	g_slots[0].writable = 1;
	CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, cs) == 0,
	      "enter equal OFF: fake host socketpair");
	g_client_fd = cs[0];
	s0 = g_sync_to_container;
	t0 = g_hyperos_caps_toggles;
	ac = hyperos_caps_query();
	focus_enter_sync_hyperos(ac);
	CHECK(drain_msg(cs[1], &m) < 0,
	      "enter equal OFF: zero SYNC_CAPSLOCK messages");
	CHECK(g_sync_to_container == s0 &&
	      g_hyperos_caps_toggles == t0,
	      "enter equal OFF: zero sync messages / zero toggles");
	CHECK(recv_led(sv[1], pair) == 0 && nano_match(0),
	      "enter equal OFF: LED force-synced to 0 (FC 62)");
	CHECK(g_ubuntu_capslock == 0 && g_hw_capslock == 0,
	      "enter equal OFF: state caches both 0");
	close(cs[0]); close(cs[1]); close(sv[0]); close(sv[1]);
	g_client_fd = -1;

	/* ---------- 9. Focus-exit policy: screen off / disabled ---------- */
	CHECK(focus_exit_should_sync(1, 0, 1, 1) == 1,
	      "policy: screen on + focus left + enabled + client -> sync");
	CHECK(focus_exit_should_sync(0, 0, 1, 1) == 0,
	      "policy: screen off -> NO sync");
	CHECK(focus_exit_should_sync(1, 1, 1, 1) == 0,
	      "policy: focus still Anland -> NO sync");
	CHECK(focus_exit_should_sync(1, 0, 0, 1) == 0,
	      "policy: kbd-grab off/disabled -> NO sync");
	CHECK(focus_exit_should_sync(1, 0, 1, 0) == 0,
	      "policy: no container client -> NO sync");

	/* Real non-focus ungrab path (screen off / ctl off / shutdown):
	 * clears LED as before, never reads or toggles HyperOS. */
	reset_state(on_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = 1;
	g_hw_capslock = 1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0,
	      "non-focus ungrab: fake evdev socketpair");
	g_slots[0].ev_fd = sv[0];
	g_slots[0].writable = 1;
	g_client_fd = -1;
	r0 = g_hyperos_caps_reads;
	t0 = g_hyperos_caps_toggles;
	do_ungrab_all("screen off");
	CHECK(g_hyperos_caps_reads == r0,
	      "non-focus ungrab: HyperOS state never read");
	CHECK(g_hyperos_caps_toggles == t0,
	      "non-focus ungrab: HyperOS never toggled");
	CHECK(recv_led(sv[1], pair) == 0 && nano_match(0),
	      "non-focus ungrab: LED cleared to 0 as before");
	CHECK(g_hw_capslock == 0, "non-focus ungrab: hw state 0");
	n = read_events(evs, 32);
	CHECK(!any_key_events(evs, n),
	      "non-focus ungrab: no KEY_CAPSLOCK on event path");
	CHECK(g_slots[0].ev_fd == -1, "non-focus ungrab: slot released");
	close(sv[1]);

	/* ---------- 10. Focus-exit ungrab does NOT clear LED first ---------- */
	reset_state(off_file);
	g_ubuntu_capslock = 1;
	g_android_capslock = 0;
	g_hw_capslock = 1;
	CHECK(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv) == 0,
	      "focus exit ungrab: fake evdev socketpair");
	g_slots[0].ev_fd = sv[0];
	g_slots[0].writable = 1;
	g_client_fd = -1;
	t0 = g_hyperos_caps_toggles;
	do_ungrab_all_focus_exit("unit focus exit");
	CHECK(recv_led(sv[1], pair) < 0,
	      "focus exit ungrab: no unconditional EV_LED=0 clear on released fd");
	CHECK(g_hyperos_caps_toggles == t0 + 1,
	      "focus exit ungrab: one HyperOS toggle after release");
	n = read_events(evs, 32);
	CHECK(count_key(evs, n, 1) == 1 && count_key(evs, n, 0) == 1,
	      "focus exit ungrab: toggle tap written to event path");
	CHECK(count_led(evs, n, 1) == 1 && nano_match(1),
	      "focus exit ungrab: physical LED ends ON (Ubuntu state)");
	CHECK(g_slots[0].ev_fd == -1 && g_hw_capslock == 1 &&
	      g_android_capslock == 1,
	      "focus exit ungrab: slot released, HyperOS/LED state 1");
	close(sv[1]);

	/* ---------- 11. T34 zero-idle policy still intact ---------- */
	CHECK(compute_poll_timeout(0, 0, 1, 0, -1, 1, 0) == -1,
	      "T34: no client + no ctl -> poll(-1)");
	CHECK(compute_poll_timeout(1, 0, 1, 1234, 0, 0, 0) == 100,
	      "T34: client fullscreen still 100 ms");

	(void)i;
	unlink(event_path);
	unlink(nanodev_path);
	printf("== kbd bidirectional Caps Lock sync: pass=%d fail=%d ==\n",
	       pass, fail);
	return fail ? 1 : 0;
}

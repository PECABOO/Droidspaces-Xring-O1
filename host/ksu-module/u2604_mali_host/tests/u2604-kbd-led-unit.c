/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604-kbd-led-unit - unit test for the Caps Lock LED paths in
 * u2604-kbd-grabd.c.
 *
 * Includes the real daemon source (main renamed) so the exact static functions
 * are exercised:
 *   - EV_LED / LED_CAPSL event encoding on the grabbed evdev fd;
 *   - SET_LED protocol message caching + immediate hardware apply;
 *   - cached state re-applied on grab / hotplug;
 *   - LED cleared on ungrab / slot release;
 *   - sysfs fallback when O_RDWR is unavailable (EACCES fallback path);
 *   - set-led/status ctl commands;
 *   - T34 no-client poll(-1) policy remains intact.
 *
 * No real input device or root is required: the evdev fd is a SOCK_DGRAM
 * socketpair (write() sends one 48-byte datagram we read back) and the sysfs
 * LED root is a temp directory via U2604_LED_SYSFS_DIR.
 */
#define _GNU_SOURCE
#include <stdio.h>

#define main u2604_kbd_daemon_main
#include "../persist/u2604-kbd-grabd.c"
#undef main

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

static int write_text(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	size_t len = strlen(text);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = write(fd, text, len);
	close(fd);
	return n == (ssize_t)len ? 0 : -1;
}

static int read_text(const char *path, char *buf, size_t len)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = read(fd, buf, len - 1);
	close(fd);
	if (n < 0)
		return -1;
	buf[n] = '\0';
	return 0;
}

/* Drain one datagram pair (EV_LED + EV_SYN) from a SOCK_DGRAM socketpair. */
static int recv_led_pair(int fd, struct input_event ev[2])
{
	ssize_t n;

	memset(ev, 0, sizeof(struct input_event) * 2);
	n = recv(fd, ev, sizeof(struct input_event) * 2, MSG_DONTWAIT);
	return n == (ssize_t)(sizeof(struct input_event) * 2) ? 0 : -1;
}

static int ev_is_led(const struct input_event ev[2], int value)
{
	return ev[0].type == EV_LED && ev[0].code == LED_CAPSL &&
	       ev[0].value == value && ev[1].type == EV_SYN &&
	       ev[1].code == SYN_REPORT && ev[1].value == 0;
}

static void setup_fake_slot(int sv[2], int writable)
{
	socketpair(AF_UNIX, SOCK_DGRAM, 0, sv);
	fcntl(sv[0], F_SETFL, O_NONBLOCK);
	fcntl(sv[1], F_SETFL, O_NONBLOCK);
	g_slots[U2604_KBD_SLOT_KBD].ev_fd = sv[0];
	g_slots[U2604_KBD_SLOT_KBD].writable = writable;
	g_slots[U2604_KBD_SLOT_KBD].found = 1;
	snprintf(g_slots[U2604_KBD_SLOT_KBD].name,
		 sizeof(g_slots[U2604_KBD_SLOT_KBD].name), "%s",
		 U2604_KBD_DEV_KBD);
	snprintf(g_slots[U2604_KBD_SLOT_KBD].path,
		 sizeof(g_slots[U2604_KBD_SLOT_KBD].path), "%s",
		 "/dev/input/event8");
}

static void send_caps_key(int down)
{
	struct u2604_kbd_msg m;

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_CAPSLOCK_KEY;
	m.code = KEY_CAPSLOCK;
	m.value = down ? 1u : 0u;
	handle_client_message(&m);
}

static void send_set_led(int on)
{
	struct u2604_kbd_msg m;

	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_SET_LED;
	m.code = U2604_KBD_LED_CAPSLOCK;
	m.value = on ? 1u : 0u;
	handle_client_message(&m);
}

int main(void)
{
	char tmpl[] = "/tmp/u2604-led-unit-XXXXXX";
	char root[64], leddir[128], devdir[192], namepath[256],
	     brightpath[256];
	char inroot[128], inevdir[192], evdev_dir[256], id_dir[320],
	     vpath[384], ppath[384], bpath[384], nanopath[192];
	unsigned char nano[80], exp_on[66], exp_off[66];
	struct input_event ev[2];
	struct u2604_kbd_msg m;
	int sv[2];
	int sv2[2];
	int ctl[2];
	char line[256];
	char reply[1024];
	char tmp[32];
	ssize_t n;

	printf("== kbd Caps Lock LED unit ==\n");

	/* ---------- temp sysfs LED tree ---------- */
	if (!mkdtemp(tmpl)) {
		perror("mkdtemp");
		return 2;
	}
	snprintf(root, sizeof(root), "%s", tmpl);
	snprintf(leddir, sizeof(leddir), "%s/input8::capslock", root);
	snprintf(devdir, sizeof(devdir), "%s/device", leddir);
	snprintf(namepath, sizeof(namepath), "%s/name", devdir);
	snprintf(brightpath, sizeof(brightpath), "%s/brightness", leddir);
	mkdir(root, 0755);
	mkdir(leddir, 0755);
	mkdir(devdir, 0755);
	write_text(namepath, "Xiaomi Keyboard\n");
	write_text(brightpath, "0\n");
	setenv("U2604_LED_SYSFS_DIR", root, 1);

	/* ---------- 1. event encoding ---------- */
	led_fill_caps_event(ev, 1);
	check("fill caps event on: EV_LED LED_CAPSL=1 + EV_SYN",
	      ev_is_led(ev, 1));
	led_fill_caps_event(ev, 0);
	check("fill caps event off: EV_LED LED_CAPSL=0 + EV_SYN",
	      ev_is_led(ev, 0));

	setup_fake_slot(sv, 1);
	check("write EV_LED=1 succeeds", led_write_evdev_fd(sv[0], 1) == 0);
	check("evdev captured EV_LED=1 + SYN",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	check("write EV_LED=0 succeeds", led_write_evdev_fd(sv[0], 0) == 0);
	check("evdev captured EV_LED=0 + SYN",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));

	/* ---------- 2. led_apply_capslock via evdev ---------- */
	g_hw_capslock = -1;
	check("apply capslock 1 via evdev returns 0",
	      led_apply_capslock(1, "unit") == 0);
	check("apply capslock 1 wrote EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	check("g_hw_capslock==1", g_hw_capslock == 1);
	check("apply capslock 0 via evdev returns 0",
	      led_apply_capslock(0, "unit") == 0);
	check("apply capslock 0 wrote EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	check("g_hw_capslock==0", g_hw_capslock == 0);

	/* ---------- 3. sysfs fallback (O_RDWR unavailable) ---------- */
	g_slots[U2604_KBD_SLOT_KBD].writable = 0;
	check("sysfs direct write 1", led_write_sysfs(1) == 0);
	check("sysfs brightness readback=1",
	      read_text(brightpath, tmp, sizeof(tmp)) == 0 &&
	      atoi(tmp) == 1);
	check("sysfs direct write 0", led_write_sysfs(0) == 0);
	check("sysfs brightness readback=0",
	      read_text(brightpath, tmp, sizeof(tmp)) == 0 &&
	      atoi(tmp) == 0);
	g_hw_capslock = -1;
	check("apply via sysfs fallback returns 0",
	      led_apply_capslock(1, "fallback") == 0);
	check("sysfs fallback set brightness=1",
	      read_text(brightpath, tmp, sizeof(tmp)) == 0 &&
	      atoi(tmp) == 1);
	check("sysfs fallback did not write evdev",
	      recv_led_pair(sv[1], ev) < 0);
	check("sysfs fallback g_hw_capslock==1", g_hw_capslock == 1);
	check("apply 0 via sysfs fallback returns 0",
	      led_apply_capslock(0, "fallback") == 0);
	check("sysfs fallback set brightness=0",
	      read_text(brightpath, tmp, sizeof(tmp)) == 0 &&
	      atoi(tmp) == 0);

	/* No grabbed fd -> apply must not touch anything. */
	g_slots[U2604_KBD_SLOT_KBD].ev_fd = -1;
	check("apply without grabbed fd returns -1",
	      led_apply_capslock(1, "no-grab") < 0);
	check("no-grab leaves sysfs brightness=0",
	      read_text(brightpath, tmp, sizeof(tmp)) == 0 &&
	      atoi(tmp) == 0);

	/* ---------- 4. SET_LED protocol message ---------- */
	setup_fake_slot(sv, 1);
	g_ubuntu_capslock = 0;
	g_hw_capslock = 0;
	memset(&m, 0, sizeof(m));
	m.type = U2604_KBD_MSG_SET_LED;
	m.code = U2604_KBD_LED_CAPSLOCK;
	m.value = 1;
	handle_client_message(&m);
	check("SET_LED capslock=1 caches g_ubuntu_capslock",
	      g_ubuntu_capslock == 1);
	check("SET_LED capslock=1 writes EV_LED=1 immediately",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	check("SET_LED capslock=1 sets hw state",
	      g_hw_capslock == 1);

	m.value = 0;
	handle_client_message(&m);
	check("SET_LED capslock=0 caches g_ubuntu_capslock",
	      g_ubuntu_capslock == 0);
	check("SET_LED capslock=0 writes EV_LED=0 immediately",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));

	m.code = 99;
	m.value = 1;
	handle_client_message(&m);
	check("SET_LED unknown LED id ignored (state stays 0)",
	      g_ubuntu_capslock == 0);
	check("SET_LED unknown LED id writes nothing",
	      recv_led_pair(sv[1], ev) < 0);

	m.code = U2604_KBD_LED_CAPSLOCK;
	m.value = 5;
	handle_client_message(&m);
	check("SET_LED non-zero value normalised to 1",
	      g_ubuntu_capslock == 1);
	check("SET_LED value 5 writes EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));

	/* ---------- 5. Grab / hotplug applies cached state ---------- */
	/* Not grabbed when Ubuntu reports capslock=1: must cache only. */
	close(sv[0]);
	close(sv[1]);
	g_slots[U2604_KBD_SLOT_KBD].ev_fd = -1;
	g_slots[U2604_KBD_SLOT_KBD].writable = 0;
	g_ubuntu_capslock = 0;
	g_hw_capslock = 0;
	m.value = 1;
	handle_client_message(&m);
	check("SET_LED while ungrabbed caches state=1",
	      g_ubuntu_capslock == 1 && g_hw_capslock == 0);

	/* Simulate grab/hotplug: slot fd becomes available, daemon applies
	 * cached Ubuntu Caps Lock state (the exact call slot_try_grab makes
	 * after a successful grab or hotplug re-grab). */
	setup_fake_slot(sv2, 1);
	check("grab/hotplug applies cached capslock=1",
	      led_apply_capslock(g_ubuntu_capslock, "grab") == 0);
	check("grab/hotplug wrote EV_LED=1",
	      recv_led_pair(sv2[1], ev) == 0 && ev_is_led(ev, 1));
	check("grab/hotplug sets hw state=1", g_hw_capslock == 1);
	/* Hotplug again: drop the slot record, re-grab with new fd, cached
	 * state must light the new device immediately. */
	g_slots[U2604_KBD_SLOT_KBD].ev_fd = -1;
	g_slots[U2604_KBD_SLOT_KBD].writable = 0;
	forget_slot(U2604_KBD_SLOT_KBD, "unit hotplug");
	check("hotplug forget_slot clears found", g_slots[0].found == 0);
	close(sv2[0]);
	close(sv2[1]);
	setup_fake_slot(sv, 1);
	check("hotplug re-grab applies cached capslock=1",
	      led_apply_capslock(g_ubuntu_capslock, "grab") == 0);
	check("hotplug re-grab wrote EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));

	/* ---------- 6. Ungrab clears LED ---------- */
	check("g_hw_capslock=1 before clear", g_hw_capslock == 1);
	led_clear_on_release(U2604_KBD_SLOT_KBD, "unit ungrab");
	check("ungrab clear writes EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	check("ungrab clear sets hw state=0", g_hw_capslock == 0);
	led_clear_on_release(U2604_KBD_SLOT_KBD, "unit ungrab again");
	check("second clear when already off writes nothing",
	      recv_led_pair(sv[1], ev) < 0);

	/* Real slot_release() path: clears hardware before EVIOCREVOKE/close. */
	g_hw_capslock = 1;
	g_ubuntu_capslock = 1;
	check("slot_release clears LED via real release path",
	      (slot_release(U2604_KBD_SLOT_KBD, "unit release"), 1));
	check("slot_release captured EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	check("slot_release closed fd and marked not writable",
	      g_slots[0].ev_fd < 0 && g_slots[0].writable == 0);
	close(sv[1]);

	/* ---------- 7. ctl set-led / status ---------- */
	setup_fake_slot(sv, 1);
	g_ubuntu_capslock = 0;
	g_hw_capslock = 0;
	check("socketpair for ctl", socketpair(AF_UNIX, SOCK_STREAM, 0, ctl) == 0);
	snprintf(line, sizeof(line), "set-led capslock 1");
	handle_ctl_line(ctl[0], line);
	n = recv(ctl[1], reply, sizeof(reply) - 1, 0);
	reply[n > 0 ? n : 0] = '\0';
	check("ctl set-led capslock 1 replies OK capslock=1",
	      strncmp(reply, "OK ", 3) == 0 &&
	      strstr(reply, "capslock=1") != NULL);
	check("ctl set-led capslock 1 writes EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));

	snprintf(line, sizeof(line), "set-led capslock 0");
	handle_ctl_line(ctl[0], line);
	n = recv(ctl[1], reply, sizeof(reply) - 1, 0);
	reply[n > 0 ? n : 0] = '\0';
	check("ctl set-led capslock 0 replies OK capslock=0",
	      strncmp(reply, "OK ", 3) == 0 &&
	      strstr(reply, "capslock=0") != NULL);
	check("ctl set-led capslock 0 writes EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));

	snprintf(line, sizeof(line), "set-led capslock bogus");
	handle_ctl_line(ctl[0], line);
	n = recv(ctl[1], reply, sizeof(reply) - 1, 0);
	reply[n > 0 ? n : 0] = '\0';
	check("ctl set-led invalid replies ERR",
	      strncmp(reply, "ERR", 3) == 0);

	snprintf(line, sizeof(line), "status");
	handle_ctl_line(ctl[0], line);
	n = recv(ctl[1], reply, sizeof(reply) - 1, 0);
	reply[n > 0 ? n : 0] = '\0';
	check("ctl status reports capslock and led fields",
	      strstr(reply, " capslock=0") != NULL &&
	      strstr(reply, " led=0") != NULL);
	close(ctl[0]);
	close(ctl[1]);

	/* ---------- 8. Deferred LED while CapsLock key held + settle ---------- */
	g_ubuntu_capslock = 0;
	g_hw_capslock = 0;
	g_capslock_key_held = 0;
	g_capslock_settle_until_ms = 0;
	g_caps_led_pending = 0;
	g_caps_led_due_ms = -1;
	g_caps_led_defer_logged = 0;

	/* ON edge (0 -> 1) arrives while the key is physically held. */
	send_caps_key(1);
	check("CAPSLOCK_KEY down marks key held", g_capslock_key_held == 1);
	send_set_led(1);
	check("SET_LED 1 mid-hold deferred (no evdev write)",
	      recv_led_pair(sv[1], ev) < 0);
	check("SET_LED 1 mid-hold cached pending, hw unchanged",
	      g_ubuntu_capslock == 1 && g_caps_led_pending == 1 &&
	      g_hw_capslock == 0);
	check("held timer does not shorten poll timeout",
	      led_timer_timeout_ms(100) == 100);
	send_caps_key(0);
	check("CAPSLOCK_KEY up schedules settle window",
	      g_capslock_key_held == 0 && g_caps_led_due_ms >= 0);
	check("no EV_LED write before settle expires",
	      recv_led_pair(sv[1], ev) < 0);
	check("settle timer bounds poll timeout",
	      led_timer_timeout_ms(100) <= CAPSLOCK_LED_SETTLE_MS);
	g_caps_led_due_ms = mono_ms() - 1;
	led_service_pending();
	check("settle elapsed applies deferred EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	check("deferred apply updates hw state", g_hw_capslock == 1);

	/* OFF edge (1 -> 0) arrives just after key up, inside settle window. */
	send_caps_key(1);
	send_caps_key(0);
	send_set_led(0);
	check("SET_LED 0 inside post-release settle deferred",
	      recv_led_pair(sv[1], ev) < 0 && g_ubuntu_capslock == 0 &&
	      g_caps_led_pending == 1 && g_hw_capslock == 1);
	g_caps_led_due_ms = mono_ms() - 1;
	led_service_pending();
	check("post-release settle applies EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0) &&
	      g_hw_capslock == 0);

	/* SET_LED 0 arriving while key is held: must never be dropped. */
	g_ubuntu_capslock = 1;
	g_hw_capslock = 1;
	send_caps_key(1);
	send_set_led(0);
	check("SET_LED 0 mid-hold deferred, not dropped",
	      recv_led_pair(sv[1], ev) < 0 && g_caps_led_pending == 1 &&
	      g_capslock_key_held == 1);
	send_caps_key(0);
	g_caps_led_due_ms = mono_ms() - 1;
	led_service_pending();
	check("mid-hold SET_LED 0 applied after release",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0) &&
	      g_hw_capslock == 0);

	/* Rapid 10x sequence: ON arrives mid-hold, OFF arrives after release. */
	{
		int state = 0;
		int i, ok = 1;

		for (i = 0; i < 10; i++) {
			int desired = !state;

			send_caps_key(1);
			if (desired) {
				send_set_led(1);
				if (recv_led_pair(sv[1], ev) >= 0)
					ok = 0;
				send_caps_key(0);
			} else {
				send_caps_key(0);
				send_set_led(0);
				if (recv_led_pair(sv[1], ev) >= 0)
					ok = 0;
			}
			g_caps_led_due_ms = mono_ms() - 1;
			led_service_pending();
			if (recv_led_pair(sv[1], ev) != 0 ||
			    !ev_is_led(ev, desired))
				ok = 0;
			if (g_hw_capslock != desired ||
			    g_ubuntu_capslock != desired)
				ok = 0;
			state = desired;
		}
		check("rapid 10x toggle: no mid-hold writes, final LED == XKB",
		      ok && state == 0 && g_hw_capslock == 0 &&
		      g_caps_led_pending == 0);
	}

	/* Latest authoritative state wins when multiple SET_LED queue mid-hold. */
	send_caps_key(1);
	send_set_led(1);
	send_set_led(0);
	check("queued burst mid-hold writes nothing",
	      recv_led_pair(sv[1], ev) < 0);
	send_caps_key(0);
	g_caps_led_due_ms = mono_ms() - 1;
	led_service_pending();
	check("queued burst applies only latest state (0)",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0) &&
	      g_hw_capslock == 0);

	/* slot_release cancels deferred state and key-held flag. */
	send_caps_key(1);
	send_set_led(1);
	slot_release(U2604_KBD_SLOT_KBD, "unit deferred release");
	check("slot_release clears held/pending timer state",
	      g_capslock_key_held == 0 && g_caps_led_pending == 0 &&
	      g_caps_led_due_ms == -1);
	close(sv[1]);
	setup_fake_slot(sv, 1);

	/* ---------- 10. Nanosic physical LED path + strict guard ---------- */
	/*
	 * Fake /sys/class/input/event8/device/id/{vendor,product,bustype}
	 * (0006:15d9:00a3 = Xiaomi Nanosic virtual HID keyboard) and a fake
	 * /dev/nanodev0 regular file to capture the exact 66-byte I2C frame.
	 */
	memset(exp_off, 0, sizeof(exp_off));
	exp_off[0] = 0x32; exp_off[1] = 0x00; exp_off[2] = 0x4E;
	exp_off[3] = 0x31; exp_off[4] = 0x80; exp_off[5] = 0x38;
	exp_off[6] = 0x2E; exp_off[7] = 0x01; exp_off[8] = 0xFC;
	exp_off[9] = 0x62;
	memcpy(exp_on, exp_off, sizeof(exp_on));
	exp_on[8] = 0xFD;
	exp_on[9] = 0x63;

	snprintf(inroot, sizeof(inroot), "%s/input", root);
	snprintf(inevdir, sizeof(inevdir), "%s/event8", inroot);
	snprintf(evdev_dir, sizeof(evdev_dir), "%s/device", inevdir);
	snprintf(id_dir, sizeof(id_dir), "%s/id", evdev_dir);
	snprintf(vpath, sizeof(vpath), "%s/vendor", id_dir);
	snprintf(ppath, sizeof(ppath), "%s/product", id_dir);
	snprintf(bpath, sizeof(bpath), "%s/bustype", id_dir);
	snprintf(nanopath, sizeof(nanopath), "%s/nanodev0", root);
	mkdir(inroot, 0755);
	mkdir(inevdir, 0755);
	mkdir(evdev_dir, 0755);
	mkdir(id_dir, 0755);
	write_text(vpath, "15d9\n");
	write_text(ppath, "00a3\n");
	write_text(bpath, "0006\n");
	write_text(nanopath, "SENTINEL\n");
	setenv("U2604_INPUT_SYSFS_ROOT", inroot, 1);
	setenv("U2604_NANODEV_PATH", nanopath, 1);

	check("nanosic guard accepts Xiaomi virtual HID 0006:15d9:00a3",
	      led_nanosic_is_supported() == 1);
	g_hw_capslock = -1;
	check("nanosic apply ON returns 0",
	      led_apply_capslock(1, "nano on") == 0);
	check("nanosic apply ON still writes EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	memset(nano, 0, sizeof(nano));
	check("nanosic ON wrote exact 66-byte packet (2e 01 fd 63)",
	      read_text(nanopath, (char *)nano, sizeof(nano)) == 0 &&
	      memcmp(nano, exp_on, sizeof(exp_on)) == 0);
	check("nanosic apply OFF returns 0",
	      led_apply_capslock(0, "nano off") == 0);
	check("nanosic apply OFF still writes EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	memset(nano, 0, sizeof(nano));
	check("nanosic OFF wrote exact 66-byte packet (2e 01 fc 62)",
	      read_text(nanopath, (char *)nano, sizeof(nano)) == 0 &&
	      memcmp(nano, exp_off, sizeof(exp_off)) == 0);

	/* Guard: a normal USB/BT keyboard (vendor 046d) gets EV_LED only. */
	write_text(vpath, "046d\n");
	check("nanosic guard rejects non-Nanosic vendor 046d",
	      led_nanosic_is_supported() == 0);
	check("non-Nanosic apply ON succeeds via EV_LED",
	      led_apply_capslock(1, "usb on") == 0);
	check("non-Nanosic apply ON wrote EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	memset(nano, 0, sizeof(nano));
	check("non-Nanosic apply ON did NOT touch nanodev0",
	      read_text(nanopath, (char *)nano, sizeof(nano)) == 0 &&
	      memcmp(nano, exp_off, sizeof(exp_off)) == 0);
	write_text(vpath, "15d9\n");

	/* Guard: even a spoofed name cannot pass a non-Nanosic HID id. */
	snprintf(g_slots[U2604_KBD_SLOT_KBD].name,
		 sizeof(g_slots[U2604_KBD_SLOT_KBD].name), "%s",
		 "USB Keyboard");
	check("nanosic guard rejects non-Xiaomi device name",
	      led_nanosic_is_supported() == 0);
	check("non-Xiaomi apply OFF succeeds via EV_LED",
	      led_apply_capslock(0, "usb off") == 0);
	check("non-Xiaomi apply OFF wrote EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	memset(nano, 0, sizeof(nano));
	check("non-Xiaomi apply OFF did NOT touch nanodev0",
	      read_text(nanopath, (char *)nano, sizeof(nano)) == 0 &&
	      memcmp(nano, exp_off, sizeof(exp_off)) == 0);
	snprintf(g_slots[U2604_KBD_SLOT_KBD].name,
		 sizeof(g_slots[U2604_KBD_SLOT_KBD].name), "%s",
		 U2604_KBD_DEV_KBD);

	/* Guard: wrong bustype (e.g. USB 0003) is rejected too. */
	write_text(bpath, "0003\n");
	check("nanosic guard rejects non-virtual bustype 0003",
	      led_nanosic_is_supported() == 0);
	write_text(bpath, "0006\n");

	/* sysfs fallback (O_RDONLY grab) still sends the Nanosic frame. */
	g_slots[U2604_KBD_SLOT_KBD].writable = 0;
	g_hw_capslock = -1;
	check("nanosic sysfs-fallback apply ON returns 0",
	      led_apply_capslock(1, "nano fallback") == 0);
	check("nanosic sysfs-fallback writes no evdev LED",
	      recv_led_pair(sv[1], ev) < 0);
	check("nanosic sysfs-fallback sets brightness=1",
	      read_text(brightpath, tmp, sizeof(tmp)) == 0 &&
	      atoi(tmp) == 1);
	memset(nano, 0, sizeof(nano));
	check("nanosic sysfs-fallback wrote ON packet to nanodev0",
	      read_text(nanopath, (char *)nano, sizeof(nano)) == 0 &&
	      memcmp(nano, exp_on, sizeof(exp_on)) == 0);
	g_slots[U2604_KBD_SLOT_KBD].writable = 1;

	/* Ungrab clear sends EV_LED=0 and the Nanosic OFF frame. */
	check("g_hw_capslock=1 before nanosic clear", g_hw_capslock == 1);
	led_clear_on_release(U2604_KBD_SLOT_KBD, "nano ungrab");
	check("nanosic clear writes EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	memset(nano, 0, sizeof(nano));
	check("nanosic clear wrote OFF packet to nanodev0",
	      read_text(nanopath, (char *)nano, sizeof(nano)) == 0 &&
	      memcmp(nano, exp_off, sizeof(exp_off)) == 0);
	check("nanosic clear sets g_hw_capslock=0", g_hw_capslock == 0);

	/* Guard: if the Nanosic write fails, apply reports failure. */
	g_hw_capslock = 0;
	setenv("U2604_NANODEV_PATH", "/nonexistent/u2604-nanodev0", 1);
	check("nanosic write failure makes apply return -1",
	      led_apply_capslock(1, "nano fail") < 0);
	check("nanosic write failure still wrote EV_LED=1",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 1));
	check("nanosic write failure leaves g_hw_capslock unchanged",
	      g_hw_capslock == 0);
	setenv("U2604_NANODEV_PATH", nanopath, 1);
	/* Re-sync software/hardware state to OFF. */
	g_hw_capslock = -1;
	check("nanosic re-sync OFF returns 0",
	      led_apply_capslock(0, "nano resync") == 0);
	check("nanosic re-sync OFF wrote EV_LED=0",
	      recv_led_pair(sv[1], ev) == 0 && ev_is_led(ev, 0));
	unsetenv("U2604_INPUT_SYSFS_ROOT");
	unsetenv("U2604_NANODEV_PATH");

	/* ---------- 9. T34 zero-idle policy preserved ---------- */
	check("T34: no client + no ctl -> poll(-1)",
	      compute_poll_timeout(0, 0, 1, 0, -1, 1, 0) == -1);
	check("T34: client fullscreen still 100 ms",
	      compute_poll_timeout(1, 0, 1, 1234, 0, 0, 0) == 100);
	check("T34: client screen off still 1000 ms",
	      compute_poll_timeout(1, 0, 0, 1234, 0, 0, 0) == 1000);
	check("T34: no client + ctl open still 1000 ms",
	      compute_poll_timeout(0, 1, 1, 0, -1, 1, 0) == 1000);

	close(sv[0]);
	close(sv[1]);
	unlink(namepath);
	unlink(brightpath);
	rmdir(devdir);
	rmdir(leddir);
	rmdir(root);

	printf("== kbd Caps Lock LED: pass=%d fail=%d ==\n", pass, fail);
	return fail ? 1 : 0;
}

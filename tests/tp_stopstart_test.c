/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * Offline unit tests for the stop -> start phantom-finger fix.
 *
 * Covers:
 *   1. Neutral-state predicates (key bitmap / MT slot ids) used by both the
 *      host grabd grab gate and the container bridge attach gate.
 *   2. Bounded idle-wait decision: defer while busy, proceed immediately when
 *      neutral, and NEVER hang (timeout fallback).
 *   3. Pre-grab / pre-attach evdev drain on a real pipe fd: a queued mid-touch
 *      frame is consumed completely before the fd is handed to libinput, so a
 *      clean 1-finger tap after the drain cannot see a phantom finger.
 *   4. Simulated stop -> start sequences:
 *        - clean start (idle device)            -> grab/attach immediately
 *        - finger down at grab, lifts later     -> defer, then grab neutral
 *        - finger never lifts (stuck/hardware)  -> bounded timeout, no hang
 *        - mid-touch press frame queued on fd   -> drained to zero
 *   5. Compiled-in grab timeout sanity + header/source contracts.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdint.h>
#include <fcntl.h>

#include "u2604_tp_proto.h"
#include "u2604_tp_mt.h"

/* Include the host daemon source to test its real helpers/constants. */
#define main u2604_touchpad_daemon_main
#include "../host/ksu-module/u2604_mali_host/persist/u2604-touchpad-grabd.c"
#undef main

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

static void set_key(unsigned long *keys, int code)
{
	keys[code / (8 * (int)sizeof(long))] |=
		1UL << (code % (8 * (int)sizeof(long)));
}

static void test_predicates(void)
{
	unsigned long keys[(KEY_MAX / (8 * sizeof(long))) + 2];
	int ids[8];
	int i;

	printf("== 1. neutral-state predicates ==\n");
	memset(keys, 0, sizeof(keys));
	check("idle key bitmap is not busy", u2604_tp_keys_busy(keys) == 0);
	set_key(keys, KEY_A);
	check("unrelated key (KEY_A) is not a touch/button", u2604_tp_keys_busy(keys) == 0);

#define KEY_CASE(code, label) do { \
	memset(keys, 0, sizeof(keys)); \
	set_key(keys, code); \
	check(label, u2604_tp_keys_busy(keys) == 1); \
} while (0)
	KEY_CASE(BTN_TOUCH, "BTN_TOUCH held -> busy");
	KEY_CASE(BTN_TOOL_FINGER, "BTN_TOOL_FINGER held -> busy");
	KEY_CASE(BTN_TOOL_DOUBLETAP, "BTN_TOOL_DOUBLETAP held -> busy");
	KEY_CASE(BTN_TOOL_TRIPLETAP, "BTN_TOOL_TRIPLETAP held -> busy");
	KEY_CASE(BTN_TOOL_QUADTAP, "BTN_TOOL_QUADTAP held -> busy");
	KEY_CASE(BTN_LEFT, "clickpad BTN_LEFT held -> busy");
#undef KEY_CASE

	for (i = 0; i < 8; i++)
		ids[i] = -1;
	check("all slots released (ids=-1) -> not busy",
	      u2604_tp_slots_busy(ids, 8) == 0);
	ids[0] = 42;
	check("slot 0 active (id=42) -> busy", u2604_tp_slots_busy(ids, 8) == 1);
	ids[0] = -1;
	ids[7] = 0;
	check("high slot active (id=0 is a valid id) -> busy",
	      u2604_tp_slots_busy(ids, 8) == 1);
	check("negative fd -> unknown/busy error flag",
	      u2604_tp_mt_busy_ioctl(-1, 8) == U2604_TP_BUSY_ERR);
}

static void test_wait_decision(void)
{
	printf("== 2. bounded idle-wait decision ==\n");
	check("neutral -> proceed immediately (0)",
	      u2604_tp_busy_wait_decision(0, 0, GRAB_IDLE_TIMEOUT_MS) == 0);
	check("neutral after 250ms wait -> proceed (0)",
	      u2604_tp_busy_wait_decision(0, 250, GRAB_IDLE_TIMEOUT_MS) == 0);
	check("busy, waited 0ms -> keep waiting (1)",
	      u2604_tp_busy_wait_decision(U2604_TP_BUSY_KEY, 0,
					  GRAB_IDLE_TIMEOUT_MS) == 1);
	check("busy, waited 299ms -> keep waiting (1)",
	      u2604_tp_busy_wait_decision(U2604_TP_BUSY_SLOT, 299,
					  GRAB_IDLE_TIMEOUT_MS) == 1);
	check("busy, waited == timeout -> proceed (2, bounded fallback)",
	      u2604_tp_busy_wait_decision(U2604_TP_BUSY_KEY, GRAB_IDLE_TIMEOUT_MS,
					  GRAB_IDLE_TIMEOUT_MS) == 2);
	check("busy, waited > timeout -> proceed (2)",
	      u2604_tp_busy_wait_decision(U2604_TP_BUSY_KEY,
					  GRAB_IDLE_TIMEOUT_MS + 500,
					  GRAB_IDLE_TIMEOUT_MS) == 2);
	check("zero timeout -> never waits forever (2)",
	      u2604_tp_busy_wait_decision(U2604_TP_BUSY_KEY, 0, 0) == 2);
	check("ioctl error state is treated as busy (never spam-grabs)",
	      u2604_tp_busy_wait_decision(U2604_TP_BUSY_ERR, 100,
					  GRAB_IDLE_TIMEOUT_MS) == 1);
	check("grab idle timeout is bounded (<= 1s)",
	      GRAB_IDLE_TIMEOUT_MS > 0 && GRAB_IDLE_TIMEOUT_MS <= 1000);
}

static void push_ev(int fd, int type, int code, int value)
{
	struct input_event e;

	memset(&e, 0, sizeof(e));
	e.type = (uint16_t)type;
	e.code = (uint16_t)code;
	e.value = value;
	if (write(fd, &e, sizeof(e)) != (ssize_t)sizeof(e))
		perror("write pipe");
}

static void test_drain_evdev_fd(void)
{
	int p[2], n, left;
	struct input_event e;

	printf("== 3. pre-grab / pre-attach evdev drain (pipe) ==\n");
	if (pipe(p) < 0) {
		perror("pipe");
		fail++;
		return;
	}
	/* The production fds are O_NONBLOCK (evdev open flags). */
	(void)fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL, 0) | O_NONBLOCK);
	n = tp_drain_evdev_fd(p[0]);
	check("empty fd drains 0 events", n == 0);

	/* A complete in-flight 1-finger press frame, as grabd would queue it
	 * between open() and SCM_RIGHTS. */
	push_ev(p[1], EV_ABS, ABS_MT_SLOT, 0);
	push_ev(p[1], EV_ABS, ABS_MT_TRACKING_ID, 42);
	push_ev(p[1], EV_ABS, ABS_MT_POSITION_X, 1800);
	push_ev(p[1], EV_ABS, ABS_MT_POSITION_Y, 1000);
	push_ev(p[1], EV_KEY, BTN_TOUCH, 1);
	push_ev(p[1], EV_KEY, BTN_TOOL_FINGER, 1);
	push_ev(p[1], EV_SYN, SYN_REPORT, 0);
	n = tp_drain_evdev_fd(p[0]);
	check("queued mid-touch press frame fully drained (7 events)", n == 7);

	/* Nothing left for libinput's post-snapshot read. */
	left = 0;
	while (read(p[0], &e, sizeof(e)) == (ssize_t)sizeof(e))
		left++;
	check("drain left 0 stale events for libevdev", left == 0);

	/* Over-long backlog is consumed in bounded passes (32 per read). */
	for (n = 0; n < 100; n++)
		push_ev(p[1], EV_ABS, ABS_MT_SLOT, n & 7);
	check("100-event backlog drained completely",
	      tp_drain_evdev_fd(p[0]) == 100);
	left = 0;
	while (read(p[0], &e, sizeof(e)) == (ssize_t)sizeof(e))
		left++;
	check("over-long backlog leaves 0 events", left == 0);
	close(p[0]);
	close(p[1]);
}

static void test_stop_start_sequences(void)
{
	unsigned long keys[(KEY_MAX / (8 * sizeof(long))) + 2];
	int ids[8], i;
	int64_t waited;
	int busy, decision;
	int steps;

	printf("== 4. simulated stop -> start grab/attach gate ==\n");
	for (i = 0; i < 8; i++)
		ids[i] = -1;

	/* 4a. clean start: device idle at first tick. */
	memset(keys, 0, sizeof(keys));
	busy = (u2604_tp_keys_busy(keys) ? U2604_TP_BUSY_KEY : 0) |
	       (u2604_tp_slots_busy(ids, 8) ? U2604_TP_BUSY_SLOT : 0);
	check("clean stop->start: neutral sample -> grab/attach at t=0",
	      u2604_tp_busy_wait_decision(busy, 0, GRAB_IDLE_TIMEOUT_MS) == 0);

	/* 4b. finger down at grab (user clicked Start / switched to Anland),
	 * lifts 40 ms later -> gate defers, then attaches neutral. */
	memset(keys, 0, sizeof(keys));
	set_key(keys, BTN_TOUCH);
	set_key(keys, BTN_TOOL_FINGER);
	ids[0] = 42;
	waited = 0;
	steps = 0;
	for (;;) {
		busy = (u2604_tp_keys_busy(keys) ? U2604_TP_BUSY_KEY : 0) |
		       (u2604_tp_slots_busy(ids, 8) ? U2604_TP_BUSY_SLOT : 0);
		decision = u2604_tp_busy_wait_decision(busy, waited,
						       GRAB_IDLE_TIMEOUT_MS);
		if (decision != 1)
			break;
		steps++;
		waited += 20;
		if (waited >= 40) {
			/* finger lifted: kernel clears keys + slot */
			memset(keys, 0, sizeof(keys));
			for (i = 0; i < 8; i++)
				ids[i] = -1;
		}
		if (steps > 50)
			break;
	}
	check("mid-touch grab deferred while finger down",
	      steps >= 2 && steps <= 4);
	check("grab proceeds neutral once finger lifted (decision 0)",
	      decision == 0 && busy == 0);

	/* 4c. finger/button never released (broken driver): bounded timeout. */
	memset(keys, 0, sizeof(keys));
	set_key(keys, BTN_TOUCH);
	ids[0] = 77;
	waited = 0;
	decision = 1;
	for (steps = 0; decision == 1 && steps < 1000; steps++) {
		busy = (u2604_tp_keys_busy(keys) ? U2604_TP_BUSY_KEY : 0) |
		       (u2604_tp_slots_busy(ids, 8) ? U2604_TP_BUSY_SLOT : 0);
		decision = u2604_tp_busy_wait_decision(busy, waited,
						       GRAB_IDLE_TIMEOUT_MS);
		waited += 10;
	}
	check("stuck busy device falls back after bounded timeout (no hang)",
	      decision == 2 && waited <= GRAB_IDLE_TIMEOUT_MS + 20);

	/* 4d. bridge attach gate: a finger that is already up when the fd is
	 * handed over leaves a neutral snapshot -> next 1-finger tap is left. */
	memset(keys, 0, sizeof(keys));
	for (i = 0; i < 8; i++)
		ids[i] = -1;
	busy = (u2604_tp_keys_busy(keys) ? U2604_TP_BUSY_KEY : 0) |
	       (u2604_tp_slots_busy(ids, 8) ? U2604_TP_BUSY_SLOT : 0);
	check("bridge attach snapshot neutral -> no seeded fake finger",
	      busy == 0 && u2604_tp_busy_wait_decision(busy, 0, 300) == 0);
}

int main(void)
{
	printf("== stop->start phantom-finger unit tests ==\n");
	test_predicates();
	test_wait_decision();
	test_drain_evdev_fd();
	test_stop_start_sequences();
	printf("== summary: pass=%d fail=%d ==\n", pass, fail);
	return fail ? 1 : 0;
}

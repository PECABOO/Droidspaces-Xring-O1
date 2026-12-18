/*
 * u2604_tp_proto.h - shared protocol definitions for the u2604 magnetic-keyboard
 * touchpad bridge (Android host daemon <-> ubuntu2604 container service <-> mutter).
 *
 * Stage 1 of the u2604 touchpad grab work.
 *
 * Two wire formats live here:
 *
 *  1. Host <-> container control channel, AF_UNIX SOCK_SEQPACKET on
 *     /data/local/tmp/mb-sock-ubuntu2604/touchpad.sock
 *        (bind-mounted into the container as /opt/mb-sock/touchpad.sock)
 *     One fixed-size `struct u2604_grab_msg` per datagram. GRAB additionally
 *     carries exactly one file descriptor (the open, EVIOCGRAB'd evdev fd)
 *     via SCM_RIGHTS.
 *
 *     Stage 3-finger (B-PC) adds a best-effort raw MT frame stream on the
 *     same SEQPACKET socket: `struct u2604_tp_frame` datagrams (type
 *     U2604_GRAB_MSG_TP_FRAME) carrying the MT-slot centroid and its per-frame
 *     raw delta. It is strictly additive: an old bridge ignores unknown
 *     message types, and an old host simply sends no frames so the bridge
 *     falls back to libinput gestures. The mutter-side wire format
 *     (`struct u2604_tp_event`) is NOT changed, so zero mutter rebuild is
 *     required.
 *
 *  2. Container -> mutter event channel, AF_UNIX SOCK_STREAM on
 *     /run/u2604-touchpad-mutter.sock
 *     Fixed-size `struct u2604_tp_event` records, no framing header.
 */

#ifndef U2604_TP_PROTO_H
#define U2604_TP_PROTO_H

#include <stdint.h>

/* ------------------------------------------------------------------ */
/* Paths                                                               */
/* ------------------------------------------------------------------ */

/* Container-side paths. */
#define U2604_TP_MUTTER_SOCK  "/run/u2604-touchpad-mutter.sock"
#define U2604_TP_HOST_SOCK    "/opt/mb-sock/touchpad.sock"
#define U2604_TP_CTL_SOCK     "/opt/mb-sock/touchpad-ctl.sock"

/* Host-side equivalents (same directory, bind-mounted). */
#define U2604_TP_HOST_SOCK_HOST "/data/local/tmp/mb-sock-ubuntu2604/touchpad.sock"
#define U2604_TP_CTL_SOCK_HOST  "/data/local/tmp/mb-sock-ubuntu2604/touchpad-ctl.sock"
#define U2604_TP_SOCK_DIR_HOST  "/data/local/tmp/mb-sock-ubuntu2604"

/* Device we are allowed to grab. Never a touchscreen. */
#define U2604_TP_DEV_NAME     "Xiaomi Touch"

/* ------------------------------------------------------------------ */
/* 1. Host <-> container control messages                              */
/* ------------------------------------------------------------------ */

#define U2604_GRAB_MSG_GRAB   1u  /* + 1 fd via SCM_RIGHTS */
#define U2604_GRAB_MSG_UNGRAB 2u  /* no fd */
#define U2604_GRAB_MSG_TP_FRAME 3u /* raw MT centroid frame, no fd */

struct u2604_grab_msg {
	uint32_t type;              /* U2604_GRAB_MSG_* */
	uint32_t major;             /* st_rdev major of the evdev node */
	uint32_t minor;             /* st_rdev minor of the evdev node */
	char     dev_path[64];      /* e.g. "/dev/input/event10" (host view) */
	char     dev_name[64];      /* e.g. "Xiaomi Touch" */
};

/*
 * Raw MT gesture frame (host -> container, SOCK_SEQPACKET datagram).
 *
 * The host daemon drains the EVIOCGRAB'd evdev fd on every poll wakeup and
 * emits one frame per SYN_REPORT whenever a touch sequence is active. All
 * coordinates are in the kernel's raw ABS_MT_POSITION_X/Y units. The host
 * parser tracks ABS_MT_SLOT / ABS_MT_TRACKING_ID, computes the centroid of
 * all active slots (never slot 0 alone), and resets the baseline (dx=dy=0,
 * flags U2604_TP_FRAME_COUNT_CHANGED) whenever the active finger count or
 * slot assignment changes. That makes staggered 2->3 finger landing and
 * staggered lift-off jump-free at the source.
 */
#define U2604_TP_FRAME_COUNT_CHANGED 0x1u
#define U2604_TP_FRAME_SYN_DROPPED   0x2u
#define U2604_TP_FRAME_LIFT_TAIL     0x4u /* fingers dropped below 3 after a 3+ sequence */

/* Xiaomi Touch kernel ABS_MT_POSITION_X/Y range (33x37 units/mm). */
#define U2604_TP_RAW_DEFAULT_MAX_X 3683
#define U2604_TP_RAW_DEFAULT_MAX_Y 2175

struct u2604_tp_frame {
	uint32_t type;        /* U2604_GRAB_MSG_TP_FRAME */
	uint32_t fingers;     /* number of active MT slots */
	uint32_t seq;         /* monotonic frame sequence (debug/ordering) */
	uint32_t flags;       /* U2604_TP_FRAME_* */
	uint64_t time_us;     /* evdev event timestamp (CLOCK_MONOTONIC, us) */
	double   centroid_x;  /* raw centroid X, valid when fingers > 0 */
	double   centroid_y;  /* raw centroid Y, valid when fingers > 0 */
	double   dx;          /* raw centroid delta since previous same-count frame */
	double   dy;
};

union u2604_host_packet {
	struct u2604_grab_msg grab;
	struct u2604_tp_frame frame;
};

/* ------------------------------------------------------------------ */
/* 2. Container -> mutter events                                       */
/* ------------------------------------------------------------------ */

#define U2604_TP_MAGIC 0x55545031u /* "UTP1" */

enum u2604_tp_ev_type {
	TP_EV_MOTION        = 1, /* dx, dy, dx_unaccel, dy_unaccel */
	TP_EV_BUTTON        = 2, /* code (linux BTN_*), value (1=down, 0=up) */
	TP_EV_SCROLL_FINGER = 3, /* dx, dy, flags (bit0=horiz_finish, bit1=vert_finish) */
	TP_EV_SWIPE         = 4, /* phase (0=BEGIN,1=UPDATE,2=END,3=CANCEL), fingers, dx, dy, dx_unaccel, dy_unaccel */
	TP_EV_PINCH         = 5, /* phase, fingers, dx, dy, dx_unaccel, dy_unaccel, scale, angle_delta */
	TP_EV_HOLD          = 6, /* phase (0=BEGIN,2=END,3=CANCEL), fingers */
	TP_EV_RELEASE_ALL   = 7, /* release any active buttons / cancel in-flight gestures */
};

/* TP_EV_SWIPE / TP_EV_PINCH / TP_EV_HOLD phase values carried in ->code. */
enum u2604_tp_phase {
	TP_PHASE_BEGIN  = 0,
	TP_PHASE_UPDATE = 1,
	TP_PHASE_END    = 2,
	TP_PHASE_CANCEL = 3,
};

/* TP_EV_SCROLL_FINGER flags carried in ->value. */
#define U2604_TP_SCROLL_HORIZ_FINISH 0x1u
#define U2604_TP_SCROLL_VERT_FINISH  0x2u

struct u2604_tp_event {
	uint32_t magic;       /* U2604_TP_MAGIC */
	uint32_t type;        /* enum u2604_tp_ev_type */
	uint64_t time_us;     /* libinput event timestamp, microseconds */
	uint32_t code;        /* button code or gesture phase */
	uint32_t value;       /* button state (0/1) or finger_count or scroll finish bitmask */
	double   dx;
	double   dy;
	double   dx_unaccel;
	double   dy_unaccel;
	double   scale;
	double   angle_delta;
};

#endif /* U2604_TP_PROTO_H */

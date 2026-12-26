/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_kbd_state.h - the key state machine, isolated from sockets and fds.
 *
 * This is the part that can silently break a keyboard: which code a press
 * produces, which code its release must undo, what happens when Fn changes
 * layer between the two edges, and what RELEASE_ALL has to clean up. Keeping it
 * in a header with no I/O lets u2604-kbd-selftest link and exercise *the same
 * code* the shipping bridge runs, so a green test is evidence about production
 * behaviour rather than about a re-implementation.
 *
 * The caller supplies two sinks:
 *   ubuntu_sink(code, value)  deliver a key edge to mutter
 *   hyperos_sink(code, value) deliver a key edge to the host's uinput device
 *
 * Invariants this file is responsible for (all asserted by the self-test):
 *   1. Every press has exactly one matching release, on the same sink with the
 *      same code. No key can be left down on either side.
 *   2. The press decision is remembered per *input* code, so a release reuses
 *      it instead of re-deciding. Since T15 the codes are identity, but the
 *      route is not, and a route must never change under a held key.
 *   3. If Fn is released before the F key, the release arrives carrying the
 *      other layer's code; the press record of the *peer* physical key is
 *      adopted so the release still lands on the key that was pressed.
 *   4. A release for a key that was never pressed emits nothing at all. A
 *      fabricated release would decrement a per-seat count belonging to a
 *      genuinely held key and is exactly how a stuck modifier happens.
 *   5. Autorepeat neither double-presses nor re-fires a HyperOS tap.
 */

#ifndef U2604_KBD_STATE_H
#define U2604_KBD_STATE_H

#include <stdint.h>
#include <string.h>

#include "u2604_kbd_remap.h"

typedef void (*u2604_kbd_sink_fn) (void *user, uint16_t code, uint32_t value);

/* "no slot" - used when a caller feeds a key without device attribution. */
#define U2604_KBD_SLOT_NONE 0xFFu

typedef struct {
	uint8_t  active;
	uint16_t out_code;
	uint8_t  route;
	uint8_t  slot;       /* which grabbed device produced the press */
} u2604_kbd_press_rec;

typedef struct {
	/* What mutter currently believes is held, by the code we SENT. */
	uint8_t sent_down[KEY_CNT];
	/* What HyperOS currently believes is held, by the code we SENT. */
	uint8_t hyperos_down[KEY_CNT];
	/* Press-edge decision per input code, so a release can reuse it. */
	u2604_kbd_press_rec press[KEY_CNT];

	u2604_kbd_sink_fn ubuntu_sink;
	u2604_kbd_sink_fn hyperos_sink;
	void *user;

	/* Statistics (also asserted by the self-test). */
	unsigned long n_ubuntu_edges;
	unsigned long n_hyperos_taps;
	unsigned long n_release_all;
	unsigned long n_unmapped_presses;
	unsigned long n_counterpart_adopts;
	unsigned long n_ignored_autorepeat;
	unsigned long n_duplicate_presses;
} u2604_kbd_state;

static inline void
u2604_kbd_state_init (u2604_kbd_state     *st,
                      u2604_kbd_sink_fn   ubuntu_sink,
                      u2604_kbd_sink_fn   hyperos_sink,
                      void               *user)
{
	memset (st, 0, sizeof (*st));
	st->ubuntu_sink = ubuntu_sink;
	st->hyperos_sink = hyperos_sink;
	st->user = user;
}

static inline void
u2604_kbd_state_release_ubuntu (u2604_kbd_state *st, const char *why)
{
	uint32_t code;

	(void) why;

	for (code = 0; code < KEY_CNT; code++)
		{
			if (!st->sent_down[code])
				continue;
			st->sent_down[code] = 0;
			if (st->ubuntu_sink)
				st->ubuntu_sink (st->user, (uint16_t) code, 0);
			st->n_ubuntu_edges++;
		}

	/* Always signal the release-all record, even when nothing was held, so
	 * mutter also cancels any autorepeat it is running for this channel. */
	if (st->ubuntu_sink)
		st->ubuntu_sink (st->user, 0xFFFFu, 0);   /* sentinel: RELEASE_ALL */
	st->n_release_all++;
}

static inline void
u2604_kbd_state_release_hyperos (u2604_kbd_state *st)
{
	uint32_t code;

	for (code = 0; code < KEY_CNT; code++)
		{
			if (!st->hyperos_down[code])
				continue;
			st->hyperos_down[code] = 0;
			if (st->hyperos_sink)
				st->hyperos_sink (st->user, (uint16_t) code, 0);
		}
}

static inline void
u2604_kbd_state_release_all (u2604_kbd_state *st, const char *why)
{
	u2604_kbd_state_release_hyperos (st);
	u2604_kbd_state_release_ubuntu (st, why);
	memset (st->press, 0, sizeof (st->press));
}

/*
 * Is `out_code` on `route` still claimed by a live press record other than
 * `except_in`? Used by the single-slot teardown to decide whether a code may
 * really be released.
 */
static inline int
u2604_kbd_out_code_claimed (const u2604_kbd_state *st,
                            uint16_t out_code,
                            uint8_t  route,
                            uint32_t except_in)
{
 uint32_t i;

	for (i = 0; i < KEY_CNT; i++)
		{
			if (i == except_in || !st->press[i].active)
				continue;
			if (st->press[i].out_code == out_code &&
			    st->press[i].route == route)
				return 1;
		}
	return 0;
}

/*
 * Release everything a single grabbed device is holding.
 *
 * Called when one HID collection detaches (or its fd is revoked) while the other
 * stays grabbed. Without it, a key whose press arrived from the departing
 * collection would stay held in mutter for as long as the *other* collection
 * kept the grab alive - which, for a modifier, is indistinguishable from a stuck
 * keyboard. A code the surviving collection is also holding is left alone.
 *
 * Known and accepted limitation: the two collections are one logical keyboard,
 * so a code held down on *both* at once is tracked once (the second press is
 * swallowed by the duplicate-press guard). Tearing down the collection that owns
 * the record therefore releases it even though the other still holds it. That is
 * the same outcome as RELEASE_ALL and strictly better than leaving it stuck; the
 * firmware does not report the same code from both collections in practice.
 */
static inline void
u2604_kbd_state_release_slot (u2604_kbd_state *st, uint8_t slot, const char *why)
{
	uint32_t in_code;

	(void) why;

	if (slot == U2604_KBD_SLOT_NONE)
		return;

	for (in_code = 0; in_code < KEY_CNT; in_code++)
		{
			u2604_kbd_press_rec *p = &st->press[in_code];
			uint16_t out;
			uint8_t route;

			if (!p->active || p->slot != slot)
				continue;

			out = p->out_code;
			route = p->route;
			p->active = 0;

			/* Still held by the collection that remains: leave it. */
			if (u2604_kbd_out_code_claimed (st, out, route, in_code))
				continue;

			if (route == KBD_ROUTE_HYPEROS)
				{
					if (!st->hyperos_down[out])
						continue;
					st->hyperos_down[out] = 0;
					if (st->hyperos_sink)
						st->hyperos_sink (st->user, out, 0);
				}
			else
				{
					if (out >= KEY_CNT || !st->sent_down[out])
						continue;
					st->sent_down[out] = 0;
					if (st->ubuntu_sink)
						st->ubuntu_sink (st->user, out, 0);
					st->n_ubuntu_edges++;
				}
		}
}

/*
 * Feed one evdev KEY event.
 *
 * `value` is the raw evdev value: 0 release, 1 press, 2 autorepeat.
 * `slot` identifies which grabbed device produced it, so a per-device teardown
 * can release exactly what that device was holding; pass U2604_KBD_SLOT_NONE
 * when the caller does not attribute events (unit tests, single-device use).
 */
static inline void
u2604_kbd_state_feed_slot (u2604_kbd_state *st, uint16_t in_code,
                           uint32_t value, uint8_t slot)
{
	u2604_kbd_result r;
	uint16_t out_code;
	uint8_t route;

	if (in_code >= KEY_CNT)
		return;

	/*
	 * Autorepeat is generated by mutter itself from the initial press (the
	 * keymap decides which keys repeat), so forwarding value==2 would inject
	 * a second press edge and trip the seat's "multiple presses" guard. The
	 * only case worth honouring is a repeat that arrives with no press
	 * record at all - i.e. we joined mid-hold - which is promoted to a press.
	 */
	if (value == 2)
		{
			if (!st->press[in_code].active)
				value = 1;
			else
				{
					st->n_ignored_autorepeat++;
					return;
				}
		}

	if (value == 0)
		{
			/* Release: reuse the press-edge decision. */
			if (st->press[in_code].active)
				{
					out_code = st->press[in_code].out_code;
					route = st->press[in_code].route;
					st->press[in_code].active = 0;
				}
			else
				{
					uint16_t peer;

					/* Fn changed layer between press and release:
					 * adopt the peer physical key's decision. */
					if (u2604_kbd_peer (in_code, &peer) &&
					    peer < KEY_CNT && st->press[peer].active)
						{
							out_code = st->press[peer].out_code;
							route = st->press[peer].route;
							st->press[peer].active = 0;
							st->n_counterpart_adopts++;
						}
					else
						{
							u2604_kbd_remap (in_code, 0, &r);
							out_code = r.out_code;
							route = r.route;
						}
				}

			if (route == KBD_ROUTE_HYPEROS)
				{
					if (st->hyperos_down[out_code])
						{
							st->hyperos_down[out_code] = 0;
							if (st->hyperos_sink)
								st->hyperos_sink (st->user, out_code, 0);
						}
				}
			else
				{
					if (out_code < KEY_CNT && st->sent_down[out_code])
						{
							st->sent_down[out_code] = 0;
							if (st->ubuntu_sink)
								st->ubuntu_sink (st->user, out_code, 0);
							st->n_ubuntu_edges++;
						}
				}
			return;
		}

	/* Press. */
	u2604_kbd_remap (in_code, value, &r);
	out_code = r.out_code;
	route = r.route;
	if (!r.mapped)
		st->n_unmapped_presses++;

	if (route == KBD_ROUTE_HYPEROS)
		{
			/* A HyperOS action is a tap: down now, up on the release edge.
			 * A repeat press of a code already down is swallowed so the
			 * tap count stays honest. */
			if (st->hyperos_down[out_code])
				{
					st->n_duplicate_presses++;
					return;
				}
			st->hyperos_down[out_code] = 1;
			if (st->hyperos_sink)
				st->hyperos_sink (st->user, out_code, 1);
			st->n_hyperos_taps++;
		}
	else
		{
			if (out_code >= KEY_CNT)
				return;
			/* A second press of a code we already hold must not be
			 * forwarded: the seat keeps a per-code press count and
			 * rejects a duplicate down, which would leave the matching
			 * release unmatched. Skipping it keeps the down/up pair
			 * balanced. */
			if (st->sent_down[out_code])
				{
					st->n_duplicate_presses++;
					return;
				}
			st->sent_down[out_code] = 1;
			if (st->ubuntu_sink)
				st->ubuntu_sink (st->user, out_code, 1);
			st->n_ubuntu_edges++;
		}

	/* Only now record the press, so the early returns above cannot leave a
	 * press record claiming a key we never actually sent. */
	st->press[in_code].active = 1;
	st->press[in_code].out_code = out_code;
	st->press[in_code].route = route;
	st->press[in_code].slot = slot;
}

/* Convenience wrapper for callers with no device attribution. */
static inline void
u2604_kbd_state_feed (u2604_kbd_state *st, uint16_t in_code, uint32_t value)
{
	u2604_kbd_state_feed_slot (st, in_code, value, U2604_KBD_SLOT_NONE);
}

#endif /* U2604_KBD_STATE_H */

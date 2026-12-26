/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_kbd_remap.h - the pure, side-effect-free remap decision.
 *
 * Deliberately separated from u2604-kbd-bridge.c so the exact same function can
 * be linked into the self-test binary. If the test passes, the shipping bridge
 * is using the table that was tested - not a copy of it.
 */

#ifndef U2604_KBD_REMAP_H
#define U2604_KBD_REMAP_H

#include <stdint.h>

#include "u2604_kbd_map.h"

typedef struct {
	uint16_t out_code;   /* code to emit */
	uint8_t  route;      /* u2604_kbd_route */
	uint8_t  mapped;     /* 1 = a rule matched, 0 = passthrough */
} u2604_kbd_result;

/*
 * Remap one evdev KEY code.
 *
 * Since T15 both halves of the table are code identity: the firmware already
 * reports the right code for the layer Fn selects, so the only decision left is
 * the *route* (Ubuntu vs HyperOS). `out_code` is therefore the input code for
 * every rule and for the passthrough case alike - which is also why press and
 * release can never disagree about which key they refer to.
 *
 * `value` is the raw evdev value (0 release, 1 press, 2 autorepeat). It does not
 * change the decision - both edges of a key must map identically or the release
 * would land on a different key and stick - but the caller needs it to decide
 * whether a HyperOS tap should fire, so it is passed through here for clarity
 * and for the test to assert edge-independence.
 */
static inline void
u2604_kbd_remap (uint16_t in_code, uint32_t value, u2604_kbd_result *out)
{
	const u2604_kbd_rule *rule = u2604_kbd_lookup (in_code);

	(void) value;

	out->mapped = rule != NULL;
	if (rule) {
		out->out_code = rule->out_code;
		out->route = rule->route;
	} else {
		out->out_code = in_code;
		out->route = KBD_ROUTE_UBUNTU;
	}
}

#endif /* U2604_KBD_REMAP_H */

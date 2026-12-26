/* SPDX-License-Identifier: LicenseRef-MITNC-1.0 */
/*
 * u2604_kbd_map.h - the ONE authoritative Fn / F-row routing table.
 *
 * Hardware facts (measured on this exact Xiaomi Pad 7 Ultra magnetic keyboard,
 * and unchanged by this revision):
 *
 *   * With Fn NOT held the firmware reports *system shortcut* codes:
 *     KEY_BRIGHTNESSDOWN, KEY_BRIGHTNESSUP, KEY_F20, KEY_SYSRQ, KEY_F24,
 *     KEY_F23, KEY_PREVIOUSSONG, KEY_PLAYPAUSE, KEY_NEXTSONG, KEY_MUTE,
 *     KEY_VOLUMEDOWN, KEY_VOLUMEUP.
 *   * With Fn held it reports plain KEY_F1..KEY_F12.
 *   * The two code sets are disjoint, so the *code itself* identifies the
 *     layer. That keeps the mapping stateless and therefore immune to a
 *     dropped Fn press/release - the failure mode that would otherwise leave
 *     the F-row stuck on the wrong layer.
 *
 * T15: the two layers are INVERTED relative to the original design. Both halves
 * are now pure *code identity*: no rule rewrites a code any more. The only
 * thing a rule decides is where the key goes. That is deliberate, and it is
 * what the user asked for:
 *
 *   A. "bare F-row" - Fn NOT held: the keycap's second legend is the shortcut.
 *        F1  brightness -      KEY_BRIGHTNESSDOWN  -> HyperOS
 *        F2  brightness +      KEY_BRIGHTNESSUP    -> HyperOS
 *        F3  microphone mute   KEY_F20             -> HyperOS
 *        F4  screenshot        KEY_SYSRQ           -> Ubuntu
 *        F5  XiaoAi            KEY_F24             -> HyperOS
 *        F6  do-not-disturb    KEY_F23             -> HyperOS
 *        F7  previous track    KEY_PREVIOUSSONG    -> Ubuntu
 *        F8  play/pause        KEY_PLAYPAUSE       -> Ubuntu
 *        F9  next track        KEY_NEXTSONG        -> Ubuntu
 *        F10 mute              KEY_MUTE            -> Ubuntu
 *        F11 volume -          KEY_VOLUMEDOWN      -> Ubuntu
 *        F12 volume +          KEY_VOLUMEUP        -> Ubuntu
 *
 *   B. "Fn+F-row" - Fn held: the keycap's first legend is the function.
 *        Fn+F1..Fn+F12 report plain KEY_F1..KEY_F12 and are passed through to
 *        Ubuntu untouched, so every F-key function of the container and every
 *        application shortcut bound to F1..F12 behaves exactly as printed.
 *
 * Why exactly those five go back to HyperOS: brightness, microphone mute,
 * XiaoAi and do-not-disturb are not functions of Ubuntu at all - the container
 * has no backend for any of them - so leaving them on the Ubuntu route made the
 * keys look dead. HyperOS owns the panel, the microphone and the Xiaomi
 * framework, so the host daemon re-injects them through its uinput device.
 * F4 is the mirror-image decision: HyperOS's screenshot UI is not what the user
 * wants while working in the container, so the bare screenshot key is routed to
 * Ubuntu (KEY_SYSRQ, the same code GNOME binds to Print).
 *
 * Everything not in either table is forwarded verbatim.
 */

#ifndef U2604_KBD_MAP_H
#define U2604_KBD_MAP_H

#include <linux/input.h>
#include <stdint.h>

/* Where a translated key goes. */
typedef enum {
	/* Send the translated code into Ubuntu (mutter) as a normal key. */
	KBD_ROUTE_UBUNTU = 0,
	/* Do not send to Ubuntu at all; inject the translated code back into
	 * HyperOS through the host daemon's /dev/uinput device. */
	KBD_ROUTE_HYPEROS = 1,
} u2604_kbd_route;

/*
 * The physical key a rule belongs to: the same F-row position appears exactly
 * once in each half, with a different code. Pairing the two halves by this
 * field - rather than by assuming one is the numerical inverse of the other -
 * is what lets a release edge that crosses the Fn boundary land on the key that
 * was actually pressed.
 */
enum {
	U2604_KBD_PHYS_F1 = 0,
	U2604_KBD_PHYS_F2,
	U2604_KBD_PHYS_F3,
	U2604_KBD_PHYS_F4,
	U2604_KBD_PHYS_F5,
	U2604_KBD_PHYS_F6,
	U2604_KBD_PHYS_F7,
	U2604_KBD_PHYS_F8,
	U2604_KBD_PHYS_F9,
	U2604_KBD_PHYS_F10,
	U2604_KBD_PHYS_F11,
	U2604_KBD_PHYS_F12,
	U2604_KBD_N_PHYS
};

typedef struct {
	uint16_t in_code;     /* code the hardware actually reports */
	uint16_t out_code;    /* code we emit (== in_code: this table is identity) */
	uint8_t  route;       /* u2604_kbd_route */
	uint8_t  phys;        /* U2604_KBD_PHYS_F1..F12, pairs the two halves */
	const char *label;    /* for --dump-map / logs / tests */
} u2604_kbd_rule;

/*
 * A. Bare F1..F12 - Fn NOT held. The firmware already reports the shortcut
 *    code, so only the route is decided here. Five keys go back to HyperOS
 *    because the container cannot implement them; the rest stay in Ubuntu.
 */
static const u2604_kbd_rule u2604_kbd_rules_bare[] = {
	{ KEY_BRIGHTNESSDOWN, KEY_BRIGHTNESSDOWN, KBD_ROUTE_HYPEROS, U2604_KBD_PHYS_F1,
	  "bare F1  brightness- (HyperOS)" },
	{ KEY_BRIGHTNESSUP,   KEY_BRIGHTNESSUP,   KBD_ROUTE_HYPEROS, U2604_KBD_PHYS_F2,
	  "bare F2  brightness+ (HyperOS)" },
	{ KEY_F20,            KEY_F20,            KBD_ROUTE_HYPEROS, U2604_KBD_PHYS_F3,
	  "bare F3  mic-mute    (HyperOS)" },
	{ KEY_SYSRQ,          KEY_SYSRQ,          KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F4,
	  "bare F4  screenshot  (Ubuntu)" },
	{ KEY_F24,            KEY_F24,            KBD_ROUTE_HYPEROS, U2604_KBD_PHYS_F5,
	  "bare F5  XiaoAi      (HyperOS)" },
	{ KEY_F23,            KEY_F23,            KBD_ROUTE_HYPEROS, U2604_KBD_PHYS_F6,
	  "bare F6  DND         (HyperOS)" },
	{ KEY_PREVIOUSSONG,   KEY_PREVIOUSSONG,   KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F7,
	  "bare F7  previous    (Ubuntu)" },
	{ KEY_PLAYPAUSE,      KEY_PLAYPAUSE,      KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F8,
	  "bare F8  play/pause  (Ubuntu)" },
	{ KEY_NEXTSONG,       KEY_NEXTSONG,       KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F9,
	  "bare F9  next        (Ubuntu)" },
	{ KEY_MUTE,           KEY_MUTE,           KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F10,
	  "bare F10 mute        (Ubuntu)" },
	{ KEY_VOLUMEDOWN,     KEY_VOLUMEDOWN,     KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F11,
	  "bare F11 volume-     (Ubuntu)" },
	{ KEY_VOLUMEUP,       KEY_VOLUMEUP,       KBD_ROUTE_UBUNTU,  U2604_KBD_PHYS_F12,
	  "bare F12 volume+     (Ubuntu)" },
};

/*
 * B. Fn+F1..F12 - Fn HELD. Plain KEY_F1..KEY_F12, passed straight into Ubuntu.
 *    No rule here is ever routed to HyperOS: with Fn held the key IS the F-key
 *    the user asked for, and intercepting it is exactly the behaviour T15
 *    removed.
 */
static const u2604_kbd_rule u2604_kbd_rules_fn[] = {
	{ KEY_F1,  KEY_F1,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F1,  "Fn+F1  -> F1" },
	{ KEY_F2,  KEY_F2,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F2,  "Fn+F2  -> F2" },
	{ KEY_F3,  KEY_F3,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F3,  "Fn+F3  -> F3" },
	{ KEY_F4,  KEY_F4,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F4,  "Fn+F4  -> F4" },
	{ KEY_F5,  KEY_F5,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F5,  "Fn+F5  -> F5" },
	{ KEY_F6,  KEY_F6,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F6,  "Fn+F6  -> F6" },
	{ KEY_F7,  KEY_F7,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F7,  "Fn+F7  -> F7" },
	{ KEY_F8,  KEY_F8,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F8,  "Fn+F8  -> F8" },
	{ KEY_F9,  KEY_F9,  KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F9,  "Fn+F9  -> F9" },
	{ KEY_F10, KEY_F10, KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F10, "Fn+F10 -> F10" },
	{ KEY_F11, KEY_F11, KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F11, "Fn+F11 -> F11" },
	{ KEY_F12, KEY_F12, KBD_ROUTE_UBUNTU, U2604_KBD_PHYS_F12, "Fn+F12 -> F12" },
};

#define U2604_KBD_N_BARE  (sizeof (u2604_kbd_rules_bare) / sizeof (u2604_kbd_rules_bare[0]))
#define U2604_KBD_N_FN    (sizeof (u2604_kbd_rules_fn) / sizeof (u2604_kbd_rules_fn[0]))
#define U2604_KBD_N_TOTAL (U2604_KBD_N_BARE + U2604_KBD_N_FN)

/* Upper bound for a buffer filled by u2604_kbd_hyperos_codes(). */
#define U2604_KBD_MAX_HYPEROS U2604_KBD_N_TOTAL

static inline const char *
u2604_kbd_route_name (uint8_t route)
{
	return route == KBD_ROUTE_HYPEROS ? "hyperos" : "ubuntu";
}

/*
 * Linear accessor over both halves, so callers that must consider the whole
 * table (the HyperOS whitelist, the uinput capability set, --dump-map) do not
 * have to know which half a rule lives in. Index 0..U2604_KBD_N_TOTAL-1.
 */
static inline const u2604_kbd_rule *
u2604_kbd_rule_at (unsigned i)
{
	if (i < U2604_KBD_N_FN)
		return &u2604_kbd_rules_fn[i];
	i -= U2604_KBD_N_FN;
	if (i < U2604_KBD_N_BARE)
		return &u2604_kbd_rules_bare[i];
	return NULL;
}

/*
 * Resolve a code to its rule. The Fn half is searched first purely so the
 * common F-key case is cheap; the two halves are disjoint, so order cannot
 * change the answer.
 */
static inline const u2604_kbd_rule *
u2604_kbd_lookup (uint16_t code)
{
	unsigned i;

	for (i = 0; i < U2604_KBD_N_FN; i++) {
		if (u2604_kbd_rules_fn[i].in_code == code)
			return &u2604_kbd_rules_fn[i];
	}
	for (i = 0; i < U2604_KBD_N_BARE; i++) {
		if (u2604_kbd_rules_bare[i].in_code == code)
			return &u2604_kbd_rules_bare[i];
	}
	return NULL;
}

/*
 * The same *physical key* in the opposite Fn layer.
 *
 * Returns the in_code the firmware would report for that key with Fn in the
 * other state. The state machine needs it because the user may release Fn
 * before the F key: the release edge then arrives carrying the other layer's
 * code, and without this pairing it would land on a different key and stick it
 * down.
 *
 * Note this is deliberately NOT "the other half's out_code". Both halves are
 * code identity now, so an inverse-of-the-table lookup would return the code
 * unchanged and the release would be lost. The pairing is by `phys`, which is
 * what actually identifies a physical key.
 */
static inline int
u2604_kbd_peer (uint16_t code, uint16_t *peer_in_code)
{
	const u2604_kbd_rule *r = u2604_kbd_lookup (code);
	unsigned i;

	if (!r)
		return 0;

	for (i = 0; i < U2604_KBD_N_FN; i++) {
		if (&u2604_kbd_rules_fn[i] == r)
			continue;
		if (u2604_kbd_rules_fn[i].phys == r->phys) {
			*peer_in_code = u2604_kbd_rules_fn[i].in_code;
			return 1;
		}
	}
	for (i = 0; i < U2604_KBD_N_BARE; i++) {
		if (&u2604_kbd_rules_bare[i] == r)
			continue;
		if (u2604_kbd_rules_bare[i].phys == r->phys) {
			*peer_in_code = u2604_kbd_rules_bare[i].in_code;
			return 1;
		}
	}
	return 0;
}

/*
 * The complete set of codes the host daemon's uinput passthrough may inject,
 * collected from the table itself.
 *
 * Derived from the rules rather than written out a second time, so the table,
 * the daemon's UI_SET_KEYBIT advertisement and its HOST_KEY whitelist can never
 * drift apart. Returns the number of codes written (never more than `cap`).
 */
static inline unsigned
u2604_kbd_hyperos_codes (uint16_t *dst, unsigned cap)
{
	unsigned i, n = 0;

	for (i = 0; i < U2604_KBD_N_TOTAL && n < cap; i++) {
		const u2604_kbd_rule *r = u2604_kbd_rule_at (i);

		if (r->route == KBD_ROUTE_HYPEROS)
			dst[n++] = r->out_code;
	}
	return n;
}

/*
 * Is `code` one the table routes to HyperOS? Any other code is a protocol
 * error and is refused, which is what keeps the passthrough device from
 * becoming a general-purpose keyboard-injection path.
 *
 * Implemented over both halves: after T15 the HyperOS-routed rules live in the
 * *bare* half, so a whitelist that only scanned the Fn half would (a) reject
 * every legitimate key and (b) still advertise five codes nothing may send.
 */
static inline int
u2604_kbd_hyperos_code_allowed (uint16_t code)
{
	unsigned i;

	for (i = 0; i < U2604_KBD_N_TOTAL; i++) {
		const u2604_kbd_rule *r = u2604_kbd_rule_at (i);

		if (r->route == KBD_ROUTE_HYPEROS && r->out_code == code)
			return 1;
	}
	return 0;
}

#endif /* U2604_KBD_MAP_H */

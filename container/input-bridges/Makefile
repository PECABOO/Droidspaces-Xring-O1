# SPDX-License-Identifier: LicenseRef-MITNC-1.0
CC ?= gcc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2 -Wall -Wextra -Werror
PREFIX ?= /usr/local

TOUCHPAD_LIBS := $(shell $(PKG_CONFIG) --libs libinput libudev 2>/dev/null || printf '%s' '-linput -ludev') -lm
TOUCHPAD_CFLAGS := $(shell $(PKG_CONFIG) --cflags libinput libudev 2>/dev/null)

KBD_BINS := u2604-kbd-bridge kbd-grab u2604-kbd-selftest u2604-kbd-itest
TOUCHPAD_BINS := u2604-touchpad-bridge touchpad-grab

.PHONY: all kbd touchpad test install clean

all: touchpad kbd

touchpad: $(TOUCHPAD_BINS)

kbd: $(KBD_BINS)

u2604-touchpad-bridge: u2604-touchpad-bridge.c u2604_tp_proto.h u2604_tp_mt.h \
	u2604_tp_3fg.h u2604_tp_xlate.h u2604_tp_raw.h
	$(CC) $(CFLAGS) $(TOUCHPAD_CFLAGS) -o $@ $< $(TOUCHPAD_LIBS)

touchpad-grab: touchpad-grab.c u2604_tp_proto.h
	$(CC) $(CFLAGS) -static -o $@ $<

u2604-kbd-bridge: u2604-kbd-bridge.c u2604_kbd_proto.h u2604_kbd_state.h u2604_kbd_remap.h u2604_kbd_map.h
	$(CC) $(CFLAGS) -o $@ $<

kbd-grab: kbd-grab.c u2604_kbd_proto.h
	$(CC) $(CFLAGS) -static -o $@ $<

u2604-kbd-selftest: u2604-kbd-selftest.c u2604_kbd_state.h u2604_kbd_remap.h u2604_kbd_map.h
	$(CC) $(CFLAGS) -o $@ $<

u2604-kbd-itest: u2604-kbd-itest.c u2604_kbd_proto.h u2604_kbd_map.h
	$(CC) $(CFLAGS) -o $@ $<

test: u2604-kbd-bridge u2604-kbd-selftest u2604-kbd-itest
	./u2604-kbd-selftest
	./u2604-kbd-itest ./u2604-kbd-bridge

install: all
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 0755 u2604-touchpad-bridge touchpad-grab u2604-kbd-bridge kbd-grab $(DESTDIR)$(PREFIX)/bin/

clean:
	rm -f $(TOUCHPAD_BINS) $(KBD_BINS)

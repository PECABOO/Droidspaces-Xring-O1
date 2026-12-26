#!/bin/sh
# u2604-v760-preflight.sh — read-only in-container checks for a
# Droidspaces-Xring-O1 v1.2.0 container that must keep working on BOTH
# Droidspaces v7.4.0 and v7.6.0.
#
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# Copy this script onto the shared /opt/mb-sock bind mount (or push it into
# the container) and run it after every start. It never writes anything and
# never signals a process; it exits non-zero only when a check that would
# break the v7.6.0 runtime path fails.

set -u

PROG=$(basename "$0")
rc=0

pass()  { printf '  PASS  %s\n' "$*"; }
warnc() { printf '  WARN  %s\n' "$*"; }
info()  { printf '  INFO  %s\n' "$*"; }
fail()  { printf '  FAIL  %s\n' "$*" >&2; rc=1; }

say()   { printf '%s: %s\n' "$PROG" "$*"; }

# ---------------------------------------------------------------------------
say "runtime identity"

if [ -r /run/droidspaces/container.config ]; then
    unpriv=$(sed -n 's/^unprivileged=//p' /run/droidspaces/container.config | head -n 1)
    net=$(sed -n 's/^net_mode=//p' /run/droidspaces/container.config | head -n 1)
    case "$unpriv" in
        0) pass "booted privileged (unprivileged=0)" ;;
        1) fail "booted unprivileged: the v1.2.0 GPU/USB/Android-storage stack does not support user-namespace mode" ;;
        *) warnc "container.config has no usable unprivileged key (older backend)" ;;
    esac
    info "net_mode=$net"
else
    warnc "/run/droidspaces/container.config not readable (older backend or not yet written)"
fi

if [ "$(id -u)" = "0" ] && [ "$(id -u)" = "$(awk '/^Uid:/{print $2}' /proc/self/status 2>/dev/null || echo 0)" ]; then
    info "container uid 0 (host id: $(awk '/^Uid:/{print $2}' /proc/self/status 2>/dev/null | head -n 1))"
fi

# ---------------------------------------------------------------------------
say "GPU / display path"

if [ -c /dev/mali0 ]; then
    pass "/dev/mali0 present"
else
    fail "/dev/mali0 missing: PanVK/Panfrost cannot reach kbase"
fi
if [ -c /dev/dri/card0 ]; then
    pass "/dev/dri/card0 present (xring-card0.service worked)"
else
    fail "/dev/dri/card0 missing: mutter/Xwayland GBM will not initialise"
fi
if [ -d /dev/dma_heap ] && [ -n "$(ls -A /dev/dma_heap 2>/dev/null)" ]; then
    pass "/dev/dma_heap populated"
else
    warnc "/dev/dma_heap empty (dma-buf import experiments will fail)"
fi

# ---------------------------------------------------------------------------
say "Anland / host integration"

if [ -S /run/display.sock ]; then
    pass "Anland broker socket bound at /run/display.sock"
else
    fail "/run/display.sock missing: mutter-anland waits forever"
fi
for f in /opt/mb-sock /opt/mb-sock/brightness.sock /opt/mb-sock/touchpad.sock /opt/mb-sock/kbd.sock; do
    if [ -e "$f" ]; then
        info "$f present"
    else
        warnc "$f missing (the matching host daemon is not running)"
    fi
done

# ---------------------------------------------------------------------------
say "network / resolver"

if command -v getent >/dev/null 2>&1 && getent hosts ports.ubuntu.com >/dev/null 2>&1; then
    pass "DNS resolves (getent hosts ports.ubuntu.com)"
else
    warnc "DNS does not resolve yet (eth0 may still be waiting for its lease)"
fi
if [ -e /etc/resolv.conf ] && [ "$(head -c 1 /etc/resolv.conf)" != "" ] && grep -q nameserver /etc/resolv.conf 2>/dev/null; then
    info "resolv.conf carries nameservers"
fi
if [ -e /proc/sys/net/ipv4/ping_group_range ]; then
    info "ping_group_range=$(cat /proc/sys/net/ipv4/ping_group_range)"
fi

# ---------------------------------------------------------------------------
say "systemd health"

if command -v systemctl >/dev/null 2>&1; then
    failed=$(systemctl --failed --no-legend --no-pager 2>/dev/null | grep -vc '^$' || true)
    case "$failed" in
        0) pass "systemd reports 0 failed units" ;;
        *) warnc "systemd reports $failed failed unit(s): $(systemctl --failed --no-legend --no-pager 2>/dev/null | awk '{print $1}' | tr '\n' ' ')" ;;
    esac
else
    info "systemctl not present"
fi

# ---------------------------------------------------------------------------
say "PulseAudio module lock (v7.6.0+ only)"

if [ -n "${PULSE_SERVER:-}" ]; then
    warnc "PULSE_SERVER=$PULSE_SERVER is set; since v7.6.0 the Termux PulseAudio server starts with --disallow-module-loading, so 'pactl load-module' is refused inside the container"
else
    pass "PULSE_SERVER not set; audio goes through the in-container PipeWire stack (v7.6.0 module lock does not apply)"
fi
if command -v pactl >/dev/null 2>&1 && [ -n "${PULSE_SERVER:-}" ]; then
    if pactl info >/dev/null 2>&1; then
        info "pactl info reached the configured server"
    else
        warnc "pactl info failed; check the Anland/PipeWire audio path"
    fi
fi

exit "$rc"

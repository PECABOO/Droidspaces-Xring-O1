#!/bin/sh
# xring-card0.sh — create the missing GPU device nodes inside the
# Droidspaces ubuntu2604 container (XRING O1 has no renderD*; every GBM/EGL/
# DRM client opens /dev/dri/card0 directly, and PanVK/Panfrost need /dev/mali0).
#
# v7.6.0-compatible update (SPDX-License-Identifier: LicenseRef-MITNC-1.0):
#   * fails soft. `mknod` needs the host's root, so an unprivileged
#     container (Droidspaces v7.6.0 user-namespace mode) always gets EPERM
#     here. The old script died with a non-zero status, which marked the
#     `xring-card0.service` unit failed and, through `desktop-session.service`
#     `Requires=`, took the whole boot down with it. Now the reason is printed
#     and the unit stays green; the desktop session still waits for the Anland
#     socket and degrades on its own if the GPU stack cannot come up.
#   * on kernels without devtmpfs (droidspaces check reports devtmpfs=0, the
#     container /dev falls back to tmpfs), droidspacesd may not mirror
#     /dev/mali0 (char 10:295). Recreate it here as a best-effort fallback,
#     alongside /dev/dri/card0 (char 226:0), with the same soft-fail policy.
#
# Runs INSIDE the container as root (systemd unit `xring-card0.service`).

set -u

CARD=${U2604_CARD0_NODE:-/dev/dri/card0}
MALI=${U2604_MALI0_NODE:-/dev/mali0}
LOG=${U2604_CARD0_LOG:-/run/u2604-card0.log}

log() {
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
    printf '%s\n' "$*"
}

ensure_node() {
    _path=$1
    _major=$2
    _minor=$3
    _what=$4
    mkdir -p "$(dirname "$_path")" 2>/dev/null || log "WARN cannot create $(dirname "$_path"): $?"
    if [ -c "$_path" ]; then
        # Idempotent: the unit is RemainAfterExit, but a manual re-run must not
        # clobber a node something else already created with the right numbers.
        chmod 0666 "$_path" 2>/dev/null || true
        chgrp droidspaces-gpu "$_path" 2>/dev/null || true
        log "$_path ($_what) already present"
        return 0
    fi
    [ -e "$_path" ] && rm -f "$_path" 2>/dev/null
    mknod "$_path" c "$_major" "$_minor" 2>/dev/null
    _rc=$?
    if [ "$_rc" -eq 0 ]; then
        chmod 0666 "$_path" 2>/dev/null || true
        chgrp droidspaces-gpu "$_path" 2>/dev/null || true
        log "created $_path (char $_major:$_minor, $_what)"
        return 0
    fi
    log "WARN mknod $_path failed (rc=$_rc): mknod needs the host's root, so an"
    log "WARN unprivileged (user-namespace) container cannot create it; the GPU"
    log "WARN stack will not come up. Keep the container privileged for PanVK."
    return 1
}

_soft=0
ensure_node "$CARD" 226 0 "card0" || _soft=1
ensure_node "$MALI" 10 295 "mali0, devtmpfs=0 fallback" || _soft=1
if [ "$_soft" -ne 0 ]; then
    log "WARN GPU device node creation incomplete; see the reasons above"
fi
# Soft-fail: never mark xring-card0.service failed on a privileged-only mknod.
exit 0

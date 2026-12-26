#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# T61 regression test: container-scoped THP / swappiness / proactive-compaction
# tuning in u2604-host-gate.sh.  Pure PC-side test using mock sysfs/proc files
# through the THP_ENABLED_PATH / VM_SWAPPINESS_PATH / VM_COMPACT_PATH env hooks.
# No adb, no root, no real sysctl is ever touched.
#
# shellcheck shell=sh

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
GATE="$ROOT/host/ksu-module/u2604_mali_host/persist/u2604-host-gate.sh"

PASS=0
FAIL=0
FAILED=""
TMPROOT=""

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }

# shellcheck disable=SC2329  # invoked through trap
cleanup() {
    [ -n "$TMPROOT" ] && rm -rf "$TMPROOT"
}
trap cleanup EXIT INT TERM

if [ ! -f "$GATE" ]; then
    printf 'FATAL: gate script not found: %s\n' "$GATE"
    exit 1
fi

TMPROOT=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t61.XXXXXX") || exit 1

# gate <--start-all|--stop-all> with mock paths for the current case.
gate() {
    _ga=$1
    if [ "${GATE_USE_BUSYBOX:-0}" = "1" ]; then
        env \
            U2604_GATE_PERSIST="$P" \
            U2604_GATE_SOCK_DIR="$S" \
            U2604_GATE_RUN_DIR="$R" \
            U2604_GATE_DS_PIDFILE="$CASE_DIR/ubuntu2604.pid" \
            U2604_GATE_DS_MOUNT="$CASE_DIR/no-mount" \
            U2604_GATE_POLL=0.1 \
            THP_ENABLED_PATH="$K/thp" \
            VM_SWAPPINESS_PATH="$K/swappiness" \
            VM_COMPACT_PATH="$K/compact" \
            U2604_MM_TUNE="${MM_TUNE_ENV:-1}" \
            busybox sh "$GATE" "$_ga"
    else
        env \
            U2604_GATE_PERSIST="$P" \
            U2604_GATE_SOCK_DIR="$S" \
            U2604_GATE_RUN_DIR="$R" \
            U2604_GATE_DS_PIDFILE="$CASE_DIR/ubuntu2604.pid" \
            U2604_GATE_DS_MOUNT="$CASE_DIR/no-mount" \
            U2604_GATE_POLL=0.1 \
            THP_ENABLED_PATH="$K/thp" \
            VM_SWAPPINESS_PATH="$K/swappiness" \
            VM_COMPACT_PATH="$K/compact" \
            U2604_MM_TUNE="${MM_TUNE_ENV:-1}" \
            sh "$GATE" "$_ga"
    fi
}

new_case() {
    CASE_DIR=$(mktemp -d "$TMPROOT/case.XXXXXX") || exit 1
    P=$CASE_DIR/persist
    S=$CASE_DIR/sock
    R=$CASE_DIR/run
    K=$CASE_DIR/sys
    mkdir -p "$P" "$S" "$K"
    MM_TUNE_ENV=1
}

file_eq() { # file_eq <path> <expected-without-newline>
    _fe_val=""
    [ -f "$1" ] || return 1
    IFS= read -r _fe_val < "$1" 2>/dev/null || return 1
    [ "$_fe_val" = "$2" ]
}

state_has() { # state_has <key=value>
    [ -f "$R/mm-orig.state" ] && grep -qx "$1" "$R/mm-orig.state"
}

if [ "${GATE_USE_BUSYBOX:-0}" = "1" ]; then
    printf '== T61 container-scoped mm tuning (shell=busybox) ==\n'
else
    printf '== T61 container-scoped mm tuning (shell=sh) ==\n'
fi

# ---- scenario 1: save exact originals, tune, restart-safe, restore --------
new_case
printf '[always] madvise never\n' > "$K/thp"
printf '120\n' > "$K/swappiness"
printf '20\n' > "$K/compact"

if gate --start-all >/dev/null 2>&1; then
    ok "start-all exits 0"
else
    bad "start-all returned non-zero"
fi
if state_has "thp=always" && state_has "swappiness=120" && \
   state_has "compaction_proactiveness=20"; then
    ok "saved exact originals (thp=[always], swappiness=120, compact=20)"
else
    bad "state file missing expected originals: $(tr '\n' ' ' < "$R/mm-orig.state" 2>/dev/null)"
fi
if file_eq "$K/thp" madvise && file_eq "$K/swappiness" 60 && \
   file_eq "$K/compact" 0; then
    ok "applied madvise / 60 / 0"
else
    bad "tuned values wrong: thp=$(cat "$K/thp" 2>/dev/null) sw=$(cat "$K/swappiness" 2>/dev/null) compact=$(cat "$K/compact" 2>/dev/null)"
fi

# Re-entrant --start-all (gate restart / service.sh --start-all) must not
# overwrite the saved originals with the already-tuned values.
if gate --start-all >/dev/null 2>&1 && state_has "thp=always" && \
   state_has "swappiness=120" && state_has "compaction_proactiveness=20"; then
    ok "second start-all keeps original state (no clobber)"
else
    bad "second start-all clobbered originals: $(tr '\n' ' ' < "$R/mm-orig.state" 2>/dev/null)"
fi

if gate --stop-all >/dev/null 2>&1; then
    ok "stop-all exits 0"
else
    bad "stop-all returned non-zero"
fi
if file_eq "$K/thp" always && file_eq "$K/swappiness" 120 && \
   file_eq "$K/compact" 20; then
    ok "restored exact originals (always / 120 / 20)"
else
    bad "restore wrong: thp=$(cat "$K/thp" 2>/dev/null) sw=$(cat "$K/swappiness" 2>/dev/null) compact=$(cat "$K/compact" 2>/dev/null)"
fi
if [ ! -e "$R/mm-orig.state" ]; then
    ok "stop-all removes mm-orig.state"
else
    bad "mm-orig.state still present after stop-all"
fi

# ---- scenario 2: non-default active THP token (never) ---------------------
new_case
printf 'always madvise [never]\n' > "$K/thp"
printf '0\n' > "$K/swappiness"
printf '0\n' > "$K/compact"
gate --start-all >/dev/null 2>&1
if state_has "thp=never" && state_has "swappiness=0" && \
   state_has "compaction_proactiveness=0"; then
    ok "parses [never] as the active THP value and saves 0 sysctls"
else
    bad "thp=never not parsed: $(tr '\n' ' ' < "$R/mm-orig.state" 2>/dev/null)"
fi
if file_eq "$K/thp" madvise && file_eq "$K/swappiness" 60 && \
   file_eq "$K/compact" 0; then
    ok "tuned from [never] originals"
else
    bad "tuned values wrong from [never] originals"
fi
gate --stop-all >/dev/null 2>&1
if file_eq "$K/thp" never && file_eq "$K/swappiness" 0 && \
   file_eq "$K/compact" 0; then
    ok "restored never / 0 / 0"
else
    bad "restore wrong from [never] originals: thp=$(cat "$K/thp" 2>/dev/null)"
fi
if [ ! -e "$R/mm-orig.state" ]; then
    ok "state removed after [never] cycle"
else
    bad "state still present after [never] cycle"
fi

# ---- scenario 3: no-mm-tune sentinel skips everything ---------------------
new_case
printf '[always] madvise never\n' > "$K/thp"
printf '120\n' > "$K/swappiness"
printf '20\n' > "$K/compact"
: > "$P/no-mm-tune"
gate --start-all >/dev/null 2>&1
if file_eq "$K/thp" "[always] madvise never" && \
   file_eq "$K/swappiness" 120 && \
   file_eq "$K/compact" 20 && [ ! -e "$R/mm-orig.state" ]; then
    ok "no-mm-tune sentinel: no tuning, no state file"
else
    bad "no-mm-tune sentinel was ignored"
fi
gate --stop-all >/dev/null 2>&1
if file_eq "$K/thp" "[always] madvise never" && \
   file_eq "$K/swappiness" 120 && \
   file_eq "$K/compact" 20; then
    ok "no-mm-tune sentinel: stop-all leaves values untouched"
else
    bad "stop-all changed values while tuning was disabled"
fi

# ---- scenario 4: U2604_MM_TUNE=0 env skips everything ---------------------
new_case
printf '[always] madvise never\n' > "$K/thp"
printf '120\n' > "$K/swappiness"
printf '20\n' > "$K/compact"
MM_TUNE_ENV=0
gate --start-all >/dev/null 2>&1
if file_eq "$K/thp" "[always] madvise never" && \
   file_eq "$K/swappiness" 120 && \
   file_eq "$K/compact" 20 && [ ! -e "$R/mm-orig.state" ]; then
    ok "U2604_MM_TUNE=0: no tuning, no state file"
else
    bad "U2604_MM_TUNE=0 was ignored"
fi

# ---- scenario 5: missing nodes are skipped non-fatally --------------------
new_case
printf '[always] madvise never\n' > "$K/thp"
printf '120\n' > "$K/swappiness"
# $K/compact intentionally absent
if gate --start-all >/dev/null 2>&1; then
    ok "start-all exits 0 with a missing compaction node"
else
    bad "start-all failed on missing compaction node"
fi
if state_has "thp=always" && state_has "swappiness=120" && \
   ! grep -q '^compaction_proactiveness=' "$R/mm-orig.state" 2>/dev/null; then
    ok "missing path not recorded in state"
else
    bad "state wrong with missing compaction node: $(tr '\n' ' ' < "$R/mm-orig.state" 2>/dev/null)"
fi
if file_eq "$K/thp" madvise && file_eq "$K/swappiness" 60; then
    ok "existing nodes still tuned with missing sibling"
else
    bad "existing nodes not tuned when sibling is missing"
fi
gate --stop-all >/dev/null 2>&1
if file_eq "$K/thp" always && file_eq "$K/swappiness" 120 && \
   [ ! -e "$R/mm-orig.state" ]; then
    ok "missing path skipped on restore; state removed"
else
    bad "restore wrong with missing compaction node"
fi

# ---- scenario 6: unwritable node is non-fatal -----------------------------
new_case
printf '[always] madvise never\n' > "$K/thp"
printf '120\n' > "$K/swappiness"
printf '20\n' > "$K/compact"
chmod 0444 "$K/swappiness"
if gate --start-all >/dev/null 2>&1; then
    ok "start-all exits 0 when a node is read-only"
else
    bad "start-all aborted on an unwritable node"
fi
if file_eq "$K/thp" madvise && file_eq "$K/swappiness" 120 && \
   file_eq "$K/compact" 0; then
    ok "unwritable node skipped, writable siblings tuned"
else
    bad "unwritable-node handling wrong"
fi
if gate --stop-all >/dev/null 2>&1 && file_eq "$K/thp" always && \
   [ ! -e "$R/mm-orig.state" ]; then
    ok "stop-all still restores writable nodes and exits 0"
else
    bad "stop-all failed with a read-only node"
fi

# ---- scenario 7: all nodes missing -> no state, no failure -----------------
new_case
if gate --start-all >/dev/null 2>&1 && [ ! -e "$R/mm-orig.state" ] && \
   gate --stop-all >/dev/null 2>&1; then
    ok "all paths missing: non-fatal, no state file"
else
    bad "all-paths-missing handling failed"
fi

printf 'T61 mm-tune: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

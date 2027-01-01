#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# T17 regression test: container memory soft guardrail (memory.high) applied by
# u2604-host-gate.sh plus the numeric memory_limit contract in
# container.config.template.  Pure PC-side test with mock cgroup files; no adb,
# no root, no real cgroup is touched.
#
# shellcheck shell=sh

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
GATE="$ROOT/host/ksu-module/u2604_mali_host/persist/u2604-host-gate.sh"
TEMPLATE="$ROOT/host/container.config.template"
CREATE="$ROOT/host/create-ubuntu2604.sh"
GUIDE="$ROOT/docs/MAINTAINER-GUIDE.md"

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

TMPROOT=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t17.XXXXXX") || exit 1

printf '== T17 container memcg soft guardrail ==\n'

if sh -n "$GATE" 2>/dev/null; then
    ok "sh -n syntax clean for u2604-host-gate.sh"
else
    bad "sh -n failed for u2604-host-gate.sh"
fi
if command -v busybox >/dev/null 2>&1 && busybox sh -n "$GATE" 2>/dev/null; then
    ok "busybox sh -n syntax clean for u2604-host-gate.sh"
fi
if grep -q 'memcg_high_apply' "$GATE" && \
   grep -q 'no-memcg-high' "$GATE" && \
   grep -q 'U2604_MEMCG_HIGH' "$GATE"; then
    ok "host-gate carries the T17 memcg_high_apply hook"
else
    bad "host-gate missing T17 memcg hook"
fi
if grep -q '^memory_limit=8589934592$' "$TEMPLATE"; then
    ok "container.config.template uses numeric memory_limit=8589934592"
else
    bad "container.config.template missing numeric memory_limit=8589934592"
fi
if grep -q '^memory_limit=8G$' "$TEMPLATE" "$CREATE" "$GUIDE" 2>/dev/null; then
    bad "suffix memory_limit=8G still documented (Droidspaces config parser ignores it)"
else
    ok "no memory_limit=8G suffix remains in template/create/docs"
fi
if grep -q '^memory_limit=8589934592$' "$CREATE"; then
    ok "create-ubuntu2604.sh writes numeric memory_limit=8589934592"
else
    bad "create-ubuntu2604.sh missing numeric memory_limit=8589934592"
fi

new_case() {
    CASE_DIR=$(mktemp -d "$TMPROOT/case.XXXXXX") || exit 1
    P=$CASE_DIR/persist
    S=$CASE_DIR/sock
    R=$CASE_DIR/run
    K=$CASE_DIR/sys
    C=$CASE_DIR/cgroup
    TEST_HIGH=6442450944
    mkdir -p "$P" "$S" "$K" "$C"
    printf '[always] madvise never\n' > "$K/thp"
    printf '120\n' > "$K/swappiness"
    printf '20\n' > "$K/compact"
}

gate_start() {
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
        U2604_MEMCG_DIR="$C" \
        U2604_MEMCG_HIGH="${TEST_HIGH:-6442450944}" \
        sh "$GATE" --start-all
}

file_eq() {
    _fe_val=""
    [ -f "$1" ] || return 1
    IFS= read -r _fe_val < "$1" 2>/dev/null || return 1
    [ "$_fe_val" = "$2" ]
}

# ---- scenario 1: numeric max + default 6 GiB high -------------------------
new_case
printf '8589934592\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
if gate_start >/dev/null 2>&1; then
    ok "start-all exits 0 with live mock cgroup"
else
    bad "start-all returned non-zero with live mock cgroup"
fi
if file_eq "$C/memory.high" 6442450944; then
    ok "memory.high set to default 6442450944 (6 GiB)"
else
    bad "memory.high wrong: $(cat "$C/memory.high" 2>/dev/null)"
fi
# Idempotent re-run keeps the value and exits 0.
if gate_start >/dev/null 2>&1 && file_eq "$C/memory.high" 6442450944; then
    ok "second start-all keeps memory.high idempotent"
else
    bad "second start-all disturbed memory.high"
fi

# ---- scenario 2: custom high below max ------------------------------------
new_case
printf '1000000\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
TEST_HIGH=750000 gate_start >/dev/null 2>&1
if file_eq "$C/memory.high" 750000; then
    ok "U2604_MEMCG_HIGH overrides the soft limit (750000)"
else
    bad "custom U2604_MEMCG_HIGH not applied: $(cat "$C/memory.high" 2>/dev/null)"
fi

# ---- scenario 3: high >= max is left untouched ----------------------------
new_case
printf '1000000\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
TEST_HIGH=1000000 gate_start >/dev/null 2>&1
if file_eq "$C/memory.high" max; then
    ok "high >= max leaves memory.high unchanged"
else
    bad "high >= max wrote memory.high: $(cat "$C/memory.high" 2>/dev/null)"
fi

# ---- scenario 4: unlimited max ('max') is skipped -------------------------
new_case
printf 'max\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
if gate_start >/dev/null 2>&1 && file_eq "$C/memory.high" max; then
    ok "memory.max=max skipped non-fatally"
else
    bad "memory.max=max handling failed"
fi

# ---- scenario 5: missing cgroup dir is non-fatal --------------------------
new_case
rmdir "$C"
if gate_start >/dev/null 2>&1; then
    ok "missing cgroup dir skipped non-fatally"
else
    bad "missing cgroup dir caused failure"
fi

# ---- scenario 6: opt-out sentinel and U2604_MEMCG_HIGH=0 -------------------
new_case
printf '8589934592\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
: > "$P/no-memcg-high"
gate_start >/dev/null 2>&1
if file_eq "$C/memory.high" max; then
    ok "no-memcg-high sentinel skips memory.high"
else
    bad "no-memcg-high sentinel ignored"
fi
new_case
printf '8589934592\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
TEST_HIGH=0 gate_start >/dev/null 2>&1
if file_eq "$C/memory.high" max; then
    ok "U2604_MEMCG_HIGH=0 disables memory.high"
else
    bad "U2604_MEMCG_HIGH=0 ignored"
fi

# ---- scenario 7: read-only memory.high is non-fatal -----------------------
new_case
printf '8589934592\n' > "$C/memory.max"
printf 'max\n' > "$C/memory.high"
chmod 0444 "$C/memory.high"
if gate_start >/dev/null 2>&1; then
    ok "start-all exits 0 when memory.high is read-only"
else
    bad "start-all failed on read-only memory.high"
fi
if file_eq "$C/memory.high" max; then
    ok "read-only memory.high left untouched"
else
    bad "read-only memory.high modified unexpectedly"
fi
chmod 0644 "$C/memory.high"

# ---- scenario 8: no host home path leak -----------------------------------
if grep -n '/ho''me/hu' "$GATE" "$0" 2>/dev/null | grep -q .; then
    bad "host home path leak in T17 files"
else
    ok "zero host home path leaks in T17 files"
fi

printf 'T17 memcg guard: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# test-t89-t90-t92-host-opt.sh -- PC-side verification for T89, T90, T92, and
# T85/T87 host-gate integration. Zero adb commands, zero host mutations.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
PERSIST_DIR="$REPO_ROOT/host/ksu-module/u2604_mali_host/persist"

PASS=0
FAIL=0

ok() { PASS=$((PASS + 1)); printf 'PASS: %s\n' "$1"; }
fail() { FAIL=$((FAIL + 1)); printf 'FAIL: %s\n' "$1" >&2; }

assert_eq() {
    if [[ "$1" == "$2" ]]; then ok "$3"; else fail "$3 (expected='$2', actual='$1')"; fi
}

TMP="$(mktemp -d "${TMPDIR:-/tmp}/t89-t90-t92-test.XXXXXX")"
cleanup() { rm -rf "$TMP"; }
trap cleanup EXIT

# ---------------------------------------------------------------------------
# 1. Syntax, SPDX, shellcheck, path-leak checks
# ---------------------------------------------------------------------------
SCRIPTS=(
    "$PERSIST_DIR/u2604-powersave-watch.sh"
    "$PERSIST_DIR/gpufreq-boost-watchdog.sh"
    "$PERSIST_DIR/u2604-host-gate.sh"
    "$PERSIST_DIR/u2604-fps-lock.sh"
)

for s in "${SCRIPTS[@]}"; do
    base="$(basename "$s")"
    if sh -n "$s"; then ok "sh -n $base"; else fail "sh -n $base"; fi
    if command -v busybox >/dev/null 2>&1; then
        if busybox sh -n "$s"; then ok "busybox sh -n $base"; else fail "busybox sh -n $base"; fi
    fi
    if command -v shellcheck >/dev/null 2>&1; then
        if shellcheck -S warning "$s"; then ok "shellcheck -S warning $base"; else fail "shellcheck -S warning $base"; fi
    fi
done

if grep -q 'SPDX-License-Identifier: LicenseRef-MITNC-1.0' "${BASH_SOURCE[0]}"; then
    ok "SPDX header present in test-t89-t90-t92-host-opt.sh"
else
    fail "SPDX header missing in test-t89-t90-t92-host-opt.sh"
fi

LEAK_PAT="/home/""hu"
if grep -rn -- "$LEAK_PAT" "${SCRIPTS[@]}" "${BASH_SOURCE[0]}" >/dev/null 2>&1; then
    fail "Hardcoded user home path leak found"
else
    ok "Zero user home path leaks in T89/T90/T92 scripts"
fi

# ---------------------------------------------------------------------------
# 2. T89: gpufreq-boost-watchdog.sh uses zero-fork FIFO wd_sleep
# ---------------------------------------------------------------------------
if grep -q 'wd_sleep 10' "$PERSIST_DIR/gpufreq-boost-watchdog.sh" \
   && ! grep -qE '\bsleep 10\b' "$PERSIST_DIR/gpufreq-boost-watchdog.sh"; then
    ok "T89 watchdog ATTACH loop uses zero-fork wd_sleep 10"
else
    fail "T89 watchdog ATTACH loop still uses sleep 10"
fi

# ---------------------------------------------------------------------------
# 3. T89: powersave-watch yields to live u2604-schedd & keeps freeform 3f02cc2
# ---------------------------------------------------------------------------
if grep -q 'schedd_alive' "$PERSIST_DIR/u2604-powersave-watch.sh" \
   && grep -q 'anland_visible' "$PERSIST_DIR/u2604-powersave-watch.sh" \
   && grep -q 'FPS_UNLOCK_GRACE' "$PERSIST_DIR/u2604-powersave-watch.sh"; then
    ok "T89 powersave-watch has schedd_alive yield + preserves 3f02cc2 freeform/grace"
else
    fail "T89 powersave-watch missing schedd_alive or freeform guards"
fi

if grep -qE 'cc1\*|clang\*|rustc\*|ninja\*' "$PERSIST_DIR/u2604-powersave-watch.sh"; then
    # Must only appear in the TOPAPP_AUTO_USER_APPS exclusion list, NOT as wl promotion
    if grep '_tc_kind=wl' "$PERSIST_DIR/u2604-powersave-watch.sh" | grep -qE 'cc1\*|clang\*|rustc\*|ninja\*|\|make\)'; then
        fail "T89 compiler tools still promoted to wl in powersave-watch.sh"
    else
        ok "T89 compiler tools excluded from top-app promotion in powersave-watch.sh"
    fi
else
    ok "T89 compiler tools removed from powersave-watch.sh"
fi

# ---------------------------------------------------------------------------
# 4. T90: host-gate mm_tune extends page-cluster=0, stat_interval=10,
#         configurable U2604_MM_SWAPPINESS, exact restore
# ---------------------------------------------------------------------------
G="$TMP/gate"
mkdir -p "$G/persist" "$G/sock" "$G/run" "$G/vm" "$G/thp"
printf 'always [madvise] never\n' > "$G/thp/enabled"
printf '100\n' > "$G/vm/swappiness"
printf '20\n' > "$G/vm/compaction_proactiveness"
printf '3\n' > "$G/vm/page-cluster"
printf '1\n' > "$G/vm/stat_interval"

run_gate() {
    env \
        U2604_GATE_PERSIST="$G/persist" \
        U2604_GATE_SOCK_DIR="$G/sock" \
        U2604_GATE_RUN_DIR="$G/run" \
        U2604_GATE_DS_PIDFILE="$G/missing.pid" \
        U2604_GATE_DS_MOUNT="$G/missing_mnt/ubuntu2604/proc/1" \
        U2604_MM_SWAPPINESS=45 \
        THP_ENABLED_PATH="$G/thp/enabled" \
        VM_SWAPPINESS_PATH="$G/vm/swappiness" \
        VM_COMPACT_PATH="$G/vm/compaction_proactiveness" \
        VM_PAGE_CLUSTER_PATH="$G/vm/page-cluster" \
        VM_STAT_INTERVAL_PATH="$G/vm/stat_interval" \
        sh "$PERSIST_DIR/u2604-host-gate.sh" "$@"
}

run_gate --start-all
assert_eq "$(cat "$G/vm/swappiness")" "45" "T90 U2604_MM_SWAPPINESS=45 applied"
assert_eq "$(cat "$G/vm/compaction_proactiveness")" "0" "T90 compaction_proactiveness=0 applied"
assert_eq "$(cat "$G/vm/page-cluster")" "0" "T90 page-cluster=0 applied"
assert_eq "$(cat "$G/vm/stat_interval")" "10" "T90 stat_interval=10 applied"

run_gate --stop-all
assert_eq "$(cat "$G/vm/swappiness")" "100" "T90 swappiness restored to 100"
assert_eq "$(cat "$G/vm/compaction_proactiveness")" "20" "T90 compaction_proactiveness restored to 20"
assert_eq "$(cat "$G/vm/page-cluster")" "3" "T90 page-cluster restored to 3"
assert_eq "$(cat "$G/vm/stat_interval")" "1" "T90 stat_interval restored to 1"

# ---------------------------------------------------------------------------
# 5. Host-gate T85 (u2604-frametime) & T87 (u2604-schedd) hook start/stop
# ---------------------------------------------------------------------------
cat > "$G/persist/u2604-schedd" <<'EOF'
#!/bin/sh
echo "schedd $*" >> "${0}.log"
trap 'exit 0' TERM INT
sleep 30 &
wait $!
EOF
chmod +x "$G/persist/u2604-schedd"

cat > "$G/persist/u2604-frametime" <<'EOF'
#!/bin/sh
echo "frametime $*" >> "${0}.log"
trap 'exit 0' TERM INT
sleep 30 &
wait $!
EOF
chmod +x "$G/persist/u2604-frametime"

run_gate --start-all
sleep 0.2
if [[ -s "$G/persist/u2604-schedd.pid" ]] && kill -0 "$(cat "$G/persist/u2604-schedd.pid")" 2>/dev/null; then
    ok "Host-gate started u2604-schedd"
else
    fail "Host-gate failed to start u2604-schedd"
fi
if [[ -s "$G/persist/u2604-frametime.pid" ]] && kill -0 "$(cat "$G/persist/u2604-frametime.pid")" 2>/dev/null; then
    ok "Host-gate started u2604-frametime"
else
    fail "Host-gate failed to start u2604-frametime"
fi

run_gate --stop-all
if [[ ! -f "$G/persist/u2604-schedd.pid" ]]; then
    ok "Host-gate stopped u2604-schedd and removed pidfile"
else
    fail "Host-gate left u2604-schedd.pid behind"
fi
if [[ ! -f "$G/persist/u2604-frametime.pid" ]]; then
    ok "Host-gate stopped u2604-frametime and removed pidfile"
else
    fail "Host-gate left u2604-frametime.pid behind"
fi

# Opt-out sentinels
touch "$G/persist/no-schedd" "$G/persist/frametime.disable"
: > "$G/persist/u2604-schedd.log"
: > "$G/persist/u2604-frametime.log"
run_gate --start-all
sleep 0.1
if [[ ! -s "$G/persist/u2604-schedd.log" ]] && [[ ! -s "$G/persist/u2604-frametime.log" ]]; then
    ok "Host-gate honors no-schedd and frametime.disable sentinels"
else
    fail "Host-gate ignored opt-out sentinels"
fi
run_gate --stop-all

# ---------------------------------------------------------------------------
# 6. T92: u2604-fps-lock.sh caches internal_phys_id/modes per boot_id
# ---------------------------------------------------------------------------
F="$TMP/fps"
mkdir -p "$F/bin" "$F/persist"
printf '11111111-2222-3333-4444-555555555555\n' > "$F/boot_id"
: > "$F/dumpsys_display.count"

cat > "$F/bin/id" <<'EOF'
#!/bin/sh
echo 0
EOF
cat > "$F/bin/dumpsys" <<EOF
#!/bin/sh
if [ "\$1" = "display" ]; then
    echo x >> "$F/dumpsys_display.count"
    echo 'DisplayDeviceInfo{"Built-in Screen": uniqueId="local:4630946489143997568", type INTERNAL, address StablePhysical{id=4630946489143997568, port=128}, supportedModes [{id=1, width=2880, height=1800, fps=120.0, sfModeId=0}, {id=2, width=2880, height=1800, fps=60.0, sfModeId=1}], hdrCapabilities HdrCapabilities{}'
elif [ "\$1" = "SurfaceFlinger" ]; then
    echo '    renderRate=120.00 Hz'
    echo '    activeModeId=0'
    echo '    mode override by MisfDebugEnhance: yes'
    echo '    displayManagerPolicy={physical=[60.00 Hz, 120.00 Hz]}'
    echo '    mPrimaryFrameRates=[120.00 Hz]'
fi
EOF
cat > "$F/bin/service" <<'EOF'
#!/bin/sh
echo "Result: Parcel(00000000)"
EOF
chmod +x "$F/bin/id" "$F/bin/dumpsys" "$F/bin/service"

# First lock: populates cache (1 dumpsys display call)
PATH="$F/bin:$PATH" \
    U2604_FPS_CACHE="$F/persist/fps-lock.cache" \
    U2604_FPS_BOOT_ID_PATH="$F/boot_id" \
    sh "$PERSIST_DIR/u2604-fps-lock.sh" lock 120 >/dev/null
assert_eq "$(wc -l < "$F/dumpsys_display.count" | tr -d ' ')" "1" "T92 first lock calls dumpsys display once and writes cache"
[[ -f "$F/persist/fps-lock.cache" ]] && ok "T92 cache file created" || fail "T92 cache file missing"

# Second lock: hits cache (0 extra dumpsys display calls)
PATH="$F/bin:$PATH" \
    U2604_FPS_CACHE="$F/persist/fps-lock.cache" \
    U2604_FPS_BOOT_ID_PATH="$F/boot_id" \
    sh "$PERSIST_DIR/u2604-fps-lock.sh" lock 120 >/dev/null
assert_eq "$(wc -l < "$F/dumpsys_display.count" | tr -d ' ')" "1" "T92 second lock hits cache (0 extra dumpsys display calls)"

# Boot-id change invalidates cache (triggers 1 refresh)
printf 'aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee\n' > "$F/boot_id"
PATH="$F/bin:$PATH" \
    U2604_FPS_CACHE="$F/persist/fps-lock.cache" \
    U2604_FPS_BOOT_ID_PATH="$F/boot_id" \
    sh "$PERSIST_DIR/u2604-fps-lock.sh" lock 120 >/dev/null
assert_eq "$(wc -l < "$F/dumpsys_display.count" | tr -d ' ')" "2" "T92 boot_id change refreshes cache"

# Explicit --refresh-cache forces refresh
PATH="$F/bin:$PATH" \
    U2604_FPS_CACHE="$F/persist/fps-lock.cache" \
    U2604_FPS_BOOT_ID_PATH="$F/boot_id" \
    sh "$PERSIST_DIR/u2604-fps-lock.sh" --refresh-cache >/dev/null
assert_eq "$(wc -l < "$F/dumpsys_display.count" | tr -d ' ')" "3" "T92 --refresh-cache refreshes cache"

printf '\n=== T89/T90/T92 Test Summary: %d passed, %d failed ===\n' "$PASS" "$FAIL"
[[ "$FAIL" -eq 0 ]]

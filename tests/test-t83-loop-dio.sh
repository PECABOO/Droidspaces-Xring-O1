#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# T83 regression test: container-scoped loop queue & lazytime tuner
# (u2604-loop-tune.sh) and its fail-safe hook in u2604-host-gate.sh.
# Pure PC-side test using mock sysfs, /proc/mounts and mount wrapper.
# No adb, no root, no real loop device or mount is ever touched.
#
# shellcheck shell=sh

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
TUNE="$ROOT/host/ksu-module/u2604_mali_host/persist/u2604-loop-tune.sh"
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

for f in "$TUNE" "$GATE"; do
    if [ ! -f "$f" ]; then
        printf 'FATAL: missing script: %s\n' "$f"
        exit 1
    fi
done

TMPROOT=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t83.XXXXXX") || exit 1

new_case() {
    CASE_DIR=$(mktemp -d "$TMPROOT/case.XXXXXX") || exit 1
    P=$CASE_DIR/persist
    S=$CASE_DIR/sock
    R=$CASE_DIR/run
    SYS=$CASE_DIR/sys/block
    MOUNTS=$CASE_DIR/mounts
    STATE=$P/loop-tune.state
    MLOG=$CASE_DIR/mount.log
    MWRAP=$CASE_DIR/mock-mount.sh
    mkdir -p "$P" "$S" "$R" "$SYS"
    : > "$MOUNTS"
    : > "$MLOG"
    cat > "$MWRAP" <<EOF
#!/bin/sh
printf '%s\n' "\$*" >> "$MLOG"
exit 0
EOF
    chmod 0755 "$MWRAP"
}

add_mock_loop() {
    # add_mock_loop <name> <backing_file> <dio> <lbs> <ra_kb> <nr_req>
    _l=$1; _bf=$2; _dio=$3; _lbs=$4; _ra=$5; _nr=$6
    mkdir -p "$SYS/$_l/loop" "$SYS/$_l/queue"
    printf '%s\n' "$_bf" > "$SYS/$_l/loop/backing_file"
    printf '%s\n' "$_dio" > "$SYS/$_l/loop/dio"
    printf '%s\n' "$_lbs" > "$SYS/$_l/queue/logical_block_size"
    printf '%s\n' "$_lbs" > "$SYS/$_l/queue/physical_block_size"
    printf '%s\n' "$_ra" > "$SYS/$_l/queue/read_ahead_kb"
    printf '%s\n' "$_nr" > "$SYS/$_l/queue/nr_requests"
    printf '[none] mq-deadline kyber bfq\n' > "$SYS/$_l/queue/scheduler"
}

run_tune() {
    env \
        U2604_LOOP_PERSIST="$P" \
        U2604_LOOP_SYS_DIR="$SYS" \
        U2604_LOOP_MOUNTS_PATH="$MOUNTS" \
        U2604_LOOP_STATE_FILE="$STATE" \
        U2604_LOOP_MOUNT_CMD="$MWRAP" \
        U2604_LOOP_TUNE="${TUNE_ENV:-1}" \
        U2604_LOOP_RA_KB="${RA_ENV:-512}" \
        U2604_LOOP_LAZYTIME="${LT_ENV:-1}" \
        sh "$TUNE" "$@"
}

file_eq() {
    _fe_val=""
    [ -f "$1" ] || return 1
    IFS= read -r _fe_val < "$1" 2>/dev/null || return 1
    [ "$_fe_val" = "$2" ]
}

printf '== T83 loop DIO / queue / lazytime tuner ==\n'

# ---- 1. syntax & hygiene checks -------------------------------------------
if sh -n "$TUNE" && sh -n "$GATE"; then
    ok "sh -n syntax clean for u2604-loop-tune.sh and u2604-host-gate.sh"
else
    bad "sh -n failed"
fi
LEAK_PAT='/ho''me/hu'
if ! grep -q "$LEAK_PAT" "$TUNE" "$GATE"; then
    ok "zero hardcoded host home paths"
else
    bad "found host home path leak"
fi

# ---- 2. status + apply + idempotency + revert -----------------------------
new_case
TUNE_ENV=1
RA_ENV=512
LT_ENV=1
add_mock_loop loop52 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
add_mock_loop loop12 /data/apex/decompressed/com.android.resolv.apex 1 4096 128 63
printf '/dev/block/loop52 /mnt/Droidspaces/ubuntu2604 ext4 rw,seclabel,noatime,nodiratime,nodelalloc 0 0\n' > "$MOUNTS"

STATUS_OUT=$(run_tune --status ubuntu2604)
case "$STATUS_OUT" in
    *"dev=loop52"*"dio=1"*"lbs=4096"*"read_ahead_kb=128"*"nr_requests=128"*"lazytime=0"*)
        ok "--status reports exact loop52 fields" ;;
    *)
        bad "--status output unexpected: $STATUS_OUT" ;;
esac
case "$STATUS_OUT" in
    *"loop12"*) bad "--status leaked non-container apex loop12" ;;
    *) ok "--status ignores non-container apex loop12" ;;
esac

if run_tune --apply ubuntu2604 >/dev/null 2>&1; then
    ok "--apply exits 0"
else
    bad "--apply returned non-zero"
fi
if file_eq "$SYS/loop52/queue/read_ahead_kb" 512 && \
   file_eq "$SYS/loop52/queue/nr_requests" 128 && \
   file_eq "$SYS/loop12/queue/read_ahead_kb" 128; then
    ok "--apply tunes only loop52 read_ahead_kb=512, leaves nr_requests & loop12 untouched"
else
    bad "--apply values wrong"
fi
if grep -qxF -- "-o remount,lazytime /mnt/Droidspaces/ubuntu2604" "$MLOG"; then
    ok "--apply invokes mount -o remount,lazytime"
else
    bad "--apply missing remount,lazytime call: $(cat "$MLOG")"
fi

# Simulate mount now reflecting lazytime; re-entrant apply must NOT clobber state.
printf '/dev/block/loop52 /mnt/Droidspaces/ubuntu2604 ext4 rw,lazytime,seclabel,noatime,nodiratime 0 0\n' > "$MOUNTS"
: > "$MLOG"
run_tune --apply ubuntu2604 >/dev/null 2>&1
if [ ! -s "$MLOG" ] && grep -q 'ra_kb=128' "$STATE" && grep -q 'lazytime=0' "$STATE"; then
    ok "re-entrant --apply is idempotent and preserves original state"
else
    bad "re-entrant --apply clobbered state or remounted unnecessarily"
fi

if run_tune --revert ubuntu2604 >/dev/null 2>&1; then
    ok "--revert exits 0"
else
    bad "--revert returned non-zero"
fi
if file_eq "$SYS/loop52/queue/read_ahead_kb" 128 && \
   grep -qxF -- "-o remount,nolazytime /mnt/Droidspaces/ubuntu2604" "$MLOG" && \
   [ ! -e "$STATE" ]; then
    ok "--revert restores read_ahead_kb=128, runs nolazytime, removes state"
else
    bad "--revert did not cleanly restore (ra=$(cat "$SYS/loop52/queue/read_ahead_kb"), mlog=$(cat "$MLOG"))"
fi

# ---- 3. dio=0 honest warning (no unsafe online ioctl) ---------------------
new_case
add_mock_loop loop53 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 0 512 128 128
WARN_OUT=$(run_tune --apply ubuntu2604 2>&1)
case "$WARN_OUT" in
    *"dio=0"*"lbs=512"*)
        ok "--apply logs honest warning when dio=0 on lbs=512" ;;
    *)
        bad "expected honest dio=0 warning, got: $WARN_OUT" ;;
esac

# ---- 4. no-loop-tune sentinel ---------------------------------------------
new_case
add_mock_loop loop52 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
printf '/dev/block/loop52 /mnt/Droidspaces/ubuntu2604 ext4 rw,noatime 0 0\n' > "$MOUNTS"
: > "$P/no-loop-tune"
run_tune --apply ubuntu2604 >/dev/null 2>&1
if file_eq "$SYS/loop52/queue/read_ahead_kb" 128 && [ ! -s "$MLOG" ] && [ ! -e "$STATE" ]; then
    ok "no-loop-tune sentinel skips apply and state creation"
else
    bad "no-loop-tune sentinel was ignored"
fi

# ---- 5. U2604_LOOP_TUNE=0 -------------------------------------------------
new_case
add_mock_loop loop52 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
TUNE_ENV=0
run_tune --apply ubuntu2604 >/dev/null 2>&1
if file_eq "$SYS/loop52/queue/read_ahead_kb" 128 && [ ! -e "$STATE" ]; then
    ok "U2604_LOOP_TUNE=0 skips apply and state creation"
else
    bad "U2604_LOOP_TUNE=0 was ignored"
fi
TUNE_ENV=1

# ---- 6. read-only sysfs node is non-fatal ---------------------------------
new_case
add_mock_loop loop52 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
chmod 0444 "$SYS/loop52/queue/read_ahead_kb"
if run_tune --apply ubuntu2604 >/dev/null 2>&1 && run_tune --revert ubuntu2604 >/dev/null 2>&1; then
    ok "unwritable read_ahead_kb is non-fatal"
else
    bad "unwritable read_ahead_kb failed"
fi

# ---- 7. host-gate integration ---------------------------------------------
new_case
cp "$TUNE" "$P/u2604-loop-tune.sh"
chmod 0755 "$P/u2604-loop-tune.sh"
add_mock_loop loop52 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
printf '/dev/block/loop52 /mnt/Droidspaces/ubuntu2604 ext4 rw,noatime 0 0\n' > "$MOUNTS"
env \
    U2604_GATE_PERSIST="$P" \
    U2604_GATE_SOCK_DIR="$S" \
    U2604_GATE_RUN_DIR="$R" \
    U2604_GATE_DS_PIDFILE="$CASE_DIR/ubuntu2604.pid" \
    U2604_GATE_DS_MOUNT="$CASE_DIR/no-mount" \
    U2604_MM_TUNE=0 \
    U2604_LOOP_SYS_DIR="$SYS" \
    U2604_LOOP_MOUNTS_PATH="$MOUNTS" \
    U2604_LOOP_STATE_FILE="$STATE" \
    U2604_LOOP_MOUNT_CMD="$MWRAP" \
    sh "$GATE" --start-all >/dev/null 2>&1
if file_eq "$SYS/loop52/queue/read_ahead_kb" 512 && \
   grep -qxF -- "-o remount,lazytime /mnt/Droidspaces/ubuntu2604" "$MLOG"; then
    ok "host-gate --start-all invokes loop_tune_start"
else
    bad "host-gate --start-all did not apply loop tuning"
fi
printf '/dev/block/loop52 /mnt/Droidspaces/ubuntu2604 ext4 rw,lazytime,noatime 0 0\n' > "$MOUNTS"
env \
    U2604_GATE_PERSIST="$P" \
    U2604_GATE_SOCK_DIR="$S" \
    U2604_GATE_RUN_DIR="$R" \
    U2604_GATE_DS_PIDFILE="$CASE_DIR/ubuntu2604.pid" \
    U2604_GATE_DS_MOUNT="$CASE_DIR/no-mount" \
    U2604_MM_TUNE=0 \
    U2604_LOOP_SYS_DIR="$SYS" \
    U2604_LOOP_MOUNTS_PATH="$MOUNTS" \
    U2604_LOOP_STATE_FILE="$STATE" \
    U2604_LOOP_MOUNT_CMD="$MWRAP" \
    sh "$GATE" --stop-all >/dev/null 2>&1
if file_eq "$SYS/loop52/queue/read_ahead_kb" 128 && \
   grep -qxF -- "-o remount,nolazytime /mnt/Droidspaces/ubuntu2604" "$MLOG" && \
   [ ! -e "$STATE" ]; then
    ok "host-gate --stop-all invokes loop_tune_stop and restores state"
else
    bad "host-gate --stop-all did not revert loop tuning"
fi

# ---- 7b. detached loop & reused loop revert safety (A4) -------------------
new_case
add_mock_loop loop54 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
printf '/dev/block/loop54 /mnt/Droidspaces/ubuntu2604 ext4 rw,noatime 0 0\n' > "$MOUNTS"
run_tune --apply ubuntu2604 >/dev/null 2>&1
# Simulate detach: remove backing_file and mount entry
rm -f "$SYS/loop54/loop/backing_file"
: > "$MOUNTS"
run_tune --revert ubuntu2604 >/dev/null 2>&1
if file_eq "$SYS/loop54/queue/read_ahead_kb" 128 && [ ! -e "$STATE" ]; then
    ok "--revert cleans detached loop state and restores read_ahead_kb"
else
    bad "--revert leaked detached loop state or failed to restore read_ahead_kb"
fi

new_case
add_mock_loop loop55 /data/local/Droidspaces/Containers/ubuntu2604/rootfs.img 1 4096 128 128
printf '/dev/block/loop55 /mnt/Droidspaces/ubuntu2604 ext4 rw,noatime 0 0\n' > "$MOUNTS"
run_tune --apply ubuntu2604 >/dev/null 2>&1
# Simulate loop device reuse by another APEX
printf '/data/apex/decompressed/other.apex\n' > "$SYS/loop55/loop/backing_file"
printf '/dev/block/loop55 /apex/other ext4 rw,lazytime 0 0\n' > "$MOUNTS"
: > "$MLOG"
run_tune --revert ubuntu2604 >/dev/null 2>&1
if file_eq "$SYS/loop55/queue/read_ahead_kb" 512 && [ ! -s "$MLOG" ] && [ ! -e "$STATE" ]; then
    ok "--revert skips reused loop device & drops stale state"
else
    bad "--revert touched reused loop device or kept stale state"
fi

# ---- 7c. installer wiring check (A3) --------------------------------------
if grep -q 'u2604-loop-tune.sh' "$ROOT/host/ksu-module/u2604_mali_host/customize.sh" && \
   grep -q 'u2604-loop-tune.sh' "$ROOT/host/ksu-module/u2604_mali_host/service.sh"; then
    ok "u2604-loop-tune.sh wired into customize.sh and service.sh"
else
    bad "u2604-loop-tune.sh missing from customize.sh or service.sh"
fi

# ---- 8. invalid arg exits 2 -----------------------------------------------
if run_tune --bogus >/dev/null 2>&1; then
    bad "invalid arg should fail"
else
    ok "invalid arg exits non-zero"
fi

printf 'T83 loop-dio: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

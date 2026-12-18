#!/usr/bin/env bash
#
# test-gpufreq-boostd.sh — PC unit/integration tests for u2604-gpufreq-boostd.
#
# Compiles the real daemon for the host and (when available) statically for
# aarch64 with -O2 -Wall -Wextra -Werror, then runs the actual host binary
# against a fake sysfs tree via --root to prove:
#   * BOOST_MED -> BOOST_HIGH coordinated GPU/DDR/L3 programming and 1200 MHz
#     unlock/restore;
#   * GPU thermal hysteresis latch (72 C drop, stays MED at 71.5 C, recovers
#     only below 71 C) with no rapid re-entry flapping;
#   * battery fail-closed guard at >=41.0 C, hold at 40.5 C, resume <=40.0 C;
#   * SoC fail-closed guard at >=75.0 C, hold at 73.0 C, resume <=72.0 C;
#   * screen-off restore to stock and container-stopped idle behavior.
#
# Runs entirely on the PC in a temporary directory; never touches a device.

set -euo pipefail

STAGE_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SRC="$STAGE_ROOT/host/gpufreq-boost/u2604-gpufreq-boostd.c"
TEST_SELF="$STAGE_ROOT/tests/test-gpufreq-boostd.sh"

pass=0
fail=0
ok() {
    printf '  [PASS] %s\n' "$1"
    pass=$((pass + 1))
}
bad() {
    printf '  [FAIL] %s\n' "$1"
    fail=$((fail + 1))
}
assert_eq() {
    local desc=$1 got=$2 want=$3
    if [ "$got" = "$want" ]; then ok "$desc"; else bad "$desc (got=$got want=$want)"; fi
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-gpufreq-test.XXXXXX")
DPID=""
cleanup() {
    if [ -n "$DPID" ] && [ -d "/proc/$DPID" ]; then
        kill -TERM "$DPID" 2>/dev/null || true
        wait "$DPID" 2>/dev/null || true
    fi
    rm -rf -- "$TMP"
}
trap cleanup EXIT

echo "== 0. compile and static checks =="
BIN="$TMP/u2604-gpufreq-boostd-host"
if gcc -O2 -Wall -Wextra -Werror -o "$BIN" "$SRC"; then
    ok "host compile -O2 -Wall -Wextra -Werror"
else
    bad "host compile -O2 -Wall -Wextra -Werror"
    exit 1
fi
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    A64="$TMP/u2604-gpufreq-boostd-aarch64"
    if aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror -o "$A64" "$SRC"; then
        ok "aarch64 static compile -O2 -static -Wall -Wextra -Werror"
        assert_eq "aarch64 binary is statically linked AArch64" \
            "$(file -b "$A64" | grep -c 'ARM aarch64.*statically linked')" "1"
    else
        bad "aarch64 static compile -O2 -static -Wall -Wextra -Werror"
    fi
else
    echo "  [info] aarch64-linux-gnu-gcc not installed; cross-compile skipped"
fi
if grep -qE 'pk[i]ll[[:space:]]+-f|kill[a]ll' "$TEST_SELF"; then
    bad "test script contains pattern-kill command"
else
    ok "test script uses exact-PID kill only"
fi
if grep -q 'SOC_TEMP_FAIL_MC.*75000\|SOC_TEMP_FAIL_MC          75000' "$SRC" &&
   grep -q 'BATT_TEMP_FAIL_MC.*41000\|BATT_TEMP_FAIL_MC         41000' "$SRC" &&
   grep -q 'GPU_TEMP_HIGH_RESUME_MC.*71000\|GPU_TEMP_HIGH_RESUME_MC   71000' "$SRC"; then
    ok "hardware-contract thermal thresholds present"
else
    bad "hardware-contract thermal thresholds missing"
fi

ROOT=""
STATUS=""
DPIDFILE=""
DPID=""

setval() {
    local path=$1 val=$2 tmp
    tmp="$path.tmp.$$"
    printf '%s\n' "$val" > "$tmp"
    mv -f -- "$tmp" "$path"
}

getval() {
    tr -d '[:space:]' < "$1"
}

status_val() {
    local key=$1 file=${2:-$STATUS}
    awk -F= -v k="$key" '$1 == k { print $2; exit }' "$file" 2>/dev/null || true
}

wait_status() {
    local key=$1 want=$2 timeout=${3:-60} i=0
    while [ "$i" -lt "$timeout" ]; do
        if [ -f "$STATUS" ] && [ "$(status_val "$key")" = "$want" ]; then
            return 0
        fi
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

wait_status_not() {
    local key=$1 avoid=$2 timeout=${3:-60} i=0 val
    while [ "$i" -lt "$timeout" ]; do
        if [ -f "$STATUS" ]; then
            val=$(status_val "$key")
            if [ -n "$val" ] && [ "$val" != "$avoid" ]; then
                return 0
            fi
        fi
        sleep 0.1
        i=$((i + 1))
    done
    return 1
}

make_root() {
    local root=$1
    mkdir -p \
        "$root/sys/class/devfreq/gpufreq/dynamic" \
        "$root/sys/devices/platform/soc/e9f80000.gpu" \
        "$root/sys/devices/virtual/thermal/thermal_message" \
        "$root/sys/class/devfreq/ddr_devfreq" \
        "$root/sys/class/devfreq/l3_devfreq" \
        "$root/sys/class/backlight/panel0-backlight" \
        "$root/sys/class/power_supply/battery" \
        "$root/sys/class/thermal/thermal_zone0" \
        "$root/sys/class/thermal/thermal_zone1" \
        "$root/sys/class/thermal/thermal_zone2" \
        "$root/data/adb/u2604-mali-host" \
        "$root/data/local/tmp/mb-sock-ubuntu2604" \
        "$root/data/local/Droidspaces/Pids"
    setval "$root/sys/class/devfreq/gpufreq/dynamic/util" 100
    setval "$root/sys/class/devfreq/gpufreq/cur_freq" 806400000
    setval "$root/sys/class/devfreq/gpufreq/max_freq" 960000000
    setval "$root/sys/class/devfreq/gpufreq/dynamic/user_freq" 0
    setval "$root/sys/class/devfreq/gpufreq/dynamic/user_valid" 0
    setval "$root/sys/devices/platform/soc/e9f80000.gpu/dvfs_period" 100
    setval "$root/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit" 2
    setval "$root/sys/class/devfreq/ddr_devfreq/min_freq" 836000000
    setval "$root/sys/class/devfreq/ddr_devfreq/cur_freq" 836000000
    setval "$root/sys/class/devfreq/ddr_devfreq/max_freq" 9600000000
    setval "$root/sys/class/devfreq/l3_devfreq/min_freq" 238740000
    setval "$root/sys/class/devfreq/l3_devfreq/cur_freq" 238740000
    setval "$root/sys/class/devfreq/l3_devfreq/max_freq" 1593600000
    setval "$root/sys/class/backlight/panel0-backlight/brightness" 100
    setval "$root/sys/class/power_supply/battery/temp" 380
    printf 'gpu-ss-max\n' > "$root/sys/class/thermal/thermal_zone0/type"
    setval "$root/sys/class/thermal/thermal_zone0/temp" 60000
    printf 'shell-thermal\n' > "$root/sys/class/thermal/thermal_zone1/type"
    setval "$root/sys/class/thermal/thermal_zone1/temp" 35000
    printf 'soc-thermal\n' > "$root/sys/class/thermal/thermal_zone2/type"
    setval "$root/sys/class/thermal/thermal_zone2/temp" 55000
    printf '%s\n' "$$" > "$root/data/local/Droidspaces/Pids/ubuntu2604.pid"
}

start_daemon() {
    local root=$1
    : > "$STATUS"
    "$BIN" --root "$root" --status "$STATUS" --pidfile "$DPIDFILE" \
        >/dev/null 2>&1 &
    DPID=$!
    sleep 0.15
    if [ -d "/proc/$DPID" ]; then ok "daemon started (pid=$DPID)"; else bad "daemon failed to start"; fi
}

stop_daemon() {
    if [ -n "$DPID" ] && [ -d "/proc/$DPID" ]; then
        kill -TERM "$DPID" 2>/dev/null || true
        if wait "$DPID" 2>/dev/null; then ok "daemon exited cleanly on SIGTERM"; else bad "daemon exit status on SIGTERM"; fi
    fi
    DPID=""
}

assert_stock_restored() {
    local root=$1 tag=$2
    assert_eq "$tag: user_valid=0" "$(getval "$root/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
    assert_eq "$tag: user_freq=0" "$(getval "$root/sys/class/devfreq/gpufreq/dynamic/user_freq")" "0"
    assert_eq "$tag: max_freq=stock 960MHz" "$(getval "$root/sys/class/devfreq/gpufreq/max_freq")" "960000000"
    assert_eq "$tag: gpu_limit=stock 2" "$(getval "$root/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
    assert_eq "$tag: dvfs_period=stock 100" "$(getval "$root/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "100"
    assert_eq "$tag: ddr min=stock" "$(getval "$root/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"
    assert_eq "$tag: l3 min=stock" "$(getval "$root/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
}

echo "== 1. thermal hysteresis + fail-closed SoC/battery guards =="
ROOT="$TMP/root-a"
STATUS="$TMP/status-a"
DPIDFILE="$TMP/pid-a"
make_root "$ROOT"
start_daemon "$ROOT"

if wait_status state BOOST_HIGH 60; then ok "initial BOOST_HIGH reached"; else bad "initial BOOST_HIGH reached"; fi
assert_eq "BOOST_HIGH user_valid=1" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "1"
assert_eq "BOOST_HIGH user_freq=1200MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "1200000000"
assert_eq "BOOST_HIGH max_freq=1200MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "1200000000"
assert_eq "BOOST_HIGH gpu_limit=0 unlocked" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "0"
assert_eq "BOOST_HIGH dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
assert_eq "BOOST_HIGH ddr min=9600" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "9600000000"
assert_eq "BOOST_HIGH l3 min=1593.6" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1593600000"
assert_eq "status reports batt_temp_mc=38000" "$(status_val batt_temp_mc)" "38000"
assert_eq "status reports soc_temp_mc=55000" "$(status_val soc_temp_mc)" "55000"
assert_eq "status reports container_up=1" "$(status_val container_up)" "1"

# 72 C trips BOOST_HIGH -> BOOST_MED and latches until <71 C.
setval "$ROOT/sys/class/thermal/thermal_zone0/temp" 72000
if wait_status state BOOST_MED 30; then ok "gpu 72C drops HIGH->MED"; else bad "gpu 72C drops HIGH->MED"; fi
assert_eq "MED thermal_high_latched=1" "$(status_val thermal_high_latched)" "1"
assert_eq "MED restores max_freq=960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "MED restores gpu_limit=2" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
assert_eq "MED user_valid=1" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "1"
assert_eq "MED user_freq=806.4MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "806400000"
assert_eq "MED ddr min=6400" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "6400000000"
assert_eq "MED l3 min=1132.8" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1132800000"
setval "$ROOT/sys/class/thermal/thermal_zone0/temp" 71500
sleep 0.9
assert_eq "71.5C stays latched in MED (no flap)" "$(status_val state)" "BOOST_MED"
assert_eq "high_entries still 1 at 71.5C" "$(status_val high_entries)" "1"
assert_eq "71.5C high latch still set" "$(status_val thermal_high_latched)" "1"
setval "$ROOT/sys/class/thermal/thermal_zone0/temp" 70500
if wait_status state BOOST_HIGH 30; then ok "70.5C clears latch and re-enters HIGH"; else bad "70.5C clears latch and re-enters HIGH"; fi
assert_eq "high_entries incremented to 2" "$(status_val high_entries)" "2"
assert_eq "re-entered HIGH max_freq=1200MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "1200000000"

# Battery 41.0 C fail-closed guard.
setval "$ROOT/sys/class/power_supply/battery/temp" 410
if wait_status state THERMAL_COOLDOWN 30; then ok "batt 41.0C enters THERMAL_COOLDOWN"; else bad "batt 41.0C enters THERMAL_COOLDOWN"; fi
assert_eq "batt guard reason=batt" "$(status_val thermal_guard_reason)" "batt"
assert_eq "batt guard thermal_guard=1" "$(status_val thermal_guard)" "1"
assert_eq "batt guard reports batt_temp_mc=41000" "$(status_val batt_temp_mc)" "41000"
assert_stock_restored "$ROOT" "batt guard"
setval "$ROOT/sys/class/power_supply/battery/temp" 405
setval "$ROOT/sys/class/thermal/thermal_zone0/temp" 60000
sleep 0.9
assert_eq "batt 40.5C stays in cooldown (hysteresis)" "$(status_val state)" "THERMAL_COOLDOWN"
assert_eq "batt 40.5C reason still batt" "$(status_val thermal_guard_reason)" "batt"
setval "$ROOT/sys/class/power_supply/battery/temp" 400
if wait_status thermal_guard 0 40; then ok "batt 40.0C clears fail-closed guard"; else bad "batt 40.0C clears fail-closed guard"; fi
if wait_status state BOOST_HIGH 60; then ok "boost re-engages after battery cooldown"; else bad "boost re-engages after battery cooldown"; fi

# SoC 75.0 C fail-closed guard.
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 75000
if wait_status state THERMAL_COOLDOWN 30; then ok "SoC 75.0C enters THERMAL_COOLDOWN"; else bad "SoC 75.0C enters THERMAL_COOLDOWN"; fi
assert_eq "SoC guard reason=soc" "$(status_val thermal_guard_reason)" "soc"
assert_eq "SoC guard reports soc_temp_mc=75000" "$(status_val soc_temp_mc)" "75000"
assert_stock_restored "$ROOT" "SoC guard"
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 73000
sleep 0.9
assert_eq "SoC 73.0C stays in cooldown (hysteresis)" "$(status_val state)" "THERMAL_COOLDOWN"
assert_eq "SoC 73.0C reason still soc" "$(status_val thermal_guard_reason)" "soc"
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 72000
if wait_status thermal_guard 0 40; then ok "SoC 72.0C clears fail-closed guard"; else bad "SoC 72.0C clears fail-closed guard"; fi
stop_daemon

echo "== 2. screen-off restores stock and idles =="
ROOT="$TMP/root-b"
STATUS="$TMP/status-b"
DPIDFILE="$TMP/pid-b"
make_root "$ROOT"
start_daemon "$ROOT"
if wait_status state BOOST_HIGH 60; then ok "screen-off test reached BOOST_HIGH"; else bad "screen-off test reached BOOST_HIGH"; fi
setval "$ROOT/sys/class/backlight/panel0-backlight/brightness" 0
if wait_status screen_off 1 30; then ok "screen-off detected"; else bad "screen-off detected"; fi
assert_eq "screen-off state=IDLE" "$(status_val state)" "IDLE"
assert_stock_restored "$ROOT" "screen-off"
sleep 0.4
assert_eq "screen-off stays IDLE without boost" "$(status_val state)" "IDLE"
stop_daemon

echo "== 3. container-stopped idle behavior =="
ROOT="$TMP/root-c"
STATUS="$TMP/status-c"
DPIDFILE="$TMP/pid-c"
make_root "$ROOT"
rm -f "$ROOT/data/local/Droidspaces/Pids/ubuntu2604.pid"
start_daemon "$ROOT"
if wait_status container_up 0 30; then ok "container-stopped detected"; else bad "container-stopped detected"; fi
assert_eq "container-stopped state=IDLE" "$(status_val state)" "IDLE"
assert_eq "container-stopped screen_off=0" "$(status_val screen_off)" "0"
assert_eq "container-stopped boost_entries=0" "$(status_val boost_entries)" "0"
assert_stock_restored "$ROOT" "container-stopped"
sleep 0.5
assert_eq "container-stopped never enters boost under high util" "$(status_val state)" "IDLE"
assert_eq "container-stopped high_entries=0" "$(status_val high_entries)" "0"
stop_daemon

echo
echo "================ tests: $pass passed, $fail failed ================"
[ "$fail" -eq 0 ]

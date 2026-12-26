#!/usr/bin/env bash
#
# test-gpufreq-boostd.sh — PC unit/integration tests for u2604-gpufreq-boostd.
#
# Compiles the real daemon for the host and (when available) statically for
# aarch64 with -O2 -Wall -Wextra -Werror, then runs the actual host binary
# against a fake sysfs tree via --root to prove:
#   * BOOST_MED -> BOOST_MID/BOOST_HIGH coordinated GPU/DDR/L3 programming and 1200 MHz
#     unlock/restore;
#   * GPU thermal hysteresis latch (72 C drop, stays MED at 71.5 C, recovers
#     only below 71 C) with no rapid re-entry flapping;
#   * battery fail-closed guard at >=41.0 C, hold at 40.5 C, resume <=40.0 C;
#   * SoC fail-closed guard at >=75.0 C, hold at 73.0 C, resume <=72.0 C;
#   * screen-off restore to stock and container-stopped idle behavior;
#   * v3.3 bright-foreground 70 ms IDLE poll / dvfs_period=20, low-frequency
#     saturation fast-path (208.9 MHz @ 95% -> ACTIVE_DVFS + 441.6 MHz pulse),
#     recalibrated shell thresholds (45/47/49 C) with soft step-down, env
#     overrides and 50000 mC clamps;
#   * v3.4 screen-on DDR 4200 MHz awake floor + exact stock restore on
#     screen-off/container-stop/hard-guard/exit, GPU 65-80% BOOST_MID band
#     (960 MHz / DDR 8533 / L3 1440, <60% back to BOOST_MED, demand>=640 to
#     BOOST_HIGH), and SoC 70 C / battery 40.5 C warm pre-cap (clear at
#     67 C / 39.5 C) blocking MED/MID/HIGH without thermal_guard=1.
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
if gcc -O2 -Wall -Wextra -Werror -fsanitize=address,undefined -o "$BIN" "$SRC"; then
    ok "host compile -O2 -Wall -Wextra -Werror -fsanitize=address,undefined"
else
    bad "host compile -O2 -Wall -Wextra -Werror -fsanitize=address,undefined"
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
if grep -q 'SHELL_TEMP_HIGH_MAX_MC.*45000' "$SRC" &&
   grep -q 'SHELL_TEMP_MED_MAX_MC.*47000' "$SRC" &&
   grep -q 'SHELL_TEMP_CUTOFF_MC.*49000' "$SRC" &&
   grep -q 'SHELL_TEMP_HARD_CEILING_MC.*50000' "$SRC" &&
   grep -q 'version=3.4' "$SRC"; then
    ok "v3.4 shell thresholds, 50000 mC ceiling and status version present"
else
    bad "v3.3 shell thresholds, ceiling or status version missing"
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
    printf '208900000 278530000 334230000 441600000 556800000 672000000 806400000 960000000 1075200000 1200000000\n' \
        > "$root/sys/class/devfreq/gpufreq/available_frequencies"
    setval "$root/sys/devices/platform/soc/e9f80000.gpu/dvfs_period" 100
    setval "$root/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit" 2
    setval "$root/sys/class/devfreq/ddr_devfreq/min_freq" 836000000
    setval "$root/sys/class/devfreq/ddr_devfreq/cur_freq" 836000000
    setval "$root/sys/class/devfreq/ddr_devfreq/max_freq" 9600000000
    printf '836000000 1672000000 2133000000 2750000000 3608000000 4200000000 5472000000 6400000000 8533000000 9600000000\n' \
        > "$root/sys/class/devfreq/ddr_devfreq/available_frequencies"
    setval "$root/sys/class/devfreq/l3_devfreq/min_freq" 238740000
    setval "$root/sys/class/devfreq/l3_devfreq/cur_freq" 238740000
    setval "$root/sys/class/devfreq/l3_devfreq/max_freq" 1593600000
    printf '238740000 334230000 417790000 595200000 768000000 940800000 1132800000 1286400000 1440000000 1593600000\n' \
        > "$root/sys/class/devfreq/l3_devfreq/available_frequencies"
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

# 72 C trips BOOST_HIGH -> BOOST_MID (util 100 >= 65%) and latches until <71 C.
setval "$ROOT/sys/class/thermal/thermal_zone0/temp" 72000
if wait_status state BOOST_MID 30; then ok "gpu 72C drops HIGH->MID (util 100)"; else bad "gpu 72C drops HIGH->MID (util 100)"; fi
assert_eq "MID thermal_high_latched=1" "$(status_val thermal_high_latched)" "1"
assert_eq "MID restores max_freq=960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "MID restores gpu_limit=2" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
assert_eq "MID user_valid=1" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "1"
assert_eq "MID user_freq=960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "960000000"
assert_eq "MID ddr min=8533" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "8533000000"
assert_eq "MID l3 min=1440" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1440000000"
setval "$ROOT/sys/class/thermal/thermal_zone0/temp" 71500
sleep 0.9
assert_eq "71.5C stays latched in MID (no flap)" "$(status_val state)" "BOOST_MID"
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
setval "$ROOT/sys/class/power_supply/battery/temp" 395
if wait_status warm_guard 0 40; then ok "batt 39.5C clears warm pre-cap"; else bad "batt 39.5C clears warm pre-cap"; fi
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

echo "== 4. low-frequency saturation fast-path + ACTIVE_DVFS DDR/L3 floors =="
ROOT="$TMP/root-d"
STATUS="$TMP/status-d"
DPIDFILE="$TMP/pid-d"
make_root "$ROOT"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 208900000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 69
start_daemon "$ROOT"
if wait_status version 3.4 30; then ok "status version=3.4"; else bad "status version=3.4"; fi
assert_eq "idle 208.9MHz@69% stays IDLE" "$(status_val state)" "IDLE"
assert_eq "bright-foreground IDLE keeps dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
assert_eq "bright-foreground IDLE default poll 70ms" "$(status_val idle_poll_ms)" "70"
assert_eq "idle keeps awake DDR 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "idle keeps stock L3 min" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
sleep 0.5
assert_eq "anti-ping-pong idle still IDLE" "$(status_val state)" "IDLE"
assert_eq "anti-ping-pong user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 95
if wait_status state ACTIVE_DVFS 30; then ok "208.9MHz@95% enters ACTIVE_DVFS immediately"; else bad "208.9MHz@95% enters ACTIVE_DVFS immediately"; fi
assert_eq "low-freq fast-path pulses user_freq=441.6MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "441600000"
assert_eq "low-freq fast-path user_valid=1" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "1"
assert_eq "ACTIVE_DVFS pulse_active=1" "$(status_val pulse_active)" "1"
assert_eq "ACTIVE_DVFS ddr min=awake 4200MHz" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "ACTIVE_DVFS l3 min=768MHz" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "768000000"
assert_eq "ACTIVE_DVFS dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 441600000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 60
if wait_status pulse_active 0 30; then ok "pulse released after kernel follows"; else bad "pulse released after kernel follows"; fi
assert_eq "pulse release user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
assert_eq "pulse release user_freq=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "0"
assert_eq "pulse release keeps ACTIVE_DVFS floors" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 208900000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 69
if wait_status state IDLE 60; then ok "ACTIVE_DVFS returns to IDLE after hold"; else bad "ACTIVE_DVFS returns to IDLE after hold"; fi
assert_eq "IDLE release ddr min=awake 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "IDLE release l3 min=stock" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
assert_eq "IDLE still dvfs_period=20 in foreground" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
stop_daemon

echo "== 5. shell thermal recalibration + soft step-down =="
ROOT="$TMP/root-e"
STATUS="$TMP/status-e"
DPIDFILE="$TMP/pid-e"
make_root "$ROOT"
start_daemon "$ROOT"
if wait_status state BOOST_HIGH 60; then ok "shell test reached BOOST_HIGH"; else bad "shell test reached BOOST_HIGH"; fi
assert_eq "shell thresholds default HIGH/MED/CUTOFF=45000/47000/49000" \
    "$(status_val shell_high_max_mc)/$(status_val shell_med_max_mc)/$(status_val shell_cutoff_mc)" "45000/47000/49000"
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 43500
sleep 0.5
assert_eq "shell 43.5C stays BOOST_HIGH (no v3.2 cliff)" "$(status_val state)" "BOOST_HIGH"
assert_eq "shell 43.5C keeps max_freq=1200MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "1200000000"
assert_eq "shell 43.5C thermal_guard=0" "$(status_val thermal_guard)" "0"
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 45000
if wait_status state BOOST_MID 30; then ok "shell 45.0C drops HIGH->MID (util 100)"; else bad "shell 45.0C drops HIGH->MID (util 100)"; fi
assert_eq "shell 45C thermal_high_latched=1" "$(status_val thermal_high_latched)" "1"
assert_eq "shell 45C dvfs_period stays 20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 47000
if wait_status state ACTIVE_DVFS 30; then ok "shell 47.0C drops MED->ACTIVE_DVFS"; else bad "shell 47.0C drops MED->ACTIVE_DVFS"; fi
assert_eq "shell 47C thermal_med_latched=1" "$(status_val thermal_med_latched)" "1"
assert_eq "shell 47C max_freq=stock 960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "shell 47C gpu_limit=stock 2" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
assert_eq "shell 47C user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
assert_eq "shell 47C dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
assert_eq "shell 47C ddr min=awake 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "shell 47C l3 min=768MHz" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "768000000"
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 49000
if wait_status thermal_guard_reason shell_soft 30; then ok "shell 49.0C enters shell_soft"; else bad "shell 49.0C enters shell_soft"; fi
assert_eq "shell 49C state=ACTIVE_DVFS" "$(status_val state)" "ACTIVE_DVFS"
assert_eq "shell 49C shell_soft=1" "$(status_val shell_soft)" "1"
assert_eq "shell 49C thermal_guard=0" "$(status_val thermal_guard)" "0"
assert_eq "shell 49C max_freq=stock 960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "shell 49C user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
assert_eq "shell 49C dvfs_period stays 20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
assert_eq "shell 49C ddr min=awake 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "shell 49C l3 min=768MHz" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "768000000"
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 43500
if wait_status shell_soft 0 30; then ok "shell <44C clears shell_soft"; else bad "shell <44C clears shell_soft"; fi
if wait_status state BOOST_HIGH 60; then ok "boost re-engages after shell recovery"; else bad "boost re-engages after shell recovery"; fi
assert_eq "shell recovery dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
stop_daemon

echo "== 6. env overrides and safe clamps =="
ROOT="$TMP/root-f"
STATUS="$TMP/status-f"
DPIDFILE="$TMP/pid-f"
make_root "$ROOT"
: > "$STATUS"
U2604_GPUFREQ_IDLE_POLL_MS=999 \
U2604_GPUFREQ_SHELL_HIGH_MAX_MC=46000 \
U2604_GPUFREQ_SHELL_CUTOFF_MC=99999 \
"$BIN" --root "$ROOT" --status "$STATUS" --pidfile "$DPIDFILE" \
    >/dev/null 2>&1 &
DPID=$!
sleep 0.15
if [ -d "/proc/$DPID" ]; then ok "env-override daemon started (pid=$DPID)"; else bad "env-override daemon failed to start"; fi
if wait_status version 3.4 30; then ok "env-override status version=3.4"; else bad "env-override status version=3.4"; fi
assert_eq "IDLE_POLL_MS=999 clamps to 250" "$(status_val idle_poll_ms)" "250"
assert_eq "shell HIGH_MAX env override 46000" "$(status_val shell_high_max_mc)" "46000"
assert_eq "shell MED_MAX stays default 47000" "$(status_val shell_med_max_mc)" "47000"
assert_eq "shell CUTOFF env 99999 clamps to 50000" "$(status_val shell_cutoff_mc)" "50000"
if wait_status state BOOST_HIGH 60; then ok "env-override daemon reaches BOOST_HIGH"; else bad "env-override daemon reaches BOOST_HIGH"; fi
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 45500
sleep 0.5
assert_eq "env HIGH_MAX=46000 keeps 45.5C in BOOST_HIGH" "$(status_val state)" "BOOST_HIGH"
setval "$ROOT/sys/class/thermal/thermal_zone1/temp" 46000
if wait_status state BOOST_MID 30; then ok "env HIGH_MAX=46000 demotes at 46.0C"; else bad "env HIGH_MAX=46000 demotes at 46.0C"; fi
stop_daemon
ROOT="$TMP/root-g"
STATUS="$TMP/status-g"
DPIDFILE="$TMP/pid-g"
make_root "$ROOT"
: > "$STATUS"
U2604_GPUFREQ_IDLE_POLL_MS=5 \
"$BIN" --root "$ROOT" --status "$STATUS" --pidfile "$DPIDFILE" \
    >/dev/null 2>&1 &
DPID=$!
sleep 0.15
if [ -d "/proc/$DPID" ]; then ok "lower-clamp daemon started (pid=$DPID)"; else bad "lower-clamp daemon failed to start"; fi
if wait_status version 3.4 30; then ok "lower-clamp status version=3.4"; else bad "lower-clamp status version=3.4"; fi
assert_eq "IDLE_POLL_MS=5 clamps to 50" "$(status_val idle_poll_ms)" "50"
stop_daemon

echo "== 7. v3.4 awake DDR 4200 floor lifecycle =="
ROOT="$TMP/root-h"
STATUS="$TMP/status-h"
DPIDFILE="$TMP/pid-h"
make_root "$ROOT"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 208900000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 69
start_daemon "$ROOT"
if wait_status version 3.4 30; then ok "awake-floor status version=3.4"; else bad "awake-floor status version=3.4"; fi
if wait_status state IDLE 30; then ok "screen-on IDLE baseline"; else bad "screen-on IDLE baseline"; fi
assert_eq "screen-on IDLE holds DDR 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "screen-on IDLE keeps stock L3" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 95
if wait_status state ACTIVE_DVFS 30; then ok "screen-on ACTIVE_DVFS reached"; else bad "screen-on ACTIVE_DVFS reached"; fi
assert_eq "screen-on ACTIVE holds DDR 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "screen-on ACTIVE holds L3 768 floor" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "768000000"
setval "$ROOT/sys/class/backlight/panel0-backlight/brightness" 0
if wait_status screen_off 1 30; then ok "screen-off during awake test"; else bad "screen-off during awake test"; fi
assert_eq "screen-off restores stock DDR 836" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"
assert_eq "screen-off restores stock L3 238.7" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
setval "$ROOT/sys/class/backlight/panel0-backlight/brightness" 100
if wait_status screen_off 0 80; then ok "screen-on resumes after screen-off"; else bad "screen-on resumes after screen-off"; fi
if wait_status state ACTIVE_DVFS 30; then ok "wake re-enters ACTIVE_DVFS"; else bad "wake re-enters ACTIVE_DVFS"; fi
assert_eq "wake holds DDR 4200 floor again" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
kill -TERM "$DPID" 2>/dev/null || true
if wait "$DPID" 2>/dev/null; then ok "awake-floor daemon exited on SIGTERM"; else bad "awake-floor daemon exit"; fi
DPID=""
assert_eq "exit restores stock DDR 836" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"
assert_eq "exit restores stock L3 238.7" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"

ROOT="$TMP/root-h2"
STATUS="$TMP/status-h2"
DPIDFILE="$TMP/pid-h2"
make_root "$ROOT"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 208900000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 95
start_daemon "$ROOT"
if wait_status state ACTIVE_DVFS 30; then ok "stop-test ACTIVE_DVFS reached"; else bad "stop-test ACTIVE_DVFS reached"; fi
assert_eq "stop-test holds DDR 4200 floor" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
rm -f "$ROOT/data/local/Droidspaces/Pids/ubuntu2604.pid"
if wait_status container_up 0 30; then ok "container-stop detected during awake test"; else bad "container-stop detected during awake test"; fi
assert_eq "container-stop restores stock DDR 836" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"
assert_eq "container-stop restores stock L3 238.7" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
stop_daemon

echo "== 8. v3.4 GPU 65-80% BOOST_MID band =="
ROOT="$TMP/root-m"
STATUS="$TMP/status-m"
DPIDFILE="$TMP/pid-m"
make_root "$ROOT"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 806400000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 70
start_daemon "$ROOT"
if wait_status state BOOST_MID 30; then ok "util 70% enters BOOST_MID"; else bad "util 70% enters BOOST_MID"; fi
assert_eq "MID user_valid=1" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "1"
assert_eq "MID user_freq=960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "960000000"
assert_eq "MID max_freq=stock 960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "MID gpu_limit=stock 2 (no unlock write)" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
assert_eq "MID dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
assert_eq "MID ddr min=8533" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "8533000000"
assert_eq "MID l3 min=1440" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1440000000"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 960000000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 61
sleep 0.4
assert_eq "MID util 61 stays BOOST_MID (hysteresis)" "$(status_val state)" "BOOST_MID"
assert_eq "MID util 61 keeps user_freq=960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "960000000"
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 59
if wait_status state BOOST_MED 30; then ok "util 59% drops MID->MED"; else bad "util 59% drops MID->MED"; fi
assert_eq "MED user_freq=806.4MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "806400000"
assert_eq "MED max_freq=960MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "MED gpu_limit=2" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
assert_eq "MED ddr min=6400" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "6400000000"
assert_eq "MED l3 min=1132.8" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1132800000"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 806400000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 70
if wait_status state BOOST_MID 30; then ok "util 70% re-enters BOOST_MID from MED"; else bad "util 70% re-enters BOOST_MID from MED"; fi
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 960000000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 90
if wait_status state BOOST_HIGH 30; then ok "MID demand>=640 promotes BOOST_HIGH"; else bad "MID demand>=640 promotes BOOST_HIGH"; fi
assert_eq "HIGH user_freq=1200MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "1200000000"
assert_eq "HIGH max_freq=1200MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "1200000000"
assert_eq "HIGH gpu_limit=0 unlocked" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "0"
assert_eq "HIGH ddr min=9600" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "9600000000"
assert_eq "HIGH l3 min=1593.6" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1593600000"
stop_daemon

ROOT="$TMP/root-m2"
STATUS="$TMP/status-m2"
DPIDFILE="$TMP/pid-m2"
make_root "$ROOT"
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 806400000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 70
start_daemon "$ROOT"
if wait_status state BOOST_MID 30; then ok "demote-test BOOST_MID reached"; else bad "demote-test BOOST_MID reached"; fi
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 960000000
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 10
if wait_status state ACTIVE_DVFS 60; then ok "MID low-demand demotes to ACTIVE_DVFS"; else bad "MID low-demand demotes to ACTIVE_DVFS"; fi
assert_eq "MID low-demand demote user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
assert_eq "MID low-demand demote user_freq=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "0"
assert_eq "MID low-demand demote max_freq=stock 960" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "MID low-demand demote ddr=awake 4200" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "MID low-demand demote l3=768" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "768000000"
assert_eq "MID low-demand demote dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
stop_daemon

echo "== 9. v3.4 warm pre-cap and hard guards =="
ROOT="$TMP/root-w"
STATUS="$TMP/status-w"
DPIDFILE="$TMP/pid-w"
make_root "$ROOT"
start_daemon "$ROOT"
if wait_status state BOOST_HIGH 60; then ok "warm-test initial BOOST_HIGH"; else bad "warm-test initial BOOST_HIGH"; fi
assert_eq "warm initial warm_guard=0" "$(status_val warm_guard)" "0"
assert_eq "warm initial thermal_guard=0" "$(status_val thermal_guard)" "0"
setval "$ROOT/sys/class/power_supply/battery/temp" 405
if wait_status warm_guard 1 30; then ok "batt 40.5C enters warm pre-cap"; else bad "batt 40.5C enters warm pre-cap"; fi
if wait_status state ACTIVE_DVFS 30; then ok "warm pre-cap drops to ACTIVE_DVFS"; else bad "warm pre-cap drops to ACTIVE_DVFS"; fi
assert_eq "warm pre-cap thermal_guard=0" "$(status_val thermal_guard)" "0"
assert_eq "warm pre-cap reason=warm" "$(status_val thermal_guard_reason)" "warm"
assert_eq "warm pre-cap user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"
assert_eq "warm pre-cap dvfs_period=20" "$(getval "$ROOT/sys/devices/platform/soc/e9f80000.gpu/dvfs_period")" "20"
assert_eq "warm pre-cap ddr=awake 4200" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"
assert_eq "warm pre-cap l3=768" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "768000000"
assert_eq "warm pre-cap max_freq=stock 960" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "warm pre-cap gpu_limit=2" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
sleep 0.6
assert_eq "warm pre-cap blocks MED/MID/HIGH at util 100" "$(status_val state)" "ACTIVE_DVFS"
assert_eq "warm pre-cap still warm_guard=1 under load" "$(status_val warm_guard)" "1"
setval "$ROOT/sys/class/power_supply/battery/temp" 395
if wait_status warm_guard 0 30; then ok "batt 39.5C clears warm pre-cap"; else bad "batt 39.5C clears warm pre-cap"; fi
if wait_status state BOOST_HIGH 60; then ok "boost re-engages after warm clear"; else bad "boost re-engages after warm clear"; fi
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 70000
if wait_status warm_guard 1 30; then ok "SoC 70.0C enters warm pre-cap"; else bad "SoC 70.0C enters warm pre-cap"; fi
if wait_status state ACTIVE_DVFS 30; then ok "SoC warm drops to ACTIVE_DVFS"; else bad "SoC warm drops to ACTIVE_DVFS"; fi
assert_eq "SoC warm thermal_guard=0" "$(status_val thermal_guard)" "0"
assert_eq "SoC warm reason=warm" "$(status_val thermal_guard_reason)" "warm"
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 67500
sleep 0.4
assert_eq "SoC 67.5C stays warm-latched" "$(status_val warm_guard)" "1"
assert_eq "SoC 67.5C stays ACTIVE_DVFS under load" "$(status_val state)" "ACTIVE_DVFS"
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 67000
if wait_status warm_guard 0 30; then ok "SoC 67.0C clears warm pre-cap"; else bad "SoC 67.0C clears warm pre-cap"; fi
if wait_status state BOOST_HIGH 60; then ok "boost re-engages after SoC warm clear"; else bad "boost re-engages after SoC warm clear"; fi
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 75000
if wait_status state THERMAL_COOLDOWN 30; then ok "SoC 75.0C hard guard enters THERMAL_COOLDOWN"; else bad "SoC 75.0C hard guard enters THERMAL_COOLDOWN"; fi
assert_eq "SoC hard guard thermal_guard=1" "$(status_val thermal_guard)" "1"
assert_eq "SoC hard guard reason=soc" "$(status_val thermal_guard_reason)" "soc"
assert_eq "SoC hard guard restores stock DDR 836" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"
assert_eq "SoC hard guard restores stock L3" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
assert_eq "SoC hard guard restores stock max 960" "$(getval "$ROOT/sys/class/devfreq/gpufreq/max_freq")" "960000000"
assert_eq "SoC hard guard restores gpu_limit 2" "$(getval "$ROOT/sys/devices/virtual/thermal/thermal_message/devfreq_gpu_limit")" "2"
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 72000
if wait_status thermal_guard 0 40; then ok "SoC 72.0C clears hard guard"; else bad "SoC 72.0C clears hard guard"; fi
if wait_status state ACTIVE_DVFS 30; then ok "warm pre-cap holds after hard guard clears at 72C"; else bad "warm pre-cap holds after hard guard clears at 72C"; fi
assert_eq "72C warm pre-cap still warm_guard=1" "$(status_val warm_guard)" "1"
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 67000
if wait_status warm_guard 0 30; then ok "SoC 67.0C clears post-hard warm latch"; else bad "SoC 67.0C clears post-hard warm latch"; fi
if wait_status state BOOST_HIGH 60; then ok "boost re-engages after post-hard warm clear"; else bad "boost re-engages after post-hard warm clear"; fi
setval "$ROOT/sys/class/power_supply/battery/temp" 410
if wait_status state THERMAL_COOLDOWN 30; then ok "batt 41.0C hard guard enters THERMAL_COOLDOWN"; else bad "batt 41.0C hard guard enters THERMAL_COOLDOWN"; fi
assert_eq "batt hard guard thermal_guard=1" "$(status_val thermal_guard)" "1"
assert_eq "batt hard guard reason=batt" "$(status_val thermal_guard_reason)" "batt"
assert_eq "batt hard guard restores stock DDR 836" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"
assert_eq "batt hard guard restores stock L3" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "238740000"
stop_daemon

echo
echo "================ tests: $pass passed, $fail failed ================"
[ "$fail" -eq 0 ]

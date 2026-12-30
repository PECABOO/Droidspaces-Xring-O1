#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test-t85-frametime-dvfs.sh — PC unit/integration tests for T85:
# Frame-Time Driven DVFS (u2604-frametime SOCK_DGRAM telemetry <-> u2604-gpufreq-boostd v3.5).
#
# Runs entirely on the PC in a temporary directory with ASan+UBSan enabled;
# never touches a live device.

set -euo pipefail

REPO_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SRC="$REPO_ROOT/host/gpufreq-boost/u2604-gpufreq-boostd.c"
INC="$REPO_ROOT/host/gpufreq-boost"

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

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t85-test.XXXXXX")
DPID=""
cleanup() {
    if [ -n "$DPID" ] && [ -d "/proc/$DPID" ]; then
        kill -TERM "$DPID" 2>/dev/null || true
        wait "$DPID" 2>/dev/null || true
    fi
    rm -rf -- "$TMP"
}
trap cleanup EXIT

BIN="$TMP/u2604-gpufreq-boostd-host"
echo "== 0. compile (ASan+UBSan) =="
if gcc -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -ffile-prefix-map="$REPO_ROOT"=/src/u2604 \
    -fmacro-prefix-map="$REPO_ROOT"=/src/u2604 \
    -I"$INC" -o "$BIN" "$SRC"; then
    ok "host compile -O2 -Wall -Wextra -Werror -fsanitize=address,undefined"
else
    bad "host compile failed"
    exit 1
fi

setval() {
    local path=$1 val=$2 tmp
    tmp="$path.tmp.$$"
    printf '%s\n' "$val" > "$tmp"
    mv -f -- "$tmp" "$path"
}
getval() { tr -d '[:space:]' < "$1"; }
status_val() {
    local key=$1 file=${2:-$STATUS}
    awk -F= -v k="$key" '$1 == k { print $2; exit }' "$file" 2>/dev/null || true
}
wait_status() {
    local key=$1 want=$2 timeout=${3:-50} i=0
    while [ "$i" -lt "$timeout" ]; do
        if [ -f "$STATUS" ] && [ "$(status_val "$key")" = "$want" ]; then
            return 0
        fi
        sleep 0.05
        i=$((i + 1))
    done
    return 1
}

send_ft_pkt() {
    local sock=$1 magic=$2 ver=$3 flags=$4 budget=$5 p50=$6 p95=$7 max=$8 win=$9 over=${10} consec=${11} resv=${12:-0}
    python3 - "$sock" "$magic" "$ver" "$flags" "$budget" "$p50" "$p95" "$max" "$win" "$over" "$consec" "$resv" <<'PY'
import socket, struct, sys, time
sock_path = sys.argv[1]
magic = int(sys.argv[2], 0)
ver = int(sys.argv[3], 0)
flags = int(sys.argv[4], 0)
budget = int(sys.argv[5], 0)
p50 = int(sys.argv[6], 0)
p95 = int(sys.argv[7], 0)
mx = int(sys.argv[8], 0)
win = int(sys.argv[9], 0)
over = int(sys.argv[10], 0)
consec = int(sys.argv[11], 0)
resv = int(sys.argv[12], 0)
pkt = struct.pack('<IHHQIIIIHHHH', magic, ver, flags, time.monotonic_ns(), budget, p50, p95, mx, win, over, consec, resv)
assert len(pkt) == 40
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.sendto(pkt, sock_path)
s.close()
PY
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
    setval "$root/sys/class/devfreq/gpufreq/dynamic/util" 25
    setval "$root/sys/class/devfreq/gpufreq/cur_freq" 441600000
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
    setval "$root/sys/class/power_supply/battery/temp" 370
    printf 'gpu-ss-max\n' > "$root/sys/class/thermal/thermal_zone0/type"
    setval "$root/sys/class/thermal/thermal_zone0/temp" 55000
    printf 'shell-thermal\n' > "$root/sys/class/thermal/thermal_zone1/type"
    setval "$root/sys/class/thermal/thermal_zone1/temp" 34000
    printf 'soc-thermal\n' > "$root/sys/class/thermal/thermal_zone2/type"
    setval "$root/sys/class/thermal/thermal_zone2/temp" 52000
    printf '%s\n' "$$" > "$root/data/local/Droidspaces/Pids/ubuntu2604.pid"
}

ROOT="$TMP/root"
STATUS="$TMP/status"
PIDFILE="$TMP/boostd.pid"
FTSOCK="$TMP/frametime.sock"
make_root "$ROOT"
: > "$STATUS"

U2604_FT_SOCK="$FTSOCK" "$BIN" --root "$ROOT" --status "$STATUS" --pidfile "$PIDFILE" >/dev/null 2>&1 &
DPID=$!

for _ in $(seq 1 40); do
    [ -S "$FTSOCK" ] && break
    sleep 0.02
done
if [ -S "$FTSOCK" ]; then
    ok "telemetry SOCK_DGRAM socket created"
    mode=$(stat -c '%a' "$FTSOCK")
    assert_eq "socket permissions are 0600 (root-only)" "$mode" "600"
else
    bad "telemetry socket not created"
    exit 1
fi

if wait_status version 3.5 30; then ok "status version=3.5"; else bad "status version=3.5 (got=$(status_val version))"; fi
assert_eq "initial state is IDLE with low util" "$(status_val state)" "IDLE"
assert_eq "initial ft_active=0" "$(status_val ft_active)" "0"
assert_eq "initial ft_boosts=0" "$(status_val ft_boosts)" "0"

echo "== 1. malformed datagrams dropped safely =="
python3 - "$FTSOCK" <<'PY'
import socket, struct, sys, time
path = sys.argv[1]
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.sendto(b"", path)
s.sendto(b"short", path)
s.sendto(b"X" * 64, path)
# Wrong magic
s.sendto(struct.pack('<IHHQIIIIHHHH', 0xdeadbeef, 1, 2, time.monotonic_ns(), 8333, 15000, 15000, 20000, 6, 4, 4, 0), path)
# Wrong version
s.sendto(struct.pack('<IHHQIIIIHHHH', 0x54463455, 99, 2, time.monotonic_ns(), 8333, 15000, 15000, 20000, 6, 4, 4, 0), path)
# Non-zero reserved
s.sendto(struct.pack('<IHHQIIIIHHHH', 0x54463455, 1, 2, time.monotonic_ns(), 8333, 15000, 15000, 20000, 6, 4, 4, 1), path)
# Out-of-range budget (too small)
s.sendto(struct.pack('<IHHQIIIIHHHH', 0x54463455, 1, 2, time.monotonic_ns(), 100, 15000, 15000, 20000, 6, 4, 4, 0), path)
# Zero window_frames without IDLE flag
s.sendto(struct.pack('<IHHQIIIIHHHH', 0x54463455, 1, 0, time.monotonic_ns(), 8333, 15000, 15000, 20000, 0, 0, 0, 0), path)
s.close()
PY
sleep 0.2
assert_eq "daemon survived malformed datagrams" "$([ -d "/proc/$DPID" ] && echo alive || echo dead)" "alive"
assert_eq "malformed datagrams did not activate ft" "$(status_val ft_active)" "0"
assert_eq "malformed datagrams did not trigger boost" "$(status_val state)" "IDLE"

echo "== 2. Fast-Up <20ms latency jump to BOOST_MED and BOOST_HIGH =="
t_ms=$(python3 - "$FTSOCK" "$STATUS" <<'PY'
import socket, struct, sys, time
sock_path, status_path = sys.argv[1], sys.argv[2]
pkt = struct.pack('<IHHQIIIIHHHH', 0x54463455, 1, 0, time.monotonic_ns(), 8333, 9800, 11000, 12000, 6, 2, 2, 0)
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
t0 = time.monotonic()
s.sendto(pkt, sock_path)
s.close()
deadline = t0 + 0.5
while time.monotonic() < deadline:
    try:
        with open(status_path) as f:
            txt = f.read()
        if 'state=BOOST_MED\n' in txt:
            print(f"{(time.monotonic() - t0) * 1000:.1f}")
            sys.exit(0)
    except OSError:
        pass
    time.sleep(0.001)
print("TIMEOUT")
sys.exit(1)
PY
)
if [ "$t_ms" != "TIMEOUT" ]; then
    ok "Fast-Up to BOOST_MED triggered in ${t_ms} ms"
    python3 -c "import sys; sys.exit(0 if float('$t_ms') < 20.0 else 1)" \
        && ok "Fast-Up latency < 20 ms (${t_ms} ms)" \
        || bad "Fast-Up latency >= 20 ms (${t_ms} ms)"
else
    bad "Fast-Up to BOOST_MED timed out"
fi
assert_eq "ft_active=1 after valid packet" "$(status_val ft_active)" "1"
assert_eq "ft_p95_us=11000" "$(status_val ft_p95_us)" "11000"
assert_eq "ft_over=2" "$(status_val ft_over)" "2"
assert_eq "ft_boosts=1" "$(status_val ft_boosts)" "1"
assert_eq "BOOST_MED ddr min=6400" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "6400000000"

# Severe stall (FT_FLAG_STALL=2, max_us=18000 > 1.8*8333) -> BOOST_HIGH
send_ft_pkt "$FTSOCK" 0x54463455 1 2 8333 12000 16000 18000 6 4 3 0
if wait_status state BOOST_HIGH 20; then ok "severe stall jumped to BOOST_HIGH"; else bad "severe stall jumped to BOOST_HIGH (got=$(status_val state))"; fi
assert_eq "BOOST_HIGH unlocked 1200 MHz" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_freq")" "1200000000"
assert_eq "BOOST_HIGH ddr min=9600" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "9600000000"
assert_eq "BOOST_HIGH l3 min=1593.6" "$(getval "$ROOT/sys/class/devfreq/l3_devfreq/min_freq")" "1593600000"

echo "== 3. Smooth-Down when frames comfortably under budget =="
setval "$ROOT/sys/class/devfreq/gpufreq/dynamic/util" 25
setval "$ROOT/sys/class/devfreq/gpufreq/cur_freq" 441600000
for _ in 1 2 3 4 5 6; do
    send_ft_pkt "$FTSOCK" 0x54463455 1 0 8333 5500 6000 6200 6 0 0 0
    sleep 0.12
done
st_after=$(status_val state)
if [ "$st_after" = "ACTIVE_DVFS" ] || [ "$st_after" = "IDLE" ]; then
    ok "Smooth-Down stepped down to $st_after"
else
    bad "Smooth-Down stayed elevated (state=$st_after)"
fi
assert_eq "Smooth-Down keeps DDR awake floor 4200 MHz" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "4200000000"

echo "== 3b. Single stall packet does NOT bounce/re-promote inside stale window =="
# Let previous packet expire first so ft_boosts starts from a clean baseline
sleep 1.6
prev_boosts=$(status_val ft_boosts)
send_ft_pkt "$FTSOCK" 0x54463455 1 2 8333 12000 16000 18000 6 4 4 0
if wait_status state BOOST_HIGH 20; then ok "single stall promoted to BOOST_HIGH"; else bad "single stall promoted to BOOST_HIGH (got=$(status_val state))"; fi
# Wait past HOLD_HIGH_EXIT_MS (1000 ms) but BEFORE U2604_FT_STALE_MS (1500 ms)
sleep 1.25
assert_eq "single stall stepped down cleanly without bounce" "$(status_val state)" "ACTIVE_DVFS"
assert_eq "ft_boosts incremented exactly once (no re-promotion)" "$(status_val ft_boosts)" "$((prev_boosts + 1))"

echo "== 4. Stale telemetry expiration fallback =="
sleep 1.7
assert_eq "stale telemetry expired ft_active=0" "$(status_val ft_active)" "0"
assert_eq "stale telemetry cleared ft_p95_us=0" "$(status_val ft_p95_us)" "0"
assert_eq "stale telemetry cleared ft_over=0" "$(status_val ft_over)" "0"

echo "== 5. Thermal redlines override frametime stall =="
# Hard SoC redline 75 C -> THERMAL_COOLDOWN
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 75000
if wait_status state THERMAL_COOLDOWN 20; then ok "SoC 75C entered THERMAL_COOLDOWN"; else bad "SoC 75C entered THERMAL_COOLDOWN"; fi
send_ft_pkt "$FTSOCK" 0x54463455 1 2 8333 18000 22000 30000 6 6 6 0
sleep 0.15
assert_eq "stall packet cannot override THERMAL_COOLDOWN" "$(status_val state)" "THERMAL_COOLDOWN"
assert_eq "THERMAL_COOLDOWN user_valid=0" "$(getval "$ROOT/sys/class/devfreq/gpufreq/dynamic/user_valid")" "0"

# Warm guard (70 C) holds ACTIVE_DVFS even under severe stall
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 70000
if wait_status state ACTIVE_DVFS 30; then ok "SoC 70C exited cooldown into warm ACTIVE_DVFS"; else bad "SoC 70C warm ACTIVE_DVFS (got=$(status_val state))"; fi
assert_eq "warm_guard=1" "$(status_val warm_guard)" "1"
send_ft_pkt "$FTSOCK" 0x54463455 1 2 8333 18000 22000 30000 6 6 6 0
sleep 0.15
assert_eq "stall packet cannot override warm_guard" "$(status_val state)" "ACTIVE_DVFS"

# Clear warm guard, test screen_off override
setval "$ROOT/sys/class/thermal/thermal_zone2/temp" 52000
setval "$ROOT/sys/class/backlight/panel0-backlight/brightness" 0
if wait_status screen_off 1 30; then ok "screen_off=1 detected"; else bad "screen_off=1 detected"; fi
send_ft_pkt "$FTSOCK" 0x54463455 1 2 8333 18000 22000 30000 6 6 6 0
sleep 0.15
assert_eq "stall packet cannot override screen_off" "$(status_val state)" "IDLE"
assert_eq "screen_off restores stock DDR min" "$(getval "$ROOT/sys/class/devfreq/ddr_devfreq/min_freq")" "836000000"

echo "== 6. clean SIGTERM shutdown + socket cleanup =="
kill -TERM "$DPID" 2>/dev/null || true
if wait "$DPID" 2>/dev/null; then ok "daemon exited cleanly on SIGTERM (ASan+UBSan clean)"; else bad "daemon SIGTERM exit error"; fi
DPID=""
assert_eq "socket unlinked on clean exit" "$([ -e "$FTSOCK" ] && echo exists || echo removed)" "removed"

echo "== 7. zero host home-path leaks in owned sources =="
HOME_NEEDLE='/home/''hu'
if grep -rnF "$HOME_NEEDLE" \
    "$REPO_ROOT/host/gpufreq-boost/" \
    "$REPO_ROOT/host/frametime-observer/u2604-frametime/src/" \
    "$REPO_ROOT/tests/test-t85-frametime-dvfs.sh" >/dev/null 2>&1; then
    bad "found host home-path leak in owned source files"
else
    ok "zero host home-path leaks in owned source files"
fi

echo
printf 'T85 summary: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]

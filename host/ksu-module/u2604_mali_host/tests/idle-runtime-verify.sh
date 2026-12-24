#!/bin/sh
# Runtime verification of the idle-cost behaviour on the PC (x86_64 build).
#
# Checks, against the real daemon binaries:
#   * no container client  -> poll(-1): 0 jiffies, 0 rchar, no /proc or sysfs
#     or /dev/input access in strace;
#   * client + screen on + Anland absent -> <0.5% CPU, <2 KB/s rchar, and
#     /proc/<pid>/cmdline opens stay tiny (2 s rate limit + PID cache);
#   * client + screen off -> <0.5% CPU, only ~1 Hz backlight reads, zero
#     /proc cmdline and /dev/input opens;
#   * brightnessd blocks in poll(-1): 0 jiffies / 0 rchar when idle;
#   * gpufreq-boostd sleeps 5 s when the container pidfile is absent.
#
# Uses only exact PIDs.  No adb, no device access.

# shellcheck shell=sh

BIN_DIR=${BIN_DIR:?set BIN_DIR to the directory holding the x86 test binaries}
# These unit tests run the real daemons unprivileged on the PC; the socket
# SO_PEERCRED guard has an explicit opt-in for exactly this harness.
export U2604_ALLOW_NONROOT_TEST=1

PASS=0
FAIL=0
FAILED=""
T=""
PIDS=""

ok()   { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }
check() { _c_desc=$1; _c_cond=$2; if [ "$_c_cond" = "1" ]; then ok "$_c_desc"; else bad "$_c_desc"; fi; }

cleanup() {
    for _p in $PIDS; do
        [ -n "$_p" ] && [ -d "/proc/$_p" ] && kill -KILL "$_p" 2>/dev/null
    done
    [ -n "$T" ] && rm -rf "$T"
}
trap cleanup EXIT INT TERM

newtmp() {
    T=$(mktemp -d "${TMPDIR:-/tmp}/u2604-idle.XXXXXX")
    mkdir -p "$T/sock" "$T/log" "$T/bin"
    echo 255 > "$T/backlight"
}

wait_sock() {
    _ws_i=0
    while [ "$_ws_i" -lt 200 ]; do
        [ -S "$1" ] && return 0
        sleep 0.01
        _ws_i=$((_ws_i + 1))
    done
    return 1
}

pid_jiffies() { awk '{print $14 + $15}' "/proc/$1/stat" 2>/dev/null; }
pid_rchar()   { awk '/^rchar:/{print $2}' "/proc/$1/io" 2>/dev/null; }

ctl_status() {
    python3 - "$1" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(2.0)
s.connect(sys.argv[1])
s.sendall(b"status\n")
print(s.recv(4096).decode(errors="replace").strip())
PY
}

start_client() {
    # background SOCK_SEQPACKET client that stays connected until killed
    python3 - "$1" <<'PY' >/dev/null 2>&1 &
import socket, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
s.connect(sys.argv[1])
time.sleep(30)
PY
    _sc_pid=$!
    PIDS="$PIDS $_sc_pid"
    sleep 0.4
    printf '%s' "$_sc_pid"
}

measure_window() {
    # measure_window <pid> <seconds> -> sets MW_J (jiffies) and MW_R (rchar)
    _mw_p=$1
    _mw_s=$2
    _mw_j0=$(pid_jiffies "$_mw_p")
    _mw_r0=$(pid_rchar "$_mw_p")
    sleep "$_mw_s"
    _mw_j1=$(pid_jiffies "$_mw_p")
    _mw_r1=$(pid_rchar "$_mw_p")
    MW_J=$((_mw_j1 - _mw_j0))
    MW_R=$((_mw_r1 - _mw_r0))
}

run_daemon_measure() {
    # run_daemon_measure <kind> <bin>
    _kind=$1
    _bin=$2
    newtmp
    _sock=$T/sock/data.sock
    _ctl=$T/sock/ctl.sock
    _pidf=$T/pid
    if [ "$_kind" = "kbd" ]; then
        U2604_BACKLIGHT_PATH=$T/backlight "$_bin" --socket "$_sock" \
            --ctl "$_ctl" --log "$T/log/d.log" --pidfile "$_pidf" \
            --enabled 1 --no-uinput </dev/null >/dev/null 2>&1 &
    else
        U2604_BACKLIGHT_PATH=$T/backlight "$_bin" --socket "$_sock" \
            --ctl "$_ctl" --log "$T/log/d.log" --pidfile "$_pidf" \
            --enabled 1 </dev/null >/dev/null 2>&1 &
    fi
    _dpid=$!
    PIDS="$PIDS $_dpid"
    wait_sock "$_ctl" || { bad "$_kind: ctl socket never appeared"; return; }
    sleep 0.3

    # ---- A. no client: zero jiffies, zero rchar -------------------------
    measure_window "$_dpid" 1.5
    _jd=$MW_J; _rd=$MW_R
    check "$_kind/no-client: 0 CPU jiffies (got $_jd)" \
          "$([ "$_jd" -eq 0 ] && echo 1 || echo 0)"
    check "$_kind/no-client: rchar delta 0 bytes (got $_rd)" \
          "$([ "$_rd" -eq 0 ] && echo 1 || echo 0)"

    _st=$(ctl_status "$_ctl")
    check "$_kind/no-client: status shows client_connected=0" \
          "$(printf '%s' "$_st" | grep -q 'client_connected=0' && echo 1 || echo 0)"
    check "$_kind/no-client: status shows anland_pid=0 anland_fg=0" \
          "$(printf '%s' "$_st" | grep -q 'anland_fg=0 screen_on=1 anland_pid=0' && echo 1 || echo 0)"
    sleep 0.2
    measure_window "$_dpid" 1.0
    check "$_kind/no-client: still idle after ctl status (jd=$MW_J rd=$MW_R)" \
          "$([ "$MW_J" -eq 0 ] && [ "$MW_R" -eq 0 ] && echo 1 || echo 0)"

    # ---- B. client connected, screen on, Anland absent -------------------
    _cpid=$(start_client "$_sock")
    # Warm-up: the connect-time refresh does one full /proc scan (~8 KB on a
    # desktop, ~25 KB on the tablet).  Steady state is what the acceptance
    # criterion is about, so let one periodic scan pass before measuring.
    sleep 2.5
    measure_window "$_dpid" 5.0
    _jd=$MW_J; _rd=$MW_R
    _cpu_x100=$(( _jd * 10000 / 500 ))
    _rps=$(( _rd / 5 ))
    check "$_kind/client-screen-on: CPU < 0.5% (${_cpu_x100} hundredths %, jd=$_jd)" \
          "$([ "$_cpu_x100" -lt 50 ] && echo 1 || echo 0)"
    check "$_kind/client-screen-on: rchar < 2048 B/s (got ${_rps} B/s)" \
          "$([ "$_rps" -lt 2048 ] && echo 1 || echo 0)"
    _st=$(ctl_status "$_ctl")
    check "$_kind/client-screen-on: status client_connected=1 screen_on=1 anland_pid=0" \
          "$(printf '%s' "$_st" | grep -q 'client_connected=1 anland_fg=0 screen_on=1 anland_pid=0' && echo 1 || echo 0)"

    # ---- C. screen off: skip anland/device scans, ~1 Hz backlight --------
    echo 0 > "$T/backlight"
    sleep 1.4
    measure_window "$_dpid" 3.0
    _jd=$MW_J; _rd=$MW_R
    _cpu_x100=$(( _jd * 10000 / 300 ))
    _rps=$(( _rd / 3 ))
    check "$_kind/client-screen-off: CPU < 0.5% (${_cpu_x100} hundredths %, jd=$_jd)" \
          "$([ "$_cpu_x100" -lt 50 ] && echo 1 || echo 0)"
    check "$_kind/client-screen-off: rchar < 512 B/s (got ${_rps} B/s)" \
          "$([ "$_rps" -lt 512 ] && echo 1 || echo 0)"
    _st=$(ctl_status "$_ctl")
    check "$_kind/client-screen-off: status screen_on=0" \
          "$(printf '%s' "$_st" | grep -q 'screen_on=0' && echo 1 || echo 0)"

    kill -TERM "$_cpid" "$_dpid" 2>/dev/null
    sleep 0.2
    [ -d "/proc/$_cpid" ] && kill -KILL "$_cpid" 2>/dev/null
    [ -d "/proc/$_dpid" ] && kill -KILL "$_dpid" 2>/dev/null
    wait "$_cpid" 2>/dev/null
    wait "$_dpid" 2>/dev/null
    PIDS=""
    rm -rf "$T"
    T=""
}

trace_window_counts() {
    # trace_window_counts <trace> <t_start> <t_end> <backlight_path>
    # -> sets TW_CMD, TW_BL, TW_DEV
    _tw=$(python3 - "$1" "$2" "$3" "$4" <<'PY'
import re, sys
trace, t0, t1, blpath = sys.argv[1], float(sys.argv[2]), float(sys.argv[3]), sys.argv[4]
cmd = bl = dev = 0
for line in open(trace, errors="replace"):
    m = re.match(r'^(?:\d+\s+)?(\d+\.\d+)\s+openat\(.*?"([^"]+)"', line)
    if not m:
        continue
    ts = float(m.group(1))
    if ts < t0 or ts >= t1:
        continue
    path = m.group(2)
    if re.match(r'^/proc/\d+/cmdline$', path):
        cmd += 1
    if path == blpath:
        bl += 1
    if path.startswith('/dev/input/event'):
        dev += 1
print(cmd, bl, dev)
PY
)
    TW_CMD=${_tw%% *}
    _tw_rest=${_tw#* }
    TW_BL=${_tw_rest%% *}
    TW_DEV=${_tw_rest#* }
}

run_daemon_trace() {
    # run_daemon_trace <kind> <bin>
    _kind=$1
    _bin=$2
    newtmp
    _sock=$T/sock/data.sock
    _ctl=$T/sock/ctl.sock
    _pidf=$T/pid
    _trace=$T/trace
    if [ "$_kind" = "kbd" ]; then
        U2604_BACKLIGHT_PATH=$T/backlight strace -f -ttt -e trace=openat \
            -o "$_trace" "$_bin" --socket "$_sock" --ctl "$_ctl" \
            --log "$T/log/d.log" --pidfile "$_pidf" --enabled 1 \
            --no-uinput </dev/null >/dev/null 2>&1 &
    else
        U2604_BACKLIGHT_PATH=$T/backlight strace -f -ttt -e trace=openat \
            -o "$_trace" "$_bin" --socket "$_sock" --ctl "$_ctl" \
            --log "$T/log/d.log" --pidfile "$_pidf" --enabled 1 \
            </dev/null >/dev/null 2>&1 &
    fi
    _spid=$!
    PIDS="$PIDS $_spid"
    wait_sock "$_ctl" || { bad "$_kind/trace: ctl socket never appeared"; return; }
    sleep 0.3
    _dpid=$(cat "$_pidf" 2>/dev/null)
    PIDS="$PIDS $_dpid"

    _t0=$(date +%s.%N)
    sleep 1.5
    _t1=$(date +%s.%N)

    _cpid=$(start_client "$_sock")
    sleep 0.8
    _t2=$(date +%s.%N)
    sleep 3.2
    _t3=$(date +%s.%N)

    echo 0 > "$T/backlight"
    sleep 1.4
    _t4=$(date +%s.%N)
    sleep 3.2
    _t5=$(date +%s.%N)

    kill -TERM "$_cpid" "$_spid" 2>/dev/null
    sleep 0.2
    [ -d "/proc/$_cpid" ] && kill -KILL "$_cpid" 2>/dev/null
    [ -n "$_dpid" ] && [ -d "/proc/$_dpid" ] && kill -KILL "$_dpid" 2>/dev/null
    [ -d "/proc/$_spid" ] && kill -KILL "$_spid" 2>/dev/null
    wait "$_cpid" 2>/dev/null
    wait "$_spid" 2>/dev/null

    # strace flushes its -o file at exit, so parse the completed trace now.
    trace_window_counts "$_trace" "$_t0" "$_t1" "$T/backlight"
    check "$_kind/trace/no-client: zero /proc cmdline opens (got $TW_CMD)" \
          "$([ "$TW_CMD" -eq 0 ] && echo 1 || echo 0)"
    check "$_kind/trace/no-client: zero backlight opens (got $TW_BL)" \
          "$([ "$TW_BL" -eq 0 ] && echo 1 || echo 0)"
    check "$_kind/trace/no-client: zero evdev opens (got $TW_DEV)" \
          "$([ "$TW_DEV" -eq 0 ] && echo 1 || echo 0)"

    trace_window_counts "$_trace" "$_t2" "$_t3" "$T/backlight"
    # Two 2 s scan ticks in the 3.2 s window, each probing at most the newest
    # 64 pids (ANLAND_SCAN_WINDOW); the full /proc readdir is only every 60 s.
    check "$_kind/trace/screen-on: cmdline opens bounded (got $TW_CMD, want <=200)" \
          "$([ "$TW_CMD" -le 200 ] && echo 1 || echo 0)"
    check "$_kind/trace/screen-on: backlight read ~2 Hz (got $TW_BL, want 1..10)" \
          "$([ "$TW_BL" -ge 1 ] && [ "$TW_BL" -le 10 ] && echo 1 || echo 0)"
    check "$_kind/trace/screen-on: discover retry bounded (evdev=$TW_DEV, want <=200)" \
          "$([ "$TW_DEV" -le 200 ] && echo 1 || echo 0)"

    trace_window_counts "$_trace" "$_t4" "$_t5" "$T/backlight"
    check "$_kind/trace/screen-off: zero cmdline opens (got $TW_CMD)" \
          "$([ "$TW_CMD" -eq 0 ] && echo 1 || echo 0)"
    check "$_kind/trace/screen-off: zero evdev opens (got $TW_DEV)" \
          "$([ "$TW_DEV" -eq 0 ] && echo 1 || echo 0)"
    check "$_kind/trace/screen-off: backlight read ~1 Hz (got $TW_BL, want 1..6)" \
          "$([ "$TW_BL" -ge 1 ] && [ "$TW_BL" -le 6 ] && echo 1 || echo 0)"

    PIDS=""
    rm -rf "$T"
    T=""
}

run_brightness() {
    newtmp
    "$BIN_DIR/u2604-brightnessd" --socket "$T/sock/brightness.sock" \
        --log "$T/log/b.log" --pidfile "$T/bpid" \
        </dev/null >/dev/null 2>&1 &
    _bp=$!
    PIDS="$PIDS $_bp"
    wait_sock "$T/sock/brightness.sock" || { bad "brightnessd: socket never appeared"; return; }
    sleep 0.2
    measure_window "$_bp" 2.0
    check "brightnessd/idle: 0 CPU jiffies (got $MW_J)" \
          "$([ "$MW_J" -eq 0 ] && echo 1 || echo 0)"
    check "brightnessd/idle: rchar delta 0 bytes (got $MW_R)" \
          "$([ "$MW_R" -eq 0 ] && echo 1 || echo 0)"
    kill -TERM "$_bp" 2>/dev/null
    wait "$_bp" 2>/dev/null
    PIDS=""
    rm -rf "$T"
    T=""
}

run_gpufreq() {
    newtmp
    "$BIN_DIR/u2604-gpufreq-boostd" --status "$T/sock/gpufreq.status" \
        --pidfile "$T/gpid" --container-pidfile "$T/no-such-container.pid" \
        </dev/null >/dev/null 2>&1 &
    _gp=$!
    PIDS="$PIDS $_gp"
    sleep 0.3
    measure_window "$_gp" 2.0
    check "gpufreq/container-down: 0 CPU jiffies (got $MW_J)" \
          "$([ "$MW_J" -eq 0 ] && echo 1 || echo 0)"
    check "gpufreq/container-down: rchar delta < 64 bytes (got $MW_R)" \
          "$([ "$MW_R" -lt 64 ] && echo 1 || echo 0)"
    check "gpufreq/container-down: status state=IDLE" \
          "$(grep -q '^state=IDLE$' "$T/sock/gpufreq.status" 2>/dev/null && echo 1 || echo 0)"
    kill -TERM "$_gp" 2>/dev/null
    wait "$_gp" 2>/dev/null
    PIDS=""
    rm -rf "$T"
    T=""
}

if [ ! -x "$BIN_DIR/u2604-kbd-grabd" ]; then
    echo "FATAL: missing x86 test binaries in $BIN_DIR"
    exit 1
fi

printf '== daemon idle runtime verification ==\n'
run_daemon_measure kbd "$BIN_DIR/u2604-kbd-grabd"
run_daemon_measure tp  "$BIN_DIR/u2604-touchpad-grabd"
if command -v strace >/dev/null 2>&1; then
    run_daemon_trace kbd "$BIN_DIR/u2604-kbd-grabd"
    run_daemon_trace tp  "$BIN_DIR/u2604-touchpad-grabd"
else
    echo "  (strace not installed; skipping syscall-window checks)"
fi
run_brightness
run_gpufreq

printf 'idle-runtime: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

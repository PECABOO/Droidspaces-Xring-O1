#!/bin/sh
# Targeted verification of the T22 watcher idle fixes:
#   * screen off -> pidof is NEVER called;
#   * screen on + Anland absent -> rescan is limited to at most once per 5 s
#     even when PID_RESCAN would otherwise allow more often;
#   * steady screen-off saver keeps working (state stays saver, no pidof).

# shellcheck shell=sh

HERE=$(cd "$(dirname "$0")" && pwd)
WATCH=${WATCH:-$(cd "$HERE/.." && pwd)/persist/u2604-powersave-watch.sh}

PASS=0
FAIL=0
T=""
WPID=""

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf '  FAIL %s\n' "$1"; }
check() { if [ "$2" = "1" ]; then ok "$1"; else bad "$1"; fi; }

cleanup() {
    [ -n "$WPID" ] && [ -d "/proc/$WPID" ] && kill -KILL "$WPID" 2>/dev/null
    [ -n "$T" ] && rm -rf "$T"
}
trap cleanup EXIT INT TERM

setup() {
    T=$(mktemp -d "${TMPDIR:-/tmp}/u2604-ps-idle.XXXXXX")
    mkdir -p "$T/persist" "$T/sock" "$T/bin" "$T/gate"
    export U2604_PS_PERSIST=$T/persist
    export U2604_PS_SOCK_DIR=$T/sock
    export U2604_PS_BACKLIGHT=$T/backlight
    export U2604_PS_PROC=$T/proc
    export U2604_PS_TICKS_FILE=$T/ticks
    export U2604_PS_CLOCK=$T/bin/fakeclock
    export U2604_PS_SLEEP_CMD=$T/bin/gatetick
    export U2604_PS_POLL=1
    export U2604_PS_SAVER_POLL=0.25
    export U2604_PS_IDLE_THRESHOLD=60
    export U2604_PS_SOFF_CONFIRM=1
    export U2604_PS_HB=10
    export U2604_PS_PID_RESCAN=10
    unset U2604_PS_ANLAND_PID
    printf '255\n' > "$U2604_PS_BACKLIGHT"
    printf '0\n' > "$T/clock"
    cat > "$T/bin/fakeclock" <<'EOF'
#!/bin/sh
cat "$FAKE_CLOCK"
EOF
    cat > "$T/bin/gatetick" <<'EOF'
#!/bin/sh
while [ ! -e "$GATE_DIR/go" ]; do sleep 0.005; done
rm -f "$GATE_DIR/go"
printf 'acked\n' > "$GATE_DIR/acked"
_c=$(cat "$FAKE_CLOCK")
echo $((_c + 1)) > "$FAKE_CLOCK"
EOF
    cat > "$T/bin/pidof" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$PIDOF_LOG"
exit 1
EOF
    chmod +x "$T/bin/fakeclock" "$T/bin/gatetick" "$T/bin/pidof"
    export FAKE_CLOCK=$T/clock
    export GATE_DIR=$T/gate
    export PIDOF_LOG=$T/pidof.log
    : > "$PIDOF_LOG"
    export PATH=$T/bin:$PATH
}

teardown() {
    [ -n "$WPID" ] && kill -KILL "$WPID" 2>/dev/null
    wait "$WPID" 2>/dev/null
    WPID=""
    rm -rf "$T"
    T=""
}

start_watch() {
    sh "$WATCH" >/dev/null 2>&1 &
    WPID=$!
    _i=0
    while [ "$_i" -lt 400 ]; do
        [ -f "$U2604_PS_SOCK_DIR/powersave.state" ] && return 0
        sleep 0.01
        _i=$((_i + 1))
    done
    return 1
}

advance() {
    _i=0
    while [ "$_i" -lt "$1" ]; do
        rm -f "$GATE_DIR/acked"
        : > "$GATE_DIR/go"
        _j=0
        while [ ! -e "$GATE_DIR/acked" ] && [ "$_j" -lt 1000 ]; do
            sleep 0.005
            _j=$((_j + 1))
        done
        [ -e "$GATE_DIR/acked" ] || return 1
        _i=$((_i + 1))
    done
    return 0
}

state_of() {
    sed -n 's/^state=//p' "$U2604_PS_SOCK_DIR/powersave.state" 2>/dev/null | head -1
}

printf '== powersave watcher idle verification ==\n'

# A. screen off: no pidof at all, including steady saver ticks
setup
printf '0\n' > "$U2604_PS_BACKLIGHT"
start_watch || bad "watcher never published state"
advance 3 || bad "gate stalled entering saver"
check "screen-off enters saver" \
      "$([ "$(state_of)" = "saver" ] && echo 1 || echo 0)"
advance 20 || bad "gate stalled in saver"
_calls=$(wc -l < "$PIDOF_LOG" 2>/dev/null || echo 0)
check "screen-off: zero pidof calls over 23 ticks (got $_calls)" \
      "$([ "$_calls" -eq 0 ] && echo 1 || echo 0)"
check "steady screen-off stays saver" \
      "$([ "$(state_of)" = "saver" ] && echo 1 || echo 0)"
teardown

# B. screen on, Anland absent: 5 s minimum rescan even with PID_RESCAN=1
setup
export U2604_PS_PID_RESCAN=1
start_watch || bad "watcher never published state"
advance 20 || bad "gate stalled in screen-on scan test"
_calls=$(wc -l < "$PIDOF_LOG" 2>/dev/null || echo 0)
check "screen-on/Anland-absent: pidof called (got $_calls)" \
      "$([ "$_calls" -ge 1 ] && echo 1 || echo 0)"
check "screen-on/Anland-absent: <=5 pidof calls over 20 s (got $_calls)" \
      "$([ "$_calls" -le 5 ] && echo 1 || echo 0)"
teardown

printf 'powersave-idle: pass=%d fail=%d\n' "$PASS" "$FAIL"
[ "$FAIL" -eq 0 ]

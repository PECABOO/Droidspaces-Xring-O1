#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604 Android host keyboard-grab supervisor.
#
# Keeps /data/adb/u2604-mali-host/u2604-kbd-grabd alive in the root cgroup with
# oom_score_adj=0, serving:
#   /data/local/tmp/mb-sock-ubuntu2604/kbd.sock      (container bridge)
#   /data/local/tmp/mb-sock-ubuntu2604/kbd-ctl.sock  (kbd-grab CLI)
# both bind-mounted into the ubuntu2604 container as /opt/mb-sock/*.
#
# Deliberately the same shape as touchpad-grab-supervisor.sh: root cgroup,
# pidfiles, exact-PID signalling only: it only ever signals the PID it started.

echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
RUN_DIR=${U2604_KBD_SUP_RUN_DIR:-$PERSIST/run}
SOCK="$SOCK_DIR/kbd.sock"
CTL="$SOCK_DIR/kbd-ctl.sock"
BIN="$PERSIST/u2604-kbd-grabd"
LOG="$RUN_DIR/kbdd.log"
OUT="$RUN_DIR/kbdd.out"

mkdir -p "$SOCK_DIR" "$RUN_DIR"
chmod 0700 "$RUN_DIR"
chmod 1777 "$SOCK_DIR"

echo $$ > "$PERSIST/kbd-sup.pid"

STOP=0
P=""

cleanup() {
    STOP=1
    if [ -n "$P" ]; then
        kill -TERM "$P" 2>/dev/null
        # give it up to 2s to revoke both grabs + destroy uinput cleanly
        _n=0
        while [ -d "/proc/$P" ] && [ $_n -lt 20 ]; do
            sleep 0.1
            _n=$((_n + 1))
        done
        [ -d "/proc/$P" ] && kill -KILL "$P" 2>/dev/null
    fi
    rm -f "$SOCK" "$CTL"
    exit 0
}

trap cleanup TERM INT HUP

while [ "$STOP" = "0" ]; do
    # Only remove a stale socket; never touch a live one.
    [ -S "$SOCK" ] || rm -f "$SOCK"
    [ -S "$CTL" ] || rm -f "$CTL"

    "$BIN" --socket "$SOCK" --ctl "$CTL" --log "$LOG" \
        --pidfile "$PERSIST/kbd.pid" --enabled 1 \
        </dev/null >>"$OUT" 2>&1 &
    P=$!

    echo "$P" > "$PERSIST/kbd.pid"
    echo "$P" > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo 0 > "/proc/$P/oom_score_adj" 2>/dev/null || true

    # wait for both sockets, then relax permissions for the container user
    _i=0
    while [ $_i -lt 20 ]; do
        if [ -S "$SOCK" ] && [ -S "$CTL" ]; then
            chmod 0600 "$SOCK" 2>/dev/null
            chmod 0600 "$CTL" 2>/dev/null
            break
        fi
        sleep 0.2
        _i=$((_i + 1))
    done

    wait "$P" || true
    [ "$STOP" = "1" ] && break

    # Unexpected exit: back off briefly and restart.
    sleep 1
done

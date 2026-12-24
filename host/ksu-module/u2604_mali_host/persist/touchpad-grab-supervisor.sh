#!/system/bin/sh
# u2604 Android host touchpad-grab supervisor.
#
# Keeps /data/adb/u2604-mali-host/u2604-touchpad-grabd alive in the root cgroup
# with oom_score_adj=0, serving:
#   /data/local/tmp/mb-sock-ubuntu2604/touchpad.sock      (container bridge)
#   /data/local/tmp/mb-sock-ubuntu2604/touchpad-ctl.sock  (touchpad-grab CLI)
# both bind-mounted into the ubuntu2604 container as /opt/mb-sock/*.
#
# Mirrors brightness-supervisor.sh: root cgroup, pidfiles, exact-PID signalling only,
# only ever signals the exact PID it started.

echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
RUN_DIR=${U2604_TP_SUP_RUN_DIR:-$PERSIST/run}
SOCK="$SOCK_DIR/touchpad.sock"
CTL="$SOCK_DIR/touchpad-ctl.sock"
BIN="$PERSIST/u2604-touchpad-grabd"
LOG="$RUN_DIR/touchpadd.log"
OUT="$RUN_DIR/touchpadd.out"

mkdir -p "$SOCK_DIR" "$RUN_DIR"
chmod 0700 "$RUN_DIR"
chmod 1777 "$SOCK_DIR"

echo $$ > "$PERSIST/touchpad-sup.pid"

STOP=0
P=""

cleanup() {
    STOP=1
    if [ -n "$P" ]; then
        kill -TERM "$P" 2>/dev/null
        # give it up to 2s to revoke + close the grab cleanly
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
        --pidfile "$PERSIST/touchpad.pid" --enabled 1 \
        </dev/null >>"$OUT" 2>&1 &
    P=$!

    echo "$P" > "$PERSIST/touchpad.pid"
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

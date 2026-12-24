#!/system/bin/sh
# u2604 Android global-brightness bridge host supervisor.
# Keeps /data/adb/u2604-mali-host/u2604-brightnessd alive, in the root cgroup with
# oom_score_adj=0, serving /data/local/tmp/mb-sock-ubuntu2604/brightness.sock
# (bind-mounted into the ubuntu2604 container as /opt/mb-sock/brightness.sock).
#
# Deliberately uses root cgroup, pidfiles and exact-PID signalling only,
# only ever signals the exact PID it started.

echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
RUN_DIR=${U2604_BRIGHTNESS_RUN_DIR:-$PERSIST/run}
SOCK="$SOCK_DIR/brightness.sock"
BIN="$PERSIST/u2604-brightnessd"
LOG="$RUN_DIR/brightnessd.log"
OUT="$RUN_DIR/brightnessd.out"

mkdir -p "$SOCK_DIR" "$RUN_DIR"
chmod 0700 "$RUN_DIR"
chmod 1777 "$SOCK_DIR"

echo $$ > "$PERSIST/brightness-sup.pid"

STOP=0
P=""

cleanup() {
    STOP=1
    if [ -n "$P" ]; then
        kill -TERM "$P" 2>/dev/null
        # give it up to 2s to exit cleanly, then force only that exact PID
        _n=0
        while [ -d "/proc/$P" ] && [ $_n -lt 20 ]; do
            sleep 0.1
            _n=$((_n + 1))
        done
        [ -d "/proc/$P" ] && kill -KILL "$P" 2>/dev/null
    fi
    rm -f "$SOCK"
    exit 0
}

trap cleanup TERM INT HUP

while [ "$STOP" = "0" ]; do
    # Only remove a stale socket; never touch a live one.
    [ -S "$SOCK" ] || rm -f "$SOCK"

    "$BIN" --socket "$SOCK" --log "$LOG" --pidfile "$PERSIST/brightness.pid" \
        </dev/null >>"$OUT" 2>&1 &
    P=$!

    echo "$P" > "$PERSIST/brightness.pid"
    echo "$P" > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo 0 > "/proc/$P/oom_score_adj" 2>/dev/null || true

    # wait for the socket, then relax permissions for the container user
    _i=0
    while [ $_i -lt 15 ]; do
        if [ -S "$SOCK" ]; then
            chmod 0666 "$SOCK" 2>/dev/null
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

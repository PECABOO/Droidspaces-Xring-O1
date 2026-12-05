#!/system/bin/sh
# u2604 XRING O1 gpufreq Lazy Boost host supervisor.
# Mirrors brightness-supervisor.sh: root cgroup, pidfile, exact PID signaling only.

echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
BIN="$PERSIST/u2604-gpufreq-boostd"
STATUS="$SOCK_DIR/gpufreq-boost.status"
OUT="$SOCK_DIR/gpufreq-boost.out"

mkdir -p "$SOCK_DIR"
chmod 0777 "$SOCK_DIR"

echo $$ > "$PERSIST/gpufreq-boost-sup.pid"

STOP=0
P=""

cleanup() {
    STOP=1
    if [ -n "$P" ]; then
        kill -TERM "$P" 2>/dev/null
        _n=0
        while [ -d "/proc/$P" ] && [ $_n -lt 20 ]; do
            sleep 0.1
            _n=$((_n + 1))
        done
        [ -d "/proc/$P" ] && kill -KILL "$P" 2>/dev/null
    fi
    exit 0
}

trap cleanup TERM INT HUP

while [ "$STOP" = "0" ]; do
    "$BIN" --status "$STATUS" --pidfile "$PERSIST/gpufreq-boost.pid" \
        </dev/null >>"$OUT" 2>&1 &
    P=$!
    echo "$P" > "$PERSIST/gpufreq-boost.pid"
    echo "$P" > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo 0 > "/proc/$P/oom_score_adj" 2>/dev/null || true

    wait "$P" || true
    [ "$STOP" = "1" ] && break
    sleep 2
done

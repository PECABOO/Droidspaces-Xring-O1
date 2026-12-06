#!/system/bin/sh
# u2604 MaliBridge host supervisor.
# Launches the bridge binary as u2604-mali-bridge (renamed from vkbridge-server so that
# unrelated tooling which matches on the *vkbridge-server* name can no longer find it).
echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
mkdir -p "$SOCK_DIR"
chmod 0777 "$SOCK_DIR"
export VKBRIDGE_MEM_BUDGET_TOTAL_MB=4096
export VKBRIDGE_MEM_BUDGET_PID_MB=2048
export VKBRIDGE_MEM_MIN_AVAIL_MB=2048
export VKBRIDGE_MAP_LIMIT=60000
export VKBRIDGE_MEM_STATS=1
export VKBRIDGE_CACHED_READBACK=1
export VKBRIDGE_SERVER_HIDE_EXTS=VK_KHR_push_descriptor
export VKBRIDGE_NO_DESC_BATCH=1
echo $$ > "$PERSIST/sup.pid"
STOP=0
trap 'STOP=1; [ -n "${P:-}" ] && kill -TERM "$P" 2>/dev/null; rm -f "$SOCK_DIR/mali.sock"; exit 0' TERM INT
while [ "$STOP" = "0" ]; do
    rm -f "$SOCK_DIR/mali.sock"
    "$PERSIST/u2604-mali-bridge" --socket "$SOCK_DIR/mali.sock" --log "$SOCK_DIR/server.log" </dev/null >>"$SOCK_DIR/stdout.log" 2>&1 &
    P=$!
    echo "$P" > "$PERSIST/server.pid"
    echo "$P" > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo 0 > "/proc/$P/oom_score_adj" 2>/dev/null || true
    for _i in 1 2 3 4 5 6 7 8 9 10; do
        [ -S "$SOCK_DIR/mali.sock" ] && chmod 0666 "$SOCK_DIR/mali.sock" && break
        sleep 0.2
    done
    wait "$P" || true
    [ "$STOP" = "1" ] && break
    sleep 1
done

#!/system/bin/sh
# supervisor.sh — keep exactly one MaliBridge vkbridge-server alive forever.
#
# THE PROBLEM THIS SOLVES
# -----------------------
# vkbridge-server installs a PR_SET_PDEATHSIG handler: when its parent thread
# dies, the kernel sends it SIGKILL. Under `adb shell su -c '...'` the parent is
# the adbd session, which Android tears down (and reaps the whole cgroup) as soon
# as the adb connection drops. Net effect: the GPU bridge dies mid-frame and the
# container's Vulkan clients get ECONNRESET / hang.
#
# THE FIX (two parts, both needed)
# --------------------------------
#   1. a supervisor that NEVER exits, so PDEATHSIG never fires, and that
#      re-execs the server if it dies for any other reason;
#   2. move both supervisor and server into the ROOT cgroup by writing their PIDs
#      to /sys/fs/cgroup/cgroup.procs, so Android's per-session cgroup reaping
#      cannot collect them.
#
# Also: oom_score_adj 0 so the LMKD does not pick the GPU bridge during memory
# pressure (it is a foreground-class service for our purposes).
#
# Started by the KSU module's service.sh via setsid; safe to run by hand for
# debugging (it is idempotent: it removes a stale socket before binding).
set -u

PERSIST=${PERSIST:-/data/adb/u2604-mali-host}
SERVER=${SERVER:-$PERSIST/vkbridge-server}
SOCK_DIR=${SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
SOCK=$SOCK_DIR/mali.sock
LOG=$SOCK_DIR/server.log
OUT=$SOCK_DIR/stdout.log

# --- memory budget knobs (MiB). The bridge proxies GPU buffers; without a
# --- budget a runaway client can pin all of system RAM.
export VKBRIDGE_MEM_BUDGET_TOTAL_MB=${VKBRIDGE_MEM_BUDGET_TOTAL_MB:-4096}
export VKBRIDGE_MEM_BUDGET_PID_MB=${VKBRIDGE_MEM_BUDGET_PID_MB:-2048}
export VKBRIDGE_MEM_MIN_AVAIL_MB=${VKBRIDGE_MEM_MIN_AVAIL_MB:-2048}
export VKBRIDGE_MAP_LIMIT=${VKBRIDGE_MAP_LIMIT:-60000}
export VKBRIDGE_MEM_STATS=${VKBRIDGE_MEM_STATS:-1}
export VKBRIDGE_CACHED_READBACK=${VKBRIDGE_CACHED_READBACK:-1}

# --- part 2 of the fix: escape the adb session cgroup
echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

mkdir -p "$SOCK_DIR"
chmod 0777 "$SOCK_DIR"

[ -x "$SERVER" ] || { echo "supervisor: missing $SERVER" >&2; exit 1; }

echo $$ > "$PERSIST/sup.pid"
: > "$OUT"

STOP=0
P=""

on_term() {
    STOP=1
    [ -n "$P" ] && kill -TERM "$P" 2>/dev/null
    rm -f "$SOCK"
    exit 0
}
trap on_term TERM INT

while [ "$STOP" = "0" ]; do
    # Always start from a clean socket: a stale unix socket makes bind() fail
    # with EADDRINUSE and the server exits before anyone can connect.
    rm -f "$SOCK"

    "$SERVER" --socket "$SOCK" --log "$LOG" </dev/null >>"$OUT" 2>&1 &
    P=$!

    echo "$P" > "$PERSIST/server.pid"

    # --- part 2 again, for the child
    echo "$P" > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo 0 > "/proc/$P/oom_score_adj" 2>/dev/null || true

    # The socket appears within ~1 s of exec; poll briefly, then relax perms so
    # the container's unprivileged desktop user can connect.
    for _i in 1 2 3 4 5 6 7 8 9 10; do
        [ -S "$SOCK" ] && chmod 0666 "$SOCK" && break
        sleep 0.2
    done

    wait "$P" || true
    [ "$STOP" = "1" ] && break

    # Crash loop backoff: one second is enough to absorb a transient EADDRINUSE,
    # and short enough that a client reconnect succeeds immediately.
    sleep 1
done

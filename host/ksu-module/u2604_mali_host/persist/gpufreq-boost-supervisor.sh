#!/system/bin/sh
# u2604 XRING O1 gpufreq Lazy Boost host supervisor (M3 hardened).
#
# Design contract (all four are required for a daemon that must survive for days):
#
#  1. SINGLETON. Ownership is an atomically created lock *directory*
#     ($LOCKDIR = .../gpufreq-boost.lock) holding the owner PID. `mkdir` is the
#     only atomic primitive available to toybox sh, so it is the mutex. A lock is
#     only considered live when /proc/<pid>/cmdline still names this script, which
#     makes PID reuse after a restart harmless. A stale lock is reaped and re-taken.
#     Nothing else in the system may run two supervisors: two of them would each
#     own a boostd and the two would fight over user_freq / dvfs_period.
#
#  2. SIGHUP IS NOT A STOP SIGNAL. The previous revision trapped HUP into the
#     cleanup path, so any session teardown (adb/su shell exit, cgroup or tty
#     hangup) silently killed the supervisor *and* its child, leaving the status
#     file frozen at the last write with no process behind it. A daemon must
#     ignore HUP/QUIT/PIPE and only honour TERM/INT.
#
#  3. SELF-HEALING WITH BACKOFF. The child is restarted with exponential backoff
#     (1,2,4,8,16,30 s cap) and the backoff is reset only after the child has run
#     for >=60 s, so a crash-looping binary cannot become a fork storm. Restarting
#     the *supervisor* is the job of the sibling gpufreq-boost-watchdog.sh, which
#     blocks in `wait` and so costs nothing while healthy.
#
#  4. LMK RESISTANCE. Supervisor and child are pushed into the root cgroup and to
#     oom_score_adj=-900 (verified writable on this kernel). -1000 is reserved for
#     init-class processes; -900 keeps the daemon effectively unkillable by lmkd
#     while still allowing an explicit root kill for debugging.
#
# Idle cost is zero by construction: the supervisor only ever blocks in `wait`,
# and the watchdog wakes once every 10 s to stat one directory.
#
# Exact-PID signalling only.

echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
RUN_DIR=${U2604_GPUFREQ_SUP_RUN_DIR:-$PERSIST/run}
BIN="$PERSIST/u2604-gpufreq-boostd"
STATUS="$SOCK_DIR/gpufreq-boost.status"
OUT="$RUN_DIR/gpufreq-boost.out"
LOG="$RUN_DIR/gpufreq-boost-supervisor.log"
PIDFILE="$PERSIST/gpufreq-boost.pid"
SUPPID="$PERSIST/gpufreq-boost-sup.pid"
LOCKDIR="$PERSIST/gpufreq-boost.lock"
STOPMARK="$PERSIST/gpufreq-boost.stopping"
SELF=gpufreq-boost-supervisor.sh

mkdir -p "$SOCK_DIR" "$RUN_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null
chmod 1777 "$SOCK_DIR" 2>/dev/null

# --- logging (bounded; the file is truncated instead of growing without limit) ---
log() {
    if [ -f "$LOG" ] && [ "$(stat -c %s "$LOG" 2>/dev/null || echo 0)" -gt 262144 ]; then
        : > "$LOG"
    fi
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
}

# A marker from a previous intentional stop must not veto this run.
rm -f "$STOPMARK" 2>/dev/null

# --- singleton: is <pid> a live supervisor? ---
is_sup_pid() {
    _p="$1"
    [ -n "$_p" ] || return 1
    [ -d "/proc/$_p" ] || return 1
    tr '\0' ' ' < "/proc/$_p/cmdline" 2>/dev/null | grep -q "$SELF"
}

acquire_lock() {
    if mkdir "$LOCKDIR" 2>/dev/null; then
        echo $$ > "$LOCKDIR/pid" 2>/dev/null
        return 0
    fi
    _owner=$(cat "$LOCKDIR/pid" 2>/dev/null)
    if is_sup_pid "$_owner"; then
        # Genuine duplicate launch (manual `sh service.sh`, second boot stage, ...).
        return 1
    fi
    # Stale lock: previous owner died without cleanup. Reap and retake once.
    log "reaping stale lock (owner=${_owner:-none})"
    rm -rf "$LOCKDIR" 2>/dev/null
    if mkdir "$LOCKDIR" 2>/dev/null; then
        echo $$ > "$LOCKDIR/pid" 2>/dev/null
        return 0
    fi
    return 1
}

if ! acquire_lock; then
    log "another supervisor owns $LOCKDIR, exiting"
    exit 1
fi

# --- orphan reaping: if a previous supervisor was SIGKILLed, its boostd child was
#     reparented to init and is still writing user_freq / dvfs_period. Starting a
#     second boostd on top of it is exactly the duplicate-instance failure we are
#     fixing, so retire the orphan first -- by exact PID, and only after confirming
#     via cmdline that the PID really is our binary.
is_boostd_pid() {
    _p="$1"
    [ -n "$_p" ] || return 1
    [ -d "/proc/$_p" ] || return 1
    tr '\0' ' ' < "/proc/$_p/cmdline" 2>/dev/null | grep -q "u2604-gpufreq-boostd"
}

_orphan=$(cat "$PIDFILE" 2>/dev/null)
if is_boostd_pid "$_orphan" && [ "$_orphan" != "$$" ]; then
    log "reaping orphaned boostd pid=$_orphan"
    kill -TERM "$_orphan" 2>/dev/null
    _n=0
    while [ -d "/proc/$_orphan" ] && [ $_n -lt 20 ]; do
        sleep 0.1
        _n=$((_n + 1))
    done
    [ -d "/proc/$_orphan" ] && kill -KILL "$_orphan" 2>/dev/null
fi

echo $$ > "$SUPPID"
echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
echo -900 > "/proc/$$/oom_score_adj" 2>/dev/null || true
log "supervisor up (lock=$LOCKDIR, oom_score_adj=$(cat /proc/$$/oom_score_adj 2>/dev/null))"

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
    rm -f "$PIDFILE" 2>/dev/null
    # A clean stop must not be undone by the guard, and a crash must never look
    # like a clean stop. This marker is the only thing that means "on purpose".
    : > "$STOPMARK" 2>/dev/null
    rm -rf "$LOCKDIR" 2>/dev/null
    log "supervisor stop (requested)"
    exit 0
}

trap cleanup TERM INT
# HUP/QUIT/PIPE must be absorbed, never acted on: a daemon that exits on hangup
# is a daemon that dies whenever its launching shell goes away.
trap '' HUP QUIT PIPE


# Make sure a guard exists. When this supervisor was itself started by the guard,
# the guard sets U2604_GPUFREQ_GUARDED=1 and this is a no-op -- otherwise the two
# would bootstrap each other forever.
if [ "${U2604_GPUFREQ_GUARDED:-0}" != "1" ] && [ -x "$PERSIST/gpufreq-boost-watchdog.sh" ]; then
    _wd=$(cat "$PERSIST/gpufreq-boost-wd.pid" 2>/dev/null)
    if ! { [ -n "$_wd" ] && tr '\0' ' ' < "/proc/$_wd/cmdline" 2>/dev/null | grep -q "gpufreq-boost-watchdog.sh"; }; then
        log "no guard found, spawning gpufreq-boost-watchdog.sh"
        setsid "$PERSIST/gpufreq-boost-watchdog.sh" </dev/null >>"$OUT" 2>&1 &
    fi
fi

BACKOFF=1
while [ "$STOP" = "0" ]; do
    _t0=$(date +%s)

    "$BIN" --status "$STATUS" --pidfile "$PIDFILE" \
        </dev/null >>"$OUT" 2>&1 &
    P=$!
    echo "$P" > "$PIDFILE"
    echo "$P" > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true
    echo -900 > "/proc/$P/oom_score_adj" 2>/dev/null || true
    log "boostd started pid=$P"

    wait "$P"
    _rc=$?
    [ "$STOP" = "1" ] && break

    _ran=$(( $(date +%s) - _t0 ))
    log "boostd pid=$P exited after ${_ran}s (wait_rc=$_rc), restarting in ${BACKOFF}s"

    # A child that survived a while was not crash-looping: forgive the backoff.
    if [ "$_ran" -ge 60 ]; then
        BACKOFF=1
    fi
    sleep "$BACKOFF"
    BACKOFF=$(( BACKOFF * 2 ))
    [ "$BACKOFF" -gt 30 ] && BACKOFF=30
done

#!/system/bin/sh
# u2604 XRING O1 gpufreq boost -- level-2 guard ("watchdog").
#
# WHY THIS FILE EXISTS
# --------------------
# The level-1 supervisor already restarts its boostd child, but nothing restarted
# the supervisor itself: a SIGKILL, an lmkd reclaim or a cgroup teardown left the
# status file frozen at its last write with no process behind it, and the only
# recovery was a manual `sh service.sh`. This guard is that missing link.
#
# ZERO IDLE COST BY CONSTRUCTION
# ------------------------------
# In the normal path this script starts the supervisor once and then blocks
# forever in `wait`. A poll loop would fork a `sleep` every few seconds for the
# whole life of the tablet; blocking on `wait` costs nothing until the child
# actually dies. The only polling is the rare ATTACH path described below.
#
# INTENTIONAL STOP vs CRASH
# -------------------------
# A clean stop must not be undone by the guard, and a crash must never be mistaken
# for a clean stop. The supervisor touches $STOPMARK from its TERM/INT handler;
# this guard only stands down when that marker is present, and it clears any stale
# marker before starting. SIGKILL leaves no marker, so it always restarts.
#
# ATTACH MODE (why there is no bootstrap loop)
# --------------------------------------------
# The supervisor also spawns a guard when it finds none, so a guard can come up
# while a supervisor is already live. If the guard blindly spawned its own
# supervisor, the singleton lock would reject it, the guard would read that as a
# crash, and the two would restart each other forever. So before spawning, the
# guard checks whether a live supervisor already owns the level-1 lock and, if so,
# simply attaches to it instead of starting a rival.
#
# SINGLETON
# ---------
# Own atomic mkdir lock ($WDLOCK). Two guards would each own a supervisor and the
# pair would fight over user_freq / dvfs_period.
#
# Exact-PID signalling only.

echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null || true

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
RUN_DIR=${U2604_GPUFREQ_WD_RUN_DIR:-$PERSIST/run}
OUT="$RUN_DIR/gpufreq-boost.out"
LOG="$RUN_DIR/gpufreq-boost-supervisor.log"
WDLOCK="$PERSIST/gpufreq-boost-watchdog.lock"
WDPID="$PERSIST/gpufreq-boost-wd.pid"
SUPLOCK="$PERSIST/gpufreq-boost.lock"
STOPMARK="$PERSIST/gpufreq-boost.stopping"
SUP="$PERSIST/gpufreq-boost-supervisor.sh"
SELF=gpufreq-boost-watchdog.sh

mkdir -p "$SOCK_DIR" "$RUN_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null
chmod 1777 "$SOCK_DIR" 2>/dev/null

# T89: zero-fork sleep for the rare ATTACH polling loop using mksh's builtin
# `read -t` on a persistent FIFO, falling back to /bin/sleep otherwise.
WD_FIFO="$RUN_DIR/gpufreq-boost-wd.tick"
WD_READ_T=0
[ -p "$WD_FIFO" ] || {
    rm -f "$WD_FIFO" 2>/dev/null
    mkfifo "$WD_FIFO" 2>/dev/null
}
if [ -p "$WD_FIFO" ] && exec 9<>"$WD_FIFO" 2>/dev/null; then
    # shellcheck disable=SC3045  # mksh extension, feature-detected below
    read -t 0 _wd_probe <&9 2>/dev/null
    [ "$?" -ne 2 ] && WD_READ_T=1
fi

wd_sleep() {
    if [ "$WD_READ_T" = "1" ]; then
        # shellcheck disable=SC3045,SC2162  # mksh builtin timeout; zero forks
        read -t "$1" _wd_tick <&9 2>/dev/null || true
    else
        sleep "$1"
    fi
}

log() {
    if [ -f "$LOG" ] && [ "$(stat -c %s "$LOG" 2>/dev/null || echo 0)" -gt 262144 ]; then
        : > "$LOG"
    fi
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
}

cmdline_has() {
    _p="$1"; _pat="$2"
    [ -n "$_p" ] || return 1
    [ -d "/proc/$_p" ] || return 1
    tr '\0' ' ' < "/proc/$_p/cmdline" 2>/dev/null | grep -q "$_pat"
}

# PID of a live level-1 supervisor, or empty.
live_sup_pid() {
    _c=$(cat "$SUPLOCK/pid" 2>/dev/null)
    if cmdline_has "$_c" "gpufreq-boost-supervisor.sh"; then
        echo "$_c"
    fi
}

# --- singleton ---
if ! mkdir "$WDLOCK" 2>/dev/null; then
    _owner=$(cat "$WDLOCK/pid" 2>/dev/null)
    if cmdline_has "$_owner" "$SELF"; then
        log "guard already running (pid=$_owner), exiting"
        exit 1
    fi
    log "reaping stale guard lock (owner=${_owner:-none})"
    rm -rf "$WDLOCK" 2>/dev/null
    mkdir "$WDLOCK" 2>/dev/null || exit 1
fi
echo $$ > "$WDLOCK/pid" 2>/dev/null
echo $$ > "$WDPID" 2>/dev/null
echo -900 > "/proc/$$/oom_score_adj" 2>/dev/null || true
log "guard up (oom_score_adj=$(cat /proc/$$/oom_score_adj 2>/dev/null))"

# A marker left over from a previous intentional stop must not veto this run.
rm -f "$STOPMARK" 2>/dev/null

STOP=0
P=""
cleanup() {
    STOP=1
    if [ -n "$P" ]; then
        kill -TERM "$P" 2>/dev/null
        _n=0
        while [ -d "/proc/$P" ] && [ $_n -lt 30 ]; do
            sleep 0.1
            _n=$((_n + 1))
        done
        [ -d "/proc/$P" ] && kill -KILL "$P" 2>/dev/null
    fi
    rm -rf "$WDLOCK" 2>/dev/null
    rm -f "$WDPID" 2>/dev/null
    log "guard stop (requested)"
    exit 0
}
trap cleanup TERM INT
trap '' HUP QUIT PIPE

BACKOFF=2
while [ "$STOP" = "0" ]; do
    # ATTACH: never start a rival supervisor. If one is already live, follow it
    # with a coarse 10 s poll (this path is rare; the normal path never polls).
    while [ "$STOP" = "0" ]; do
        _live=$(live_sup_pid)
        [ -n "$_live" ] || break
        log "attaching to live supervisor pid=$_live"
        while [ "$STOP" = "0" ] && cmdline_has "$_live" "gpufreq-boost-supervisor.sh"; do
            wd_sleep 10
        done
    done
    [ "$STOP" = "1" ] && break

    _t0=$(date +%s)
    # Tell the supervisor it is already guarded so it does not spawn a second guard.
    U2604_GPUFREQ_GUARDED=1 "$SUP" </dev/null >>"$OUT" 2>&1 &
    P=$!
    log "supervisor started pid=$P"

    wait "$P"
    _rc=$?
    [ "$STOP" = "1" ] && break

    if [ -f "$STOPMARK" ]; then
        rm -f "$STOPMARK" 2>/dev/null
        log "supervisor pid=$P stopped intentionally, guard standing down"
        break
    fi

    _ran=$(( $(date +%s) - _t0 ))
    log "supervisor pid=$P died uncleanly after ${_ran}s (rc=$_rc), restarting in ${BACKOFF}s"
    if [ "$_ran" -ge 120 ]; then
        BACKOFF=2
    fi
    sleep "$BACKOFF"
    BACKOFF=$(( BACKOFF * 2 ))
    [ "$BACKOFF" -gt 60 ] && BACKOFF=60
done

rm -rf "$WDLOCK" 2>/dev/null
rm -f "$WDPID" 2>/dev/null
exit 0

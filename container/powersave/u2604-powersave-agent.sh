#!/bin/sh
# u2604 T22 powersave agent -- CONTAINER side (Ubuntu 26.04, systemd).
#
# ROLE
#   Reads the state the host watcher publishes on the shared bind mount
#   (/opt/mb-sock == host /data/local/tmp/mb-sock-ubuntu2604):
#       powersave.state     key=value snapshot, written with rename(2)
#       powersave.poke      FIFO, wake-up only (may be missing: never fatal)
#       powersave.disabled  manual bypass switch, honoured in both directions
#   and applies exactly one thing: the system power profile.
#       saver  -> powerprofilesctl set power-saver (when available)
#       active -> powerprofilesctl set <profile captured before saver>
#
# WHAT IT DELIBERATELY DOES NOT DO
#   * It never freezes, stops, reniced or signals a user process. No systemctl
#     stop, no SIGSTOP, no cgroup freezer, no `kill` other than the exact PID of
#     its own heartbeat child. A compile, a download, an ssh session, systemd,
#     journald, NetworkManager and the desktop session keep running untouched.
#   * It never touches gnome-shell's scheduling class, its refresh rate or its
#     timers. The saving comes from the platform power profile (EPP / GPU devfreq
#     hints / panel self-refresh), which is the only knob that is safe to move
#     under a live compositor.
#   * Optional extension point: executable hooks in $HOOK_DIR/idle.d/*.sh and
#     $HOOK_DIR/active.d/*.sh run on each transition with a hard 5 s timeout (or
#     fire-and-forget when `timeout` is absent). Empty by default; a hook that
#     hangs or fails can never wedge the agent.
#
# FAULT SAFETY (the desktop must never be stuck in saver)
#   1. TERM/INT and any EXIT restore the captured profile before leaving.
#   2. A stale heartbeat (host watcher killed, tablet rebooted, bind mount gone)
#      restores active by itself after HOST_STALE seconds.
#   3. The profile captured before saver is persisted in $PROFILE_SAVED, so a
#      crash *while in saver* is recovered by the next start. If the captured
#      profile is itself "power-saver" (i.e. we crashed and restarted inside
#      saver), the restore target falls back to $DEFAULT_PROFILE instead of
#      latching saver forever.
#   4. A missing powerprofilesctl, a failing D-Bus call or a read-only mount are
#      logged and skipped: the agent degrades to a state publisher, never to a
#      blocker.
#
# IDLE COST
#   The loop blocks in `read` on the FIFO: zero wake-ups while nothing happens.
#   One heartbeat child writes one byte every $TICK seconds so staleness can be
#   detected; that is the entire steady-state cost.

# shellcheck shell=sh

SHARED=${U2604_PS_SHARED:-/opt/mb-sock}
RUN_DIR=${U2604_PS_RUN_DIR:-/run/u2604-powersave}
HOOK_DIR=${U2604_PS_HOOK_DIR:-/etc/u2604-powersave}
PP=${U2604_PS_POWERPROFILESCTL:-powerprofilesctl}
DEFAULT_PROFILE=${U2604_PS_DEFAULT_PROFILE:-balanced}
TICK=${U2604_PS_TICK:-5}
HOST_STALE=${U2604_PS_HOST_STALE:-45}
LOG=${U2604_PS_LOG:-$SHARED/powersave-agent.log}

STATE_FILE=$SHARED/powersave.state
FIFO=$SHARED/powersave.poke
DISABLE=$SHARED/powersave.disabled
PROFILE_SAVED=$RUN_DIR/profile.saved
AGENT_STATE=$RUN_DIR/agent.state
IDLE_MARK=$RUN_DIR/idle
PIDFILE=$RUN_DIR/agent.pid
LOG_MAX=262144
SELF=u2604-powersave-agent.sh

num_or() {
    case "$1" in
        ''|*[!0-9]*) printf '%s' "$2" ;;
        *) printf '%s' "$1" ;;
    esac
}

TICK=$(num_or "$TICK" 5)
HOST_STALE=$(num_or "$HOST_STALE" 45)
[ "$TICK" -ge 1 ] || TICK=1
[ "$HOST_STALE" -ge 5 ] || HOST_STALE=5

mkdir -p "$RUN_DIR" 2>/dev/null
mkdir -p "$SHARED" 2>/dev/null

log() {
    if [ -f "$LOG" ]; then
        _lsz=$(stat -c %s "$LOG" 2>/dev/null)
        case "$_lsz" in ''|*[!0-9]*) _lsz=0 ;; esac
        if [ "$_lsz" -gt "$LOG_MAX" ]; then
            : > "$LOG" 2>/dev/null
        fi
    fi
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
}

have_pp() {
    command -v "$PP" >/dev/null 2>&1
}

# --- power profile ---------------------------------------------------------

pp_get() {
    have_pp || return 1
    "$PP" get 2>/dev/null
}

pp_set() {
    have_pp || return 1
    "$PP" set "$1" 2>/dev/null
}

valid_profile() {
    case "$1" in
        performance|balanced|power-saver) return 0 ;;
        *) return 1 ;;
    esac
}

# save_profile: capture the pre-saver profile once. Never captures "power-saver"
# as the restore target -- that value can only be observed here when a previous
# agent died inside saver, and latching it would leave the desktop slow forever.
save_profile() {
    [ -f "$PROFILE_SAVED" ] && return 0
    _sp=$(pp_get)
    valid_profile "$_sp" || _sp=""
    if [ -z "$_sp" ]; then
        _sp=$DEFAULT_PROFILE
    elif [ "$_sp" = "power-saver" ]; then
        log "WARN pre-saver profile reads power-saver (previous crash?); restoring to $DEFAULT_PROFILE"
        _sp=$DEFAULT_PROFILE
    fi
    printf '%s\n' "$_sp" > "$PROFILE_SAVED" 2>/dev/null
    log "captured pre-saver profile: $_sp"
}

restore_profile() {
    [ -f "$PROFILE_SAVED" ] || return 0
    _rp=""
    # Value, not exit status: `read` returns 1 on a file without a trailing
    # newline even though it assigned the value (same reasoning as the watcher).
    read -r _rp < "$PROFILE_SAVED" 2>/dev/null
    valid_profile "$_rp" || _rp=$DEFAULT_PROFILE
    if pp_set "$_rp"; then
        log "power profile restored to $_rp"
    else
        log "WARN cannot restore power profile to $_rp (powerprofilesctl missing or D-Bus unavailable)"
    fi
    rm -f "$PROFILE_SAVED" 2>/dev/null
}

run_hooks() {
    _rh_dir=$HOOK_DIR/$1.d
    [ -d "$_rh_dir" ] || return 0
    for _rh_h in "$_rh_dir"/*.sh; do
        [ -f "$_rh_h" ] && [ -x "$_rh_h" ] || continue
        if command -v timeout >/dev/null 2>&1; then
            timeout 5 "$_rh_h" >/dev/null 2>&1
        else
            # No timeout(1): never let a hook block the state machine.
            "$_rh_h" >/dev/null 2>&1 &
        fi
    done
}

# CUR starts as "unknown" on purpose: the very first evaluation must run the
# full apply path and publish agent.state, and must restore a profile captured
# by a previous (crashed) run even when the host is already back to active.
CUR=unknown
SINCE=0

write_agent_state() {
    _wa_tmp="$AGENT_STATE.tmp.$$"
    {
        printf 'version=1\n'
        printf 'state=%s\n' "$CUR"
        printf 'reason=%s\n' "$1"
        printf 'since=%s\n' "$SINCE"
        printf 'profile=%s\n' "$(pp_get 2>/dev/null)"
        printf 'saved_profile=%s\n' "$(cat "$PROFILE_SAVED" 2>/dev/null)"
        printf 'disabled=%s\n' "$([ -e "$DISABLE" ] && printf yes || printf no)"
        printf 'pid=%s\n' "$$"
    } > "$_wa_tmp" 2>/dev/null && chmod 0644 "$_wa_tmp" 2>/dev/null \
        && mv -f "$_wa_tmp" "$AGENT_STATE" 2>/dev/null || rm -f "$_wa_tmp" 2>/dev/null
}

enter_saver() {
    [ "$CUR" = "saver" ] && return 0
    save_profile
    if pp_set power-saver; then
        log "entered saver (power profile -> power-saver, reason=$1)"
    else
        log "entered saver without powerprofilesctl (reason=$1); state published only"
    fi
    : > "$IDLE_MARK" 2>/dev/null
    CUR=saver
    SINCE=$(date +%s 2>/dev/null)
    run_hooks idle
    write_agent_state "$1"
}

enter_active() {
    [ "$CUR" = "active" ] && return 0
    restore_profile
    rm -f "$IDLE_MARK" 2>/dev/null
    CUR=active
    SINCE=$(date +%s 2>/dev/null)
    log "entered active (reason=$1)"
    run_hooks active
    write_agent_state "$1"
}

# --- lifecycle -------------------------------------------------------------

# Singleton, checked *before* any trap is installed: a duplicate start must exit
# without running cleanup, or it would restore the pre-saver profile that the
# live agent is still tracking. Two agents would capture two different
# "pre-saver" profiles and the second one would restore the wrong value on stop.
# Same guard as the host daemons -- the pidfile is only trusted while
# /proc/<pid>/cmdline still names this script, so a recycled PID can never look
# alive.
_old=$(cat "$PIDFILE" 2>/dev/null)
if [ -n "$_old" ] && [ "$_old" != "$$" ] && [ -r "/proc/$_old/cmdline" ] \
   && grep -q "$SELF" "/proc/$_old/cmdline" 2>/dev/null; then
    log "another agent is already running (pid=$_old), exiting"
    exit 0
fi

STOP=0
TICKER=""
RESTORED=0

cleanup() {
    trap - EXIT 2>/dev/null
    STOP=1
    # Fault safety #1: never leave the desktop in saver on the way out. Runs for
    # TERM/INT and for any ordinary exit; guarded so it can only run once.
    if [ "$RESTORED" = "0" ]; then
        RESTORED=1
        if [ "$CUR" = "saver" ]; then
            restore_profile
            rm -f "$IDLE_MARK" 2>/dev/null
            run_hooks active
        fi
        write_agent_state "agent_stop"
    fi
    # Exact-PID only: this kills the heartbeat child this agent started, nothing
    # else on the system.
    if [ -n "$TICKER" ] && [ -d "/proc/$TICKER" ]; then
        kill -TERM "$TICKER" 2>/dev/null
    fi
    rm -f "$PIDFILE" 2>/dev/null
    log "agent stop (profile handed back, state=active)"
    exit 0
}

trap cleanup TERM INT
trap cleanup EXIT
trap '' HUP QUIT PIPE

echo $$ > "$PIDFILE" 2>/dev/null

# A stale "idle" marker from a crashed run must not outlive the crash.
rm -f "$IDLE_MARK" 2>/dev/null

if have_pp; then _have_pp=yes; else _have_pp=no; fi
log "agent started (pid $$, shared=$SHARED, tick=${TICK}s, host_stale=${HOST_STALE}s, powerprofilesctl=$_have_pp)"

# Startup reconcile: a profile captured by a previous run means that run died
# inside saver (a clean stop always removes the file). Restore first, then let
# the loop re-apply saver if the host still asks for it -- the desktop is never
# inherited in the slow profile.
if [ -f "$PROFILE_SAVED" ]; then
    log "found profile captured by a previous run; restoring before first evaluation"
    restore_profile
fi

# Heartbeat child: one byte every TICK seconds so the main loop can notice a
# dead host. Re-opens the FIFO each tick (O_RDWR never blocks) so a recreated
# FIFO is picked up automatically.
(
    while [ "$STOP" = "0" ]; do
        sleep "$TICK" 2>/dev/null
        [ "$STOP" = "0" ] || break
        exec 8<>"$FIFO" 2>/dev/null || continue
        printf 'tick\n' >&8 2>/dev/null
        exec 8>&- 2>/dev/null
    done
) &
TICKER=$!

# --- main loop -------------------------------------------------------------
while [ "$STOP" = "0" ]; do
    # 1. Attach to the FIFO first: a poke that lands between attach and evaluate
    #    is buffered by the kernel, so it can never be lost, and the evaluate
    #    below already sees any state change that happened before the attach.
    if [ ! -p "$FIFO" ]; then
        [ -e "$FIFO" ] && rm -f "$FIFO" 2>/dev/null
        mkfifo "$FIFO" 2>/dev/null && chmod 0666 "$FIFO" 2>/dev/null
    fi
    exec 3<>"$FIFO" 2>/dev/null

    # 2. Evaluate the published state.
    _st=""
    _rsn=""
    _hb=""
    if [ -r "$STATE_FILE" ]; then
        while IFS='=' read -r _k _v; do
            case "$_k" in
                state) _st=$_v ;;
                reason) _rsn=$_v ;;
                hb) _hb=$_v ;;
            esac
        done < "$STATE_FILE"
    fi

    _now=$(date +%s 2>/dev/null)
    case "$_now" in ''|*[!0-9]*) _now=0 ;; esac
    case "$_hb" in ''|*[!0-9]*) _hb=0 ;; esac

    _fresh=0
    if [ "$_hb" -gt 0 ] && [ "$_now" -gt 0 ] && [ $((_now - _hb)) -le "$HOST_STALE" ]; then
        _fresh=1
    fi

    if [ -e "$DISABLE" ]; then
        enter_active disabled
    elif [ "$_st" = "saver" ] && [ "$_fresh" = "1" ]; then
        enter_saver "${_rsn:-host}"
    elif [ "$_st" = "saver" ]; then
        enter_active host_stale
    else
        enter_active "${_rsn:-active}"
    fi

    # 3. Block until the host pokes or the heartbeat ticks. Zero CPU while idle.
    if ! read -r _line <&3 2>/dev/null; then
        # FIFO closed / replaced under us: drop the fd, reopen next round, and
        # back off one second so a broken mount cannot spin.
        exec 3>&- 2>/dev/null
        sleep 1
    fi
done

cleanup

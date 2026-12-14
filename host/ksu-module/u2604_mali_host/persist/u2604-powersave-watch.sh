#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# u2604 T22 powersave watcher -- HOST side (Android /system/bin/sh, mksh).
#
# WHAT IT DOES
#   Once per second it reads exactly two cheap kernel signals:
#     * screen state      /sys/class/backlight/panel0-backlight/brightness  (0 == off)
#     * Anland foreground /proc/<pid>/oom_score_adj of com.anland.consumer   (0 == top-app)
#   While the tablet stays continuously non-interactive -- screen off, or screen
#   on with Anland pushed to the background -- for longer than IDLE_THRESHOLD
#   seconds, it publishes state=saver for the container-side agent
#   (u2604-powersave-agent.sh). The instant the screen is on AND Anland is
#   foreground again it publishes state=active: one rename(2) plus one FIFO
#   poke, i.e. far below the 1 s recovery budget.
#
# WHY A STATE FILE INSTEAD OF A SOCKET
#   The host -> container direction is a *level*, not an event stream. A file
#   written with write-tmp + rename(2) is always a complete, self-consistent
#   snapshot: the agent may start late, restart, or miss every notification and
#   still converge on the right state, and neither side can wedge on a half-open
#   connection. That is the same reason u2604-gpufreq-boostd publishes
#   gpufreq-boost.status the same way. The FIFO ($SOCK_DIR/powersave.poke) is a
#   pure latency optimisation on top: it only wakes the agent so it re-reads the
#   file immediately instead of on its next 5 s safety tick. A missing, stale or
#   unwritable FIFO can never lose a state change.
#
# IDLE COST
#   The steady-state loop is builtins only: one `read` of the backlight node, one
#   `read` of oom_score_adj, one arithmetic test, and one `sleep 1` fork. No awk,
#   no stat, no grep per tick (the 1 s sysfs poll is the only way a plain shell
#   can observe panel state; there is no uevent API available to sh). The state
#   file is rewritten only on a transition or every HB_EVERY seconds, so the loop
#   does not dirty the tmpfs 86 400 times a day.
#
# FAULT SAFETY
#   The container agent must never be left locked in saver. Three independent
#   mechanisms guarantee that:
#     1. TERM/INT (and any other clean exit) rewrite state=active before exiting;
#     2. the agent restores by itself when the heartbeat in the state file goes
#        stale (HOST_STALE, default 45 s), so a SIGKILL of this watcher is safe;
#     3. a disable flag (either $PERSIST/powersave.disabled or the shared
#        $SOCK_DIR/powersave.disabled that `powersave-ctl off` writes) forces
#        active and is re-checked every tick.
#
# Style mirrors anland-sock-watch.sh / gpufreq-boost-supervisor.sh: pidfile guard
# verified through /proc/<pid>/cmdline, bounded log, exact-PID signalling only,
# never pkill / killall, no reboot instruction anywhere.

# shellcheck shell=sh

PERSIST=${U2604_PS_PERSIST:-/data/adb/u2604-mali-host}
SOCK_DIR=${U2604_PS_SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
BACKLIGHT=${U2604_PS_BACKLIGHT:-/sys/class/backlight/panel0-backlight/brightness}
PROC=${U2604_PS_PROC:-/proc}

# Test / diagnostics hooks. All of them are empty in production, and the code
# paths they open cost one `[ -n ... ]` test per tick.
CLOCK=${U2604_PS_CLOCK:-}
SLEEP_CMD=${U2604_PS_SLEEP_CMD:-}
TICKS_FILE=${U2604_PS_TICKS_FILE:-}
ANLAND_PID=${U2604_PS_ANLAND_PID:-}

STATE_FILE=$SOCK_DIR/powersave.state
FIFO=$SOCK_DIR/powersave.poke
DISABLE_SHARED=$SOCK_DIR/powersave.disabled
DISABLE_LOCAL=$PERSIST/powersave.disabled
LOG=$SOCK_DIR/powersave-watch.log
PIDFILE=$PERSIST/u2604-powersave-watch.pid
LOG_MAX=262144
SELF=u2604-powersave-watch.sh

POLL=${U2604_PS_POLL:-1}
# While in saver the loop runs at SAVER_POLL so the wake-up path is measured in
# a fraction of a second instead of up to a full POLL interval. That is the
# difference between "restores in about a second" and "restores within 1 s".
SAVER_POLL=${U2604_PS_SAVER_POLL:-0.25}
IDLE_THRESHOLD=${U2604_PS_IDLE_THRESHOLD:-60}
SOFF_CONFIRM=${U2604_PS_SOFF_CONFIRM:-1}
HB_EVERY=${U2604_PS_HB:-10}
PID_RESCAN=${U2604_PS_PID_RESCAN:-10}

# --- numeric guards --------------------------------------------------------
# A typo in an env override must not turn into a busy loop or a never-idle
# watcher: every tunable is validated once, here.
num_or() {
    case "$1" in
        ''|*[!0-9]*) printf '%s' "$2" ;;
        *) printf '%s' "$1" ;;
    esac
}

POLL=$(num_or "$POLL" 1)
IDLE_THRESHOLD=$(num_or "$IDLE_THRESHOLD" 60)
SOFF_CONFIRM=$(num_or "$SOFF_CONFIRM" 1)
HB_EVERY=$(num_or "$HB_EVERY" 10)
PID_RESCAN=$(num_or "$PID_RESCAN" 10)
[ "$POLL" -ge 1 ] || POLL=1
# SAVER_POLL must be a positive decimal; anything else falls back to 0.25.
case "$SAVER_POLL" in
    ''|*[!0-9.]*|*.*.*) SAVER_POLL=0.25 ;;
    0|0.0|0.00) SAVER_POLL=0.25 ;;
esac
[ "$PID_RESCAN" -ge 1 ] || PID_RESCAN=1
[ "$HB_EVERY" -ge 1 ] || HB_EVERY=1

mkdir -p "$SOCK_DIR" 2>/dev/null
chmod 0777 "$SOCK_DIR" 2>/dev/null
mkdir -p "$PERSIST" 2>/dev/null

# --- single instance -------------------------------------------------------
# Same convention as anland-sock-watch.sh: the pidfile alone is not trusted,
# /proc/<pid>/cmdline must still name this script, so a PID recycled by a reboot
# can never make a dead watcher look alive.
_old=$(cat "$PIDFILE" 2>/dev/null)
if [ -n "$_old" ] && [ "$_old" != "$$" ] && grep -q "$SELF" "/proc/$_old/cmdline" 2>/dev/null; then
    exit 0
fi
echo $$ > "$PIDFILE" 2>/dev/null

log() {
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
}

rotate_log() {
    [ -f "$LOG" ] || return 0
    _sz=$(stat -c %s "$LOG" 2>/dev/null)
    case "$_sz" in ''|*[!0-9]*) return 0 ;; esac
    [ "$_sz" -gt "$LOG_MAX" ] || return 0
    mv -f "$LOG" "$LOG.1" 2>/dev/null
}

now_s() {
    if [ -n "$CLOCK" ]; then
        "$CLOCK" 2>/dev/null
    else
        date +%s
    fi
}

# --- shared channel --------------------------------------------------------

# ensure_fifo: (re)create the wake-up FIFO. A regular file left in its place by
# an older revision, or a FIFO owned by another uid, is replaced -- but only
# after checking that it really is not a FIFO.
ensure_fifo() {
    [ -p "$FIFO" ] && return 0
    [ -e "$FIFO" ] && rm -f "$FIFO" 2>/dev/null
    mkfifo "$FIFO" 2>/dev/null || return 1
    chmod 0666 "$FIFO" 2>/dev/null
    return 0
}

# poke: wake the container agent. Opened O_RDWR on purpose: opening a FIFO for
# writing alone blocks until a reader appears, which would park this watcher
# forever whenever the agent is stopped. With O_RDWR the open never blocks and,
# if nobody is listening, the byte is simply discarded -- the state file remains
# the source of truth.
poke() {
    [ -p "$FIFO" ] || return 0
    ( exec 9<>"$FIFO" 2>/dev/null && printf 'poke\n' >&9 ) 2>/dev/null
    return 0
}

# write_state <state> <reason> <screen> <fg> <idle_for> <now>
# Atomic: tmp file + chmod + rename(2), exactly like write_status() in
# u2604-gpufreq-boostd.c. A reader never sees a truncated file.
write_state() {
    _ws_tmp="$STATE_FILE.tmp.$$"
    if ! {
        printf 'version=1\n'
        printf 'state=%s\n' "$1"
        printf 'reason=%s\n' "$2"
        printf 'since=%s\n' "$_since"
        printf 'hb=%s\n' "$6"
        printf 'screen=%s\n' "$3"
        printf 'anland_fg=%s\n' "$4"
        printf 'idle_for=%s\n' "$5"
        printf 'threshold=%s\n' "$IDLE_THRESHOLD"
        printf 'soff_confirm=%s\n' "$SOFF_CONFIRM"
        printf 'poll=%s\n' "$POLL"
        printf 'pid=%s\n' "$$"
    } > "$_ws_tmp" 2>/dev/null; then
        rm -f "$_ws_tmp" 2>/dev/null
        return 1
    fi
    chmod 0644 "$_ws_tmp" 2>/dev/null
    mv -f "$_ws_tmp" "$STATE_FILE" 2>/dev/null || {
        rm -f "$_ws_tmp" 2>/dev/null
        return 1
    }
    return 0
}

# --- inputs ----------------------------------------------------------------

# read_screen: 1 == panel lit, 0 == off. An unreadable node means "assume on":
# guessing "off" would park a visible desktop in saver, which is the one failure
# mode this component must never produce.
read_screen() {
    # `read` is deliberately not used as the success condition: on a node whose
    # content lacks a trailing newline it still assigns the value but returns 1,
    # and on a missing node it leaves the variable empty. The value is what
    # matters, not the exit status.
    _rs_b=""
    # A readability pre-test keeps the shell's own "cannot open" message off
    # stderr: this runs once a second and must not spam the log or dmesg.
    if [ -r "$BACKLIGHT" ]; then
        read -r _rs_b < "$BACKLIGHT" 2>/dev/null
    fi
    case "$_rs_b" in
        ''|*[!0-9]*) printf '1' ;;
        *) if [ "$_rs_b" -gt 0 ]; then printf '1'; else printf '0'; fi ;;
    esac
}

# anland_pids: pid list of com.anland.consumer. pidof matches on the process
# name, which is what the touchpad-grab daemon does too (cmdline scan). Cached
# and only rescanned every PID_RESCAN ticks -- pidof is a fork and this loop
# runs once a second.
anland_pids() {
    if [ -n "$ANLAND_PID" ]; then
        printf '%s' "$ANLAND_PID"
        return 0
    fi
    pidof com.anland.consumer 2>/dev/null
}

# anland_fg: 1 when any consumer process is top-app (oom_score_adj == 0) --
# the exact test u2604-touchpad-grabd.c uses (update_anland()).
anland_fg() {
    [ -n "$_pids" ] || return 1
    # shellcheck disable=SC2086  # deliberate word splitting: a pid list
    for _af_p in $_pids; do
        [ -d "$PROC/$_af_p" ] || continue
        _af_o=""
        read -r _af_o < "$PROC/$_af_p/oom_score_adj" 2>/dev/null
        [ "$_af_o" = "0" ] && return 0
    done
    return 1
}

# --- lifecycle -------------------------------------------------------------

STOP=0
STATE=active
REASON=watcher_start
_since=0
_last_write=0
_idle_since=0
_pids=""
_scan_in=0
_tick=0

finish() {
    # Fault safety #1: a clean stop must hand the desktop back at full speed.
    # Written before the pidfile is dropped so the agent can never observe
    # "watcher gone" while still being told saver.
    _now=$(now_s)
    case "$_now" in ''|*[!0-9]*) _now=0 ;; esac
    if write_state active watcher_stop "$(read_screen)" 0 0 "$_now"; then
        poke
    fi
    [ "$(cat "$PIDFILE" 2>/dev/null)" = "$$" ] && rm -f "$PIDFILE" 2>/dev/null
    log "watcher stop (state handed back to active)"
    exit 0
}

trap finish TERM INT
# HUP/QUIT/PIPE are absorbed, never acted on: this is a daemon, and a session
# teardown must not silently drop the container out of saver handling.
trap '' HUP QUIT PIPE

ensure_fifo || log "WARN cannot create $FIFO; agent will fall back to its safety tick"
chmod 0666 "$FIFO" 2>/dev/null

log "watcher started (pid $$, poll ${POLL}s, idle_threshold=${IDLE_THRESHOLD}s, soff_confirm=${SOFF_CONFIRM}s, hb=${HB_EVERY}s)"

while [ "$STOP" = "0" ]; do
    _tick=$((_tick + 1))
    [ -n "$TICKS_FILE" ] && printf '%s\n' "$_tick" > "$TICKS_FILE" 2>/dev/null

    _now=$(now_s)
    case "$_now" in ''|*[!0-9]*) _now=0 ;; esac

    _screen=$(read_screen)

    _scan_in=$((_scan_in - 1))
    if [ -z "$_pids" ] || [ "$_scan_in" -le 0 ]; then
        _pids=$(anland_pids)
        _scan_in=$PID_RESCAN
    fi

    _fg=0
    if [ "$_screen" = "1" ] && anland_fg; then
        _fg=1
    fi

    _idle_for=0
    if [ "$_screen" = "1" ] && [ "$_fg" = "1" ]; then
        # Interactive: the idle clock is fully reset, and recovery is immediate
        # (no confirmation delay) so "back to Anland" is a sub-second event.
        _idle_since=0
        _want=active
        _reason=foreground
    else
        [ "$_idle_since" = "0" ] && _idle_since=$_now
        _idle_for=$((_now - _idle_since))
        [ "$_idle_for" -ge 0 ] || _idle_for=0
        _want=$STATE
        _reason=$REASON
        if [ "$_screen" = "0" ] && [ "$_idle_for" -ge "$SOFF_CONFIRM" ]; then
            _want=saver
            _reason=screen_off
        elif [ "$_screen" = "1" ] && [ "$_idle_for" -ge "$IDLE_THRESHOLD" ]; then
            _want=saver
            _reason=background_idle
        fi
    fi

    # Manual bypass wins over everything, in both directions: dropping the flag
    # while in saver restores active on the very next tick.
    if [ -e "$DISABLE_LOCAL" ] || [ -e "$DISABLE_SHARED" ]; then
        if [ "$_want" = "saver" ]; then
            _want=active
            _reason=disabled
        fi
    fi

    # The very first publication documents that the watcher came up, unless the
    # tablet is already idle, in which case the computed reason is kept.
    if [ "$_tick" -eq 1 ] && [ "$_want" = "$STATE" ]; then
        _reason=watcher_start
    fi

    if [ "$_tick" -eq 1 ] || [ "$_want" != "$STATE" ] \
       || [ $((_now - _last_write)) -ge "$HB_EVERY" ]; then
        if [ "$_want" != "$STATE" ]; then
            _since=$_now
        elif [ "$_tick" -eq 1 ]; then
            _since=$_now
        fi
        if write_state "$_want" "$_reason" \
             "$([ "$_screen" = "1" ] && printf on || printf off)" \
             "$_fg" "$_idle_for" "$_now"; then
            _last_write=$_now
            if [ "$_want" != "$STATE" ]; then
                poke
                log "state $STATE -> $_want (reason=$_reason screen=$_screen anland_fg=$_fg idle=${_idle_for}s)"
                STATE=$_want
                REASON=$_reason
                rotate_log
            fi
        else
            log "WARN cannot write $STATE_FILE"
        fi
    fi

    # Saver runs at the faster cadence so a screen-on / foreground event is
    # observed (and published) well inside the 1 s recovery budget.
    if [ "$STATE" = "saver" ]; then
        _interval=$SAVER_POLL
    else
        _interval=$POLL
    fi
    if [ -n "$SLEEP_CMD" ]; then
        "$SLEEP_CMD" "$_interval"
    else
        sleep "$_interval"
    fi
done

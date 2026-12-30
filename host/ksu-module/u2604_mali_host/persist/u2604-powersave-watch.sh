#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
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
# T57 FOREGROUND-ONLY TOP-APP SCHEDULING
#   While the screen is on AND com.anland.consumer is foreground, the container
#   desktop's gnome-shell, Xwayland and both input bridges are moved into
#   Android's top-app cpuset (cpus 2-9) and top-app cpuctl (shares=5120,
#   latency_sensitive=1); gnome-shell is reniced to -5 and registered with the
#   Mali CSF driver via add_prioritized_process.  Interactive container user
#   workloads (chromium/chrome/firefox/electron/bilibili/code/wine/box64/steam
#   /compilers/ninja/make) are promoted to the top-app cgroups too, while gnome-shell
#   stays the ONLY renice -5 / Mali-prioritized process.  Process discovery is scoped to
#   the running container by matching /proc/<pid>/root (or the container's
#   mount/pid namespace) against the container init PID, so unrelated Android
#   processes are never touched.  The full scan only runs on an inactive ->
#   active transition or when the tracked gnome-shell PID disappears; steady
#   active refreshes newly spawned workloads every TOPAPP_RESCAN_EVERY seconds,
#   while screen-off/background/idle ticks do no extra fork or /proc scan.  The
#   instant Anland leaves the foreground, the screen turns off, or the watcher
#   traps/exits, every recorded PID is returned to the root cgroups and
#   gnome-shell is removed from the Mali priority list.  Opt out with
#   $PERSIST/no-topapp-sched or U2604_TOPAPP_SCHED=0.
#
# XRING O1 FOREGROUND CPU SCHEDULING TIERS
#   On foreground entry the watcher invokes u2604-sched-tune.sh --eval (default
#   perf tier), re-evaluates thermal tier roughly every 5 s while foreground,
#   and invokes --restore immediately on background/screen-off/stop.  The
#   helper has no resident process and screen-off/background steady state
#   performs zero forks for it.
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
# no pattern-kill command and no system-restart instruction anywhere.

# shellcheck shell=sh

PERSIST=${U2604_PS_PERSIST:-/data/adb/u2604-mali-host}
SOCK_DIR=${U2604_PS_SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
RUN_DIR=${U2604_PS_RUN_DIR:-$PERSIST/run}
BACKLIGHT=${U2604_PS_BACKLIGHT:-/sys/class/backlight/panel0-backlight/brightness}
PROC=${U2604_PS_PROC:-/proc}

# T57: every path touched by top-app scheduling is overridable for PC tests.
CPUSET_DIR=${U2604_PS_CPUSET_DIR:-/dev/cpuset}
CPUCTL_DIR=${U2604_PS_CPUCTL_DIR:-/dev/cpuctl}
CPUSET_TOPAPP=${U2604_PS_CPUSET_TOPAPP:-${U2604_PS_TOPAPP_CPUSET:-$CPUSET_DIR/top-app/cgroup.procs}}
CPUCTL_TOPAPP=${U2604_PS_CPUCTL_TOPAPP:-${U2604_PS_TOPAPP_CPUCTL:-$CPUCTL_DIR/top-app/cgroup.procs}}
CPUSET_ROOT=${U2604_PS_CPUSET_ROOT:-$CPUSET_DIR/cgroup.procs}
CPUCTL_ROOT=${U2604_PS_CPUCTL_ROOT:-$CPUCTL_DIR/cgroup.procs}
MALI_DIR=${U2604_PS_MALI_DIR:-${U2604_PS_MALI_PRIO_DIR:-/sys/class/misc/mali0/device}}
MALI_PRIO_ADD=${U2604_PS_MALI_PRIO_ADD:-${U2604_PS_MALI_ADD_PRIO:-$MALI_DIR/add_prioritized_process}}
MALI_PRIO_REMOVE=${U2604_PS_MALI_PRIO_REMOVE:-${U2604_PS_MALI_REMOVE_PRIO:-$MALI_DIR/remove_prioritized_process}}
DS_PID_FILE=${U2604_PS_DS_PIDFILE:-${U2604_PS_CONTAINER_PIDFILE:-/data/local/Droidspaces/Pids/ubuntu2604.pid}}
DS_MOUNT=${U2604_PS_DS_MOUNT:-/mnt/Droidspaces/ubuntu2604/proc/1}
CONTAINER_ROOT=${U2604_PS_CONTAINER_ROOT:-${U2604_PS_CTR_ROOT:-}}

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
LOG=$RUN_DIR/powersave-watch.log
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

# Optional 120 Hz lock while the screen is on AND Anland is foreground.
# Locking is skipped when the opt-out sentinel exists; unlock is always called
# immediately on screen-off/background/watcher-stop so standby LTPO stays free.
FPS_LOCK_ENABLE=${U2604_PS_FPS_LOCK_ENABLE:-1}
FPS_LOCK_SCRIPT=${U2604_PS_FPS_LOCK_SCRIPT:-$PERSIST/u2604-fps-lock.sh}
FPS_LOCK_HZ=${U2604_PS_FPS_LOCK_HZ:-120}
FPS_LOCK_NO_SENTINEL=${U2604_PS_FPS_LOCK_NO_SENTINEL:-$PERSIST/no-fps-lock}
FPS_UNLOCK_GRACE=${U2604_PS_FPS_UNLOCK_GRACE:-3}
_fps_lock_state=unknown
_fps_lost_since=""

# True when the native C scheduler daemon (u2604-schedd) is running. When live,
# this watcher skips redundant shell top-app scans and 5 s sched-tune forks
# while keeping display/fps-lock/powersave-agent state management intact.
schedd_alive() {
    [ -r "$SCHEDD_PIDFILE" ] || return 1
    _sd_pid=$(cat "$SCHEDD_PIDFILE" 2>/dev/null)
    case "$_sd_pid" in
        ''|*[!0-9]*) return 1 ;;
    esac
    [ -d "$PROC/$_sd_pid" ] || return 1
    grep -q 'u2604-schedd' "$PROC/$_sd_pid/cmdline" 2>/dev/null || return 1
    return 0
}

# T57 foreground-only top-app scheduling opt-out.
TOPAPP_SCHED_ENABLE=${U2604_TOPAPP_SCHED:-1}
TOPAPP_NO_SENTINEL=${U2604_PS_TOPAPP_NO_SENTINEL:-$PERSIST/no-topapp-sched}
TOPAPP_RESCAN_EVERY=${U2604_PS_TOPAPP_RESCAN_EVERY:-15}
TOPAPP_AUTO_USER_APPS=${TOPAPP_AUTO_USER_APPS:-1}
RENICE_CMD=${U2604_PS_RENICE_CMD:-}

# XRING O1 foreground CPU scheduling tier hook (u2604-sched-tune.sh).  The
# script is stateless/one-shot: this watcher only invokes it on foreground
# enter/exit and every ~5 s while foreground for thermal re-evaluation.
SCHED_TUNE_ENABLE=${U2604_PS_SCHED_TUNE:-1}
SCHED_TUNE_SCRIPT=${U2604_PS_SCHED_TUNE_SCRIPT:-$PERSIST/u2604-sched-tune.sh}
SCHED_EVAL_EVERY=${U2604_PS_SCHED_EVAL_EVERY:-5}
SCHED_NO_SENTINEL=${U2604_PS_SCHED_NO_SENTINEL:-$PERSIST/no-sched-tune}
SCHEDD_PIDFILE=${U2604_PS_SCHEDD_PIDFILE:-$PERSIST/u2604-schedd.pid}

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
TOPAPP_RESCAN_EVERY=$(num_or "$TOPAPP_RESCAN_EVERY" 15)
SCHED_EVAL_EVERY=$(num_or "$SCHED_EVAL_EVERY" 5)
FPS_UNLOCK_GRACE=$(num_or "$FPS_UNLOCK_GRACE" 3)
[ "$POLL" -ge 1 ] || POLL=1
# SAVER_POLL must be a positive decimal; anything else falls back to 0.25.
case "$SAVER_POLL" in
    ''|*[!0-9.]*|*.*.*) SAVER_POLL=0.25 ;;
    0|0.0|0.00) SAVER_POLL=0.25 ;;
esac
[ "$PID_RESCAN" -ge 1 ] || PID_RESCAN=1
[ "$TOPAPP_RESCAN_EVERY" -ge 1 ] || TOPAPP_RESCAN_EVERY=15
[ "$HB_EVERY" -ge 1 ] || HB_EVERY=1
[ "$SCHED_EVAL_EVERY" -ge 1 ] || SCHED_EVAL_EVERY=5
[ "$FPS_UNLOCK_GRACE" -ge 0 ] || FPS_UNLOCK_GRACE=3
umask 022
mkdir -p "$PERSIST" "$RUN_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null

# The steady-state sleep must not fork either: on Android each toybox `sleep`
# exec is attributed ~254 KB of rchar to this process when it is reaped, which
# is what turned the old 0.25 s saver loop into a GB/day /proc read machine.
# mksh's builtin `read -t` on an idle FIFO sleeps in the kernel with zero
# forks; shells without it fall back to /bin/sleep.
PS_READ_T=0
if [ -z "$SLEEP_CMD" ]; then
    PS_TICK=$RUN_DIR/powersave.tick
    [ -p "$PS_TICK" ] || {
        rm -f "$PS_TICK" 2>/dev/null
        mkfifo "$PS_TICK" 2>/dev/null
    }
    if [ -p "$PS_TICK" ] && exec 9<>"$PS_TICK" 2>/dev/null; then
        # shellcheck disable=SC3045  # mksh extension, feature-detected below
        read -t 0 _ps_probe <&9 2>/dev/null
        [ "$?" -ne 2 ] && PS_READ_T=1
    fi
fi
FAST_READ_T=0
[ "$PS_READ_T" = "1" ] && [ -z "$SLEEP_CMD" ] && FAST_READ_T=1

mkdir -p "$SOCK_DIR" 2>/dev/null
chmod 1777 "$SOCK_DIR" 2>/dev/null

# --- single instance -------------------------------------------------------
# Same convention as anland-sock-watch.sh: the pidfile alone is not trusted,
# /proc/<pid>/cmdline must still name this script, so a PID recycled by a restart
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

now_set() {
    # `_now` only drives idle/hb scheduling, so a monotonic "seconds since
    # start" is enough.  mksh's SECONDS builtin keeps this fork-free; the
    # CLOCK hook (tests) keeps the old fake-epoch semantics.
    if [ -n "$CLOCK" ]; then
        _now=$("$CLOCK" 2>/dev/null)
    else
        # shellcheck disable=SC3028  # mksh/dash provide SECONDS; feature-tested
        _now=${SECONDS:-}
        case "$_now" in
            ''|*[!0-9]*) _now=$(date +%s) ;;
        esac
    fi
    case "$_now" in ''|*[!0-9]*) _now=0 ;; esac
}

abs_now_set() {
    # Only the state-file heartbeat is compared against the container agent's
    # absolute `date +%s`, so the external date fork happens only when a state
    # write is actually due (transition or HB_EVERY heartbeat).
    _abs_now=""
    if [ -n "$CLOCK" ]; then
        _abs_now=$("$CLOCK" 2>/dev/null)
    elif [ -n "${_start_epoch:-}" ]; then
        # shellcheck disable=SC3028  # SECONDS is the mksh/dash builtin clock
        _abs_now=${SECONDS:-}
        case "$_abs_now" in
            ''|*[!0-9]*) ;;
            *) _abs_now=$((_start_epoch + _abs_now)) ;;
        esac
    fi
    case "$_abs_now" in ''|*[!0-9]*) _abs_now=$(date +%s) ;; esac
    case "$_abs_now" in ''|*[!0-9]*) _abs_now=0 ;; esac
}

sleep_interval() {
    if [ -n "$SLEEP_CMD" ]; then
        "$SLEEP_CMD" "$1"
    elif [ "$PS_READ_T" = "1" ]; then
        # shellcheck disable=SC3045  # mksh builtin timeout; zero forks
        read -t "$1" _ps_tick <&9 2>/dev/null || true
    else
        sleep "$1"
    fi
}

# Only invoke the external fps-lock script on an actual state transition, so
# the steady-state loop remains pure shell builtins (zero forks when unchanged).
# unlock clears the 1035 override and restores the full display policy.
fps_lock_set() {
    _fl_want=$1
    _fl_reason=$2
    if [ "$FPS_LOCK_ENABLE" != "1" ] || [ ! -x "$FPS_LOCK_SCRIPT" ]; then
        _fl_want=0
        _fl_reason=disabled
    fi
    [ "$_fl_want" = "$_fps_lock_state" ] && return 0
    if [ "$_fl_want" = "1" ]; then
        if "$FPS_LOCK_SCRIPT" lock "$FPS_LOCK_HZ" >>"$LOG" 2>&1; then
            _fps_lock_state=1
            log "fps-lock on ($_fl_reason)"
        fi
    else
        "$FPS_LOCK_SCRIPT" unlock >>"$LOG" 2>&1 || true
        _fps_lock_state=0
        log "fps-lock off ($_fl_reason)"
    fi
}

# --- T57 foreground-only top-app scheduling --------------------------------
# The full scan runs when the watcher transitions into the foreground state or
# when the tracked gnome-shell PID disappears.  While steadily active, a slow
# TOPAPP_RESCAN_EVERY-second scan promotes only newly spawned container
# workloads; screen-off/background ticks never scan or fork.

topapp_allowed() {
    [ "$TOPAPP_SCHED_ENABLE" = "0" ] && return 1
    [ -e "$TOPAPP_NO_SENTINEL" ] && return 1
    return 0
}

# Resolve the running container's reference root and namespaces once per scan.
topapp_scope_set() {
    _ic_ref_root=""
    _ic_ref_pidns=""
    _ic_ref_mntns=""
    _ta_ctr_pid=""
    if [ -r "$DS_PID_FILE" ]; then
        read -r _ta_ctr_pid < "$DS_PID_FILE" 2>/dev/null
    fi
    case "$_ta_ctr_pid" in
        ''|*[!0-9]*) _ta_ctr_pid="" ;;
    esac
    if [ -n "$CONTAINER_ROOT" ]; then
        _ic_ref_root=$CONTAINER_ROOT
    elif [ -n "$_ta_ctr_pid" ] && [ -d "$PROC/$_ta_ctr_pid" ]; then
        _ic_ref_root=$PROC/$_ta_ctr_pid/root
    elif [ -d "$DS_MOUNT" ]; then
        _ic_ref_root=${DS_MOUNT%/proc/1}
        [ "$_ic_ref_root" != "$DS_MOUNT" ] || _ic_ref_root=$DS_MOUNT
    fi
    # A container sharing the host root (or host namespaces) gives no
    # discrimination: drop that reference rather than risk matching Android
    # processes.  A real Droidspaces container has a distinct rootfs inode and
    # its own pid/mount namespace.
    # shellcheck disable=SC3013  # mksh, dash and BusyBox ash all implement -ef
    if [ -n "$_ic_ref_root" ] && [ "$_ic_ref_root" -ef / ]; then
        _ic_ref_root=""
    fi
    if [ -n "$_ta_ctr_pid" ] && [ -d "$PROC/$_ta_ctr_pid" ]; then
        _ic_ref_pidns=$(readlink "$PROC/$_ta_ctr_pid/ns/pid" 2>/dev/null)
        _ic_ref_mntns=$(readlink "$PROC/$_ta_ctr_pid/ns/mnt" 2>/dev/null)
        _ic_self_pidns=$(readlink "$PROC/self/ns/pid" 2>/dev/null)
        _ic_self_mntns=$(readlink "$PROC/self/ns/mnt" 2>/dev/null)
        if [ -n "$_ic_ref_pidns" ] && [ "$_ic_ref_pidns" = "$_ic_self_pidns" ]; then
            _ic_ref_pidns=""
        fi
        if [ -n "$_ic_ref_mntns" ] && [ "$_ic_ref_mntns" = "$_ic_self_mntns" ]; then
            _ic_ref_mntns=""
        fi
    fi
}

# topapp_is_container_proc <pid>: fail-closed containment test.  A PID is only
# eligible when its root directory is the same inode as the container root, or
# when its pid/mount namespace matches the container init PID.
topapp_is_container_proc() {
    _ic_pid=$1
    # A resolved container root inode is authoritative and a pure builtin
    # `-ef` test: skip every non-container Android PID with ZERO forks (no
    # readlink) before touching comm/cmdline.
    if [ -n "$_ic_ref_root" ]; then
        # shellcheck disable=SC3013  # mksh, dash and BusyBox ash all implement -ef
        [ "$PROC/$_ic_pid/root" -ef "$_ic_ref_root" ] && return 0
        return 1
    fi
    if [ -n "$_ic_ref_pidns" ]; then
        _ic_ns=$(readlink "$PROC/$_ic_pid/ns/pid" 2>/dev/null)
        if [ -n "$_ic_ns" ] && [ "$_ic_ns" = "$_ic_ref_pidns" ]; then
            return 0
        fi
    fi
    if [ -n "$_ic_ref_mntns" ]; then
        _ic_ns=$(readlink "$PROC/$_ic_pid/ns/mnt" 2>/dev/null)
        if [ -n "$_ic_ns" ] && [ "$_ic_ns" = "$_ic_ref_mntns" ]; then
            return 0
        fi
    fi
    return 1
}

topapp_gs_alive() {
    _ga_pid=$1
    [ -n "$_ga_pid" ] || return 1
    [ -d "$PROC/$_ga_pid" ] || return 1
    # $(cat), not `read`: mksh truncates zero-size procfs/sysfs nodes on read.
    _ga_comm=""
    if [ -r "$PROC/$_ga_pid/comm" ]; then
        _ga_comm=$(cat "$PROC/$_ga_pid/comm" 2>/dev/null)
    fi
    case "$_ga_comm" in
        '') return 0 ;;
        gnome-shell) return 0 ;;
        *) return 1 ;;
    esac
}

# topapp_classify_pid <pid>: classify one already-scoped container PID.
# Caller must run topapp_is_container_proc first so host PIDs never pay for
# cat/cmdline forks.  Result in _tc_kind (gs/xw/tp/kb/wl or empty).
topapp_classify_pid() {
    _tc_pid=$1
    _tc_kind=""
    _tc_comm=""
    if [ -r "$PROC/$_tc_pid/comm" ]; then
        _tc_comm=$(cat "$PROC/$_tc_pid/comm" 2>/dev/null)
    fi
    case "$_tc_comm" in
        gnome-shell) _tc_kind=gs ;;
        Xwayland) _tc_kind=xw ;;
        u2604-touchpad-*) _tc_kind=tp ;;
        u2604-kbd-bridg*) _tc_kind=kb ;;
        # Interactive container user workloads: promoted to top-app cgroup
        # only, never reniced/Mali-prioritized (gnome-shell stays alone).
        # Build/compiler tools (cc1*, clang*, rustc*, ninja*, make, etc.) are
        # intentionally excluded so T87 u2604-schedd can keep them off prime cores.
        chromium*|chrome*|firefox*|electron*|bilibili*|code|wine*|box64*|steam*|obsidian|obs*|ffmpeg|mpv|vlc|antigravity|codex|qq|wechat|kdenlive|blender|gimp) _tc_kind=wl ;;
    esac
    if [ -z "$_tc_kind" ] && [ -z "$_tc_comm" ] && [ -r "$PROC/$_tc_pid/cmdline" ]; then
        _tc_cmd=$(tr '\0' ' ' < "$PROC/$_tc_pid/cmdline" 2>/dev/null)
        case "$_tc_cmd" in
            *gnome-shell*) _tc_kind=gs ;;
            *Xwayland*) _tc_kind=xw ;;
            *u2604-touchpad-bridge*) _tc_kind=tp ;;
            *u2604-kbd-bridge*) _tc_kind=kb ;;
            *)
                _tc_base=${_tc_cmd%% *}
                _tc_base=${_tc_base##*/}
                case "$_tc_base" in
                    chromium*|chrome*|firefox*|electron*|bilibili*|code|wine*|box64*|steam*|obsidian|obs*|ffmpeg|mpv|vlc|antigravity|codex|qq|wechat|kdenlive|blender|gimp) _tc_kind=wl ;;
                esac
                ;;
        esac
    fi
    # Generalized desktop user-app promotion.  This runs only for PIDs that
    # already passed the zero-fork container scope test, so Android host PIDs
    # never pay for a status/comm read.  A regular user UID (1000..65533) whose
    # comm is not idle desktop session plumbing becomes a top-app-only workload
    # just like the explicit allowlist (never reniced/Mali-prioritized).
    if [ -z "$_tc_kind" ] && [ "$TOPAPP_AUTO_USER_APPS" = "1" ] \
       && [ -n "$_tc_comm" ] && [ -r "$PROC/$_tc_pid/status" ]; then
        # $(cat), not `read`: Android mksh truncates st_size==0 procfs reads to 1 byte.
        _tc_status=$(cat "$PROC/$_tc_pid/status" 2>/dev/null)
        _tc_nl='
'
        _tc_uid=${_tc_status#*"${_tc_nl}Uid:"}
        if [ "$_tc_uid" != "$_tc_status" ]; then
            _tc_uid=${_tc_uid#"${_tc_uid%%[![:space:]]*}"}
            _tc_uid=${_tc_uid%%[!0-9]*}
        else
            _tc_uid=""
        fi
        case "$_tc_uid" in
            ''|*[!0-9]*) ;;
            *)
                if [ "$_tc_uid" -ge 1000 ] && [ "$_tc_uid" -lt 65534 ]; then
                    case "$_tc_comm" in
                        # Idle session plumbing/shell/utilities stay out of
                        # top-app.  pipewire/wireplumber/xdg-desktop-portal*
                        # are deliberately NOT excluded: OBS and media apps
                        # rely on them for screen capture and low-latency audio.
                        systemd|\(sd-pam\)|dbus-daemon|dbus-broker*|gnome-session*|gsd-*|gvfs*|at-spi*|evolution-*|goa-*|tracker-*|localsearch*|ibus-*|fcitx*|dconf-service|gnome-keyring*|ssh-agent|gpg-agent|xdg-document-*|xdg-permission-*|u2604-volume-*|cc1*|clang*|gcc|g++|rustc|cargo|ld|lld|mold|ninja*|make|xz|zstd|tar|dpkg|apt-get|sh|bash|dash|zsh|sleep|cat|tail|awk|sed|grep|env|sudo|su|login|sshd) ;;
                        *) _tc_kind=wl ;;
                    esac
                fi
                ;;
        esac
    fi
    return 0
}

# topapp_apply_pids <reason>: scan the container's desktop processes and move
# them into top-app.  Missing sysfs nodes, a failing renice or an unwritable
# Mali priority node are all non-fatal.
topapp_apply_pids() {
    _ap_reason=$1
    topapp_scope_set
    _ap_pids=""
    _ap_gs=""
    for _ap_d in "$PROC"/[0-9]*; do
        [ -d "$_ap_d" ] || continue
        _ap_p=${_ap_d##*/}
        [ "$_ap_p" = "$$" ] && continue
        topapp_is_container_proc "$_ap_p" || continue
        topapp_classify_pid "$_ap_p"
        _ap_kind=$_tc_kind
        [ -n "$_ap_kind" ] || continue
        if [ "$_ap_kind" = "gs" ] && [ -z "$_ap_gs" ]; then
            _ap_gs=$_ap_p
        fi
        case " $_ap_pids " in
            *" $_ap_p "*) ;;
            *) _ap_pids="$_ap_pids $_ap_p" ;;
        esac
    done
    _ap_pids=${_ap_pids# }
    # shellcheck disable=SC2086  # deliberate word splitting of the pid list
    for _ap_p in $_ap_pids; do
        if [ -w "$CPUSET_TOPAPP" ]; then
            echo "$_ap_p" >> "$CPUSET_TOPAPP" 2>/dev/null || true
        fi
        if [ -w "$CPUCTL_TOPAPP" ]; then
            echo "$_ap_p" >> "$CPUCTL_TOPAPP" 2>/dev/null || true
        fi
    done
    if [ -n "$_ap_gs" ]; then
        # Android toybox `renice -n N` adds N to the current nice instead of
        # setting it, so applying -5 on every foreground transition would
        # drive gnome-shell to -10, -15, ...  Read the current nice and only
        # apply the difference needed to reach exactly -5.
        _ap_nice=""
        if [ -r "$PROC/$_ap_gs/stat" ]; then
            _ap_nice=$(awk '{print $19}' "$PROC/$_ap_gs/stat" 2>/dev/null)
        fi
        case "$_ap_nice" in
            ''|-) _ap_nice=0 ;;
            *[!0-9-]*) _ap_nice=0 ;;
        esac
        _ap_delta=$(( -5 - _ap_nice ))
        if [ "$_ap_delta" -ne 0 ]; then
            if [ -n "$RENICE_CMD" ]; then
                "$RENICE_CMD" -n "$_ap_delta" "$_ap_gs" >/dev/null 2>&1 || true
            else
                renice -n "$_ap_delta" "$_ap_gs" >/dev/null 2>&1 || true
            fi
        fi
        if [ -w "$MALI_PRIO_ADD" ]; then
            echo "$_ap_gs" >> "$MALI_PRIO_ADD" 2>/dev/null || true
        fi
    fi
    _topapp_pids=$_ap_pids
    _topapp_gs_pid=$_ap_gs
    _topapp_state=active
    _topapp_rescan_in=$TOPAPP_RESCAN_EVERY
    log "top-app sched on (reason=$_ap_reason pids=${_ap_pids:-none} gs=${_ap_gs:-none})"
    return 0
}

# topapp_refresh_workloads <reason>: periodic steady-active scan for newly
# spawned container workloads (Electron/Chromium/Bilibili/Wine/game helpers).
# Never re-renices or re-adds Mali priority; writes cgroup files and logs only
# when new PIDs are actually discovered.
topapp_refresh_workloads() {
    _tw_reason=$1
    [ "$_topapp_state" = "active" ] || return 0
    topapp_scope_set
    # Drop dead PIDs from the tracked set before looking for new ones so long
    # foreground sessions never accumulate stale or recycled PIDs.
    _tw_keep=""
    # shellcheck disable=SC2086  # deliberate word splitting of the pid list
    for _tw_p in $_topapp_pids; do
        [ -d "$PROC/$_tw_p" ] || continue
        _tw_keep="$_tw_keep $_tw_p"
    done
    _topapp_pids=${_tw_keep# }
    _tw_new=""
    for _tw_d in "$PROC"/[0-9]*; do
        [ -d "$_tw_d" ] || continue
        _tw_p=${_tw_d##*/}
        [ "$_tw_p" = "$$" ] && continue
        case " $_topapp_pids " in
            *" $_tw_p "*) continue ;;
        esac
        topapp_is_container_proc "$_tw_p" || continue
        topapp_classify_pid "$_tw_p"
        [ "$_tc_kind" = "wl" ] || continue
        _tw_new="$_tw_new $_tw_p"
    done
    _tw_new=${_tw_new# }
    [ -n "$_tw_new" ] || return 0
    # shellcheck disable=SC2086  # deliberate word splitting of the pid list
    for _tw_p in $_tw_new; do
        if [ -w "$CPUSET_TOPAPP" ]; then
            echo "$_tw_p" >> "$CPUSET_TOPAPP" 2>/dev/null || true
        fi
        if [ -w "$CPUCTL_TOPAPP" ]; then
            echo "$_tw_p" >> "$CPUCTL_TOPAPP" 2>/dev/null || true
        fi
    done
    _topapp_pids="$_topapp_pids $_tw_new"
    log "top-app new workloads (reason=$_tw_reason pids=$_tw_new)"
    return 0
}

# topapp_sched_revert <reason>: hand every recorded PID back to the root
# cgroups and drop gnome-shell's Mali priority slot.
topapp_sched_revert() {
    _tr_reason=$1
    if [ "$_topapp_state" != "active" ]; then
        return 0
    fi
    # shellcheck disable=SC2086  # deliberate word splitting of the pid list
    for _tr_p in $_topapp_pids; do
        if [ -w "$CPUSET_ROOT" ]; then
            echo "$_tr_p" >> "$CPUSET_ROOT" 2>/dev/null || true
        fi
        if [ -w "$CPUCTL_ROOT" ]; then
            echo "$_tr_p" >> "$CPUCTL_ROOT" 2>/dev/null || true
        fi
    done
    if [ -n "$_topapp_gs_pid" ] && [ -w "$MALI_PRIO_REMOVE" ]; then
        echo "$_topapp_gs_pid" >> "$MALI_PRIO_REMOVE" 2>/dev/null || true
    fi
    log "top-app sched off (reason=$_tr_reason pids=${_topapp_pids:-none} gs=${_topapp_gs_pid:-none})"
    _topapp_pids=""
    _topapp_gs_pid=""
    _topapp_state=inactive
    _topapp_rescan_in=0
    return 0
}

# topapp_sched_set <want 0|1> <reason>
topapp_sched_set() {
    _ts_want=$1
    _ts_reason=$2
    if [ "$_ts_want" = "1" ]; then
        if [ "$_topapp_state" = "active" ]; then
            if [ -n "$_topapp_gs_pid" ] && ! topapp_gs_alive "$_topapp_gs_pid"; then
                # Tracked gnome-shell disappeared or the PID was reused: drop
                # its old Mali priority slot and rescan for the replacement.
                if [ -w "$MALI_PRIO_REMOVE" ]; then
                    echo "$_topapp_gs_pid" >> "$MALI_PRIO_REMOVE" 2>/dev/null || true
                fi
                _topapp_gs_pid=""
                topapp_apply_pids "$_ts_reason"
                return 0
            fi
            # Steady active: slow periodic workload refresh only.
            _topapp_rescan_in=$((_topapp_rescan_in - 1))
            if [ "$_topapp_rescan_in" -le 0 ]; then
                _topapp_rescan_in=$TOPAPP_RESCAN_EVERY
                topapp_refresh_workloads "$_ts_reason"
            fi
            return 0
        fi
        topapp_apply_pids "$_ts_reason"
        return 0
    fi
    topapp_sched_revert "$_ts_reason"
    return 0
}

# --- XRING O1 foreground CPU scheduling tier hook --------------------------
# Lifecycle edges only: --eval on foreground entry, a slow thermal --eval
# every SCHED_EVAL_EVERY seconds while foreground, and --restore immediately
# on background/screen-off/stop.  Screen-off/background steady state never
# forks for this feature.
sched_tune_run() {
    _sr_arg=$1
    [ -f "$SCHED_TUNE_SCRIPT" ] || return 0
    sh "$SCHED_TUNE_SCRIPT" "$_sr_arg" >> "$LOG" 2>&1 || true
    return 0
}

sched_tune_tick() {
    _st_want=$1
    if [ "$_st_want" = "1" ]; then
        if [ "$_sched_live" != "1" ]; then
            sched_tune_run --eval
            _sched_live=1
            _sched_eval_in=$SCHED_EVAL_EVERY
        else
            _sched_eval_in=$((_sched_eval_in - 1))
            if [ "$_sched_eval_in" -le 0 ]; then
                sched_tune_run --eval
                _sched_eval_in=$SCHED_EVAL_EVERY
            fi
        fi
    else
        if [ "$_sched_live" = "1" ]; then
            sched_tune_run --restore
            _sched_live=0
        fi
        _sched_eval_in=0
    fi
    return 0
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
    [ "$PS_POKE_FD" -eq 8 ] && echo poke >&8 2>/dev/null
    return 0
}

# write_state <state> <reason> <screen> <fg> <idle_for> <now>
# Atomic: tmp file + chmod + rename(2), exactly like write_status() in
# u2604-gpufreq-boostd.c. A reader never sees a truncated file.
write_state() {
    # Temp lives in the root-only RUN_DIR, then rename(2) replaces
    # $STATE_FILE itself (never follows a planted symlink at that name).
    _ws_tmp=$(mktemp "$RUN_DIR/powersave.state.XXXXXX" 2>/dev/null) || return 1
    abs_now_set
    _ws_hb=$_abs_now
    case "$_ws_hb" in ''|*[!0-9]*) _ws_hb="$6" ;; esac
    if ! {
        echo 'version=1'
        echo "state=$1"
        echo "reason=$2"
        echo "since=$_since"
        echo "hb=$_ws_hb"
        echo "screen=$3"
        echo "anland_fg=$4"
        echo "idle_for=$5"
        echo "threshold=$IDLE_THRESHOLD"
        echo "soff_confirm=$SOFF_CONFIRM"
        echo "poll=$POLL"
        echo "pid=$$"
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

# write_state_fast <state> <reason> <screen> <fg> <idle_for> <now>
# Steady-state heartbeat writer with ZERO forks: used only when the published
# state is unchanged, so the loop stays pure shell builtins (no `mv` exec every
# HB_EVERY seconds). Content is identical to write_state(); transitions and
# the first publication still go through write_state()'s tmp+rename(2).
write_state_fast() {
    _wf_tmp=$(mktemp "$RUN_DIR/powersave.state.XXXXXX" 2>/dev/null) || return 1
    abs_now_set
    _wf_hb=$_abs_now
    case "$_wf_hb" in ''|*[!0-9]*) _wf_hb="$6" ;; esac
    # `echo` is a shell builtin here (unlike printf, which is /system/bin/printf
    # on Android mksh). The snapshot is written to a private temp file and
    # rename(2)-swapped in, so a reader never sees a partial file and a planted
    # symlink at $STATE_FILE is replaced rather than followed.
    _wf_content="version=1
state=$1
reason=$2
since=$_since
hb=$_wf_hb
screen=$3
anland_fg=$4
idle_for=$5
threshold=$IDLE_THRESHOLD
soff_confirm=$SOFF_CONFIRM
poll=$POLL
pid=$$"
    if ! echo "$_wf_content" > "$_wf_tmp" 2>/dev/null; then
        rm -f "$_wf_tmp" 2>/dev/null
        return 1
    fi
    chmod 0644 "$_wf_tmp" 2>/dev/null
    if ! mv -f "$_wf_tmp" "$STATE_FILE" 2>/dev/null; then
        rm -f "$_wf_tmp" 2>/dev/null
        return 1
    fi
    return 0
}

# --- inputs ----------------------------------------------------------------

# read_screen: 1 == panel lit, 0 == off. An unreadable node means "assume on":
# guessing "off" would park a visible desktop in saver, which is the one failure
# mode this component must never produce.
read_screen_set() {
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
        ''|*[!0-9]*) _screen=1 ;;
        *) if [ "$_rs_b" -gt 0 ]; then _screen=1; else _screen=0; fi ;;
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
        # $(cat), not `read`: Android mksh truncates st_size==0 procfs reads to 1 byte.
        [ -r "$PROC/$_af_p/oom_score_adj" ] && _af_o=$(cat "$PROC/$_af_p/oom_score_adj" 2>/dev/null)
        _af_o=${_af_o#"${_af_o%%[![:space:]]*}"}
        _af_o=${_af_o%"${_af_o##*[![:space:]]}"}
        [ "$_af_o" = "0" ] && return 0
    done
    return 1
}

# anland_visible: 1 when any consumer process is visible (0 == top-app,
# 100..102 == HyperOS floating window, <= 200 == perceptible overlay),
# excluding true background (700/900).
anland_visible() {
    [ -n "$_pids" ] || return 1
    # shellcheck disable=SC2086  # deliberate word splitting: a pid list
    for _av_p in $_pids; do
        [ -d "$PROC/$_av_p" ] || continue
        _av_o=""
        # $(cat), not `read`: Android mksh truncates st_size==0 procfs reads to 1 byte
        # (turning "700"/"900" into "7"/"9" <= 200!).
        [ -r "$PROC/$_av_p/oom_score_adj" ] && _av_o=$(cat "$PROC/$_av_p/oom_score_adj" 2>/dev/null)
        _av_o=${_av_o#"${_av_o%%[![:space:]]*}"}
        _av_o=${_av_o%"${_av_o##*[![:space:]]}"}
        case "$_av_o" in
            ''|*[!0-9]*) continue ;;
        esac
        [ "$_av_o" -le 200 ] && return 0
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
_steady_hb=0
_next_scan_at=0
_screen=1
_screen_txt=on
_abs_now=0
_now=0
PS_POKE_FD=0
_start_epoch=""
_topapp_state=inactive
_topapp_pids=""
_topapp_gs_pid=""
_topapp_rescan_in=0
_sched_live=0
_sched_eval_in=0
_ic_ref_root=""
_ic_ref_pidns=""
_ic_ref_mntns=""
if [ -z "$CLOCK" ]; then
    _start_epoch=$(date +%s 2>/dev/null)
    case "$_start_epoch" in ''|*[!0-9]*) _start_epoch="" ;; esac
fi
_screen=1
_screen_txt=on
_abs_now=0
_now=0

finish() {
    # Clear the traps first: finish() exits, and the EXIT trap must not recurse.
    trap - 0 INT TERM
    # Fault safety #1: a clean stop must hand the desktop back at full speed.
    # Written before the pidfile is dropped so the agent can never observe
    # "watcher gone" while still being told saver.
    read_screen_set
    if [ "$_screen" = "1" ]; then
        _screen_txt=on
    else
        _screen_txt=off
    fi
    now_set
    if write_state active watcher_stop "$_screen_txt" 0 0 "$_now"; then
        poke
    fi
    # Never leave a 120 Hz override behind when the watcher stops cleanly.
    fps_lock_set 0 watcher_stop
    # T57: never leave container desktop PIDs parked in top-app.
    topapp_sched_set 0 watcher_stop
    # XRING O1: never leave tuned CPU scheduling behind on watcher stop.
    sched_tune_run --restore
    _sched_live=0
    [ "$(cat "$PIDFILE" 2>/dev/null)" = "$$" ] && rm -f "$PIDFILE" 2>/dev/null
    log "watcher stop (state handed back to active)"
    exit 0
}

trap finish 0 TERM INT
# HUP/QUIT/PIPE are absorbed, never acted on: this is a daemon, and a session
# teardown must not silently drop the container out of saver handling.
trap '' HUP QUIT PIPE

ensure_fifo || log "WARN cannot create $FIFO; agent will fall back to its safety tick"
chmod 0666 "$FIFO" 2>/dev/null
# Keep the poke FIFO open read-write so a wake-up is one builtin `echo` and no
# fork/subshell (the FIFO stays writable even with no reader attached).
if [ -p "$FIFO" ] && exec 8<>"$FIFO" 2>/dev/null; then
    PS_POKE_FD=8
fi

log "watcher started (pid $$, poll ${POLL}s, idle_threshold=${IDLE_THRESHOLD}s, soff_confirm=${SOFF_CONFIRM}s, hb=${HB_EVERY}s)"

while [ "$STOP" = "0" ]; do
    _tick=$((_tick + 1))
    [ -n "$TICKS_FILE" ] && echo "$_tick" > "$TICKS_FILE" 2>/dev/null

    # Screen-off saver steady state: a minimal builtin-only loop. It reads only
    # the backlight node, never calls pidof/date, never forks (builtin `echo`
    # heartbeat, builtin `read -t 1` sleep), and keeps the 1 s cadence so a
    # screen-on transition is still observed within a second.
    if [ "$STATE" = "saver" ] && [ "$_fps_lock_state" = "0" ] \
       && [ ! -e "$DISABLE_LOCAL" ] && [ ! -e "$DISABLE_SHARED" ]; then
        while [ "$STOP" = "0" ]; do
            _rs_b=""
            read -r _rs_b < "$BACKLIGHT" 2>/dev/null
            case "$_rs_b" in
                0|00|000) ;;
                *) _screen=1; _screen_txt=on; break ;;
            esac
            _screen=0
            _screen_txt=off
            _steady_hb=$((_steady_hb + 1))
            if [ "$_steady_hb" -ge "$HB_EVERY" ]; then
                now_set
                _idle_for=$((_now - _idle_since))
                [ "$_idle_for" -ge 0 ] || _idle_for=0
                if write_state_fast saver screen_off off 0 "$_idle_for" "$_now"; then
                    _last_write=$_now
                    _steady_hb=0
                else
                    log "WARN cannot write $STATE_FILE"
                fi
            fi
            if [ "$FAST_READ_T" = "1" ]; then
                # shellcheck disable=SC3045  # mksh builtin timeout, feature-detected
                read -t 1 _ps_tick <&9 2>/dev/null || true
            else
                sleep_interval 1
            fi
            [ -e "$DISABLE_LOCAL" ] && break
            [ -e "$DISABLE_SHARED" ] && break
            _tick=$((_tick + 1))
            [ -n "$TICKS_FILE" ] && echo "$_tick" > "$TICKS_FILE" 2>/dev/null
        done
        _steady_hb=0
    fi

    read_screen_set
    if [ "$_screen" = "1" ]; then
        _screen_txt=on
    else
        _screen_txt=off
    fi

    # Screen-off fast path: unlock immediately even while already in saver
    # steady state, then the low-overhead loop below costs zero forks.
    if [ "$_screen" = "0" ]; then
        _fps_lost_since=""
        [ "$_fps_lock_state" = "0" ] || fps_lock_set 0 screen_off
        topapp_sched_set 0 screen_off
    fi

    _steady_hb=0
    now_set

    _fg=0
    if [ "$_screen" = "1" ]; then
        # Never call pidof while the screen is off.  While it is on, an empty
        # pid list must still obey the rescan limit (at most once per 5 s):
        # the old `[ -z "$_pids" ] ||` condition rescanned every tick when
        # Anland was not running, which is what burned 115 GB of rchar.
        _scan_in=$((_scan_in - 1))
        if [ "$_scan_in" -le 0 ] && [ "$_now" -ge "$_next_scan_at" ]; then
            _pids=$(anland_pids)
            _scan_in=$PID_RESCAN
            _next_scan_at=$((_now + 5))
        fi
        if [ -n "$_pids" ] && anland_fg; then
            _fg=1
        fi
    else
        _pids=""
        _scan_in=0
        _next_scan_at=0
    fi

    _vis=0
    if [ "$_fg" = "1" ] || { [ "$_screen" = "1" ] && [ -n "$_pids" ] && anland_visible; }; then
        _vis=1
    fi

    _idle_for=0
    if [ "$_screen" = "1" ] && [ "$_fg" = "1" ]; then
        # Interactive: the idle clock is fully reset, and recovery is immediate
        # (no confirmation delay) so "back to Anland" is a sub-second event.
        _idle_since=0
        _want=active
        _reason=foreground
    elif [ "$_screen" = "1" ] && [ "$_vis" = "1" ]; then
        # Visible behind a HyperOS freeform window / overlay (oom_score_adj <= 200):
        # keep the desktop active so GPU/power profiles are not throttled mid-session.
        _idle_since=0
        _want=active
        _reason=visible_overlay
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

    # Lock 120 Hz on screen-on + Anland foreground. While already locked, keep
    # the lock as long as Anland stays visible (e.g. HyperOS floating window
    # oom_score_adj <= 200) to avoid 120->60->120 mode thrash; wait for
    # FPS_UNLOCK_GRACE seconds after visibility is lost before unlocking.
    # Screen-off, opt-out sentinels and watcher exit always unlock immediately.
    _fps_want=0
    _fps_reason=background
    if [ "$_screen" = "1" ] \
       && [ ! -e "$FPS_LOCK_NO_SENTINEL" ] \
       && [ ! -e "$DISABLE_LOCAL" ] && [ ! -e "$DISABLE_SHARED" ]; then
        if [ "$_fg" = "1" ]; then
            _fps_lost_since=""
            _fps_want=1
            _fps_reason=screen_on_anland_fg
        elif [ "$_fps_lock_state" = "1" ]; then
            if anland_visible; then
                _fps_lost_since=""
                _fps_want=1
                _fps_reason=screen_on_anland_visible
            else
                [ -n "$_fps_lost_since" ] || _fps_lost_since=$_now
                _fps_lost_for=$((_now - _fps_lost_since))
                [ "$_fps_lost_for" -ge 0 ] || _fps_lost_for=0
                if [ "$_fps_lost_for" -lt "$FPS_UNLOCK_GRACE" ]; then
                    _fps_want=1
                    _fps_reason=grace
                else
                    _fps_lost_since=""
                fi
            fi
        else
            _fps_lost_since=""
        fi
    else
        _fps_lost_since=""
        if [ "$_screen" = "0" ]; then
            _fps_reason=screen_off
        elif [ -e "$FPS_LOCK_NO_SENTINEL" ] || [ -e "$DISABLE_LOCAL" ] || [ -e "$DISABLE_SHARED" ]; then
            _fps_reason=disabled
        fi
    fi
    fps_lock_set "$_fps_want" "$_fps_reason"

    # T57: top-app scheduling + Mali priority only while screen-on + Anland
    # foreground and not opted out; yield to native u2604-schedd when alive.
    _schedd_live=0
    if [ "$_screen" = "1" ] && [ "$_fg" = "1" ] && schedd_alive; then
        _schedd_live=1
    fi

    _topapp_want=0
    _topapp_reason=background
    if [ "$_schedd_live" = "1" ]; then
        _topapp_want=0
        _topapp_reason=schedd_active
    elif [ "$_screen" = "1" ] && [ "$_fg" = "1" ] && topapp_allowed; then
        _topapp_want=1
        _topapp_reason=screen_on_anland_fg
    fi
    topapp_sched_set "$_topapp_want" "$_topapp_reason"

    # XRING O1: apply/evaluate foreground CPU scheduling tiers; restore
    # immediately when Anland leaves foreground, screen turns off, or
    # native u2604-schedd takes over.
    _sched_want=0
    if [ "$_schedd_live" != "1" ] && [ "$_screen" = "1" ] && [ "$_fg" = "1" ] \
       && [ "$SCHED_TUNE_ENABLE" = "1" ] \
       && [ ! -e "$SCHED_NO_SENTINEL" ]; then
        _sched_want=1
    fi
    sched_tune_tick "$_sched_want"

    # The very first publication documents that the watcher came up, unless the
    # tablet is already idle, in which case the computed reason is kept.
    if [ "$_tick" -eq 1 ] && [ "$_want" = "$STATE" ]; then
        _reason=watcher_start
    fi

    if [ "$_want" != "$STATE" ] || [ "$_tick" -eq 1 ]; then
        _since=$_now
        if write_state "$_want" "$_reason" \
             "$_screen_txt" \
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
    elif [ $((_now - _last_write)) -ge "$HB_EVERY" ]; then
        # Unchanged state: pure-builtin heartbeat, zero forks in steady state.
        if write_state_fast "$_want" "$_reason" \
             "$_screen_txt" \
             "$_fg" "$_idle_for" "$_now"; then
            _last_write=$_now
        else
            log "WARN cannot write $STATE_FILE"
        fi
    fi

    # Saver runs at the faster cadence so a screen-on / foreground event is
    # observed (and published) well inside the 1 s recovery budget.
    if [ "$STATE" = "saver" ] && [ "$_screen" = "0" ]; then
        _interval=1
    elif [ "$STATE" = "saver" ]; then
        _interval=$SAVER_POLL
    else
        _interval=$POLL
    fi
    sleep_interval "$_interval"
done

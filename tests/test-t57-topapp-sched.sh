#!/bin/sh
# tests/test-t57-topapp-sched.sh -- PC-side unit/integration tests for:
#   * T57 foreground-only top-app cgroup scheduling + Mali CSF priority in
#     u2604-powersave-watch.sh, plus Nice=-5 on u2604-touchpad-bridge.service;
#   * expanded container workload promotion/restore and the foreground
#     u2604-sched-tune.sh --eval/--restore lifecycle hook;
#   * T60 relaxed gnome-shell malloc thresholds / restored 2G shader cache in
#     u2604-perf-trim.sh (tight malloc settings stay on portal services).
#
# Runs entirely on the PC in a scratch directory with fake sysfs/proc paths;
# never touches a device, /dev/cpuset, /dev/cpuctl or /sys.

# shellcheck shell=sh

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
WATCH=${WATCH:-$ROOT/host/ksu-module/u2604_mali_host/persist/u2604-powersave-watch.sh}
PERF_TRIM=${PERF_TRIM:-$ROOT/container/perf-trim/u2604-perf-trim.sh}
TOUCHPAD_SVC=${TOUCHPAD_SVC:-$ROOT/container/input-bridges/u2604-touchpad-bridge.service}
WATCH_SH=${WATCH_SH:-sh}
ORIG_PATH=$PATH

PASS=0
FAIL=0
FAILED=""
T=""
WPID=""

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }
check() { if [ "$2" = "1" ]; then ok "$1"; else bad "$1"; fi; }

cleanup() {
    stop_watch_kill
    [ -n "$T" ] && rm -rf "$T"
    PATH=$ORIG_PATH
}
trap cleanup EXIT INT TERM

stop_watch_kill() {
    if [ -n "$WPID" ] && [ -d "/proc/$WPID" ]; then
        kill -KILL "$WPID" 2>/dev/null
    fi
    if [ -n "$WPID" ]; then
        wait "$WPID" 2>/dev/null
    fi
    WPID=""
}

has_line() {
    [ -f "$1" ] || return 1
    grep -Fxq -- "$2" "$1" 2>/dev/null
}

line_count() {
    if [ -f "$1" ]; then
        wc -l < "$1" | tr -d ' '
    else
        printf '0'
    fi
}

match_count() {
    if [ -f "$1" ]; then
        grep -c -- "$2" "$1" 2>/dev/null || true
    else
        printf '0'
    fi
}

state_of() {
    sed -n 's/^state=//p' "$U2604_PS_SOCK_DIR/powersave.state" 2>/dev/null | head -n 1
}

state_field() {
    sed -n "s/^$1=//p" "$U2604_PS_SOCK_DIR/powersave.state" 2>/dev/null | head -n 1
}

set_proc_nice() {
    printf '%d (%s) S 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 %s\n' \
        "$1" "$2" "$3" > "$T/proc/$1/stat"
}

make_proc() {
    _mp_pid=$1
    _mp_comm=$2
    _mp_root=$3
    _mp_uid=${4:-}
    mkdir -p "$T/proc/$_mp_pid"
    printf '%s\n' "$_mp_comm" > "$T/proc/$_mp_pid/comm"
    set_proc_nice "$_mp_pid" "$_mp_comm" 0
    ln -sfn "$_mp_root" "$T/proc/$_mp_pid/root"
    if [ -n "$_mp_uid" ]; then
        printf 'Name:\t%s\nUid:\t%s\t%s\t%s\t%s\n' \
            "$_mp_comm" "$_mp_uid" "$_mp_uid" "$_mp_uid" "$_mp_uid" \
            > "$T/proc/$_mp_pid/status"
    fi
}

setup() {
    T=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t57.XXXXXX")
    mkdir -p "$T/persist" "$T/sock" "$T/run" "$T/bin" "$T/gate" \
             "$T/proc" "$T/ctrroot" "$T/hostroot"

    unset U2604_TOPAPP_SCHED RENICE_FAIL
    unset U2604_PS_CPUSET_DIR U2604_PS_CPUCTL_DIR
    unset U2604_PS_MALI_DIR U2604_PS_MALI_PRIO_DIR
    unset U2604_PS_TOPAPP_CPUSET U2604_PS_TOPAPP_CPUCTL
    unset U2604_PS_MALI_ADD_PRIO U2604_PS_MALI_REMOVE_PRIO
    unset U2604_PS_CONTAINER_PIDFILE U2604_PS_CTR_ROOT
    unset U2604_PS_CONTAINER_ROOT
    unset U2604_PS_RENICE_CMD
    unset U2604_PS_SCHED_TUNE U2604_PS_SCHED_TUNE_SCRIPT
    unset U2604_PS_SCHED_EVAL_EVERY U2604_PS_SCHED_NO_SENTINEL
    unset U2604_PS_TOPAPP_RESCAN_EVERY
    unset TOPAPP_AUTO_USER_APPS
    unset SCHED_LOG

    export U2604_PS_PERSIST=$T/persist
    export U2604_PS_SOCK_DIR=$T/sock
    export U2604_PS_RUN_DIR=$T/run
    export U2604_PS_BACKLIGHT=$T/backlight
    export U2604_PS_PROC=$T/proc
    export U2604_PS_TICKS_FILE=$T/ticks
    export U2604_PS_CLOCK=$T/bin/fakeclock
    export U2604_PS_SLEEP_CMD=$T/bin/gatetick
    export U2604_PS_POLL=1
    export U2604_PS_SAVER_POLL=0.25
    export U2604_PS_IDLE_THRESHOLD=60
    export U2604_PS_SOFF_CONFIRM=1
    export U2604_PS_HB=10
    export U2604_PS_PID_RESCAN=10
    export U2604_PS_ANLAND_PID=400
    export U2604_PS_DS_PIDFILE=$T/ds.pid
    export U2604_PS_DS_MOUNT=$T/no-mount
    export U2604_PS_CPUSET_TOPAPP=$T/cpuset.top
    export U2604_PS_CPUCTL_TOPAPP=$T/cpuctl.top
    export U2604_PS_CPUSET_ROOT=$T/cpuset.root
    export U2604_PS_CPUCTL_ROOT=$T/cpuctl.root
    export U2604_PS_MALI_PRIO_ADD=$T/mali.add
    export U2604_PS_MALI_PRIO_REMOVE=$T/mali.remove
    export U2604_PS_TOPAPP_NO_SENTINEL=$T/persist/no-topapp-sched
    export U2604_PS_RENICE_CMD=$T/bin/renice
    export FAKE_CLOCK=$T/clock
    export GATE_DIR=$T/gate
    export RENICE_LOG=$T/renice.log

    printf '255\n' > "$T/backlight"
    printf '0\n' > "$T/clock"
    : > "$T/cpuset.top"
    : > "$T/cpuctl.top"
    : > "$T/cpuset.root"
    : > "$T/cpuctl.root"
    : > "$T/mali.add"
    : > "$T/mali.remove"
    : > "$T/renice.log"
    rm -f "$T/gate/go" "$T/gate/done"

    cat > "$T/bin/fakeclock" <<'EOF'
#!/bin/sh
cat "$FAKE_CLOCK"
EOF
    cat > "$T/bin/gatetick" <<'EOF'
#!/bin/sh
_c=$(cat "$FAKE_CLOCK")
echo $((_c + 1)) > "$FAKE_CLOCK"
: > "$GATE_DIR/done"
while [ ! -e "$GATE_DIR/go" ]; do sleep 0.005; done
rm -f "$GATE_DIR/go"
EOF
    cat > "$T/bin/renice" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$RENICE_LOG"
[ "${RENICE_FAIL:-0}" = "1" ] && exit 1
exit 0
EOF
    chmod +x "$T/bin/fakeclock" "$T/bin/gatetick" "$T/bin/renice"
    printf '#!/bin/sh\nexit 0\n' > "$T/persist/u2604-fps-lock.sh"
    chmod +x "$T/persist/u2604-fps-lock.sh"

    make_proc 100 systemd "$T/ctrroot"
    printf '100\n' > "$T/ds.pid"
    make_proc 200 gnome-shell "$T/ctrroot"
    make_proc 201 Xwayland "$T/ctrroot"
    make_proc 202 u2604-touchpad- "$T/ctrroot"
    make_proc 203 u2604-kbd-bridg "$T/ctrroot"
    # Host-side decoys with identical comm names: must never be touched.
    make_proc 300 gnome-shell "$T/hostroot"
    make_proc 301 Xwayland "$T/hostroot"
    make_proc 302 u2604-touchpad- "$T/hostroot"
    make_proc 303 u2604-kbd-bridg "$T/hostroot"
    make_proc 400 com.anland.consumer "$T/hostroot"
    printf '0\n' > "$T/proc/400/oom_score_adj"

    PATH=$T/bin:$ORIG_PATH
    export PATH
}

teardown() {
    stop_watch_kill
    PATH=$ORIG_PATH
    [ -n "$T" ] && rm -rf "$T"
    T=""
    unset U2604_TOPAPP_SCHED RENICE_FAIL
    unset TOPAPP_AUTO_USER_APPS
}

start_watch() {
    rm -f "$GATE_DIR/done"
    "$WATCH_SH" "$WATCH" >"$T/watcher.out" 2>"$T/watcher.err" &
    WPID=$!
    _i=0
    while [ "$_i" -lt 800 ]; do
        if [ -f "$GATE_DIR/done" ] && [ -f "$U2604_PS_SOCK_DIR/powersave.state" ]; then
            return 0
        fi
        sleep 0.01
        _i=$((_i + 1))
    done
    return 1
}

advance() {
    _i=0
    while [ "$_i" -lt "$1" ]; do
        rm -f "$GATE_DIR/done"
        : > "$GATE_DIR/go"
        _j=0
        while [ ! -e "$GATE_DIR/done" ] && [ "$_j" -lt 2000 ]; do
            sleep 0.005
            _j=$((_j + 1))
        done
        [ -e "$GATE_DIR/done" ] || return 1
        _i=$((_i + 1))
    done
    return 0
}

block_has() {
    printf '%s\n' "$1" | grep -Fq -- "$2"
}

printf '== T57 top-app scheduling verification ==\n'

# A. Foreground activation, container scoping, steady state, PID change,
#    background revert, re-arm and screen-off revert.
setup
start_watch || bad "A: watcher never started"
check "A: foreground state is active" \
      "$([ "$(state_of)" = "active" ] && echo 1 || echo 0)"
check "A: state records anland_fg=1" \
      "$([ "$(state_field anland_fg)" = "1" ] && echo 1 || echo 0)"
for _p in 200 201 202 203; do
    check "A: container pid $_p moved to cpuset top-app" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && echo 1 || echo 0)"
    check "A: container pid $_p moved to cpuctl top-app" \
          "$(has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
for _p in 300 301 302 303; do
    check "A: host decoy $_p never moved to top-app" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" || has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 0 || echo 1)"
done
check "A: root cgroups untouched on activation" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 0 ] && [ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 0 ] && echo 1 || echo 0)"
check "A: renice -n -5 applied to gnome-shell 200" \
      "$(has_line "$RENICE_LOG" "-n -5 200" && echo 1 || echo 0)"
check "A: Mali priority add received gnome-shell 200" \
      "$(has_line "$U2604_PS_MALI_PRIO_ADD" "200" && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && echo 1 || echo 0)"
check "A: Mali priority remove untouched on activation" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_REMOVE")" -eq 0 ] && echo 1 || echo 0)"

# Steady active state: a new container gnome-shell appearing must not trigger
# a rescan/reapply while the tracked PID is alive.
make_proc 210 gnome-shell "$T/ctrroot"
advance 5 || bad "A: gate stalled in steady active state"
check "A: steady active does not rescan/reapply new pid 210" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "210" && echo 1 || echo 0)"
check "A: steady active keeps cpuset writes at 4" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 4 ] && echo 1 || echo 0)"
check "A: steady active keeps cpuctl writes at 4" \
      "$([ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 4 ] && echo 1 || echo 0)"
check "A: steady active keeps renice at 1 call" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && echo 1 || echo 0)"
check "A: steady active keeps Mali add at 1 write" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && echo 1 || echo 0)"

# Tracked gnome-shell PID change: old 200 disappears, new 210 is picked up.
rm -rf "$T/proc/200"
advance 1 || bad "A: gate stalled on gnome-shell PID change"
check "A: PID change moves replacement gnome-shell 210 to top-app" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "210" && has_line "$U2604_PS_CPUCTL_TOPAPP" "210" && echo 1 || echo 0)"
check "A: PID change removes old gnome-shell 200 from Mali priority" \
      "$(has_line "$U2604_PS_MALI_PRIO_REMOVE" "200" && echo 1 || echo 0)"
check "A: PID change adds new gnome-shell 210 to Mali priority" \
      "$(has_line "$U2604_PS_MALI_PRIO_ADD" "210" && echo 1 || echo 0)"
check "A: PID change reniced new gnome-shell 210" \
      "$(has_line "$RENICE_LOG" "-n -5 210" && echo 1 || echo 0)"
check "A: PID change does not touch root cgroups" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 0 ] && echo 1 || echo 0)"

# Background: anland_fg becomes 0 -> immediate revert.
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "A: gate stalled on background transition"
for _p in 201 202 203 210; do
    check "A: background returns pid $_p to root cpuset" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && echo 1 || echo 0)"
    check "A: background returns pid $_p to root cpuctl" \
          "$(has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
check "A: background removes gnome-shell 210 from Mali priority" \
      "$(has_line "$U2604_PS_MALI_PRIO_REMOVE" "210" && echo 1 || echo 0)"
check "A: background does not rewrite top-app cgroups" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 8 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 8 ] && echo 1 || echo 0)"
check "A: background stays active below the idle threshold" \
      "$([ "$(state_of)" = "active" ] && echo 1 || echo 0)"

# Steady background: no extra scans/reverts.
advance 3 || bad "A: gate stalled in background"
check "A: steady background performs no extra root writes" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 4 ] && [ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 4 ] && echo 1 || echo 0)"
check "A: steady background performs no extra Mali writes" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_REMOVE")" -eq 2 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 2 ] && echo 1 || echo 0)"
check "A: steady background performs no extra renice calls" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 2 ] && echo 1 || echo 0)"

# Re-foreground: inactive -> active transition applies again.
printf '0\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "A: gate stalled on re-foreground"
check "A: re-foreground reapplies top-app cgroups" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 12 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 12 ] && echo 1 || echo 0)"
check "A: re-foreground re-adds gnome-shell 210 to Mali priority" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 3 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "210" && echo 1 || echo 0)"
check "A: re-foreground re-renices gnome-shell 210" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 3 ] && echo 1 || echo 0)"

# Screen-off: immediate revert, then steady screen-off saver does no scans.
printf '0\n' > "$T/backlight"
advance 1 || bad "A: gate stalled on screen-off transition"
check "A: screen-off immediately returns PIDs to root cgroups" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 8 ] && [ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 8 ] && echo 1 || echo 0)"
check "A: screen-off immediately removes gnome-shell from Mali priority" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_REMOVE")" -eq 3 ] && has_line "$U2604_PS_MALI_PRIO_REMOVE" "210" && echo 1 || echo 0)"
advance 1 || bad "A: gate stalled entering saver"
check "A: screen-off enters saver" \
      "$([ "$(state_of)" = "saver" ] && echo 1 || echo 0)"
make_proc 220 gnome-shell "$T/ctrroot"
advance 5 || bad "A: gate stalled in steady saver"
check "A: steady screen-off does no top-app/root writes" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 12 ] && [ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 8 ] && echo 1 || echo 0)"
check "A: steady screen-off does no Mali/renice writes" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 3 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_REMOVE")" -eq 3 ] && [ "$(line_count "$RENICE_LOG")" -eq 3 ] && echo 1 || echo 0)"
check "A: steady screen-off never scans/applies new pid 220" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "220" && echo 1 || echo 0)"
teardown

# B. Opt-out sentinel: blocks activation while present, reverts when added.
setup
: > "$U2604_PS_TOPAPP_NO_SENTINEL"
start_watch || bad "B: watcher never started"
advance 2 || bad "B: gate stalled with sentinel"
check "B: sentinel prevents all top-app actions" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 0 ] && [ "$(line_count "$RENICE_LOG")" -eq 0 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 0 ] && echo 1 || echo 0)"
rm -f "$U2604_PS_TOPAPP_NO_SENTINEL"
advance 1 || bad "B: gate stalled after sentinel removal"
check "B: removing sentinel activates top-app" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "200" && has_line "$U2604_PS_CPUCTL_TOPAPP" "200" && echo 1 || echo 0)"
: > "$U2604_PS_TOPAPP_NO_SENTINEL"
advance 1 || bad "B: gate stalled after sentinel re-add"
check "B: adding sentinel reverts PIDs to root cgroups" \
      "$(has_line "$U2604_PS_CPUSET_ROOT" "200" && has_line "$U2604_PS_CPUCTL_ROOT" "200" && echo 1 || echo 0)"
check "B: adding sentinel removes Mali priority" \
      "$(has_line "$U2604_PS_MALI_PRIO_REMOVE" "200" && echo 1 || echo 0)"
teardown

# C. Environment opt-out U2604_TOPAPP_SCHED=0.
setup
export U2604_TOPAPP_SCHED=0
start_watch || bad "C: watcher never started"
advance 3 || bad "C: gate stalled with env opt-out"
check "C: U2604_TOPAPP_SCHED=0 prevents all top-app actions" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 0 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 0 ] && [ "$(line_count "$RENICE_LOG")" -eq 0 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 0 ] && echo 1 || echo 0)"
teardown

# D. Non-fatal renice failure and missing Mali priority nodes.
setup
rm -f "$U2604_PS_MALI_PRIO_ADD" "$U2604_PS_MALI_PRIO_REMOVE"
export RENICE_FAIL=1
start_watch || bad "D: watcher never started"
check "D: cgroup moves still succeed when renice/Mali fail" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 4 ] && has_line "$U2604_PS_CPUSET_TOPAPP" "200" && echo 1 || echo 0)"
check "D: renice failure is attempted and non-fatal" \
      "$(has_line "$RENICE_LOG" "-n -5 200" && [ -d "/proc/$WPID" ] && echo 1 || echo 0)"
check "D: state remains active after renice/Mali failure" \
      "$([ "$(state_of)" = "active" ] && echo 1 || echo 0)"
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "D: gate stalled after background"
check "D: revert still works without Mali remove node" \
      "$(has_line "$U2604_PS_CPUSET_ROOT" "200" && [ -d "/proc/$WPID" ] && echo 1 || echo 0)"
teardown

# E. TERM/trap revert.
setup
start_watch || bad "E: watcher never started"
check "E: pre-trap activation applied" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "200" && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
kill -TERM "$WPID" 2>/dev/null
: > "$GATE_DIR/go"
wait "$WPID" 2>/dev/null || true
WPID=""
check "E: TERM returns recorded PIDs to root cpuset" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 4 ] && has_line "$U2604_PS_CPUSET_ROOT" "200" && echo 1 || echo 0)"
check "E: TERM returns recorded PIDs to root cpuctl" \
      "$([ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 4 ] && has_line "$U2604_PS_CPUCTL_ROOT" "203" && echo 1 || echo 0)"
check "E: TERM removes gnome-shell from Mali priority" \
      "$(has_line "$U2604_PS_MALI_PRIO_REMOVE" "200" && echo 1 || echo 0)"
check "E: TERM publishes watcher_stop state and removes pidfile" \
      "$([ "$(state_of)" = "active" ] && [ "$(state_field reason)" = "watcher_stop" ] && [ ! -e "$U2604_PS_PERSIST/u2604-powersave-watch.pid" ] && echo 1 || echo 0)"
teardown

# F. Container matching via pid/mount namespace fallback when the root inode
#    reference collapses to the host root (unusable for discrimination).
setup
mkdir -p "$T/proc/100/ns"
ln -sfn 'pid:[4026539999]' "$T/proc/100/ns/pid"
ln -sfn 'mnt:[4026539998]' "$T/proc/100/ns/mnt"
ln -sfn / "$T/proc/100/root"
mkdir -p "$T/proc/204/ns" "$T/proc/205/ns"
printf 'Xwayland\n' > "$T/proc/204/comm"
ln -sfn "$T/hostroot" "$T/proc/204/root"
ln -sfn 'pid:[4026539999]' "$T/proc/204/ns/pid"
printf 'u2604-touchpad-\n' > "$T/proc/205/comm"
ln -sfn "$T/hostroot" "$T/proc/205/root"
ln -sfn 'mnt:[4026539998]' "$T/proc/205/ns/mnt"
start_watch || bad "F: watcher never started"
check "F: pid-namespace match includes container pid 204" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "204" && echo 1 || echo 0)"
check "F: mount-namespace match includes container pid 205" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "205" && echo 1 || echo 0)"
check "F: host decoy 300 still excluded" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "300" && echo 1 || echo 0)"
teardown

# G. Container root fallback from DS mount path when the pidfile is absent.
setup
rm -f "$T/ds.pid"
mkdir -p "$T/ctrroot/proc/1"
export U2604_PS_DS_MOUNT=$T/ctrroot/proc/1
start_watch || bad "G: watcher never started"
check "G: DS mount fallback scopes container PIDs" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 4 ] && has_line "$U2604_PS_CPUSET_TOPAPP" "200" && echo 1 || echo 0)"
check "G: DS mount fallback excludes host decoys" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "300" && echo 1 || echo 0)"
teardown

# H. cmdline fallback when /proc/<pid>/comm is unavailable.
setup
rm -f "$T/proc/201/comm"
printf '/usr/bin/Xwayland\000:0\000' > "$T/proc/201/cmdline"
mkdir -p "$T/proc/230"
printf '/usr/bin/other-daemon\000' > "$T/proc/230/cmdline"
ln -sfn "$T/ctrroot" "$T/proc/230/root"
start_watch || bad "H: watcher never started"
check "H: cmdline fallback matches container Xwayland 201" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "201" && echo 1 || echo 0)"
check "H: cmdline fallback ignores unrelated container daemon 230" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "230" && echo 1 || echo 0)"
teardown

# I. Idempotent renice: toybox `renice -n` is an increment, not an absolute
#    priority, so the watcher must read the current nice and only apply the
#    remaining delta to reach exactly -5.
setup
set_proc_nice 200 gnome-shell -5
start_watch || bad "I: watcher never started"
check "I: gnome-shell already at nice -5 is not reniced" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 0 ] && echo 1 || echo 0)"
teardown

setup
set_proc_nice 200 gnome-shell -10
start_watch || bad "I: watcher never started"
check "I: gnome-shell at nice -10 is nudged back by +5" \
      "$(has_line "$RENICE_LOG" "-n 5 200" && echo 1 || echo 0)"
teardown

# J. Expanded interactive container workloads: promoted to top-app cgroups
#    only, never reniced/Mali-prioritized, and cleanly reverted on background
#    and screen-off. Host-side same-name decoys stay untouched.
#    T89: compiler/build tools (cc1/cc1plus/clang/rustc/ninja/make) are
#    intentionally EXCLUDED from top-app so T87 u2604-schedd keeps them off
#    prime cores.
setup
for _wp in 211:chromium 212:chrome 213:firefox 214:electron 215:code \
           216:wine 217:wine64 218:wineserver 219:box64 220:steam; do
    make_proc "${_wp%%:*}" "${_wp#*:}" "$T/ctrroot"
done
for _bp in 221:cc1 222:cc1plus 223:clang 224:rustc 225:ninja 226:make; do
    make_proc "${_bp%%:*}" "${_bp#*:}" "$T/ctrroot"
done
# cmdline fallback workload (comm unavailable) must also be classified.
make_proc 227 "" "$T/ctrroot"
printf '/usr/bin/box64\000/home/user/game.exe\000' > "$T/proc/227/cmdline"
for _dp in 321:chromium 322:make 323:firefox 324:clang; do
    make_proc "${_dp%%:*}" "${_dp#*:}" "$T/hostroot"
done
start_watch || bad "J: watcher never started"
_wl_pids="211 212 213 214 215 216 217 218 219 220 227"
_build_pids="221 222 223 224 225 226"
for _p in $_wl_pids; do
    check "J: container workload pid $_p moved to cpuset top-app" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && echo 1 || echo 0)"
    check "J: container workload pid $_p moved to cpuctl top-app" \
          "$(has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
for _p in $_build_pids; do
    check "J: T89 build pid $_p excluded from top-app" \
          "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
for _p in 321 322 323 324; do
    check "J: host decoy $_p never promoted to top-app" \
          "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "J: activation promotes 4 base + 11 workload PIDs (6 build PIDs excluded)" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 15 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 15 ] && echo 1 || echo 0)"
check "J: workloads are NOT reniced (only gnome-shell)" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && has_line "$RENICE_LOG" "-n -5 200" && echo 1 || echo 0)"
check "J: workloads are NOT added to Mali priority (only gnome-shell)" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "J: gate stalled on background"
for _p in $_wl_pids; do
    check "J: background returns workload pid $_p to root cpuset" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && echo 1 || echo 0)"
    check "J: background returns workload pid $_p to root cpuctl" \
          "$(has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
check "J: background does not rewrite top-app cgroups" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 15 ] && echo 1 || echo 0)"
printf '0\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "J: gate stalled on re-foreground"
check "J: re-foreground promotes workloads again" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 30 ] && has_line "$U2604_PS_CPUSET_TOPAPP" "211" && has_line "$U2604_PS_CPUSET_TOPAPP" "227" && echo 1 || echo 0)"
printf '0\n' > "$T/backlight"
advance 1 || bad "J: gate stalled on screen-off"
for _p in $_wl_pids; do
    check "J: screen-off returns workload pid $_p to root cpuset" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && echo 1 || echo 0)"
done
teardown

# K. TERM/exit restores promoted workload PIDs to the root cgroups.
setup
make_proc 211 chromium "$T/ctrroot"
make_proc 212 make "$T/ctrroot"
start_watch || bad "K: watcher never started"
check "K: interactive workload promoted and build tool excluded before TERM" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "211" && ! has_line "$U2604_PS_CPUSET_TOPAPP" "212" && echo 1 || echo 0)"
kill -TERM "$WPID" 2>/dev/null
: > "$GATE_DIR/go"
wait "$WPID" 2>/dev/null || true
WPID=""
check "K: TERM returns workload PID 211 to root cpuset" \
      "$(has_line "$U2604_PS_CPUSET_ROOT" "211" && echo 1 || echo 0)"
check "K: TERM returns workload PID 211 to root cpuctl" \
      "$(has_line "$U2604_PS_CPUCTL_ROOT" "211" && echo 1 || echo 0)"
teardown

# L. u2604-sched-tune.sh lifecycle hook: --eval on foreground entry, slow
#    periodic thermal re-eval, immediate --restore on background/screen-off/
#    TERM, and zero calls in steady background/screen-off.
setup
cat > "$T/persist/u2604-sched-tune.sh" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$SCHED_LOG"
exit 0
EOF
chmod 755 "$T/persist/u2604-sched-tune.sh"
: > "$T/sched.log"
export U2604_PS_SCHED_TUNE_SCRIPT=$T/persist/u2604-sched-tune.sh
export SCHED_LOG=$T/sched.log
start_watch || bad "L: watcher never started"
check "L: foreground entry calls --eval" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 1 ] && has_line "$SCHED_LOG" "--eval" && echo 1 || echo 0)"
advance 4 || bad "L: gate stalled before periodic eval"
check "L: no per-second eval during first 4 steady ticks" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 1 ] && echo 1 || echo 0)"
advance 1 || bad "L: gate stalled at periodic eval"
check "L: steady foreground re-evaluates every ~5 ticks" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 2 ] && echo 1 || echo 0)"
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "L: gate stalled on background"
check "L: background immediately calls --restore" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 3 ] && [ "$(tail -n 1 "$SCHED_LOG")" = "--restore" ] && echo 1 || echo 0)"
advance 4 || bad "L: gate stalled in background"
check "L: steady background makes zero sched-tune calls" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 3 ] && echo 1 || echo 0)"
printf '0\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "L: gate stalled on re-foreground"
check "L: re-foreground calls --eval again" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 4 ] && [ "$(tail -n 1 "$SCHED_LOG")" = "--eval" ] && echo 1 || echo 0)"
printf '0\n' > "$T/backlight"
advance 1 || bad "L: gate stalled on screen-off"
check "L: screen-off immediately calls --restore" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 5 ] && [ "$(tail -n 1 "$SCHED_LOG")" = "--restore" ] && echo 1 || echo 0)"
advance 1 || bad "L: gate stalled entering saver"
advance 4 || bad "L: gate stalled in saver"
check "L: steady screen-off saver makes zero sched-tune calls" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 5 ] && echo 1 || echo 0)"
printf '255\n' > "$T/backlight"
advance 1 || bad "L: gate stalled on screen-on"
check "L: screen-on foreground calls --eval again" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 6 ] && [ "$(tail -n 1 "$SCHED_LOG")" = "--eval" ] && echo 1 || echo 0)"
kill -TERM "$WPID" 2>/dev/null
: > "$GATE_DIR/go"
wait "$WPID" 2>/dev/null || true
WPID=""
check "L: TERM/exit calls --restore" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 7 ] && [ "$(tail -n 1 "$SCHED_LOG")" = "--restore" ] && echo 1 || echo 0)"
teardown

# M. no-sched-tune sentinel suppresses all sched-tune hooks (zero calls).
setup
cat > "$T/persist/u2604-sched-tune.sh" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$SCHED_LOG"
exit 0
EOF
chmod 755 "$T/persist/u2604-sched-tune.sh"
: > "$T/sched.log"
: > "$T/persist/no-sched-tune"
export U2604_PS_SCHED_TUNE_SCRIPT=$T/persist/u2604-sched-tune.sh
export SCHED_LOG=$T/sched.log
start_watch || bad "M: watcher never started"
advance 6 || bad "M: gate stalled with sentinel"
check "M: no-sched-tune sentinel results in zero sched-tune calls" \
      "$([ "$(line_count "$SCHED_LOG")" -eq 0 ] && echo 1 || echo 0)"
teardown

# N. Container-scope check runs BEFORE comm/cmdline reads: host PIDs are
#    skipped by pure builtin `-ef` with no cat/readlink forks per PID.
setup
REAL_CAT=$(command -v cat)
REAL_READLINK=$(command -v readlink)
FORKS=$T/forks.log
export FORKS
cat > "$T/bin/cat" <<EOF
#!/bin/sh
printf 'cat %s\n' "\$*" >> "$FORKS"
exec "$REAL_CAT" "\$@"
EOF
"$REAL_CAT" > "$T/bin/readlink" <<EOF
#!/bin/sh
printf 'readlink %s\n' "\$*" >> "$FORKS"
exec "$REAL_READLINK" "\$@"
EOF
chmod 755 "$T/bin/cat" "$T/bin/readlink"
: > "$FORKS"
start_watch || bad "N: watcher never started"
advance 1 || bad "N: gate stalled"
check "N: container gnome-shell comm is still read (wrapper active)" \
      "$(grep -Fq "cat $T/proc/200/comm" "$FORKS" && echo 1 || echo 0)"
check "N: host decoy PIDs never cat comm/cmdline during scope scan" \
      "$(! grep -Eq "cat .*$T/proc/(300|301|302|303|400)/(comm|cmdline)" "$FORKS" && echo 1 || echo 0)"
check "N: host decoy PIDs never readlink'd during scope scan" \
      "$(! grep -Eq "readlink .*$T/proc/(300|301|302|303|400)/(root|ns)" "$FORKS" && echo 1 || echo 0)"
_rl_n=$(grep -c '^readlink ' "$FORKS" 2>/dev/null || true)
check "N: bounded readlink calls only for container/self scope (got $_rl_n)" \
      "$([ "$_rl_n" -le 4 ] && echo 1 || echo 0)"
teardown

# O. Steady-active periodic workload refresh promotes newly spawned
#    bilibili/electron PIDs (even after foreground entry), keeps gnome-shell as
#    the only renice/Mali process, does not log/write when nothing is new, and
#    zero-rescans in background.
setup
export U2604_PS_TOPAPP_RESCAN_EVERY=2
start_watch || bad "O: watcher never started"
make_proc 230 bilibili "$T/ctrroot"
make_proc 231 electron "$T/ctrroot"
make_proc 330 bilibili "$T/hostroot"
make_proc 331 electron "$T/hostroot"
advance 2 || bad "O: gate stalled waiting for periodic refresh"
for _p in 230 231; do
    check "O: newly spawned bilibili/electron pid $_p promoted to cpuset top-app" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && echo 1 || echo 0)"
    check "O: newly spawned bilibili/electron pid $_p promoted to cpuctl top-app" \
          "$(has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
for _p in 330 331; do
    check "O: newly spawned host decoy $_p not promoted" \
          "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "O: refresh writes only the 2 new PIDs (4 base + 2)" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 6 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 6 ] && echo 1 || echo 0)"
check "O: refresh keeps gnome-shell alone reniced" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && has_line "$RENICE_LOG" "-n -5 200" && echo 1 || echo 0)"
check "O: refresh keeps gnome-shell alone in Mali priority" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
_wlog=$U2604_PS_RUN_DIR/powersave-watch.log
check "O: refresh logs one new-workload event" \
      "$([ "$(match_count "$_wlog" "top-app new workloads")" -eq 1 ] && echo 1 || echo 0)"
advance 4 || bad "O: gate stalled over no-op refresh cycles"
check "O: no-op refresh writes no extra top-app lines" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 6 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 6 ] && echo 1 || echo 0)"
check "O: no-op refresh adds no duplicate log" \
      "$([ "$(match_count "$_wlog" "top-app new workloads")" -eq 1 ] && echo 1 || echo 0)"
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "O: gate stalled on background"
for _p in 200 201 202 203 230 231; do
    check "O: background reverts promoted pid $_p to root cpuset" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && echo 1 || echo 0)"
    check "O: background reverts promoted pid $_p to root cpuctl" \
          "$(has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
check "O: background revert does not rewrite top-app" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 6 ] && echo 1 || echo 0)"
make_proc 232 firefox "$T/ctrroot"
advance 4 || bad "O: gate stalled in background while new pid spawns"
check "O: background never rescans newly spawned pid 232" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "232" && ! has_line "$U2604_PS_CPUSET_ROOT" "232" && echo 1 || echo 0)"
check "O: background rescan makes no top-app/log writes" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 6 ] && [ "$(match_count "$_wlog" "top-app new workloads")" -eq 1 ] && echo 1 || echo 0)"
teardown

# P. Steady screen-off saver never rescans or promotes newly spawned PIDs.
setup
export U2604_PS_TOPAPP_RESCAN_EVERY=1
start_watch || bad "P: watcher never started"
printf '0\n' > "$T/backlight"
advance 1 || bad "P: gate stalled on screen-off"
advance 1 || bad "P: gate stalled entering saver"
make_proc 233 chromium "$T/ctrroot"
advance 5 || bad "P: gate stalled in screen-off saver"
check "P: screen-off saver never promotes newly spawned pid 233" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "233" && ! has_line "$U2604_PS_CPUSET_ROOT" "233" && echo 1 || echo 0)"
check "P: screen-off saver performs no top-app writes or refresh logs" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 4 ] && [ "$(match_count "$U2604_PS_RUN_DIR/powersave-watch.log" "top-app new workloads")" -eq 0 ] && echo 1 || echo 0)"
teardown

# Q. Generalized automatic user-app promotion (UID 1000) works on initial apply
#    and periodic refresh, keeps gnome-shell as the sole renice/Mali process,
#    ignores host decoys, and fully reverts on background and screen-off.
setup
export U2604_PS_TOPAPP_RESCAN_EVERY=2
make_proc 240 obs "$T/ctrroot" 1000
make_proc 241 my-custom-editor "$T/ctrroot" 1000
make_proc 242 blender "$T/ctrroot" 1000
make_proc 340 obs "$T/hostroot" 1000
make_proc 341 my-custom-editor "$T/hostroot" 1000
start_watch || bad "Q: watcher never started"
for _p in 240 241 242; do
    check "Q: auto-promoted UID 1000 pid $_p moved to cpuset top-app" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && echo 1 || echo 0)"
    check "Q: auto-promoted UID 1000 pid $_p moved to cpuctl top-app" \
          "$(has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
for _p in 340 341; do
    check "Q: host decoy $_p never auto-promoted to top-app" \
          "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "Q: initial auto-promotion writes 4 base + 3 app PIDs" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 7 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 7 ] && echo 1 || echo 0)"
check "Q: auto-promoted apps are NOT reniced (only gnome-shell)" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && has_line "$RENICE_LOG" "-n -5 200" && echo 1 || echo 0)"
check "Q: auto-promoted apps are NOT added to Mali priority (only gnome-shell)" \
      "$([ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
make_proc 243 my-new-app "$T/ctrroot" 1000
make_proc 244 custom-player "$T/ctrroot" 1000
advance 2 || bad "Q: gate stalled waiting for periodic auto refresh"
for _p in 243 244; do
    check "Q: periodic refresh auto-promotes new UID 1000 pid $_p to cpuset top-app" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && echo 1 || echo 0)"
    check "Q: periodic refresh auto-promotes new UID 1000 pid $_p to cpuctl top-app" \
          "$(has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "Q: refresh adds only the 2 new auto PIDs (7 -> 9)" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 9 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 9 ] && echo 1 || echo 0)"
check "Q: refresh keeps gnome-shell alone reniced/Mali-prioritized" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && echo 1 || echo 0)"
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "Q: gate stalled on background"
for _p in 200 201 202 203 240 241 242 243 244; do
    check "Q: background returns promoted pid $_p to root cpuset" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && echo 1 || echo 0)"
    check "Q: background returns promoted pid $_p to root cpuctl" \
          "$(has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
check "Q: background revert writes all 9 tracked PIDs to root" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 9 ] && [ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 9 ] && echo 1 || echo 0)"
printf '0\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "Q: gate stalled on re-foreground"
for _p in 240 241 242 243 244; do
    check "Q: re-foreground re-promotes auto pid $_p to top-app" \
          "$([ "$(grep -Fxc -- "$_p" "$U2604_PS_CPUSET_TOPAPP" 2>/dev/null || true)" -eq 2 ] && [ "$(grep -Fxc -- "$_p" "$U2604_PS_CPUCTL_TOPAPP" 2>/dev/null || true)" -eq 2 ] && echo 1 || echo 0)"
done
printf '0\n' > "$T/backlight"
advance 1 || bad "Q: gate stalled on screen-off"
for _p in 200 201 202 203 240 241 242 243 244; do
    check "Q: screen-off returns promoted pid $_p to root cpuset" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && echo 1 || echo 0)"
    check "Q: screen-off returns promoted pid $_p to root cpuctl" \
          "$(has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
check "Q: screen-off revert adds all 9 tracked PIDs to root (18 total)" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 18 ] && [ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 18 ] && echo 1 || echo 0)"
teardown

# R. Auto-promotion rejects container root/system daemons (UID 0) and nobody
#    (UID 65534), while still promoting a regular UID 1000 app.
setup
make_proc 250 systemd-journald "$T/ctrroot" 0
make_proc 251 cupsd "$T/ctrroot" 0
make_proc 252 cron "$T/ctrroot" 0
make_proc 253 nobody "$T/ctrroot" 65534
make_proc 254 obs "$T/ctrroot" 1000
start_watch || bad "R: watcher never started"
for _p in 250 251 252 253; do
    check "R: daemon/nobody pid $_p rejected from top-app cgroups" \
          "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "R: UID 1000 obs still auto-promoted" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "254" && has_line "$U2604_PS_CPUCTL_TOPAPP" "254" && echo 1 || echo 0)"
check "R: only 4 base + 1 allowed app promoted" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 5 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 5 ] && echo 1 || echo 0)"
check "R: rejected daemons are not reniced or Mali-prioritized" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
teardown

# S. Auto-promotion rejects UID 1000 idle session plumbing/shells/utilities but
#    keeps OBS, PipeWire/WirePlumber and desktop portals for capture/audio.
setup
for _dp in 260:gsd-power 261:gvfsd 262:dbus-daemon \
           263:tracker-miner-fs 264:bash 265:sleep; do
    make_proc "${_dp%%:*}" "${_dp#*:}" "$T/ctrroot" 1000
done
for _ap in 266:obs 267:pipewire 268:pipewire-pulse \
           269:xdg-desktop-portal 270:xdg-desktop-portal-wlr 271:wireplumber; do
    make_proc "${_ap%%:*}" "${_ap#*:}" "$T/ctrroot" 1000
done
start_watch || bad "S: watcher never started"
for _p in 260 261 262 263 264 265; do
    check "S: idle session helper pid $_p rejected from top-app cgroups" \
          "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
for _p in 266 267 268 269 270 271; do
    check "S: allowed desktop service/app pid $_p promoted to top-app cgroups" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "S: only 4 base + 6 allowed PIDs promoted" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 10 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 10 ] && echo 1 || echo 0)"
check "S: session helpers and allowed services never reniced/Mali-prioritized" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
teardown

# T. TOPAPP_AUTO_USER_APPS=0 disables auto-promotion for unknown UID 1000 comms
#    while the expanded explicit allowlist keeps working.
setup
export TOPAPP_AUTO_USER_APPS=0
make_proc 280 my-custom-editor "$T/ctrroot" 1000
make_proc 294 pipewire "$T/ctrroot" 1000
for _wp in 281:obs 282:obs-capture 283:ffmpeg 284:mpv 285:vlc \
           286:obsidian 287:antigravity 288:codex 289:qq 290:wechat \
           291:kdenlive 292:blender 293:gimp; do
    make_proc "${_wp%%:*}" "${_wp#*:}" "$T/ctrroot" 1000
done
start_watch || bad "T: watcher never started"
check "T: auto=0 leaves unknown UID 1000 app unpromoted" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "280" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "280" && echo 1 || echo 0)"
check "T: auto=0 leaves pipewire unpromoted when not explicit" \
      "$(! has_line "$U2604_PS_CPUSET_TOPAPP" "294" && ! has_line "$U2604_PS_CPUCTL_TOPAPP" "294" && echo 1 || echo 0)"
for _p in 281 282 283 284 285 286 287 288 289 290 291 292 293; do
    check "T: explicit expanded allowlist pid $_p still promoted (auto=0)" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
check "T: explicit allowlist promotes 4 base + 13 apps only" \
      "$([ "$(line_count "$U2604_PS_CPUSET_TOPAPP")" -eq 17 ] && [ "$(line_count "$U2604_PS_CPUCTL_TOPAPP")" -eq 17 ] && echo 1 || echo 0)"
check "T: explicit allowlist keeps gnome-shell as sole renice/Mali process" \
      "$([ "$(line_count "$RENICE_LOG")" -eq 1 ] && [ "$(line_count "$U2604_PS_MALI_PRIO_ADD")" -eq 1 ] && has_line "$U2604_PS_MALI_PRIO_ADD" "200" && echo 1 || echo 0)"
teardown

# U. Dead PID pruning in topapp_refresh_workloads: vanished PIDs are dropped
#    from the tracked set (both when new PIDs appear and on no-op refreshes) and
#    never written to root cgroups on revert.
setup
export U2604_PS_TOPAPP_RESCAN_EVERY=2
make_proc 270 app-one "$T/ctrroot" 1000
make_proc 271 app-two "$T/ctrroot" 1000
make_proc 272 app-three "$T/ctrroot" 1000
start_watch || bad "U: watcher never started"
for _p in 270 271 272; do
    check "U: auto app pid $_p promoted before pruning" \
          "$(has_line "$U2604_PS_CPUSET_TOPAPP" "$_p" && has_line "$U2604_PS_CPUCTL_TOPAPP" "$_p" && echo 1 || echo 0)"
done
rm -rf "$T/proc/271"
make_proc 273 app-four "$T/ctrroot" 1000
advance 2 || bad "U: gate stalled waiting for refresh with new PID"
check "U: refresh promotes new pid 273 alongside pruning dead 271" \
      "$(has_line "$U2604_PS_CPUSET_TOPAPP" "273" && has_line "$U2604_PS_CPUCTL_TOPAPP" "273" && echo 1 || echo 0)"
rm -rf "$T/proc/272"
advance 2 || bad "U: gate stalled waiting for no-op refresh pruning"
printf '100\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "U: gate stalled on background revert"
for _p in 200 201 202 203 270 273; do
    check "U: background returns live tracked pid $_p to root cgroups" \
          "$(has_line "$U2604_PS_CPUSET_ROOT" "$_p" && has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
for _p in 271 272; do
    check "U: dead pruned pid $_p is never written to root cgroups" \
          "$(! has_line "$U2604_PS_CPUSET_ROOT" "$_p" && ! has_line "$U2604_PS_CPUCTL_ROOT" "$_p" && echo 1 || echo 0)"
done
check "U: revert writes exactly 6 live PIDs to root cgroups" \
      "$([ "$(line_count "$U2604_PS_CPUSET_ROOT")" -eq 6 ] && [ "$(line_count "$U2604_PS_CPUCTL_ROOT")" -eq 6 ] && echo 1 || echo 0)"
teardown

printf '\n== T60 perf-trim config verification ==\n'

GS_BLOCK=$(awk '/gs_dropin="\[Service\]/{f=1} f{print} f && /^"$/{exit}' "$PERF_TRIM")
PORTAL_BLOCK=$(awk '/portal_dropin="\[Service\]/{f=1} f{print} f && /^"$/{exit}' "$PERF_TRIM")
SVC_BLOCK=$(awk '/^\[Service\]/{f=1;next} /^\[/{f=0} f{print}' "$TOUCHPAD_SVC")

check "T60: gnome-shell drop-in block extracted" \
      "$([ -n "$GS_BLOCK" ] && echo 1 || echo 0)"
check "T60: gnome-shell MALLOC_TRIM_THRESHOLD_=1048576" \
      "$(block_has "$GS_BLOCK" "Environment=MALLOC_TRIM_THRESHOLD_=1048576" && echo 1 || echo 0)"
check "T60: gnome-shell MESA_SHADER_CACHE_MAX_SIZE=2G restored" \
      "$(block_has "$GS_BLOCK" "Environment=MESA_SHADER_CACHE_MAX_SIZE=2G" && echo 1 || echo 0)"
check "T60: gnome-shell keeps ANLAND_IDLE_KEEPALIVE_MS" \
      "$(block_has "$GS_BLOCK" 'Environment=ANLAND_IDLE_KEEPALIVE_MS=${ANLAND_KEEPALIVE_MS}' && echo 1 || echo 0)"
check "T60: gnome-shell no longer forces MALLOC_MMAP_THRESHOLD_" \
      "$(block_has "$GS_BLOCK" "MALLOC_MMAP_THRESHOLD_" && echo 0 || echo 1)"
check "T60: gnome-shell no longer forces MALLOC_ARENA_MAX" \
      "$(block_has "$GS_BLOCK" "MALLOC_ARENA_MAX" && echo 0 || echo 1)"
check "T60: gnome-shell no longer uses 256M shader cache" \
      "$(block_has "$GS_BLOCK" "MESA_SHADER_CACHE_MAX_SIZE=256M" && echo 0 || echo 1)"
check "T60: portal services keep tight MALLOC_ARENA_MAX=2" \
      "$(block_has "$PORTAL_BLOCK" "Environment=MALLOC_ARENA_MAX=2" && echo 1 || echo 0)"
check "T60: portal services keep tight MALLOC_TRIM_THRESHOLD_=131072" \
      "$(block_has "$PORTAL_BLOCK" "Environment=MALLOC_TRIM_THRESHOLD_=131072" && echo 1 || echo 0)"
check "T60: portal services keep tight MALLOC_MMAP_THRESHOLD_=131072" \
      "$(block_has "$PORTAL_BLOCK" "Environment=MALLOC_MMAP_THRESHOLD_=131072" && echo 1 || echo 0)"
check "T57: touchpad bridge service sets Nice=-10" \
      "$(printf '%s\n' "$SVC_BLOCK" | grep -Fxq 'Nice=-10' && echo 1 || echo 0)"
check "T57: touchpad bridge ExecStart preserved" \
      "$(printf '%s\n' "$SVC_BLOCK" | grep -Fxq 'ExecStart=/usr/local/bin/u2604-touchpad-bridge' && echo 1 || echo 0)"

printf '\n== HyperOS floating-window fps-lock visibility & grace verification ==\n'

# V. anland_visible() keeps fps-lock held for oom_score_adj=102 (HyperOS
#    floating window) and 200 (perceptible overlay), unlocks after
#    FPS_UNLOCK_GRACE seconds on oom_score_adj=700 (Home/background), and
#    unlocks immediately (0 s grace) on screen-off or disable sentinel.
setup
export U2604_PS_FPS_UNLOCK_GRACE=3
export FPS_LOG=$T/fps-lock.log
: > "$FPS_LOG"
cat > "$T/persist/u2604-fps-lock.sh" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$FPS_LOG"
exit 0
EOF
chmod 755 "$T/persist/u2604-fps-lock.sh"
start_watch || bad "V: watcher never started"
check "V: foreground locks 120 Hz" \
      "$([ "$(line_count "$FPS_LOG")" -eq 1 ] && [ "$(tail -n 1 "$FPS_LOG")" = "lock 120" ] && echo 1 || echo 0)"
# HyperOS floating window (oom=102): top-app sched reverts, fps-lock stays on!
printf '102\n' > "$T/proc/400/oom_score_adj"
advance 5 || bad "V: gate stalled with oom=102"
check "V: oom=102 keeps fps-lock held (no unlock)" \
      "$(! has_line "$FPS_LOG" "unlock" && [ "$(line_count "$FPS_LOG")" -eq 1 ] && echo 1 || echo 0)"
# Boundary oom=200: still visible, still locked.
printf '200\n' > "$T/proc/400/oom_score_adj"
advance 4 || bad "V: gate stalled with oom=200"
check "V: oom=200 keeps fps-lock held (no unlock)" \
      "$(! has_line "$FPS_LOG" "unlock" && [ "$(line_count "$FPS_LOG")" -eq 1 ] && echo 1 || echo 0)"
# True background (oom=700): grace period holds for < 3 s, unlocks at >= 3 s.
printf '700\n' > "$T/proc/400/oom_score_adj"
advance 2 || bad "V: gate stalled during grace ticks"
check "V: oom=700 within grace (<3s) keeps fps-lock held" \
      "$(! has_line "$FPS_LOG" "unlock" && echo 1 || echo 0)"
advance 2 || bad "V: gate stalled past grace threshold"
check "V: oom=700 past grace (>=3s) unlocks fps-lock" \
      "$([ "$(tail -n 1 "$FPS_LOG")" = "unlock" ] && [ "$(line_count "$FPS_LOG")" -eq 2 ] && echo 1 || echo 0)"
# Re-enter foreground -> re-locks; screen-off -> unlocks IMMEDIATELY (0 s grace).
printf '0\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "V: gate stalled on re-foreground"
check "V: re-foreground re-locks 120 Hz" \
      "$([ "$(tail -n 1 "$FPS_LOG")" = "lock 120" ] && [ "$(line_count "$FPS_LOG")" -eq 3 ] && echo 1 || echo 0)"
printf '0\n' > "$T/backlight"
advance 1 || bad "V: gate stalled on screen-off"
check "V: screen-off unlocks immediately (0s grace)" \
      "$([ "$(tail -n 1 "$FPS_LOG")" = "unlock" ] && [ "$(line_count "$FPS_LOG")" -eq 4 ] && echo 1 || echo 0)"
# Disable sentinel while in oom=102 unlocks immediately (0 s grace).
printf '255\n' > "$T/backlight"
advance 1 || bad "V: gate stalled on wake"
printf '102\n' > "$T/proc/400/oom_score_adj"
advance 1 || bad "V: gate stalled on oom=102"
: > "$T/persist/no-fps-lock"
advance 1 || bad "V: gate stalled on no-fps-lock sentinel"
check "V: no-fps-lock sentinel unlocks immediately even at oom=102" \
      "$([ "$(tail -n 1 "$FPS_LOG")" = "unlock" ] && [ "$(line_count "$FPS_LOG")" -eq 6 ] && echo 1 || echo 0)"
teardown

printf '\nt57-t60: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -ne 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

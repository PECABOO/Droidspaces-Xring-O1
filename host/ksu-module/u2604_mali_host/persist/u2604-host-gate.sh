#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604-host-gate.sh -- container-lifecycle gate for the host daemons.
#
# While ubuntu2604 is NOT running there is no reason for the keyboard,
# touchpad, brightness, powersave, GPU-boost, display-socket, video-decode or VPN-sync
# daemons to be resident: they only waste CPU, battery and /proc read
# traffic.  This single lightweight gate replaces them at boot:
#
#   * ubuntu2604 stopped -> stop every desktop host daemon (exact pidfile +
#     cmdline verification only) and idle with a zero-fork builtin check
#     every 3 s;
#   * ubuntu2604 started -> start the desktop daemon set again in order,
#     reusing each supervisor's own idempotent pidfile guard, so all sockets
#     exist before the container's systemd/GNOME finishes coming up;
#   * u2604-vpn-sync.sh follows ANY running Droidspaces container (ubuntu2604,
#     test, ...): it starts when any <name>.pid is alive (or a container mount
#     exists) and stops, with pref 6098 cleanup, after the last container has
#     been confirmed down for 2 ticks.
#
# A `/data/adb/u2604-mali-host/always-on` sentinel makes service.sh fall back
# to the legacy always-on mode instead of starting this gate.
#
# Exact-PID signalling only.  No pkill, no killall, no reboot instruction.

# shellcheck shell=sh

PERSIST=${U2604_GATE_PERSIST:-/data/adb/u2604-mali-host}
SOCK_DIR=${U2604_GATE_SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
RUN_DIR=${U2604_GATE_RUN_DIR:-$PERSIST/run}
DS_PID_FILE=${U2604_GATE_DS_PIDFILE:-/data/local/Droidspaces/Pids/ubuntu2604.pid}
DS_MOUNT=${U2604_GATE_DS_MOUNT:-/mnt/Droidspaces/ubuntu2604/proc/1}
DS_PIDS_DIR=${U2604_GATE_DS_PIDS_DIR:-${DS_PID_FILE%/*}}
DS_MNT_DIR=${U2604_GATE_DS_MNT_DIR:-/mnt/Droidspaces}
# When only U2604_GATE_DS_MOUNT is overridden (offline tests), keep the
# container-mount fallback inside the sandbox instead of scanning the host's
# real /mnt/Droidspaces.
if [ -n "${U2604_GATE_DS_MOUNT:-}" ] && [ -z "${U2604_GATE_DS_MNT_DIR:-}" ]; then
    DS_MNT_DIR=${DS_MOUNT%/ubuntu2604/proc/1}
fi
GATE_POLL=${U2604_GATE_POLL:-3}

# T61: container-scoped memory compaction stall mitigation.  Paths are
# env-overridable so the whole path can be tested against temp files.
MM_TUNE=${U2604_MM_TUNE:-1}
MM_STATE=$RUN_DIR/mm-orig.state
MM_SWAPPINESS=${U2604_MM_SWAPPINESS:-60}
case "$MM_SWAPPINESS" in
    ''|*[!0-9]*) MM_SWAPPINESS=60 ;;
esac
# T17: container memory soft guardrail.  Droidspaces writes memory.max from
# container.config's numeric memory_limit (raw bytes; suffixes like 8G are
# rejected by its config parser) and never touches memory.high.  The gate
# applies a soft high boundary (default 6 GiB = 6442450944) once the
# container cgroup exists, so page reclaim kicks in before the hard cap.
# Non-fatal: missing/unwritable nodes are skipped.  Opt out with the
# $PERSIST/no-memcg-high sentinel or U2604_MEMCG_HIGH=0.
MEMCG_DIR=${U2604_MEMCG_DIR:-/sys/fs/cgroup/droidspaces/ubuntu2604}
MEMCG_HIGH=${U2604_MEMCG_HIGH:-6442450944}
THP_ENABLED_PATH=${THP_ENABLED_PATH:-/sys/kernel/mm/transparent_hugepage/enabled}
VM_SWAPPINESS_PATH=${VM_SWAPPINESS_PATH:-/proc/sys/vm/swappiness}
VM_COMPACT_PATH=${VM_COMPACT_PATH:-/proc/sys/vm/compaction_proactiveness}
if [ -n "${VM_SWAPPINESS_PATH:-}" ] && [ "$VM_SWAPPINESS_PATH" != "/proc/sys/vm/swappiness" ]; then
    VM_PAGE_CLUSTER_PATH=${VM_PAGE_CLUSTER_PATH:-${VM_SWAPPINESS_PATH%/*}/page-cluster}
    VM_STAT_INTERVAL_PATH=${VM_STAT_INTERVAL_PATH:-${VM_SWAPPINESS_PATH%/*}/stat_interval}
else
    VM_PAGE_CLUSTER_PATH=${VM_PAGE_CLUSTER_PATH:-/proc/sys/vm/page-cluster}
    VM_STAT_INTERVAL_PATH=${VM_STAT_INTERVAL_PATH:-/proc/sys/vm/stat_interval}
fi

PIDFILE=$PERSIST/u2604-host-gate.pid
LOG=$RUN_DIR/host-gate.log
GATE_FIFO=$RUN_DIR/host-gate.tick
LOG_MAX=262144
SELF=u2604-host-gate.sh

mkdir -p "$PERSIST" "$SOCK_DIR" "$RUN_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null
chmod 1777 "$SOCK_DIR" 2>/dev/null

# The idle sleep must not fork: on Android a toybox `sleep` exec reads the
# 254 KB dynamic-linker config on every fork, which is accounted to this
# process and shows up as ~85 KB/s of rchar in state A.  mksh's builtin
# `read -t` on an idle FIFO blocks in the kernel with zero forks; shells
# without that extension fall back to /bin/sleep.
GATE_READ_T=0
[ -p "$GATE_FIFO" ] || {
    rm -f "$GATE_FIFO" 2>/dev/null
    mkfifo "$GATE_FIFO" 2>/dev/null
}
if [ -p "$GATE_FIFO" ] && exec 9<>"$GATE_FIFO" 2>/dev/null; then
    # shellcheck disable=SC3045  # mksh extension, feature-detected below
    read -t 0 _gate_probe <&9 2>/dev/null
    [ "$?" -ne 2 ] && GATE_READ_T=1
fi

gate_sleep() {
    if [ "$GATE_READ_T" = "1" ]; then
        # shellcheck disable=SC3045,SC2162  # mksh builtin timeout; zero forks
        read -t "$GATE_POLL" _gate_tick <&9 2>/dev/null || true
    else
        sleep "$GATE_POLL"
    fi
}

log() {
    if [ -f "$LOG" ]; then
        _l_sz=$(stat -c %s "$LOG" 2>/dev/null)
        case "$_l_sz" in
            ''|*[!0-9]*) ;;
            *) [ "$_l_sz" -gt "$LOG_MAX" ] && : > "$LOG" ;;
        esac
    fi
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
}

# container_up: pure shell builtins (read + test -d), zero forks.  The exact
# ubuntu2604.pid is authoritative; the random-suffix *.pid.XXXXXX leftovers in
# the Pids directory are never matched.  The mountpoint is a fallback.
container_up() {
    _cu_pid=""
    [ -r "$DS_PID_FILE" ] && read -r _cu_pid < "$DS_PID_FILE" 2>/dev/null
    if [ -n "$_cu_pid" ] && [ -d "/proc/$_cu_pid" ]; then
        return 0
    fi
    [ -d "$DS_MOUNT" ]
}

# any_container_up: pure shell builtins (glob + read + test -d), zero forks.
# True when ubuntu2604 is up, OR any exact <name>.pid under $DS_PIDS_DIR
# records a live PID, OR a container mount exposes /proc/1 under $DS_MNT_DIR.
# The random-suffix *.pid.XXXXXX leftovers in the Pids directory never match
# the *.pid glob.
any_container_up() {
    container_up && return 0
    for _ac_pf in "$DS_PIDS_DIR"/*.pid; do
        [ -f "$_ac_pf" ] || continue
        _ac_pid=""
        read -r _ac_pid < "$_ac_pf" 2>/dev/null
        case "$_ac_pid" in
            ''|*[!0-9]*) continue ;;
        esac
        [ -d "/proc/$_ac_pid" ] && return 0
    done
    for _ac_mnt in "$DS_MNT_DIR"/*/proc/1; do
        [ -d "$_ac_mnt" ] && return 0
    done
    return 1
}

# stop_pidfile <cmdline-substring> <pidfile-basename>
# Only signals the exact PID recorded in the pidfile, and only after
# /proc/<pid>/cmdline still contains the expected script/binary name.
stop_pidfile() {
    _sp_pat=$1
    _sp_pf=$PERSIST/$2
    _sp_pid=$(cat "$_sp_pf" 2>/dev/null)
    case "$_sp_pid" in
        ''|*[!0-9]*) return 0 ;;
    esac
    if [ ! -d "/proc/$_sp_pid" ]; then
        rm -f "$_sp_pf" 2>/dev/null
        return 0
    fi
    _sp_cmd=$(tr '\0' ' ' < "/proc/$_sp_pid/cmdline" 2>/dev/null)
    case "$_sp_cmd" in
        *"$_sp_pat"*) ;;
        *) return 0 ;;
    esac
    kill -TERM "$_sp_pid" 2>/dev/null
    _sp_n=0
    while [ -d "/proc/$_sp_pid" ] && [ "$_sp_n" -lt 60 ]; do
        sleep 0.1
        _sp_n=$((_sp_n + 1))
    done
    if [ -d "/proc/$_sp_pid" ]; then
        kill -KILL "$_sp_pid" 2>/dev/null
    fi
    rm -f "$_sp_pf" 2>/dev/null
}

# Remove unix socket files left behind by daemons that were stopped or killed
# abruptly (supervisor SIGKILL after timeout, container crash). A stale inode
# can otherwise be raced by a freshly spawned daemon / container bridge right
# after a stop -> start, which is exactly the path where a direct restart
# (daemons kept alive) behaves differently. Only files that are sockets are
# touched, and never while the owning daemon is still alive (so a re-entrant
# --start-all cannot unlink a live listener).
socket_owner_alive() {
    _so_cs=$1
    _so_pat=""
    _so_pf=""
    case "$_so_cs" in
        touchpad.sock|touchpad-ctl.sock)
            _so_pat=u2604-touchpad-grabd; _so_pf=touchpad.pid ;;
        kbd.sock|kbd-ctl.sock)
            _so_pat=u2604-kbd-grabd; _so_pf=kbd.pid ;;
        brightness.sock)
            _so_pat=u2604-brightnessd; _so_pf=brightness.pid ;;
        mali.sock)
            _so_pat=u2604-mali-bridge; _so_pf=server.pid ;;
        vdec.sock)
            _so_pat=u2604-vdecd; _so_pf=vdec.pid ;;
        venc.sock)
            _so_pat=u2604-vencd; _so_pf=venc.pid ;;
    esac
    if [ -n "$_so_pat" ]; then
        _so_pid=$(cat "$PERSIST/$_so_pf" 2>/dev/null)
        case "$_so_pid" in
            ''|*[!0-9]*) ;;
            *)
                if [ -d "/proc/$_so_pid" ] && \
                   grep -q "$_so_pat" "/proc/$_so_pid/cmdline" 2>/dev/null; then
                    return 0
                fi
                ;;
        esac
    fi
    # Belt-and-braces: a socket currently in LISTEN state in /proc/net/unix
    # belongs to a live process even if its pidfile is missing/mismatched.
    if [ -r /proc/net/unix ] && \
       awk -v p="$SOCK_DIR/$_so_cs" \
           '$NF == p && $(NF - 2) == "01" { f = 1 } END { exit f ? 0 : 1 }' \
           /proc/net/unix 2>/dev/null; then
        return 0
    fi
    return 1
}

clean_stale_sockets() {
    for _cs in touchpad.sock touchpad-ctl.sock kbd.sock kbd-ctl.sock \
               brightness.sock mali.sock kbd-caps.sock vdec.sock venc.sock; do
        if [ -S "$SOCK_DIR/$_cs" ]; then
            socket_owner_alive "$_cs" && continue
            rm -f "$SOCK_DIR/$_cs" 2>/dev/null
        fi
    done
}

# ---------------------------------------------------------------------------
# T61 - container-scoped memory compaction stall mitigation
# ---------------------------------------------------------------------------
# While the container is up we ask THP for madvise-only, keep swappiness at
# 60 and disable proactive compaction (0): the host stays responsive to
# touch/keyboard input during heavy container page-cache reclaim.  The exact
# pre-gate values are saved once (restarts must never clobber the originals)
# and restored when the container stops.

# Read the active [token] out of transparent_hugepage/enabled into _mm_val.
mm_tune_read_thp() {
    _mm_val=""
    [ -r "$1" ] || return 1
    # Use cat, not `read`: Android mksh's `read` truncates procfs/sysfs files
    # that report st_size 0 (it returns only the first byte and status 1).
    _mm_line=$(cat "$1" 2>/dev/null) || return 1
    _mm_val=$(printf '%s\n' "$_mm_line" | sed -n 's/.*\[\([^]]*\)\].*/\1/p')
    [ -n "$_mm_val" ] || return 1
    return 0
}

# Read a plain non-negative integer sysctl into _mm_val.
mm_tune_read_int() {
    _mm_val=""
    [ -r "$1" ] || return 1
    # Same mksh procfs caveat as mm_tune_read_thp: `read` would see only the
    # first digit (e.g. "125" -> "1"), silently corrupting the saved original.
    _mm_val=$(cat "$1" 2>/dev/null) || return 1
    [ -n "$_mm_val" ] || return 1
    case "$_mm_val" in
        *[!0-9]*) _mm_val=""; return 1 ;;
    esac
    return 0
}

# Save the original active values once.  The file is published with a rename
# so a half-written state can never be mistaken for the real originals.
mm_tune_save() {
    if [ -e "$MM_STATE" ]; then
        return 0
    fi
    _mms_tmp=$RUN_DIR/.mm-orig.state.$$
    _mms_wrote=0
    # printf, not `: >`: a redirection failure on the special builtin `:`
    # aborts BusyBox sh, while printf is a normal builtin and is non-fatal.
    { printf '' > "$_mms_tmp"; } 2>/dev/null || return 0
    if mm_tune_read_thp "$THP_ENABLED_PATH"; then
        printf 'thp=%s\n' "$_mm_val" >> "$_mms_tmp" 2>/dev/null
        _mms_wrote=1
    fi
    if mm_tune_read_int "$VM_SWAPPINESS_PATH"; then
        printf 'swappiness=%s\n' "$_mm_val" >> "$_mms_tmp" 2>/dev/null
        _mms_wrote=1
    fi
    if mm_tune_read_int "$VM_COMPACT_PATH"; then
        printf 'compaction_proactiveness=%s\n' "$_mm_val" >> "$_mms_tmp" 2>/dev/null
        _mms_wrote=1
    fi
    if mm_tune_read_int "$VM_PAGE_CLUSTER_PATH"; then
        printf 'page_cluster=%s\n' "$_mm_val" >> "$_mms_tmp" 2>/dev/null
        _mms_wrote=1
    fi
    if mm_tune_read_int "$VM_STAT_INTERVAL_PATH"; then
        printf 'stat_interval=%s\n' "$_mm_val" >> "$_mms_tmp" 2>/dev/null
        _mms_wrote=1
    fi
    if [ "$_mms_wrote" = "1" ] && [ ! -e "$MM_STATE" ]; then
        chmod 0600 "$_mms_tmp" 2>/dev/null || true
        mv -f "$_mms_tmp" "$MM_STATE" 2>/dev/null || rm -f "$_mms_tmp" 2>/dev/null
    else
        rm -f "$_mms_tmp" 2>/dev/null
    fi
}

# Write the tuned values.  Missing or unwritable nodes are silently skipped.
mm_tune_apply() {
    if [ -e "$THP_ENABLED_PATH" ]; then
        { printf '%s\n' madvise > "$THP_ENABLED_PATH"; } 2>/dev/null || true
    fi
    if [ -e "$VM_SWAPPINESS_PATH" ]; then
        { printf '%s\n' "$MM_SWAPPINESS" > "$VM_SWAPPINESS_PATH"; } 2>/dev/null || true
    fi
    if [ -e "$VM_COMPACT_PATH" ]; then
        { printf '%s\n' 0 > "$VM_COMPACT_PATH"; } 2>/dev/null || true
    fi
    if [ -e "$VM_PAGE_CLUSTER_PATH" ]; then
        { printf '%s\n' 0 > "$VM_PAGE_CLUSTER_PATH"; } 2>/dev/null || true
    fi
    if [ -e "$VM_STAT_INTERVAL_PATH" ]; then
        { printf '%s\n' 10 > "$VM_STAT_INTERVAL_PATH"; } 2>/dev/null || true
    fi
}

# Restore the exact saved values and drop the state file.
mm_tune_restore() {
    if [ ! -f "$MM_STATE" ]; then
        return 0
    fi
    while IFS='=' read -r _mmk _mmv; do
        [ -n "$_mmv" ] || continue
        case "$_mmk" in
            thp)
                if [ -e "$THP_ENABLED_PATH" ]; then
                    { printf '%s\n' "$_mmv" > "$THP_ENABLED_PATH"; } 2>/dev/null || true
                fi
                ;;
            swappiness)
                if [ -e "$VM_SWAPPINESS_PATH" ]; then
                    { printf '%s\n' "$_mmv" > "$VM_SWAPPINESS_PATH"; } 2>/dev/null || true
                fi
                ;;
            compaction_proactiveness)
                if [ -e "$VM_COMPACT_PATH" ]; then
                    { printf '%s\n' "$_mmv" > "$VM_COMPACT_PATH"; } 2>/dev/null || true
                fi
                ;;
            page_cluster)
                if [ -e "$VM_PAGE_CLUSTER_PATH" ]; then
                    { printf '%s\n' "$_mmv" > "$VM_PAGE_CLUSTER_PATH"; } 2>/dev/null || true
                fi
                ;;
            stat_interval)
                if [ -e "$VM_STAT_INTERVAL_PATH" ]; then
                    { printf '%s\n' "$_mmv" > "$VM_STAT_INTERVAL_PATH"; } 2>/dev/null || true
                fi
                ;;
        esac
    done < "$MM_STATE"
    rm -f "$MM_STATE" 2>/dev/null
}

mm_tune_start() {
    if [ "$MM_TUNE" = "0" ] || [ -e "$PERSIST/no-mm-tune" ]; then
        return 0
    fi
    mm_tune_save
    mm_tune_apply
}

# T17: apply the memory.high soft limit to the live container cgroup.
memcg_high_apply() {
    if [ -e "$PERSIST/no-memcg-high" ]; then
        return 0
    fi
    case "$MEMCG_HIGH" in
        ''|0|*[!0-9]*) return 0 ;;
    esac
    [ -d "$MEMCG_DIR" ] || return 0
    _mh_max=$(cat "$MEMCG_DIR/memory.max" 2>/dev/null) || return 0
    case "$_mh_max" in
        ''|max|*[!0-9]*) return 0 ;;
    esac
    [ "$MEMCG_HIGH" -lt "$_mh_max" ] 2>/dev/null || return 0
    _mh_cur=$(cat "$MEMCG_DIR/memory.high" 2>/dev/null)
    [ "$_mh_cur" = "$MEMCG_HIGH" ] && return 0
    { printf '%s\n' "$MEMCG_HIGH" > "$MEMCG_DIR/memory.high"; } 2>/dev/null || true
}

# T83: container-scoped loop queue (read_ahead_kb) + lazytime tuning.
# Fail-safe and non-blocking; opt out with $PERSIST/no-loop-tune.
loop_tune_start() {
    if [ -e "$PERSIST/no-loop-tune" ] || [ ! -x "$PERSIST/u2604-loop-tune.sh" ]; then
        return 0
    fi
    U2604_LOOP_PERSIST="$PERSIST" \
        sh "$PERSIST/u2604-loop-tune.sh" --apply ubuntu2604 >/dev/null 2>&1 || true
}

loop_tune_stop() {
    if [ ! -x "$PERSIST/u2604-loop-tune.sh" ]; then
        return 0
    fi
    U2604_LOOP_PERSIST="$PERSIST" \
        sh "$PERSIST/u2604-loop-tune.sh" --revert ubuntu2604 >/dev/null 2>&1 || true
}

stop_desktop_daemons() {
    # The gpufreq chain is guarded by a STOPMARK: create it first so the
    # watchdog cannot resurrect the supervisor while we stop it.
    : > "$PERSIST/gpufreq-boost.stopping" 2>/dev/null
    stop_pidfile "u2604-frametime" u2604-frametime.pid
    rm -f "$PERSIST/frametime.sock" 2>/dev/null
    stop_pidfile "gpufreq-boost-watchdog.sh" gpufreq-boost-wd.pid
    stop_pidfile "gpufreq-boost-supervisor.sh" gpufreq-boost-sup.pid
    stop_pidfile "gpufreq-boost-supervisor.sh" gpufreq-boost.lock/pid
    stop_pidfile "u2604-gpufreq-boostd" gpufreq-boost.pid
    # The gpufreq chain is gone now; drop the STOPMARK so no 0-byte sentinel
    # is left in PERSIST while the container is stopped.
    rm -f "$PERSIST/gpufreq-boost.stopping" 2>/dev/null
    stop_pidfile "u2604-schedd" u2604-schedd.pid
    stop_pidfile "u2604-powersave-watch.sh" u2604-powersave-watch.pid
    sh "$PERSIST/u2604-sched-tune.sh" --restore >/dev/null 2>&1 || true
    stop_pidfile "kbd-grab-supervisor.sh" kbd-sup.pid
    stop_pidfile "u2604-kbd-grabd" kbd.pid
    stop_pidfile "touchpad-grab-supervisor.sh" touchpad-sup.pid
    stop_pidfile "u2604-touchpad-grabd" touchpad.pid
    stop_pidfile "brightness-supervisor.sh" brightness-sup.pid
    stop_pidfile "u2604-brightnessd" brightness.pid
    stop_pidfile "anland-sock-watch.sh" anland-sock-watch.pid
    stop_pidfile "u2604-mali-host/supervisor.sh" sup.pid
    stop_pidfile "u2604-mali-bridge" server.pid
    stop_pidfile "u2604-vdecd" vdec.pid
    stop_pidfile "u2604-vencd" venc.pid
    rmdir "$PERSIST/gpufreq-boost.lock" 2>/dev/null || true
    rmdir "$PERSIST/gpufreq-boost-watchdog.lock" 2>/dev/null || true
    clean_stale_sockets
    loop_tune_stop
    mm_tune_restore
}

# VPN -> Droidspaces NAT sync daemon: exact pidfile stop first, then always run
# --cleanup so a stopped container never leaves pref 6098 policy-routing state
# behind.  The no-vpn-sync sentinel is honored by start_vpn_sync(); cleanup
# still runs so opting out also removes stale rules.
stop_vpn_sync() {
    stop_pidfile "u2604-vpn-sync.sh" u2604-vpn-sync.pid
    if [ -x "$PERSIST/u2604-vpn-sync.sh" ]; then
        sh "$PERSIST/u2604-vpn-sync.sh" --cleanup >/dev/null 2>&1 || true
    fi
}

stop_all() {
    stop_desktop_daemons
    stop_vpn_sync
}

start_guarded() {
    # start_guarded <cmdline-substring> <script> <pidfile>
    _sg_pat=$1
    _sg_script=$2
    _sg_pf=$PERSIST/$3
    _sg_pid=$(cat "$_sg_pf" 2>/dev/null)
    case "$_sg_pid" in
        ''|*[!0-9]*) _sg_pid="" ;;
    esac
    if [ -n "$_sg_pid" ] && [ -d "/proc/$_sg_pid" ] \
       && grep -q "$_sg_pat" "/proc/$_sg_pid/cmdline" 2>/dev/null; then
        return 0
    fi
    setsid "$PERSIST/$_sg_script" </dev/null >/dev/null 2>&1 &
}

start_desktop_daemons() {
    mkdir -p "$SOCK_DIR" "$RUN_DIR" 2>/dev/null
    chmod 0700 "$RUN_DIR" 2>/dev/null
    chmod 1777 "$SOCK_DIR" 2>/dev/null
    # Never leave a stale socket inode from a dead daemon; live listeners are
    # preserved by clean_stale_sockets() so re-running --start-all is safe.
    clean_stale_sockets
    mm_tune_start
    memcg_high_apply
    loop_tune_start

    [ -x "$PERSIST/anland-sock-watch.sh" ] && \
        start_guarded "anland-sock-watch.sh" "anland-sock-watch.sh" \
                      "anland-sock-watch.pid"
    [ -x "$PERSIST/brightness-supervisor.sh" ] && \
        start_guarded "brightness-supervisor.sh" "brightness-supervisor.sh" \
                      "brightness-sup.pid"
    [ -x "$PERSIST/touchpad-grab-supervisor.sh" ] && \
        [ -x "$PERSIST/u2604-touchpad-grabd" ] && \
        start_guarded "touchpad-grab-supervisor.sh" \
                      "touchpad-grab-supervisor.sh" "touchpad-sup.pid"
    [ -x "$PERSIST/kbd-grab-supervisor.sh" ] && \
        [ -x "$PERSIST/u2604-kbd-grabd" ] && \
        start_guarded "kbd-grab-supervisor.sh" "kbd-grab-supervisor.sh" \
                      "kbd-sup.pid"
    [ -x "$PERSIST/u2604-powersave-watch.sh" ] && \
        start_guarded "u2604-powersave-watch.sh" \
                      "u2604-powersave-watch.sh" \
                      "u2604-powersave-watch.pid"
    if [ -x "$PERSIST/u2604-vdecd" ] && \
       [ ! -e "$PERSIST/no-vdec" ]; then
        _vd_pid=$(cat "$PERSIST/vdec.pid" 2>/dev/null)
        case "$_vd_pid" in
            ''|*[!0-9]*) _vd_pid="" ;;
        esac
        if [ -z "$_vd_pid" ] || [ ! -d "/proc/$_vd_pid" ] || \
           ! grep -q "u2604-vdecd" "/proc/$_vd_pid/cmdline" 2>/dev/null; then
            setsid "$PERSIST/u2604-vdecd" \
                --socket "$SOCK_DIR/vdec.sock" \
                --pidfile "$PERSIST/vdec.pid" \
                --allow-uid 0,1000 \
                </dev/null >/dev/null 2>&1 &
        fi
    fi
    if [ -x "$PERSIST/u2604-vencd" ] && \
       [ ! -e "$PERSIST/no-venc" ]; then
        _ve_pid=$(cat "$PERSIST/venc.pid" 2>/dev/null)
        case "$_ve_pid" in
            ''|*[!0-9]*) _ve_pid="" ;;
        esac
        if [ -z "$_ve_pid" ] || [ ! -d "/proc/$_ve_pid" ] || \
           ! grep -q "u2604-vencd" "/proc/$_ve_pid/cmdline" 2>/dev/null; then
            setsid "$PERSIST/u2604-vencd" \
                --socket "$SOCK_DIR/venc.sock" \
                --pidfile "$PERSIST/venc.pid" \
                --allow-uid 0,1000 \
                </dev/null >/dev/null 2>&1 &
        fi
    fi

    # Belt-and-braces: a stale STOPMARK from an interrupted stop must never
    # prevent the watchdog/supervisor we are about to launch from working.
    rm -f "$PERSIST/gpufreq-boost.stopping" 2>/dev/null
    if [ -x "$PERSIST/gpufreq-boost-watchdog.sh" ]; then
        _gw=$(cat "$PERSIST/gpufreq-boost-wd.pid" 2>/dev/null)
        if [ -z "$_gw" ] || \
           ! grep -q "gpufreq-boost-watchdog.sh" \
                "/proc/$_gw/cmdline" 2>/dev/null; then
            setsid "$PERSIST/gpufreq-boost-watchdog.sh" \
                </dev/null >/dev/null 2>&1 &
        fi
    elif [ -x "$PERSIST/gpufreq-boost-supervisor.sh" ]; then
        _glock=$(cat "$PERSIST/gpufreq-boost.lock/pid" 2>/dev/null)
        _gsup=$(cat "$PERSIST/gpufreq-boost-sup.pid" 2>/dev/null)
        _g_live=0
        if [ -n "$_glock" ] && \
           grep -q "gpufreq-boost-supervisor.sh" \
                "/proc/$_glock/cmdline" 2>/dev/null; then
            _g_live=1
        elif [ -n "$_gsup" ] && \
             grep -q "gpufreq-boost-supervisor.sh" \
                  "/proc/$_gsup/cmdline" 2>/dev/null; then
            _g_live=1
        fi
        if [ "$_g_live" = "0" ]; then
            setsid "$PERSIST/gpufreq-boost-supervisor.sh" \
                </dev/null >/dev/null 2>&1 &
        fi
    fi

    if [ -x "$PERSIST/u2604-schedd" ] && \
       [ ! -e "$PERSIST/no-schedd" ]; then
        _sd_pid=$(cat "$PERSIST/u2604-schedd.pid" 2>/dev/null)
        case "$_sd_pid" in
            ''|*[!0-9]*) _sd_pid="" ;;
        esac
        if [ -z "$_sd_pid" ] || [ ! -d "/proc/$_sd_pid" ] || \
           ! grep -q "u2604-schedd" "/proc/$_sd_pid/cmdline" 2>/dev/null; then
            setsid "$PERSIST/u2604-schedd" \
                --interval-ms 1000 \
                --status-file "$SOCK_DIR/schedd.status" \
                </dev/null >/dev/null 2>&1 &
            echo "$!" > "$PERSIST/u2604-schedd.pid" 2>/dev/null
        fi
    fi

    if [ -x "$PERSIST/u2604-frametime" ] && \
       [ ! -e "$PERSIST/no-frametime" ] && \
       [ ! -e "$PERSIST/frametime.disable" ]; then
        _ft_pid=$(cat "$PERSIST/u2604-frametime.pid" 2>/dev/null)
        case "$_ft_pid" in
            ''|*[!0-9]*) _ft_pid="" ;;
        esac
        if [ -z "$_ft_pid" ] || [ ! -d "/proc/$_ft_pid" ] || \
           ! grep -q "u2604-frametime" "/proc/$_ft_pid/cmdline" 2>/dev/null; then
            setsid "$PERSIST/u2604-frametime" \
                --package com.anland.consumer \
                --telemetry-sock "$PERSIST/frametime.sock" \
                --telemetry-window 6 \
                --target-fps 120 \
                --daemon </dev/null >/dev/null 2>&1 &
            echo "$!" > "$PERSIST/u2604-frametime.pid" 2>/dev/null
        fi
    fi

    if [ -x "$PERSIST/supervisor.sh" ] && \
       [ -x "$PERSIST/u2604-mali-bridge" ]; then
        start_guarded "u2604-mali-host/supervisor.sh" "supervisor.sh" \
                      "sup.pid"
    fi
}

# Event-driven VPN routing sync: follows ANY running Droidspaces container
# (ubuntu2604, test, ...), not just ubuntu2604.  Opt out with the no-vpn-sync
# sentinel; when no container is running the gate stops it (0 processes).
start_vpn_sync() {
    if [ -x "$PERSIST/u2604-vpn-sync.sh" ] && \
       [ ! -e "$PERSIST/no-vpn-sync" ]; then
        start_guarded "u2604-vpn-sync.sh" "u2604-vpn-sync.sh" \
                      "u2604-vpn-sync.pid"
    fi
}

start_all() {
    start_desktop_daemons
    start_vpn_sync
}

# Best-effort early ftun.ko guard for locked-BL temporary-root setups where
# post-fs-data.sh did not run at boot. Always fail-closed (refuses if any
# dynamic net_namespace was ever created or any container is active).
run_ftun_guard() {
    [ -x "$PERSIST/u2604-ftun-guard.sh" ] || return 0
    sh "$PERSIST/u2604-ftun-guard.sh" --unload >/dev/null 2>&1 || true
}

case "${1:-}" in
    --stop-all)
        stop_all
        exit 0
        ;;
    --start-all)
        start_all
        exit 0
        ;;
esac

# --- single instance -------------------------------------------------------
_old=$(cat "$PIDFILE" 2>/dev/null)
if [ -n "$_old" ] && [ "$_old" != "$$" ] && \
   grep -q "$SELF" "/proc/$_old/cmdline" 2>/dev/null; then
    exit 0
fi
echo $$ > "$PIDFILE" 2>/dev/null

STOP=0
cleanup() {
    trap '' TERM INT
    STOP=1
    stop_all
    [ "$(cat "$PIDFILE" 2>/dev/null)" = "$$" ] && rm -f "$PIDFILE" 2>/dev/null
    log "gate stop (requested)"
    exit 0
}
trap cleanup TERM INT
trap '' HUP QUIT PIPE

_was_up=0
_down_count=0
_cleaned=0
_vpn_was_up=0
_vpn_down_count=0
_vpn_cleaned=0
log "gate started (pid $$, poll ${GATE_POLL}s)"

while [ "$STOP" = "0" ]; do
    # Desktop daemons follow ubuntu2604 only.
    if container_up; then
        _down_count=0
        if [ "$_was_up" = "0" ]; then
            log "container up -> starting host daemons"
            run_ftun_guard
            start_desktop_daemons
            _was_up=1
            _cleaned=1
        fi
    else
        if [ "$_was_up" = "1" ]; then
            _down_count=$((_down_count + 1))
            if [ "$_down_count" -ge 2 ]; then
                log "container stopped (confirmed x$_down_count) -> stopping host daemons"
                stop_desktop_daemons
                _was_up=0
                _down_count=0
            fi
        elif [ "$_cleaned" = "0" ]; then
            # Cold boot / live upgrade with leftover daemons: clean once.
            run_ftun_guard
            stop_desktop_daemons
            _cleaned=1
        fi
    fi

    # VPN sync follows ANY running Droidspaces container (ubuntu2604, test,
    # ...), independent of the desktop daemons above.
    if any_container_up; then
        _vpn_down_count=0
        if [ "$_vpn_was_up" = "0" ]; then
            log "any container up -> starting vpn-sync"
            start_vpn_sync
            _vpn_was_up=1
            _vpn_cleaned=1
        fi
    else
        if [ "$_vpn_was_up" = "1" ]; then
            _vpn_down_count=$((_vpn_down_count + 1))
            if [ "$_vpn_down_count" -ge 2 ]; then
                log "no container running (confirmed x$_vpn_down_count) -> stopping vpn-sync"
                stop_vpn_sync
                _vpn_was_up=0
                _vpn_down_count=0
            fi
        elif [ "$_vpn_cleaned" = "0" ]; then
            # Cold boot / live upgrade with no container: stop any leftover
            # vpn-sync and clear pref 6098 rules once.
            stop_vpn_sync
            _vpn_cleaned=1
        fi
    fi
    gate_sleep
done

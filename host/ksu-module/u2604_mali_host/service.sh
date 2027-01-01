#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# service.sh — KernelSU late_start service stage (runs once /data is mounted and the
# framework is up, i.e. when /dev/mali0 and the input devices already exist).
#
# Default mode: start only the lightweight container-lifecycle gate
# (u2604-host-gate.sh).  The gate starts the host daemons when ubuntu2604 is
# running and stops them (exact pidfile + cmdline) when it is not, so a tablet
# that never starts the container has zero resident host daemons.
#
# If /data/adb/u2604-mali-host/always-on exists, fall back to the legacy
# always-on mode (start every daemon directly, no gate).
#
# Exact-PID signalling only: every process is started/stopped by its own
# pidfile with a /proc/<pid>/cmdline re-check.

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604

# Payload lives in $PERSIST, not in the module dir, so a module update never
# deletes a running script. If customize.sh has not run (manual install) or an
# older payload is missing the gate, seed it from the module directory.
if [ ! -x "$PERSIST/anland-sock-watch.sh" ] || \
   [ ! -x "$PERSIST/u2604-host-gate.sh" ] || \
   [ ! -x "$PERSIST/u2604-ftun-guard.sh" ] || \
   [ ! -x "$PERSIST/u2604-vpn-sync.sh" ] || \
   [ ! -x "$PERSIST/u2604-sched-tune.sh" ] || \
   [ ! -x "$PERSIST/u2604-loop-tune.sh" ] || \
   [ ! -x "$PERSIST/u2604-vdecd" ] || \
   [ ! -x "$PERSIST/u2604-vencd" ] || \
   [ ! -x "$PERSIST/u2604-frametime" ] || \
   [ ! -x "$PERSIST/u2604-schedd" ]; then
    if [ -d "${0%/*}/persist" ]; then
        mkdir -p "$PERSIST" "$PERSIST/ko" "$SOCK_DIR"
        chmod 1777 "$SOCK_DIR" 2>/dev/null || true
        cp -f "${0%/*}"/persist/* "$PERSIST"/ 2>/dev/null || true
        if [ -d "${0%/*}/persist/ko" ]; then
            cp -f "${0%/*}"/persist/ko/*.ko "$PERSIST/ko/" 2>/dev/null || true
        fi
        chmod 755 "$PERSIST"/* 2>/dev/null || true
        chmod 644 "$PERSIST"/ko/*.ko 2>/dev/null || true
    fi
fi
for _f in u2604-vdecd u2604-vencd u2604-frametime u2604-schedd u2604-sched-tune.sh u2604-loop-tune.sh u2604-vpn-sync.sh; do
    if [ -f "$PERSIST/$_f" ]; then
        chmod 755 "$PERSIST/$_f" 2>/dev/null || true
    fi
done
mkdir -p "$SOCK_DIR" 2>/dev/null || true
chmod 1777 "$SOCK_DIR" 2>/dev/null || true

# Synchronous early fail-closed ftun.ko guard for locked-BL temporary-root
# setups: Android has already passed post-fs-data before temp-root activates,
# so service.sh is the earliest hook that runs. Executing --unload here (BEFORE
# spawning u2604-host-gate.sh or starting any container) catches HyperOS while
# net_namespace slab is still 0/0 and unique_netns=1. Permanent KSU sees
# ALREADY_ABSENT (no-op); sessions with dynamic netns safely REFUSE.
if [ -x "$PERSIST/u2604-ftun-guard.sh" ]; then
    "$PERSIST/u2604-ftun-guard.sh" --unload >/dev/null 2>&1 || true
fi

# Stop one process by exact pidfile + /proc/<pid>/cmdline.  Used to retire an
# old gate when switching to always-on mode.
stop_exact() {
    _se_pat=$1
    _se_pf=$PERSIST/$2
    _se_pid=$(cat "$_se_pf" 2>/dev/null)
    case "$_se_pid" in
        ''|*[!0-9]*) return 0 ;;
    esac
    if [ ! -d "/proc/$_se_pid" ]; then
        rm -f "$_se_pf" 2>/dev/null
        return 0
    fi
    _se_cmd=$(tr '\0' ' ' < "/proc/$_se_pid/cmdline" 2>/dev/null)
    case "$_se_cmd" in
        *"$_se_pat"*) ;;
        *) return 0 ;;
    esac
    kill -TERM "$_se_pid" 2>/dev/null
    _se_n=0
    while [ -d "/proc/$_se_pid" ] && [ "$_se_n" -lt 100 ]; do
        sleep 0.1
        _se_n=$((_se_n + 1))
    done
    [ -d "/proc/$_se_pid" ] && kill -KILL "$_se_pid" 2>/dev/null
    rm -f "$_se_pf" 2>/dev/null
}

if [ -e "$PERSIST/always-on" ]; then
    # Legacy full always-on mode.  Retire any gate first, then let the gate's
    # shared start_all helper launch every daemon idempotently.
    stop_exact "u2604-host-gate.sh" "u2604-host-gate.pid"
    [ -x "$PERSIST/u2604-host-gate.sh" ] && \
        sh "$PERSIST/u2604-host-gate.sh" --start-all 2>/dev/null
    # start_all also launches u2604-vpn-sync.sh unless no-vpn-sync exists;
    # keep an explicit idempotent fallback for installs with an older gate.
    if [ -x "$PERSIST/u2604-vpn-sync.sh" ] && [ ! -e "$PERSIST/no-vpn-sync" ]; then
        _vpid=$(cat "$PERSIST/u2604-vpn-sync.pid" 2>/dev/null)
        if [ -z "$_vpid" ] || [ ! -d "/proc/$_vpid" ] || \
           ! grep -q "u2604-vpn-sync.sh" "/proc/$_vpid/cmdline" 2>/dev/null; then
            setsid "$PERSIST/u2604-vpn-sync.sh" </dev/null >/dev/null 2>&1 &
        fi
    fi
else
    _gpid=$(cat "$PERSIST/u2604-host-gate.pid" 2>/dev/null)
    _g_live=0
    if [ -n "$_gpid" ] && [ -d "/proc/$_gpid" ] && \
       grep -q "u2604-host-gate.sh" "/proc/$_gpid/cmdline" 2>/dev/null; then
        _g_live=1
    fi
    if [ "$_g_live" = "0" ]; then
        # Live overwrite upgrade: stop any daemons left by the old always-on
        # service.sh before handing lifecycle control to the gate.
        if [ -x "$PERSIST/u2604-host-gate.sh" ]; then
            sh "$PERSIST/u2604-host-gate.sh" --stop-all 2>/dev/null
            setsid "$PERSIST/u2604-host-gate.sh" \
                </dev/null >/dev/null 2>&1 &
        fi
    fi
fi

# Stock USB-to-serial modules (g284 kernel only, idempotent)
if [ "$(uname -r)" = "6.18.21-android17-5-g284297031c53-abogki553682993-4k" ]; then
    if [ -f /system_dlkm/flatten/lib/modules/usbserial.ko ] && ! grep -q "^usbserial " /proc/modules; then
        insmod /system_dlkm/flatten/lib/modules/usbserial.ko 2>/dev/null || true
    fi
    if [ -f /system_dlkm/flatten/lib/modules/ftdi_sio.ko ] && ! grep -q "^ftdi_sio " /proc/modules; then
        insmod /system_dlkm/flatten/lib/modules/ftdi_sio.ko 2>/dev/null || true
    fi
fi

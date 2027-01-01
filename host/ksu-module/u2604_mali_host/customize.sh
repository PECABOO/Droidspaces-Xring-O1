#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# customize.sh — KernelSU module installer hook.
# Copies the host payload into its persistent home (/data/adb/u2604-mali-host)
# so it survives module updates and is reachable from the supervisors' pidfiles.
ui_print "- u2604_mali_host v1.2.8: installing host payload"
PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
mkdir -p "$PERSIST" "$PERSIST/ko" "$SOCK_DIR"
chmod 1777 "$SOCK_DIR"
# gpufreq-boost-watchdog.sh is the level-2 guard and must be present: service.sh
# prefers it over the bare supervisor, and the supervisor re-spawns it whenever it
# finds no live guard. Omitting it here silently degrades the three-layer chain
# (watchdog -> supervisor -> boostd) to two layers.
for f in anland-sock-watch.sh brightness-supervisor.sh \
         gpufreq-boost-supervisor.sh gpufreq-boost-watchdog.sh \
         kbd-grab-supervisor.sh touchpad-grab-supervisor.sh \
         u2604-host-gate.sh u2604-vpn-sync.sh u2604-ftun-guard.sh \
         u2604-sched-tune.sh u2604-loop-tune.sh \
         u2604-v760-host-preflight.sh \
         u2604-powersave-watch.sh u2604-fps-lock.sh refresh-display.sh \
         load-usb-serial.sh \
         u2604-brightnessd u2604-kbd-grabd u2604-touchpad-grabd u2604-gpufreq-boostd \
         u2604-vdecd u2604-vencd u2604-frametime u2604-schedd; do
    if cp -f "$MODPATH/persist/$f" "$PERSIST/$f"; then
        chmod 755 "$PERSIST/$f"
    else
        ui_print "! missing payload: persist/$f"
    fi
done
if [ -f "$PERSIST/u2604-vpn-sync.sh" ]; then
    chmod 755 "$PERSIST/u2604-vpn-sync.sh"
fi
if [ -x "$PERSIST/u2604-vpn-sync.sh" ]; then
    ui_print "- u2604-vpn-sync.sh installed (0755)"
else
    ui_print "! u2604-vpn-sync.sh missing or not executable in $PERSIST"
fi
if [ -f "$PERSIST/u2604-sched-tune.sh" ]; then
    chmod 755 "$PERSIST/u2604-sched-tune.sh"
fi
if [ -x "$PERSIST/u2604-sched-tune.sh" ]; then
    ui_print "- u2604-sched-tune.sh installed (0755)"
else
    ui_print "! u2604-sched-tune.sh missing or not executable in $PERSIST"
fi
for f in u2604-vdecd u2604-vencd u2604-frametime u2604-schedd; do
    if [ -f "$PERSIST/$f" ]; then
        chmod 755 "$PERSIST/$f"
    fi
    if [ -x "$PERSIST/$f" ]; then
        ui_print "- $f installed (0755)"
    else
        ui_print "! $f missing or not executable in $PERSIST"
    fi
done
# Optional GPL-2.0 USB-to-serial modules for g284 kernel (loaded manually via load-usb-serial.sh)
for m in ch341.ko cp210x.ko pl2303.ko; do
    if cp -f "$MODPATH/persist/ko/$m" "$PERSIST/ko/$m"; then
        chmod 644 "$PERSIST/ko/$m"
    else
        ui_print "! missing payload: persist/ko/$m"
    fi
done

# Overwrite upgrade: retire the previous gate/always-on daemons by exact
# pidfile + /proc/<pid>/cmdline, then switch to the lifecycle gate (unless the
# always-on sentinel asks for the legacy mode).  Never issues a system restart.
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

if [ -x "$PERSIST/u2604-host-gate.sh" ]; then
    stop_exact "u2604-host-gate.sh" "u2604-host-gate.pid"
    sh "$PERSIST/u2604-host-gate.sh" --stop-all 2>/dev/null || true
    if [ -e "$PERSIST/always-on" ]; then
        sh "$PERSIST/u2604-host-gate.sh" --start-all 2>/dev/null || true
    else
        setsid "$PERSIST/u2604-host-gate.sh" </dev/null >/dev/null 2>&1 &
    fi
fi

ui_print "- Installed to $PERSIST"
# post-fs-data.sh deterministically re-applies sepolicy.rule after KernelSU
# has loaded all module policies (including Droidspaces' type droidspacesd),
# regardless of module directory readdir order.  Ensure it is executable.
if [ -f "$MODPATH/post-fs-data.sh" ]; then
    set_perm "$MODPATH/post-fs-data.sh" 0 0 0755
else
    ui_print "! missing post-fs-data.sh (SELinux rule ordering fix)"
fi
set_perm_recursive "$MODPATH" 0 0 0755 0755

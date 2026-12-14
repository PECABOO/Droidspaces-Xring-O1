#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# service.sh — KernelSU late_start service stage (runs once /data is mounted and the
# framework is up, i.e. when /dev/mali0 and the input devices already exist).
#
# Starts each host daemon under its own pidfile-guarded supervisor. Every check
# also verifies /proc/<pid>/cmdline still names the script, so a reboot-recycled
# PID can never make a daemon look "already running" and skip its start.
# Never uses pkill/killall: the supervisors only ever signal the exact PID they started.

PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604

# Payload lives in $PERSIST, not in the module dir, so a module update never
# deletes a running script. If customize.sh has not run (manual install), seed it.
if [ ! -x "$PERSIST/anland-sock-watch.sh" ] && [ -d "${0%/*}/persist" ]; then
    mkdir -p "$PERSIST" "$PERSIST/ko" "$SOCK_DIR"
    chmod 0777 "$SOCK_DIR" 2>/dev/null || true
    cp -f "${0%/*}"/persist/* "$PERSIST"/ 2>/dev/null || true
    if [ -d "${0%/*}/persist/ko" ]; then
        cp -f "${0%/*}"/persist/ko/*.ko "$PERSIST/ko/" 2>/dev/null || true
    fi
    chmod 755 "$PERSIST"/* 2>/dev/null || true
    chmod 644 "$PERSIST"/ko/*.ko 2>/dev/null || true
fi
mkdir -p "$SOCK_DIR" 2>/dev/null || true
chmod 0777 "$SOCK_DIR" 2>/dev/null || true

start_guarded() {
    # start_guarded <script> <pidfile>
    _pid=$(cat "$PERSIST/$2" 2>/dev/null)
    if [ -z "$_pid" ] || ! grep -q "$1" "/proc/$_pid/cmdline" 2>/dev/null; then
        setsid "$PERSIST/$1" </dev/null >/dev/null 2>&1 &
    fi
}

# Anland display-socket alias watcher — first, and unconditionally: after a cold
# boot /data/local/tmp/display_daemon.sock is gone and the ubuntu2604 alias points
# at the pre-reboot anland-<hash>.sock, so com.anland.consumer cannot connect and
# gnome-shell burns a ~95 s Type=notify timeout per round. The watcher re-points
# both aliases within ~2 s of the new broker socket and keeps doing it after
# every container restart.
[ -x "$PERSIST/anland-sock-watch.sh" ] && start_guarded anland-sock-watch.sh anland-sock-watch.pid

# Android global brightness bridge
[ -x "$PERSIST/brightness-supervisor.sh" ] && start_guarded brightness-supervisor.sh brightness-sup.pid

# Magnetic keyboard touchpad grab daemon (T19-FS fullscreen-only; never grabs without container bridge)
[ -x "$PERSIST/touchpad-grab-supervisor.sh" ] && [ -x "$PERSIST/u2604-touchpad-grabd" ] && start_guarded touchpad-grab-supervisor.sh touchpad-sup.pid

# Magnetic keyboard key grab daemon (T15 Fn/Fx invert + F4 screenshot + T19 focus; never grabs without container bridge)
[ -x "$PERSIST/kbd-grab-supervisor.sh" ] && [ -x "$PERSIST/u2604-kbd-grabd" ] && start_guarded kbd-grab-supervisor.sh kbd-sup.pid

# T22 powersave watcher (screen-off / background idle -> saver state for container agent)
[ -x "$PERSIST/u2604-powersave-watch.sh" ] && start_guarded u2604-powersave-watch.sh u2604-powersave-watch.pid

# XRING O1 GPU-frequency lazy-boost daemon (M3 hardened)
#
# The supervisor owns an atomic lock directory and restarts its own boostd child;
# the guard (gpufreq-boost-watchdog.sh) restarts the supervisor if IT dies. The
# boot path therefore only has to avoid starting a *second* copy of either. It
# checks the lock PIDs and requires /proc/<pid>/cmdline to still name the script,
# so a reboot-recycled PID can never make a dead daemon look alive.
if [ -x "$PERSIST/gpufreq-boost-watchdog.sh" ]; then
    _wdpid=$(cat "$PERSIST/gpufreq-boost-wd.pid" 2>/dev/null)
    if [ -z "$_wdpid" ] || ! grep -q "gpufreq-boost-watchdog.sh" "/proc/$_wdpid/cmdline" 2>/dev/null; then
        setsid "$PERSIST/gpufreq-boost-watchdog.sh" </dev/null >/dev/null 2>&1 &
    fi
elif [ -x "$PERSIST/gpufreq-boost-supervisor.sh" ]; then
    _glock=$(cat "$PERSIST/gpufreq-boost.lock/pid" 2>/dev/null)
    _gsup=$(cat "$PERSIST/gpufreq-boost-sup.pid" 2>/dev/null)
    _g_live=0
    if [ -n "$_glock" ] && grep -q "gpufreq-boost-supervisor.sh" "/proc/$_glock/cmdline" 2>/dev/null; then
        _g_live=1
    elif [ -n "$_gsup" ] && grep -q "gpufreq-boost-supervisor.sh" "/proc/$_gsup/cmdline" 2>/dev/null; then
        _g_live=1
    fi
    if [ "$_g_live" = "0" ]; then
        setsid "$PERSIST/gpufreq-boost-supervisor.sh" </dev/null >/dev/null 2>&1 &
    fi
fi

# Mali / Vulkan bridge (hot-standby GPU stack). Optional: the third-party binary is
# not bundled; only start when the user has placed it in $PERSIST.
if [ -x "$PERSIST/supervisor.sh" ] && [ -x "$PERSIST/u2604-mali-bridge" ]; then
    _msup=$(cat "$PERSIST/sup.pid" 2>/dev/null)
    if [ -z "$_msup" ] || ! grep -q "u2604-mali-host/supervisor.sh" "/proc/$_msup/cmdline" 2>/dev/null; then
        for _i in $(seq 1 30); do [ -c /dev/mali0 ] && break; sleep 1; done
        setsid "$PERSIST/supervisor.sh" </dev/null >/dev/null 2>&1 &
    fi
fi

# Stock USB-to-serial modules (g284 kernel only, idempotent, zero reboot)
if [ "$(uname -r)" = "6.18.21-android17-5-g284297031c53-abogki553682993-4k" ]; then
    if [ -f /system_dlkm/flatten/lib/modules/usbserial.ko ] && ! grep -q "^usbserial " /proc/modules; then
        insmod /system_dlkm/flatten/lib/modules/usbserial.ko 2>/dev/null || true
    fi
    if [ -f /system_dlkm/flatten/lib/modules/ftdi_sio.ko ] && ! grep -q "^ftdi_sio " /proc/modules; then
        insmod /system_dlkm/flatten/lib/modules/ftdi_sio.ko 2>/dev/null || true
    fi
fi

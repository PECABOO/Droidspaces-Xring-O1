#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# customize.sh — KernelSU module installer hook.
# Copies the host payload into its persistent home (/data/adb/u2604-mali-host)
# so it survives module updates and is reachable from the supervisors' pidfiles.
ui_print "- u2604_mali_host v1.2.0: installing host payload"
PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
mkdir -p "$PERSIST" "$PERSIST/ko" "$SOCK_DIR"
chmod 0777 "$SOCK_DIR"
# gpufreq-boost-watchdog.sh is the level-2 guard and must be present: service.sh
# prefers it over the bare supervisor, and the supervisor re-spawns it whenever it
# finds no live guard. Omitting it here silently degrades the three-layer chain
# (watchdog -> supervisor -> boostd) to two layers.
for f in anland-sock-watch.sh brightness-supervisor.sh \
         gpufreq-boost-supervisor.sh gpufreq-boost-watchdog.sh \
         kbd-grab-supervisor.sh touchpad-grab-supervisor.sh \
         u2604-powersave-watch.sh supervisor.sh refresh-display.sh \
         load-usb-serial.sh \
         u2604-brightnessd u2604-kbd-grabd u2604-touchpad-grabd u2604-gpufreq-boostd; do
    if cp -f "$MODPATH/persist/$f" "$PERSIST/$f"; then
        chmod 755 "$PERSIST/$f"
    else
        ui_print "! missing payload: persist/$f"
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
# An existing MaliBridge binary (if the user placed one) is kept, never overwritten.
[ -x "$PERSIST/u2604-mali-bridge" ] && ui_print "- MaliBridge binary present at $PERSIST/u2604-mali-bridge (hot-standby enabled)" \
                                   || ui_print "- No MaliBridge binary (use the PanVK primary stack; container GPU_STACK=panvk)"
ui_print "- Installed to $PERSIST"
set_perm_recursive "$MODPATH" 0 0 0755 0755

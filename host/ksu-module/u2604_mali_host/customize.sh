#!/system/bin/sh
# customize.sh — KernelSU module installer hook.
# Copies the host payload into its persistent home (/data/adb/u2604-mali-host)
# so it survives module updates and is reachable from the supervisors' pidfiles.
ui_print "- u2604_mali_host: installing host payload"
PERSIST=/data/adb/u2604-mali-host
SOCK_DIR=/data/local/tmp/mb-sock-ubuntu2604
mkdir -p "$PERSIST" "$SOCK_DIR"
chmod 0777 "$SOCK_DIR"
# gpufreq-boost-watchdog.sh is the level-2 guard and must be present: service.sh
# prefers it over the bare supervisor, and the supervisor re-spawns it whenever it
# finds no live guard. Omitting it here silently degrades the three-layer chain
# (watchdog -> supervisor -> boostd) to two layers.
for f in anland-sock-watch.sh brightness-supervisor.sh \
         gpufreq-boost-supervisor.sh gpufreq-boost-watchdog.sh \
         touchpad-grab-supervisor.sh supervisor.sh refresh-display.sh \
         u2604-brightnessd u2604-touchpad-grabd u2604-gpufreq-boostd; do
    if cp -f "$MODPATH/persist/$f" "$PERSIST/$f"; then
        chmod 755 "$PERSIST/$f"
    else
        ui_print "! missing payload: persist/$f"
    fi
done
# An existing MaliBridge binary (if the user placed one) is kept, never overwritten.
[ -x "$PERSIST/u2604-mali-bridge" ] && ui_print "- MaliBridge binary present at $PERSIST/u2604-mali-bridge (hot-standby enabled)" \
                                   || ui_print "- No MaliBridge binary (use the PanVK primary stack; container GPU_STACK=panvk)"
ui_print "- Installed to $PERSIST"
set_perm_recursive "$MODPATH" 0 0 0755 0755

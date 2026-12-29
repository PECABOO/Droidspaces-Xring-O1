#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# customize.sh — KernelSU installer for standalone xring_o1_ftun_fix v1.0.
ui_print "- xring_o1_ftun_fix v1.0: installing universal ftun.ko crash guard"
LOG_DIR=/data/adb/xring-o1-ftun-fix
mkdir -p "$LOG_DIR"
set_perm "$MODPATH/post-fs-data.sh" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/u2604-ftun-guard.sh" 0 0 0755
set_perm "$MODPATH/module.prop" 0 0 0644
ui_print "- Permanent KSU: auto-unloads in post-fs-data.sh before Android starts"
ui_print "- Locked-BL temp-root: activate BEFORE launching containers (service.sh)"
ui_print "- Log: $LOG_DIR/ftun-guard.log"

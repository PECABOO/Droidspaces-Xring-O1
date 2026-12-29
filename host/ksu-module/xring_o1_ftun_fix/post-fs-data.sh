#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# post-fs-data.sh — early-boot fail-closed unload of Xiaomi ftun.ko.
# Runs under KernelSU BusyBox (ASH_STANDALONE=1). Non-fatal on refusal.
MODDIR=${0%/*}
GUARD="$MODDIR/u2604-ftun-guard.sh"
if [ -f "$GUARD" ]; then
    U2604_FTUN_LOG=/data/adb/xring-o1-ftun-fix/ftun-guard.log \
        sh "$GUARD" --unload >/dev/null 2>&1 || true
fi
exit 0

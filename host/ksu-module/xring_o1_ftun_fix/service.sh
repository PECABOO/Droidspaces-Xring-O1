#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# service.sh — synchronous fail-closed unload of Xiaomi ftun.ko for locked-BL
# temporary-root setups (where post-fs-data already passed before activation).
# On permanent KSU where post-fs-data.sh already unloaded ftun.ko, this records
# ALREADY_ABSENT (exit 0). If any dynamic net_namespace already exists, the
# 6-gate guard safely REFUSES without unloading.
MODDIR=${0%/*}
GUARD="$MODDIR/u2604-ftun-guard.sh"
if [ -f "$GUARD" ]; then
    U2604_FTUN_LOG=/data/adb/xring-o1-ftun-fix/ftun-guard.log \
        sh "$GUARD" --unload >/dev/null 2>&1 || true
fi
exit 0

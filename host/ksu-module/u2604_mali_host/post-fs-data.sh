#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# post-fs-data.sh — deterministic re-apply of u2604_mali_host sepolicy rules.
#
# Root cause fixed here (live diagnosis 2026-12-19):
# KernelSU loads module sepolicy.rule files in filesystem readdir order. The
# u2604_mali_host rules reference type `droidspacesd`, which is declared by the
# Droidspaces module's sepolicy.rule. When u2604_mali_host is processed first,
# the `allow untrusted_app_34 droidspacesd fd use` statement fails (unknown
# type) and KernelSU logs "apply sepolicy batch partially succeeded: 2/3".
# Anland consumer (targetSdk=36 -> untrusted_app_34) then gets SELinux
# `{ use }` denials on every PanVK/mutter render_fence sync_file fd received
# via SCM_RIGHTS from droidspacesd; the fence is dropped, SurfaceFlinger scans
# out unfinished mutter frames, and the GNOME Shell dock/top-bar flicker under
# Codex input.
#
# KernelSU loads all module sepolicy.rule files before running post-fs-data
# hooks, so re-applying from here is deterministic regardless of module order.
# Idempotent and non-fatal.
KSUD=/data/adb/ksu/bin/ksud
[ -x "$KSUD" ] || KSUD=/data/adb/ksud
RULE=/data/adb/modules/u2604_mali_host/sepolicy.rule
if [ -x "$KSUD" ] && [ -f "$RULE" ]; then
    "$KSUD" sepolicy apply "$RULE" >/dev/null 2>&1 || true
fi

# Early-boot fail-closed unload of Xiaomi ftun.ko (pernet_operations global
# ftun_statistics UAF + multi-double-free). Only executes `rmmod ftun` when
# ALL 6 safety gates pass (notably unique_netns=1, slab active/num=0/0,
# all 7 ftun_stat counters=0, refcnt=0, holders empty, zero containers).
# Non-fatal so it can never block Android boot.
FTUN_GUARD=/data/adb/u2604-mali-host/u2604-ftun-guard.sh
[ -x "$FTUN_GUARD" ] || FTUN_GUARD="${0%/*}/persist/u2604-ftun-guard.sh"
if [ -f "$FTUN_GUARD" ]; then
    sh "$FTUN_GUARD" --unload >/dev/null 2>&1 || true
fi
exit 0

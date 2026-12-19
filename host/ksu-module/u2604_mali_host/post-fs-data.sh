#!/system/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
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
exit 0

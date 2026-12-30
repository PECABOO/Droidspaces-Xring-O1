#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# T81 regression check: mutter-anland default ANLAND_PARTIAL_REDRAW=1,
# preserved 3f02cc2 idle_keepalive_ms safety backstop, ubuntu2604-desktop-session
# syntax/defaults, and zero local home path leaks.
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PATCH="$REPO_ROOT/container/mutter-anland/u2604-anland-partial-redraw-pacing.patch"
SESSION="$REPO_ROOT/container/desktop-config/usr/local/bin/ubuntu2604-desktop-session"

PASS=0
FAIL=0

ok() {
    printf 'PASS: %s\n' "$1"
    PASS=$((PASS + 1))
}

bad() {
    printf 'FAIL: %s\n' "$1" >&2
    FAIL=$((FAIL + 1))
}

# 1. partial_redraw defaults to TRUE and supports 0/false/no/off kill-switch
if grep -qF '+  backend_anland->partial_redraw = TRUE;' "$PATCH"; then
    ok "patch defaults backend_anland->partial_redraw to TRUE"
else
    bad "patch does not default backend_anland->partial_redraw to TRUE"
fi

if grep -qF '+    backend_anland->partial_redraw = FALSE;' "$PATCH" && \
   grep -qF 'g_strcmp0 (partial_redraw_env, "0") == 0' "$PATCH" && \
   grep -qF 'g_ascii_strcasecmp (partial_redraw_env, "false") == 0' "$PATCH" && \
   grep -qF 'g_ascii_strcasecmp (partial_redraw_env, "no") == 0' "$PATCH" && \
   grep -qF 'g_ascii_strcasecmp (partial_redraw_env, "off") == 0' "$PATCH"; then
    ok "patch preserves ANLAND_PARTIAL_REDRAW=0/false/no/off disable path"
else
    bad "patch missing full ANLAND_PARTIAL_REDRAW=0/false/no/off disable path"
fi

# 2. Preserve 3f02cc2 black-flash fix: never coalesce idle_keepalive_ms backstop
if grep -qF '+  if (backend->trailing_release_ticks > 0 && backend->keepalive_coalesce &&' "$PATCH" && \
   grep -qF 'clutter_stage_view_has_redraw_clip (CLUTTER_STAGE_VIEW (backend->stage_view)))' "$PATCH"; then
    ok "patch preserves 3f02cc2 idle_keepalive_ms safety backstop guard"
else
    bad "patch lost 3f02cc2 trailing_release_ticks > 0 coalesce guard"
fi

# 2b. A1 fix: SDR idle_keepalive_cb queues empty MtkRegion via dedicated helper
if grep -qF '+  else if (backend->partial_redraw)' "$PATCH" && \
   grep -qF 'clutter_stage_view_queue_anland_empty_clip (' "$PATCH" && \
   grep -qF 'priv->redraw_clip = mtk_region_create ();' "$PATCH" && \
   grep -qF '+ clutter_stage_view_queue_anland_empty_clip@Base 50.1' "$PATCH"; then
    ok "patch queues empty clip via clutter_stage_view_queue_anland_empty_clip"
else
    bad "patch missing clutter_stage_view_queue_anland_empty_clip helper or symbol"
fi

# 3. Trailing tick safe minimum remains 1 (clamped 0..2)
if grep -qF '+  backend_anland->trailing_release_ticks_max = 1;' "$PATCH" && \
   grep -qF 'CLAMP (v, (gint64) 0, (gint64) 2)' "$PATCH"; then
    ok "patch keeps trailing_release_ticks_max default=1 clamped 0..2"
else
    bad "patch trailing_release_ticks_max default or clamp changed unexpectedly"
fi

# 4. ubuntu2604-desktop-session syntax and ANLAND_PRESENT_BACKEND default
if bash -n "$SESSION"; then
    ok "ubuntu2604-desktop-session passes bash -n"
else
    bad "ubuntu2604-desktop-session failed bash -n"
fi

if grep -qF 'export ANLAND_PRESENT_BACKEND="${ANLAND_PRESENT_BACKEND:-legacy}"' "$SESSION"; then
    ok "ubuntu2604-desktop-session keeps ANLAND_PRESENT_BACKEND default=legacy"
else
    bad "ubuntu2604-desktop-session changed ANLAND_PRESENT_BACKEND default"
fi

# 5. Zero local home path leaks in T81-owned files
NEEDLE='/home/'"hu"
LEAK_FOUND=0
for f in "$PATCH" "$SESSION" "$0"; do
    if grep -qF "$NEEDLE" "$f"; then
        bad "found local home path in $f"
        LEAK_FOUND=1
    fi
done
if [ "$LEAK_FOUND" -eq 0 ]; then
    ok "no local home path leaks in patch, session script, or test"
fi

printf '\nSummary: %d passed, %d failed\n' "$PASS" "$FAIL"
[ "$FAIL" -eq 0 ]

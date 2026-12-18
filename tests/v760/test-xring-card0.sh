#!/bin/bash
# test-xring-card0.sh — verify xring-card0.sh static card0/mali0 nodes,
# devtmpfs=0 mali0 (10:295) fallback, and soft-fail (always exit 0).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
CARD="$REPO/container/desktop-config/usr/local/sbin/xring-card0.sh"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0
ok()  { printf 'PASS %s\n' "$*"; pass=$((pass + 1)); }
bad() { printf 'FAIL %s\n' "$*" >&2; fail=$((fail + 1)); }

if bash -n "$CARD" && shellcheck -S warning "$CARD"; then
    ok "xring-card0.sh syntax + shellcheck"
else
    bad "xring-card0.sh syntax + shellcheck"
fi
grep -Fq 'ensure_node "$CARD" 226 0' "$CARD" && ok "card0 226:0 node defined" || bad "card0 226:0 node missing"
grep -Fq 'ensure_node "$MALI" 10 295' "$CARD" && ok "mali0 10:295 fallback defined" || bad "mali0 10:295 fallback missing"
grep -Fq 'devtmpfs=0 fallback' "$CARD" && ok "devtmpfs=0 documented" || bad "devtmpfs=0 note missing"

# Non-root or missing parent: mknod fails but the unit must still exit 0.
U2604_CARD0_NODE="$TMP/dri/card0" \
U2604_MALI0_NODE="$TMP/mali0" \
U2604_CARD0_LOG="$TMP/card0.log" \
    sh "$CARD" >"$TMP/out" 2>&1
rc=$?
[ "$rc" -eq 0 ] && ok "soft-fail exits 0 when mknod is unavailable" || bad "exit code $rc on soft-fail"
if grep -q 'mali0' "$TMP/card0.log" 2>/dev/null || [ -c "$TMP/mali0" ]; then
    ok "mali0 path attempted/logged"
else
    bad "mali0 fallback not attempted/logged"
fi

# Desktop session must retry the helper before GPU stack degradation.
SESS="$REPO/container/desktop-config/usr/local/bin/ubuntu2604-desktop-session"
if bash -n "$SESS" && shellcheck -S warning "$SESS"; then
    ok "ubuntu2604-desktop-session syntax + shellcheck"
else
    bad "ubuntu2604-desktop-session syntax + shellcheck"
fi
grep -Fq '/usr/local/sbin/xring-card0.sh' "$SESS" && ok "session retries xring-card0.sh" || bad "session retry missing"

printf 'xring-card0 tests: pass=%d fail=%d\n' "$pass" "$fail"
[ "$fail" -eq 0 ]

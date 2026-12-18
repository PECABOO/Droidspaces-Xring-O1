#!/bin/bash
# migrate-test.sh — offline behavioural test of u2604-v760-compat-migrate.sh
# (dry-run / apply / rollback / idempotence / refusal paths).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../.." && pwd)
MIGRATE="$REPO/host/u2604-v760-compat-migrate.sh"
FIX="$HERE/fixtures"

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

pass() { printf 'PASS %s\n' "$*"; }
fail() { printf 'FAIL %s\n' "$*" >&2; exit 1; }
# shellcheck disable=SC2012  # the backup files are named by the migration tool

cfg="$TMP/container.config"
cp "$FIX/config-v120-original.config" "$cfg"
before=$(sha256sum "$cfg" | awk '{print $1}')

# 1. dry-run: exit 0, file untouched.
"$MIGRATE" --dry-run --config "$cfg" >/dev/null 2>&1 || fail "dry-run exited non-zero"
after_dry=$(sha256sum "$cfg" | awk '{print $1}')
[ "$before" = "$after_dry" ] || fail "dry-run modified the file"
pass "dry-run exits 0 and writes nothing"

# 2. apply: uuid repaired, unprivileged=0 added, static_nat_ip commented,
#    duplicate bind pair collapsed, backup created.
"$MIGRATE" --apply --config "$cfg" >/dev/null 2>&1 || fail "apply exited non-zero"
grep -q '^unprivileged=0$' "$cfg" || fail "unprivileged=0 missing after apply"
uuid=$(sed -n 's/^uuid=//p' "$cfg" | head -n 1)
[[ "$uuid" =~ ^[0-9a-f]{32}$ ]] || fail "uuid not a 32-hex value: $uuid"
grep -q '^# static_nat_ip=' "$cfg" || fail "invalid static_nat_ip not commented out"
grep -q '^enable_pulseaudio=0$' "$cfg" || fail "enable_pulseaudio=0 lost"
binds=$(sed -n 's/^bind_mounts=//p' "$cfg")
[ "$binds" = "/dev/dma_heap:/dev/dma_heap,/data/local/tmp/mb-sock-ubuntu2604:/opt/mb-sock" ] || fail "bind_mounts not normalised: $binds"
# shellcheck disable=SC2012  # backup files are named by the migration tool
backups=$(ls -1 "$cfg".u2604-v760-compat.bak.* 2>/dev/null | wc -l)
[ "$backups" -ge 1 ] || fail "no backup created"
after_apply=$(sha256sum "$cfg" | awk '{print $1}')
pass "apply repairs placeholders, adds unprivileged=0 and collapses duplicate binds"

# 3. idempotence: a second apply must not change the file.
"$MIGRATE" --apply --config "$cfg" >/dev/null 2>&1 || fail "second apply exited non-zero"
after_apply2=$(sha256sum "$cfg" | awk '{print $1}')
[ "$after_apply" = "$after_apply2" ] || fail "second apply changed the file"
pass "apply is idempotent"

# 4. rollback restores the newest backup, then apply works again. The uuid is
#    regenerated, so the content is compared field-by-field, not by hash;
#    the *next* apply must then be a byte-for-byte no-op.
"$MIGRATE" --rollback --config "$cfg" >/dev/null 2>&1 || fail "rollback exited non-zero"
after_rb=$(sha256sum "$cfg" | awk '{print $1}')
[ "$after_rb" = "$before" ] || fail "rollback did not restore the pre-apply content"
"$MIGRATE" --apply --config "$cfg" >/dev/null 2>&1 || fail "re-apply after rollback failed"
grep -q '^unprivileged=0$' "$cfg" || fail "re-apply lost unprivileged=0"
uuid2=$(sed -n 's/^uuid=//p' "$cfg" | head -n 1)
[[ "$uuid2" =~ ^[0-9a-f]{32}$ ]] || fail "re-apply did not write a 32-hex uuid: $uuid2"
grep -q '^# static_nat_ip=' "$cfg" || fail "re-apply did not comment the invalid static_nat_ip"
binds2=$(sed -n 's/^bind_mounts=//p' "$cfg")
[ "$binds2" = "/dev/dma_heap:/dev/dma_heap,/data/local/tmp/mb-sock-ubuntu2604:/opt/mb-sock" ] || fail "re-apply did not normalise bind_mounts"
after_reapply=$(sha256sum "$cfg" | awk '{print $1}')
"$MIGRATE" --apply --config "$cfg" >/dev/null 2>&1 || fail "third apply failed"
after_reapply2=$(sha256sum "$cfg" | awk '{print $1}')
[ "$after_reapply" = "$after_reapply2" ] || fail "apply after rollback is not idempotent"
pass "rollback restores the newest backup and apply is reproducible"

# 5. refusal paths: bad bind option and unprivileged=1 must not touch the file.
badcfg="$TMP/bad.config"
cp "$FIX/config-bad-bind.config" "$badcfg"
before_bad=$(sha256sum "$badcfg" | awk '{print $1}')
if "$MIGRATE" --dry-run --config "$badcfg" >/dev/null 2>&1; then
    fail "dry-run accepted an unknown bind option"
fi
if "$MIGRATE" --apply --config "$badcfg" >/dev/null 2>&1; then
    fail "apply accepted an unknown bind option"
fi
after_bad=$(sha256sum "$badcfg" | awk '{print $1}')
[ "$before_bad" = "$after_bad" ] || fail "refused apply still modified the file"
pass "unknown bind option is refused and the file is left untouched"

unprivcfg="$TMP/unpriv.config"
cp "$FIX/config-unpriv.config" "$unprivcfg"
before_unpriv=$(sha256sum "$unprivcfg" | awk '{print $1}')
if "$MIGRATE" --apply --config "$unprivcfg" >/dev/null 2>&1; then
    fail "apply accepted unprivileged=1"
fi
after_unpriv=$(sha256sum "$unprivcfg" | awk '{print $1}')
[ "$before_unpriv" = "$after_unpriv" ] || fail "refused unprivileged apply modified the file"
pass "unprivileged=1 is refused on a v1.2.0 privileged rootfs"

echo "migrate-test: all checks passed"

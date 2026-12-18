#!/bin/bash
# run-offline-tests.sh — the whole offline compatibility suite for the
# proposed v1.2.0 ⇄ v7.6.0 fixes.
#
# 1. bash -n on every shell script in proposed-fixes/
# 2. shellcheck (when installed) on the same scripts
# 3. python3 parser-sim.py    (dual-version config parser, shifted-rootfs
#                              arithmetic, HostCapabilities.coerce, idshift)
# 4. bash migrate-test.sh     (migration dry-run / apply / rollback fixtures)
set -uo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)

fail=0
pass=0

run_step() {
    if "$@"; then
        pass=$((pass + 1))
    else
        fail=$((fail + 1))
        printf 'STEP FAILED: %s\n' "$*" >&2
    fi
}

echo "== 1. bash -n syntax check"
scripts=$(find "$HERE" -type f \( -name '*.sh' -o -name '*.py' \) | sort
printf '%s\n' \
    "$ROOT/host/create-ubuntu2604.sh" \
    "$ROOT/host/u2604-v760-compat-migrate.sh" \
    "$ROOT/host/u2604-v760-host-preflight.sh" \
    "$ROOT/container/u2604-v760-preflight.sh" \
    "$ROOT/container/desktop-config/usr/local/sbin/xring-card0.sh" \
    "$ROOT/container/desktop-config/usr/local/bin/ubuntu2604-desktop-session")
for f in $scripts; do
    case "$f" in
        *.py) continue ;;
    esac
    if bash -n "$f" 2>&1; then
        printf 'PASS bash -n %s\n' "${f#"$ROOT"/}"
        pass=$((pass + 1))
    else
        printf 'FAIL bash -n %s\n' "${f#"$ROOT"/}"
        fail=$((fail + 1))
    fi
done

echo "== 2. shellcheck"
if command -v shellcheck >/dev/null 2>&1; then
    for f in $scripts; do
        case "$f" in
            *.py) continue ;;
        esac
        # SC2034 (unused vars) is allowed for fixtures; everything else clean.
        if shellcheck -S warning -e SC2034 "$f" 2>&1; then
            printf 'PASS shellcheck %s\n' "${f#"$ROOT"/}"
            pass=$((pass + 1))
        else
            printf 'FAIL shellcheck %s\n' "${f#"$ROOT"/}"
            fail=$((fail + 1))
        fi
    done
else
    echo "SKIP shellcheck not installed"
fi

echo "== 3. parser / behaviour simulations"
run_step python3 "$HERE/parser-sim.py"

echo "== 4. migration behavioural test"
run_step bash "$HERE/migrate-test.sh"

echo "== 5. host preflight show running-state formats"
run_step bash "$HERE/test-host-preflight-show.sh"

echo "== 6. xring-card0 soft-fail and mali0 fallback"
run_step bash "$HERE/test-xring-card0.sh"

echo
echo "steps passed: $pass, failed: $fail"
if [ "$fail" -ne 0 ]; then
    exit 1
fi
printf 'OFFLINE TESTS OK (%s steps)\n' "$pass"

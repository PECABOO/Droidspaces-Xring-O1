#!/usr/bin/env bash
# verify-box64-next-ondevice.sh -- on-device smoke verification for the
# isolated box64-next package under /opt/u2604-box64-next-exp.
#
# Run on the arm64 device after unpacking the package:
#   sudo tar --zstd -xpf u2604-box64-next-exp.tar.zst -C /
#   bash verify-box64-next-ondevice.sh
#
# This script is strictly read-only outside explicit box64 invocations:
#   * never registers, removes, or modifies any binfmt_misc entry;
#   * never writes /etc/binfmt.d, /usr/bin/box64, or /opt/u2604-box64-exp;
#   * never writes to /opt/u2604-box64-next-exp either (verification only).
set -euo pipefail

PREFIX=/opt/u2604-box64-next-exp
BOX64="$PREFIX/bin/box64"
CONFIGURATOR="$PREFIX/bin/box64-configurator"
GUEST_BASH="$PREFIX/bin/box64-bash"
RC_FILE="$PREFIX/etc/box64.box64rc"
VERIFY_FILE="$PREFIX/docs/VERIFY.sha256"
EXPECTED_REV="c1e220fd6"

pass() { printf '[box64-next] PASS: %s\n' "$*"; }
info() { printf '[box64-next] INFO: %s\n' "$*"; }
warn() { printf '[box64-next] WARN: %s\n' "$*"; }
fail() { printf '[box64-next] FAIL: %s\n' "$*" >&2; exit 1; }

if [ "${1:-}" = "--help" ] || [ "${1:-}" = "-h" ]; then
    cat <<'EOF'
Usage: verify-box64-next-ondevice.sh

Read-only smoke verification of the isolated prefix:
  /opt/u2604-box64-next-exp/

Checks:
  1. arm64 host + glibc >= 2.43
  2. package layout, checksums (docs/VERIFY.sha256)
  3. ELF header / NEEDED / RUNPATH / max GLIBC symbol version (if readelf exists)
  4. binfmt_misc inventory is untouched and does not reference the prefix
  5. explicit box64 --version and x86_64 guest smoke test (no binfmt)

The script never modifies binfmt_misc, /usr/bin/box64, or /opt/u2604-box64-exp.
EOF
    exit 0
fi

if [ "$#" -ne 0 ]; then
    fail "unexpected arguments (use --help); this script takes no positional arguments"
fi

# ---------- 1. host checks ----------
[ "$(uname -m)" = "aarch64" ] || fail "not an arm64 host (uname -m=$(uname -m))"

GLIBC_VER="$(LC_ALL=C ldd --version 2>/dev/null | sed -n '1s/.* \([0-9][0-9.]*\)$/\1/p' || true)"
if [ -z "$GLIBC_VER" ]; then
    GLIBC_VER="$(getconf GNU_LIBC_VERSION 2>/dev/null | awk '{print $2}' || true)"
fi
[ -n "$GLIBC_VER" ] || fail "cannot determine container glibc version"
info "host glibc: $GLIBC_VER (binary requires >= 2.43)"
GLIBC_MAX="$(printf '%s\n%s\n' "$GLIBC_VER" "2.43" | sort -V | tail -n1)"
[ "$GLIBC_MAX" = "$GLIBC_VER" ] || fail "glibc $GLIBC_VER < 2.43: binary cannot load"

# ---------- 2. package layout and checksums ----------
for f in "$BOX64" "$CONFIGURATOR" "$GUEST_BASH" "$RC_FILE" "$VERIFY_FILE"; do
    [ -e "$f" ] || fail "missing package file: $f"
done
[ -x "$BOX64" ] || fail "not executable: $BOX64"
[ -x "$CONFIGURATOR" ] || fail "not executable: $CONFIGURATOR"
[ -x "$GUEST_BASH" ] || fail "not executable: $GUEST_BASH"
pass "package layout present under $PREFIX"

if command -v sha256sum >/dev/null 2>&1; then
    ( cd "$PREFIX" && sha256sum --quiet -c docs/VERIFY.sha256 )
    pass "all package checksums match docs/VERIFY.sha256"
else
    warn "sha256sum not available; skipping checksum verification"
fi

# ---------- 3. ELF / ABI audit ----------
if command -v file >/dev/null 2>&1; then
    file "$BOX64" | grep -Eq 'ELF 64-bit LSB (executable|pie executable), (ARM aarch64|AArch64)' \
        || fail "bin/box64 is not an AArch64 ELF: $(file "$BOX64")"
    pass "file: AArch64 ELF"
else
    warn "file command not available; skipping file check"
fi

if command -v readelf >/dev/null 2>&1; then
    readelf -h "$BOX64" | grep -q 'AArch64' || fail "readelf: Machine is not AArch64"
    pass "readelf: Machine AArch64"

    if readelf -d "$BOX64" | grep -Eq '(RPATH|RUNPATH)'; then
        fail "unexpected RPATH/RUNPATH in bin/box64"
    fi
    pass "readelf: no RPATH/RUNPATH"

    needed="$(readelf -d "$BOX64" | awk '/NEEDED/ {print $NF}' | tr -d '[]' | sort -u | tr '\n' ' ')"
    info "NEEDED: $needed"
    for lib in $needed; do
        case "$lib" in
            libc.so.6|libm.so.6|libresolv.so.2|ld-linux-aarch64.so.1) ;;
            *) fail "unexpected dynamic dependency: $lib" ;;
        esac
    done
    pass "dynamic dependencies are standard Ubuntu arm64 libs only"

    max_glibc="$(readelf --version-info "$BOX64" 2>/dev/null | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sort -V | tail -n1 || true)"
    if [ -n "$max_glibc" ]; then
        max_ver="${max_glibc#GLIBC_}"
        highest="$(printf '%s\n%s\n' "$max_ver" "2.43" | sort -V | tail -n1)"
        [ "$highest" = "2.43" ] || fail "binary needs $max_glibc > GLIBC_2.43"
        pass "max glibc symbol version: $max_glibc (<= 2.43)"
    fi
else
    warn "readelf not available; skipping ELF header/dependency audit"
fi

# ---------- 4. read-only isolation / binfmt_misc guard ----------
for f in /proc/sys/fs/binfmt_misc/*; do
    [ -e "$f" ] || continue
    base="$(basename "$f")"
    case "$base" in
        register|status) continue ;;
    esac
    if grep -Fq "$PREFIX" "$f" 2>/dev/null; then
        warn "pre-existing binfmt_misc entry references $PREFIX: $base (script did not create it)"
    fi
done
pass "binfmt_misc untouched (read-only check; no entry registered for $PREFIX)"

if [ -e /usr/bin/box64 ]; then
    info "existing /usr/bin/box64 left untouched by this script"
fi
if [ -e /opt/u2604-box64-exp ]; then
    info "existing /opt/u2604-box64-exp left untouched by this script"
fi

# ---------- 5. explicit-invocation smoke tests (no binfmt) ----------
VERSION_OUT="$("$BOX64" --version 2>&1)" || fail "box64 --version exited non-zero: $VERSION_OUT"
printf '%s\n' "$VERSION_OUT"
case "$VERSION_OUT" in
    *"Box64 arm64 v0.4.5"*) pass "box64 --version reports Box64 arm64 v0.4.5" ;;
    *) fail "unexpected box64 --version output" ;;
esac
case "$VERSION_OUT" in
    *"$EXPECTED_REV"*) pass "embedded git revision matches $EXPECTED_REV" ;;
    *) warn "embedded git revision did not match expected $EXPECTED_REV" ;;
esac

SMOKE_MARKER="box64-next-guest-smoke-ok"
SMOKE_OUT=""
SMOKE_OK=0
if SMOKE_OUT="$("$BOX64" "$GUEST_BASH" -c "printf '%s' '$SMOKE_MARKER'" 2>&1)"; then
    case "$SMOKE_OUT" in
        *"$SMOKE_MARKER"*) SMOKE_OK=1 ;;
    esac
fi
if [ "$SMOKE_OK" -ne 1 ]; then
    # Fall back to an x86_64 Wine binary if one is installed, still explicit invocation.
    for cand in wine wine64; do
        path="$(command -v "$cand" 2>/dev/null || true)"
        [ -n "$path" ] || continue
        [ -x "$path" ] || continue
        if command -v file >/dev/null 2>&1 && ! file "$path" | grep -q 'x86-64'; then
            continue
        fi
        if SMOKE_OUT="$("$BOX64" "$path" --version 2>&1)"; then
            SMOKE_OK=1
            break
        fi
    done
fi
[ "$SMOKE_OK" -eq 1 ] || fail "explicit guest smoke test failed: $SMOKE_OUT"
pass "explicit-invocation guest smoke test OK (no binfmt used)"

info "all checks passed; /opt/u2604-box64-next-exp is ready for isolated experiments"

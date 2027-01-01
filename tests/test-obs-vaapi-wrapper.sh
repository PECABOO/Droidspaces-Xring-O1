#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Offline regression test for the u2604-obs VA-API wrapper and the /usr/local
# bin `obs` entry point.  Pure PC-side test using a fake OBS binary, fake DRM
# directory and temporary shim/driver files; never touches a device.
#
# shellcheck shell=sh

set -u

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
WRAPPER="$ROOT/container/desktop-config/usr/local/bin/u2604-obs"
OBS_BIN="$ROOT/container/desktop-config/usr/local/bin/obs"
README="$ROOT/container/desktop-config/README.md"
VAAPI_README="$ROOT/container/vaapi-vdec/README.md"

PASS=0
FAIL=0
FAILED=""
TMP=""

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }

# shellcheck disable=SC2329  # invoked through trap
cleanup() {
    [ -n "$TMP" ] && rm -rf "$TMP"
}
trap cleanup EXIT INT TERM

for f in "$WRAPPER" "$OBS_BIN"; do
    if [ ! -f "$f" ]; then
        printf 'FATAL: missing %s\n' "$f"
        exit 1
    fi
done

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-obs-wrap.XXXXXX") || exit 1

printf '== u2604-obs VA-API wrapper ==\n'

for f in "$WRAPPER" "$OBS_BIN"; do
    b=$(basename "$f")
    if sh -n "$f" 2>/dev/null; then
        ok "sh -n $b"
    else
        bad "sh -n $b"
    fi
    if command -v busybox >/dev/null 2>&1 && busybox sh -n "$f" 2>/dev/null; then
        ok "busybox sh -n $b"
    fi
    if command -v shellcheck >/dev/null 2>&1; then
        if shellcheck -S warning "$f" >/dev/null 2>&1; then
            ok "shellcheck -S warning $b"
        else
            bad "shellcheck -S warning $b"
        fi
    fi
    if head -n 2 "$f" | grep -q 'SPDX-License-Identifier: LicenseRef-MITNC-1.0'; then
        ok "SPDX header $b"
    else
        bad "SPDX header missing in $b"
    fi
done

if [ -f "$README" ] && grep -q 'u2604-obs' "$README" && \
   grep -q 'usr/local/bin/obs' "$README"; then
    ok "desktop-config README documents u2604-obs and obs wrapper"
else
    bad "desktop-config README missing OBS wrapper entries"
fi
if [ -f "$VAAPI_README" ] && grep -q 'u2604-obs' "$VAAPI_README" && \
   grep -q 'libu2604_dri_render.so' "$VAAPI_README"; then
    ok "vaapi-vdec README documents OBS VA-API shim wrapper"
else
    bad "vaapi-vdec README missing OBS VA-API shim section"
fi

REAL="$TMP/real-obs"
cat > "$REAL" <<'EOF'
#!/bin/sh
for a in "$@"; do
    printf 'ARG=%s\n' "$a"
done
printf 'LIBVA_DRIVER_NAME=%s\n' "${LIBVA_DRIVER_NAME-__UNSET__}"
printf 'LIBVA_DRIVERS_PATH=%s\n' "${LIBVA_DRIVERS_PATH-__UNSET__}"
printf 'LD_PRELOAD=%s\n' "${LD_PRELOAD-__UNSET__}"
printf 'U2604_DRI_RENDER_SHIM=%s\n' "${U2604_DRI_RENDER_SHIM-__UNSET__}"
printf 'U2604_DRI_RENDER_TARGET=%s\n' "${U2604_DRI_RENDER_TARGET-__UNSET__}"
EOF
chmod 755 "$REAL"

SHIM="$TMP/libu2604_dri_render.so"
DRIVER="$TMP/u2604_drv_video.so"
DRVPATH="$TMP/dri"
DRM="$TMP/drm"
: > "$SHIM"
: > "$DRIVER"
mkdir -p "$DRVPATH" "$DRM"
: > "$DRM/card0"

run_wrapper_with() {
    env -u LIBVA_DRIVER_NAME -u LIBVA_DRIVERS_PATH -u LD_PRELOAD \
        -u U2604_DRI_RENDER_SHIM -u U2604_DRI_RENDER_TARGET \
        U2604_OBS_REAL="$REAL" \
        U2604_OBS_DRM_DIR="$DRM" \
        U2604_OBS_SHIM_SO="$SHIM" \
        U2604_OBS_DRIVER_SO="$DRIVER" \
        U2604_OBS_DRIVER_PATH="$DRVPATH" \
        "$@" \
        sh "$WRAPPER"
}

run_wrapper() {
    env -u LIBVA_DRIVER_NAME -u LIBVA_DRIVERS_PATH -u LD_PRELOAD \
        -u U2604_DRI_RENDER_SHIM -u U2604_DRI_RENDER_TARGET \
        U2604_OBS_REAL="$REAL" \
        U2604_OBS_DRM_DIR="$DRM" \
        U2604_OBS_SHIM_SO="$SHIM" \
        U2604_OBS_DRIVER_SO="$DRIVER" \
        U2604_OBS_DRIVER_PATH="$DRVPATH" \
        sh "$WRAPPER" "$@"
}

out=$(run_wrapper --foo "bar baz" 2>&1)
if printf '%s\n' "$out" | grep -qx 'LIBVA_DRIVER_NAME=u2604' && \
   printf '%s\n' "$out" | grep -qx "LIBVA_DRIVERS_PATH=$DRVPATH" && \
   printf '%s\n' "$out" | grep -qx "LD_PRELOAD=$SHIM" && \
   printf '%s\n' "$out" | grep -qx 'U2604_DRI_RENDER_SHIM=1' && \
   printf '%s\n' "$out" | grep -qx "U2604_DRI_RENDER_TARGET=$DRM/card0" && \
   printf '%s\n' "$out" | grep -qx 'ARG=--foo' && \
   printf '%s\n' "$out" | grep -qx 'ARG=bar baz'; then
    ok "default: injects shim + u2604 libva env and preserves arguments"
else
    bad "default injection/output wrong: $out"
fi

out=$(run_wrapper_with LIBVA_DRIVER_NAME=other LIBVA_DRIVERS_PATH=/x \
    LD_PRELOAD=/pre.so U2604_DRI_RENDER_TARGET=/dev/custom 2>&1)
if printf '%s\n' "$out" | grep -qx 'LIBVA_DRIVER_NAME=other' && \
   printf '%s\n' "$out" | grep -qx 'LIBVA_DRIVERS_PATH=/x' && \
   printf '%s\n' "$out" | grep -qx "LD_PRELOAD=$SHIM:/pre.so" && \
   printf '%s\n' "$out" | grep -qx 'U2604_DRI_RENDER_TARGET=/dev/custom'; then
    ok "existing env is preserved and LD_PRELOAD is prefixed once"
else
    bad "existing env handling wrong: $out"
fi

out=$(run_wrapper_with LD_PRELOAD="$SHIM:/pre.so" 2>&1)
if printf '%s\n' "$out" | grep -qx "LD_PRELOAD=$SHIM:/pre.so"; then
    ok "LD_PRELOAD containing shim is not duplicated"
else
    bad "duplicate LD_PRELOAD injection: $out"
fi

: > "$DRM/renderD128"
out=$(run_wrapper 2>&1)
rm -f "$DRM/renderD128"
if printf '%s\n' "$out" | grep -qx 'LD_PRELOAD=__UNSET__' && \
   printf '%s\n' "$out" | grep -qx 'U2604_DRI_RENDER_SHIM=__UNSET__'; then
    ok "real renderD128 present: shim injection skipped"
else
    bad "renderD128-present handling wrong: $out"
fi

out=$(run_wrapper_with U2604_DRI_RENDER_SHIM=0 2>&1)
if printf '%s\n' "$out" | grep -qx 'LD_PRELOAD=__UNSET__'; then
    ok "U2604_DRI_RENDER_SHIM=0 disables shim injection"
else
    bad "shim opt-out ignored: $out"
fi

out=$(env -u LIBVA_DRIVER_NAME -u LIBVA_DRIVERS_PATH -u LD_PRELOAD \
    U2604_OBS_REAL="$REAL" U2604_OBS_DRM_DIR="$DRM" \
    U2604_OBS_SHIM_SO="$TMP/missing-shim.so" \
    U2604_OBS_DRIVER_SO="$TMP/missing-driver.so" \
    sh "$WRAPPER" 2>&1)
if printf '%s\n' "$out" | grep -qx 'LIBVA_DRIVER_NAME=__UNSET__' && \
   printf '%s\n' "$out" | grep -qx 'LD_PRELOAD=__UNSET__'; then
    ok "missing driver/shim leaves environment untouched"
else
    bad "missing driver/shim handling wrong: $out"
fi

rc=0
out=$(env U2604_OBS_REAL="$TMP/no-such-obs" sh "$WRAPPER" 2>&1) || rc=$?
if [ "$rc" -eq 127 ] && printf '%s\n' "$out" | grep -q 'OBS executable not found'; then
    ok "missing real OBS binary fails with exit 127"
else
    bad "missing OBS binary handling wrong (rc=$rc): $out"
fi

FAKE_DELEGATE="$TMP/fake-u2604-obs"
cat > "$FAKE_DELEGATE" <<'EOF'
#!/bin/sh
printf 'DELEGATED=%s\n' "$*"
EOF
chmod 755 "$FAKE_DELEGATE"
out=$(env U2604_OBS_WRAPPER="$FAKE_DELEGATE" sh "$OBS_BIN" --version 2>&1)
if printf '%s\n' "$out" | grep -qx 'DELEGATED=--version'; then
    ok "obs entry point delegates to u2604-obs with arguments"
else
    bad "obs entry point delegation wrong: $out"
fi

if grep -n '/ho''me/hu' "$WRAPPER" "$OBS_BIN" "$0" 2>/dev/null | grep -q .; then
    bad "host home path leak in wrapper files"
else
    ok "zero host home path leaks in wrapper files"
fi

printf 'OBS VA-API wrapper: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

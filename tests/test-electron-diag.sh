#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test-electron-diag.sh — unit tests for u2604-electron-run and u2604-gpu-diag
# plus shellcheck / bash -n / privacy redline checks.
#
# Runs entirely on the PC in a temporary directory; never touches a device,
# never modifies system files.

set -euo pipefail

STAGE_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RUN="$STAGE_ROOT/container/desktop-config/usr/local/bin/u2604-electron-run"
DIAG="$STAGE_ROOT/container/desktop-config/usr/local/bin/u2604-gpu-diag"
TEST_SELF="$STAGE_ROOT/tests/test-electron-diag.sh"
PATCH_DIR="$STAGE_ROOT/container/xwayland/patches-hardening"
HOST_HOME=$(getent passwd "$(id -u)" 2>/dev/null | cut -d: -f6 || true)
[ -n "$HOST_HOME" ] || HOST_HOME=${HOME:-}
AT='@'
TEST_EMAIL="alice${AT}example.com"
FAKE_USER=testalice
FAKE_HOME="/home/${FAKE_USER}"
FAKE_DIGITS=1234567890
FAKE_SERIAL="SN${FAKE_DIGITS}"

pass=0
fail=0
ok() {
    printf '  [PASS] %s\n' "$1"
    pass=$((pass + 1))
}
bad() {
    printf '  [FAIL] %s\n' "$1"
    fail=$((fail + 1))
}
assert_ok() {
    local desc=$1
    shift
    if "$@"; then ok "$desc"; else bad "$desc"; fi
}
assert_contains() {
    local desc=$1 file=$2 needle=$3
    if grep -qaF -- "$needle" "$file"; then ok "$desc"; else bad "$desc (missing: $needle)"; fi
}
assert_not_contains() {
    local desc=$1 file=$2 needle=$3
    if grep -qaF -- "$needle" "$file"; then bad "$desc (found: $needle)"; else ok "$desc"; fi
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t38-test.XXXXXX")
trap 'rm -rf -- "$TMP"' EXIT

echo "== 0. static checks =="
for script in "$RUN" "$DIAG" "$TEST_SELF"; do
    if bash -n "$script"; then ok "bash -n $(basename "$script")"; else bad "bash -n $(basename "$script")"; fi
done
if command -v shellcheck >/dev/null 2>&1; then
    for script in "$RUN" "$DIAG" "$TEST_SELF"; do
        if shellcheck -S warning "$script"; then
            ok "shellcheck -S warning $(basename "$script")"
        else
            bad "shellcheck -S warning $(basename "$script")"
        fi
    done
else
    echo "  [info] shellcheck not installed; syntax tests still run"
fi
for f in "$RUN" "$DIAG"; do
    if [ -n "$HOST_HOME" ]; then
        assert_not_contains "no host home path in $(basename "$f")" "$f" "$HOST_HOME"
    else
        ok "no host home path check skipped (no home dir)"
    fi
    if grep -Eq 'pk[i]ll[[:space:]]+-f|kill[a]ll' "$f"; then
        bad "no pattern-kill commands in $(basename "$f")"
    else
        ok "no pattern-kill commands in $(basename "$f")"
    fi
done
[ -d "$PATCH_DIR" ] && ok "patches directory present" || bad "patches directory present"
for p in "$PATCH_DIR"/0001-*.patch "$PATCH_DIR"/0002-*.patch; do
    [ -f "$p" ] && ok "hardening patch present: $(basename "$p")" || bad "hardening patch missing: $p"
done

echo "== 1. u2604-electron-run flag injection =="
FAKE_APP="$TMP/fake-electron"
cat > "$FAKE_APP" <<'EOS'
#!/usr/bin/env bash
printf '%s\n' "$@"
printf 'ENV:LIBVA_DRIVER_NAME=%s\n' "${LIBVA_DRIVER_NAME-<unset>}"
EOS
chmod +x "$FAKE_APP"

"$RUN" "$FAKE_APP" --user-arg > "$TMP/run-default.out"
for f in --ozone-platform=wayland --use-gl=angle --use-angle=vulkan \
         --use-webgpu-adapter=opengles --ignore-gpu-blocklist; do
    assert_contains "default flag $f" "$TMP/run-default.out" "$f"
done
assert_contains "user arg preserved" "$TMP/run-default.out" "--user-arg"
assert_not_contains "no safe flag by default (partial-raster)" "$TMP/run-default.out" "--disable-partial-raster"
assert_not_contains "no safe flag by default (gpu-rasterization)" "$TMP/run-default.out" "--disable-gpu-rasterization"

U2604_ELECTRON_SAFE=1 "$RUN" "$FAKE_APP" --user-arg > "$TMP/run-safe.out"
assert_contains "SAFE=1 adds --disable-partial-raster" "$TMP/run-safe.out" "--disable-partial-raster"
assert_contains "SAFE=1 adds --disable-gpu-rasterization" "$TMP/run-safe.out" "--disable-gpu-rasterization"
for f in --ozone-platform=wayland --use-gl=angle --use-angle=vulkan \
         --use-webgpu-adapter=opengles --ignore-gpu-blocklist; do
    assert_contains "SAFE=1 keeps default $f" "$TMP/run-safe.out" "$f"
done
U2604_ELECTRON_SAFE=0 "$RUN" "$FAKE_APP" > "$TMP/run-safe0.out"
assert_not_contains "SAFE=0 does not add safe flags" "$TMP/run-safe0.out" "--disable-partial-raster"

U2604_ELECTRON_SAFE=1 "$RUN" "$FAKE_APP" \
    --use-angle=gl --ignore-gpu-blocklist --disable-partial-raster \
    > "$TMP/run-override.out"
assert_contains "user --use-angle=gl preserved" "$TMP/run-override.out" "--use-angle=gl"
assert_not_contains "default --use-angle=vulkan suppressed" "$TMP/run-override.out" "--use-angle=vulkan"
assert_ok "user --ignore-gpu-blocklist not duplicated" \
    test "$(grep -ac '^--ignore-gpu-blocklist$' "$TMP/run-override.out")" -eq 1
assert_ok "user --disable-partial-raster not duplicated" \
    test "$(grep -ac '^--disable-partial-raster$' "$TMP/run-override.out")" -eq 1
assert_contains "SAFE adds missing --disable-gpu-rasterization" "$TMP/run-override.out" "--disable-gpu-rasterization"

"$RUN" --print-command "$FAKE_APP" --x > "$TMP/run-print.out"
assert_contains "--print-command shows flags" "$TMP/run-print.out" "--use-gl=angle"
assert_contains "--print-command shows user arg" "$TMP/run-print.out" "--x"
if "$RUN" --help >/dev/null; then ok "--help exits 0"; else bad "--help exits 0"; fi
if "$RUN" >/dev/null 2>&1; then bad "missing app should fail"; else ok "missing app fails"; fi

SPACE_DIR="$TMP/app dir"
mkdir -p "$SPACE_DIR"
SPACE_APP="$SPACE_DIR/fake electron"
cp "$FAKE_APP" "$SPACE_APP"
chmod +x "$SPACE_APP"
"$RUN" "$SPACE_APP" --space-arg > "$TMP/run-space.out"
assert_contains "app path with spaces works" "$TMP/run-space.out" "--use-angle=vulkan"
assert_contains "app arg with space path works" "$TMP/run-space.out" "--space-arg"

echo "== 1b. GPU compositing opt-in run mode =="
U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    "$RUN" --gpu-compositing "$FAKE_APP" --gpu-arg > "$TMP/run-gpu-cli.out"
for f in --ozone-platform=x11 --use-gl=angle --use-angle=vulkan \
         --enable-features=Vulkan,DefaultANGLEVulkan \
         --use-webgpu-adapter=opengles --ignore-gpu-blocklist; do
    assert_contains "gpu-compositing injects $f" "$TMP/run-gpu-cli.out" "$f"
done
assert_not_contains "gpu-compositing replaces wayland ozone" "$TMP/run-gpu-cli.out" "--ozone-platform=wayland"
assert_contains "gpu-compositing preserves user arg" "$TMP/run-gpu-cli.out" "--gpu-arg"

U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    U2604_ELECTRON_GPU_COMP=1 "$RUN" "$FAKE_APP" --env-arg > "$TMP/run-gpu-env.out"
for f in --ozone-platform=x11 --use-gl=angle --use-angle=vulkan \
         --enable-features=Vulkan,DefaultANGLEVulkan \
         --use-webgpu-adapter=opengles --ignore-gpu-blocklist; do
    assert_contains "U2604_ELECTRON_GPU_COMP=1 injects $f" "$TMP/run-gpu-env.out" "$f"
done
assert_contains "U2604_ELECTRON_GPU_COMP=1 preserves user arg" "$TMP/run-gpu-env.out" "--env-arg"

U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    U2604_ELECTRON_GPU_COMP=yes "$RUN" "$FAKE_APP" > "$TMP/run-gpu-env-yes.out"
assert_contains "U2604_ELECTRON_GPU_COMP=yes injects x11" "$TMP/run-gpu-env-yes.out" "--ozone-platform=x11"

U2604_ELECTRON_GPU_COMP=0 "$RUN" "$FAKE_APP" > "$TMP/run-gpu-env0.out"
assert_contains "U2604_ELECTRON_GPU_COMP=0 keeps wayland default" "$TMP/run-gpu-env0.out" "--ozone-platform=wayland"
assert_not_contains "U2604_ELECTRON_GPU_COMP=0 omits Vulkan feature" \
    "$TMP/run-gpu-env0.out" "--enable-features=Vulkan,DefaultANGLEVulkan"

U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    "$RUN" --gpu-compositing "$FAKE_APP" \
    --ozone-platform=wayland --enable-features=Custom > "$TMP/run-gpu-override.out"
assert_contains "gpu mode honors user --ozone-platform" "$TMP/run-gpu-override.out" "--ozone-platform=wayland"
assert_not_contains "gpu mode suppresses default x11 when overridden" \
    "$TMP/run-gpu-override.out" "--ozone-platform=x11"
assert_contains "gpu mode honors user --enable-features" "$TMP/run-gpu-override.out" "--enable-features=Custom"
assert_not_contains "gpu mode suppresses default Vulkan feature when overridden" \
    "$TMP/run-gpu-override.out" "--enable-features=Vulkan,DefaultANGLEVulkan"
assert_ok "gpu mode --ozone-platform not duplicated" \
    test "$(grep -ac '^--ozone-platform=' "$TMP/run-gpu-override.out")" -eq 1

echo "== 1c. VA-API flag selection (T74 Phase 2) =="
MOCK_SOCK="$TMP/vdec.sock"
python3 - "$MOCK_SOCK" <<'PY'
import socket
import sys

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.bind(sys.argv[1])
s.close()
PY
assert_ok "mock vdec socket created" test -S "$MOCK_SOCK"
MOCK_DRIVER="$TMP/u2604_drv_video.so"
printf 'mock u2604 vaapi driver\n' > "$MOCK_DRIVER"
assert_ok "mock VA-API driver readable" test -r "$MOCK_DRIVER"

env -u LIBVA_DRIVER_NAME -u U2604_ELECTRON_NO_VAAPI \
    U2604_VDEC_SOCKET="$TMP/missing-vdec.sock" \
    U2604_VAAPI_DRIVER_SO="$MOCK_DRIVER" \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-vaapi-fallback.out"
assert_contains "VA-API fallback keeps Vulkan,DefaultANGLEVulkan" \
    "$TMP/run-vaapi-fallback.out" "--enable-features=Vulkan,DefaultANGLEVulkan"
assert_not_contains "VA-API fallback omits VulkanFromANGLE" \
    "$TMP/run-vaapi-fallback.out" "VulkanFromANGLE"
assert_not_contains "VA-API fallback omits render-node-override" \
    "$TMP/run-vaapi-fallback.out" "--render-node-override=/dev/dri/card0"
assert_contains "VA-API fallback does not export LIBVA_DRIVER_NAME" \
    "$TMP/run-vaapi-fallback.out" "ENV:LIBVA_DRIVER_NAME=<unset>"

env -u LIBVA_DRIVER_NAME -u U2604_ELECTRON_NO_VAAPI \
    U2604_VDEC_SOCKET="$MOCK_SOCK" \
    U2604_VAAPI_DRIVER_SO="$TMP/missing-driver.so" \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-vaapi-nodrv.out"
assert_contains "VA-API fallback when driver missing" \
    "$TMP/run-vaapi-nodrv.out" "--enable-features=Vulkan,DefaultANGLEVulkan"
assert_not_contains "VA-API missing driver omits VulkanFromANGLE" \
    "$TMP/run-vaapi-nodrv.out" "VulkanFromANGLE"

env -u LIBVA_DRIVER_NAME -u U2604_ELECTRON_NO_VAAPI \
    U2604_VDEC_SOCKET="$MOCK_SOCK" \
    U2604_VAAPI_DRIVER_SO="$MOCK_DRIVER" \
    "$RUN" --gpu-compositing "$FAKE_APP" --vaapi-arg \
    > "$TMP/run-vaapi-active.out"
for f in --ozone-platform=x11 --use-gl=angle --use-angle=vulkan \
         --render-node-override=/dev/dri/card0 \
         --enable-features=Vulkan,DefaultANGLEVulkan,VulkanFromANGLE,VaapiIgnoreDriverChecks,AcceleratedVideoDecodeLinuxGL,AcceleratedVideoDecodeLinuxZeroCopyGL \
         --use-webgpu-adapter=opengles --ignore-gpu-blocklist; do
    assert_contains "VA-API active injects $f" "$TMP/run-vaapi-active.out" "$f"
done
assert_contains "VA-API active exports LIBVA_DRIVER_NAME=u2604" \
    "$TMP/run-vaapi-active.out" "ENV:LIBVA_DRIVER_NAME=u2604"
assert_contains "VA-API active preserves user arg" \
    "$TMP/run-vaapi-active.out" "--vaapi-arg"
assert_ok "VA-API active does not use plain GPU feature list" \
    test "$(grep -ac '^--enable-features=Vulkan,DefaultANGLEVulkan$' "$TMP/run-vaapi-active.out")" -eq 0

LIBVA_DRIVER_NAME=custom \
    U2604_ELECTRON_NO_VAAPI=0 \
    U2604_VDEC_SOCKET="$MOCK_SOCK" \
    U2604_VAAPI_DRIVER_SO="$MOCK_DRIVER" \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-vaapi-preserve.out"
assert_contains "VA-API active preserves custom LIBVA_DRIVER_NAME" \
    "$TMP/run-vaapi-preserve.out" "ENV:LIBVA_DRIVER_NAME=custom"

env -u LIBVA_DRIVER_NAME \
    U2604_ELECTRON_NO_VAAPI=1 \
    U2604_VDEC_SOCKET="$MOCK_SOCK" \
    U2604_VAAPI_DRIVER_SO="$MOCK_DRIVER" \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-vaapi-disabled.out"
assert_contains "U2604_ELECTRON_NO_VAAPI=1 falls back to Vulkan,DefaultANGLEVulkan" \
    "$TMP/run-vaapi-disabled.out" "--enable-features=Vulkan,DefaultANGLEVulkan"
assert_not_contains "NO_VAAPI omits VulkanFromANGLE" \
    "$TMP/run-vaapi-disabled.out" "VulkanFromANGLE"
assert_not_contains "NO_VAAPI omits render-node-override" \
    "$TMP/run-vaapi-disabled.out" "--render-node-override=/dev/dri/card0"
assert_not_contains "NO_VAAPI omits AcceleratedVideoDecodeLinuxGL" \
    "$TMP/run-vaapi-disabled.out" "AcceleratedVideoDecodeLinuxGL"
assert_contains "NO_VAAPI does not export LIBVA_DRIVER_NAME" \
    "$TMP/run-vaapi-disabled.out" "ENV:LIBVA_DRIVER_NAME=<unset>"

echo "== 1d. X11 cold-start HiDPI scale injection =="
U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    U2604_ELECTRON_SCALE_FACTOR=2 \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-scale2.out"
assert_contains "X11 gpu mode injects --force-device-scale-factor=2" \
    "$TMP/run-scale2.out" "--force-device-scale-factor=2"

U2604_ELECTRON_SCALE_FACTOR=2 \
    "$RUN" "$FAKE_APP" > "$TMP/run-scale2-wl.out"
assert_not_contains "Wayland default mode omits --force-device-scale-factor" \
    "$TMP/run-scale2-wl.out" "--force-device-scale-factor="

U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    U2604_ELECTRON_SCALE_FACTOR=2 \
    U2604_ELECTRON_NO_SCALE=1 \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-noscale.out"
assert_not_contains "U2604_ELECTRON_NO_SCALE=1 suppresses scale factor" \
    "$TMP/run-noscale.out" "--force-device-scale-factor="

U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    U2604_ELECTRON_SCALE_FACTOR=2 \
    "$RUN" --gpu-compositing "$FAKE_APP" --force-device-scale-factor=1.5 > "$TMP/run-scale-override.out"
assert_contains "user --force-device-scale-factor preserved" \
    "$TMP/run-scale-override.out" "--force-device-scale-factor=1.5"
assert_not_contains "default scale factor suppressed on user override" \
    "$TMP/run-scale-override.out" "--force-device-scale-factor=2"

U2604_VDEC_SOCKET="$TMP/no-vdec.sock" \
    U2604_ELECTRON_SCALE_FACTOR=1 \
    "$RUN" --gpu-compositing "$FAKE_APP" > "$TMP/run-scale1.out"
assert_not_contains "scale=1 omits --force-device-scale-factor" \
    "$TMP/run-scale1.out" "--force-device-scale-factor="

echo "== 2. desktop Exec wrapping and rollback =="
DESK="$TMP/test-electron.desktop"
cat > "$DESK" <<'EOS'
[Desktop Entry]
Name=Test Electron
Comment=Unit test fixture
Exec=/usr/bin/fake-electron --foo %U
TryExec=/usr/bin/fake-electron

[Desktop Action new-window]
Name=New Window
Exec=env BAMF_DESKTOP_FILE_HINT=test /usr/bin/fake-electron --new %F
EOS
chmod 0640 "$DESK"
cp "$DESK" "$TMP/orig.desktop"
RUNNER_PATH="$TMP/bin/u2604-electron-run"
"$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$DESK" > "$TMP/wrap.out"
assert_ok "backup created" test -f "${DESK}.u2604-bak"
assert_ok "backup is byte-identical to original" cmp -s "$TMP/orig.desktop" "${DESK}.u2604-bak"
assert_ok "wrapped Exec simple line" grep -qxF "Exec=$RUNNER_PATH /usr/bin/fake-electron --foo %U" "$DESK"
assert_ok "wrapped Exec env-prefixed line safely" \
    grep -qxF "Exec=env BAMF_DESKTOP_FILE_HINT=test $RUNNER_PATH /usr/bin/fake-electron --new %F" "$DESK"
assert_ok "TryExec untouched" grep -qxF 'TryExec=/usr/bin/fake-electron' "$DESK"
assert_ok "wrapped file keeps mode 0640" test "$(stat -c %a "$DESK")" = 640
assert_ok "backup keeps mode 0640" test "$(stat -c %a "${DESK}.u2604-bak")" = 640

cp "$DESK" "$TMP/wrapped-once.desktop"
"$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$DESK" > "$TMP/wrap2.out"
assert_ok "second wrap is idempotent (content)" cmp -s "$TMP/wrapped-once.desktop" "$DESK"
assert_contains "second wrap reports already wrapped" "$TMP/wrap2.out" "already wrapped"

"$RUN" --rollback-desktop "$DESK" > "$TMP/rollback.out"
assert_ok "rollback restores original byte-for-byte" cmp -s "$TMP/orig.desktop" "$DESK"
assert_ok "rollback removes backup" test ! -e "${DESK}.u2604-bak"
assert_ok "rollback keeps mode 0640" test "$(stat -c %a "$DESK")" = 640

SYM_DESK="$TMP/symlink.desktop"
cp "$TMP/orig.desktop" "$TMP/symlink-target.desktop"
ln -s "$TMP/symlink-target.desktop" "$SYM_DESK"
if "$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$SYM_DESK" >/dev/null 2>&1; then
    bad "symlink desktop file refused"
else
    ok "symlink desktop file refused"
fi
assert_ok "symlink target unchanged" cmp -s "$TMP/orig.desktop" "$TMP/symlink-target.desktop"
assert_ok "no backup for refused symlink" test ! -e "${SYM_DESK}.u2604-bak"

if "$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$TMP/missing.desktop" >/dev/null 2>&1; then
    bad "missing desktop file fails"
else
    ok "missing desktop file fails"
fi

ENVS_DESK="$TMP/env-s.desktop"
cat > "$ENVS_DESK" <<'EOS'
[Desktop Entry]
Name=Env S
Exec=env -S "/usr/bin/fake-electron --flag" %U
EOS
cp "$ENVS_DESK" "$TMP/env-s.orig"
if "$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$ENVS_DESK" >/dev/null 2>&1; then
    bad "unsupported env -S form refused"
else
    ok "unsupported env -S form refused"
fi
assert_ok "env -S file unchanged" cmp -s "$TMP/env-s.orig" "$ENVS_DESK"
assert_ok "no backup for refused env -S" test ! -e "${ENVS_DESK}.u2604-bak"

echo "== 2b. desktop gpu-compositing wrapping =="
GPU_DESK="$TMP/gpu-compositing.desktop"
cp "$TMP/orig.desktop" "$GPU_DESK"
"$RUN" --wrap-desktop --gpu-compositing --runner "$RUNNER_PATH" "$GPU_DESK" > "$TMP/wrap-gpu.out"
assert_ok "gpu wrap backup created" test -f "${GPU_DESK}.u2604-bak"
assert_ok "gpu wrap backup is original" cmp -s "$TMP/orig.desktop" "${GPU_DESK}.u2604-bak"
assert_ok "gpu wrap Exec simple line" \
    grep -qxF "Exec=$RUNNER_PATH --gpu-compositing /usr/bin/fake-electron --foo %U" "$GPU_DESK"
assert_ok "gpu wrap Exec env line" \
    grep -qxF "Exec=env BAMF_DESKTOP_FILE_HINT=test $RUNNER_PATH --gpu-compositing /usr/bin/fake-electron --new %F" "$GPU_DESK"
cp "$GPU_DESK" "$TMP/gpu-wrapped-once.desktop"
GPU_MTIME_BEFORE=$(stat -c '%y' "$GPU_DESK")
"$RUN" --wrap-desktop --gpu-compositing --runner "$RUNNER_PATH" "$GPU_DESK" > "$TMP/wrap-gpu2.out"
assert_ok "gpu second wrap is idempotent (content)" cmp -s "$TMP/gpu-wrapped-once.desktop" "$GPU_DESK"
assert_contains "gpu second wrap reports already wrapped" "$TMP/wrap-gpu2.out" "already wrapped"
assert_ok "gpu second wrap exact mode zero writes (mtime)" \
    test "$GPU_MTIME_BEFORE" = "$(stat -c '%y' "$GPU_DESK")"

GPU_ENV_DESK="$TMP/gpu-env.desktop"
cp "$TMP/orig.desktop" "$GPU_ENV_DESK"
U2604_ELECTRON_GPU_COMP=1 "$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$GPU_ENV_DESK" > "$TMP/wrap-gpu-env.out"
assert_ok "env gpu wrap inserts --gpu-compositing" \
    grep -qxF "Exec=$RUNNER_PATH --gpu-compositing /usr/bin/fake-electron --foo %U" "$GPU_ENV_DESK"

MODE_DESK="$TMP/gpu-mode-switch.desktop"
cp "$TMP/orig.desktop" "$MODE_DESK"
"$RUN" --wrap-desktop --runner "$RUNNER_PATH" "$MODE_DESK" > /dev/null
"$RUN" --wrap-desktop --gpu-compositing --refresh-backup --runner "$RUNNER_PATH" "$MODE_DESK" \
    > "$TMP/wrap-mode-up.out"
assert_ok "mode switch default -> gpu rewrites Exec" \
    grep -qxF "Exec=$RUNNER_PATH --gpu-compositing /usr/bin/fake-electron --foo %U" "$MODE_DESK"
assert_ok "mode switch preserves original backup" cmp -s "$TMP/orig.desktop" "${MODE_DESK}.u2604-bak"
"$RUN" --wrap-desktop --gpu-compositing --runner "$RUNNER_PATH" "$MODE_DESK" \
    > "$TMP/wrap-mode-norefresh.out"
assert_contains "mode switch without --refresh-backup reports already wrapped" \
    "$TMP/wrap-mode-norefresh.out" "already wrapped"
assert_ok "mode switch without --refresh-backup leaves gpu Exec unchanged" \
    grep -qxF "Exec=$RUNNER_PATH --gpu-compositing /usr/bin/fake-electron --foo %U" "$MODE_DESK"
"$RUN" --wrap-desktop --refresh-backup --runner "$RUNNER_PATH" "$MODE_DESK" \
    > "$TMP/wrap-mode-down.out"
assert_ok "mode switch gpu -> default rewrites Exec" \
    grep -qxF "Exec=$RUNNER_PATH /usr/bin/fake-electron --foo %U" "$MODE_DESK"
assert_not_contains "mode switch gpu -> default removes --gpu-compositing" "$MODE_DESK" "--gpu-compositing"

echo "== 3. u2604-gpu-diag bundle and privacy =="
FAKE_BIN="$TMP/fakebin"
mkdir -p "$FAKE_BIN"
cat > "$FAKE_BIN/u2604-gpu-stack" <<'EOS'
#!/usr/bin/env bash
printf '%s' "$*" > "${FAKE_STACK_ARGS:?}"
echo "=== Config ==="
echo "GPU_STACK=panvk"
echo "contact=__TEST_EMAIL__ home=__FAKE_HOME__/private"
EOS
cat > "$FAKE_BIN/dmesg" <<'EOS'
#!/usr/bin/env bash
echo "[ 1.0] mali_kbase 1a000000.gpu: probe ok serial=__FAKE_SERIAL__ mac=aa:bb:cc:dd:ee:ff ip=192.168.1.42 home=__FAKE_HOME__/secret"
echo "[ 1.1] random daemon: password=hunter2 not-gpu"
EOS
cat > "$FAKE_BIN/glxinfo" <<'EOS'
#!/usr/bin/env bash
echo "OpenGL renderer string: ANGLE (Mesa, zink Vulkan 1.4 (Mali-G925-Immortalis MC16), OpenGL ES 3.2)"
echo "contact: __TEST_EMAIL__"
EOS
cat > "$FAKE_BIN/eglinfo" <<'EOS'
#!/usr/bin/env bash
echo "EGL vendor: Mesa Project"
echo "EGL version: 1.5"
EOS
cat > "$FAKE_BIN/vulkaninfo" <<'EOS'
#!/usr/bin/env bash
echo "Vulkan Instance Version: 1.4.363"
echo "deviceName = Mali-G925-Immortalis MC16"
EOS
cat > "$FAKE_BIN/wayland-info" <<'EOS'
#!/usr/bin/env bash
echo "interface: 'wl_compositor', version: 6"
echo "interface: 'zwp_linux_dmabuf_v1', version: 4"
EOS
cat > "$FAKE_BIN/xlsclients" <<'EOS'
#!/usr/bin/env bash
printf 'Machine: %s\n' "$(hostname)"
echo "Name: electron"
echo "contact: __TEST_EMAIL__"
EOS
cat > "$FAKE_BIN/getcap" <<'EOS'
#!/usr/bin/env bash
printf '%s cap_sys_nice=ep\n' "$1"
EOS
chmod +x "$FAKE_BIN"/*
sed -i "s|__TEST_EMAIL__|${TEST_EMAIL}|g; s|__FAKE_HOME__|${FAKE_HOME}|g; s|__FAKE_SERIAL__|${FAKE_SERIAL}|g" "$FAKE_BIN"/*

OUT_BUNDLE="$TMP/diag-bundle.tar.gz"
STACK_ARGS_FILE="$TMP/stack-args.txt"
HOME="$FAKE_HOME" USER="$FAKE_USER" LOGNAME="$FAKE_USER" \
ELECTRON_OZONE_PLATFORM_HINT=wayland \
ANLAND_SKIP_IMPLICIT_SYNC_WAIT=1 \
PANVK_KBASE_DRI3_IDLE_FENCE=1 \
PANVK_KBASE_MTK_PROFILE=off \
PANVK_KBASE_MTK_BOOST=0 \
PANVK_KBASE_DDR_BOOST=0 \
PANVK_KBASE_MEM_GROUP=0 \
PANVK_DEBUG=noafbc \
PANVK_BC_EXACT=1 \
PANVK_TRACE_ON_FAULT=1 \
DXVK_HUD=devinfo,fps \
BOX64_SHOWSEGV=1 \
LIBGL_KOPPER_DISABLE_X11=1 \
allow_rgb10_configs=false \
XWL_KBASE_NO_FLIP=1 \
MY_SECRET_TOKEN=supersecrettoken123 \
PRIVATE_EMAIL="$TEST_EMAIL" \
FAKE_STACK_ARGS="$STACK_ARGS_FILE" \
PATH="$FAKE_BIN:$PATH" \
"$DIAG" --output "$OUT_BUNDLE" > "$TMP/diag.out"

assert_ok "diag archive created" test -s "$OUT_BUNDLE"
assert_ok "diag archive mode 0600" test "$(stat -c %a "$OUT_BUNDLE")" = 600
assert_ok "gpu-stack called with status only" test "$(cat "$STACK_ARGS_FILE" 2>/dev/null || true)" = status

EXTRACT="$TMP/extract"
mkdir -p "$EXTRACT"
tar -xzf "$OUT_BUNDLE" -C "$EXTRACT"
BUNDLE="$EXTRACT/u2604-gpu-diag"
assert_ok "bundle dir exists" test -d "$BUNDLE"
for n in 00-summary.txt 10-gpu-stack-status.txt 20-active-env.txt \
         21-anland-sync.txt 22-file-caps.txt 30-icd-egl-gl.txt \
         40-xwayland.txt 50-dmesg-gpu.txt 60-config.txt \
         90-redaction.txt 95-debug-hints.txt; do
    assert_ok "bundle contains $n" test -f "$BUNDLE/$n"
done

assert_contains "gpu-stack status present" "$BUNDLE/10-gpu-stack-status.txt" "GPU_STACK=panvk"
assert_contains "active env Electron hint" "$BUNDLE/20-active-env.txt" "ELECTRON_OZONE_PLATFORM_HINT=wayland"
assert_contains "active env Anland sync" "$BUNDLE/20-active-env.txt" "ANLAND_SKIP_IMPLICIT_SYNC_WAIT=1"
assert_contains "active env PanVK sync" "$BUNDLE/20-active-env.txt" "PANVK_KBASE_DRI3_IDLE_FENCE=1"
assert_contains "active env XWL no-flip" "$BUNDLE/20-active-env.txt" "XWL_KBASE_NO_FLIP=1"
assert_contains "active env MTK profile off" "$BUNDLE/20-active-env.txt" "PANVK_KBASE_MTK_PROFILE=off"
assert_contains "active env MTK boost 0" "$BUNDLE/20-active-env.txt" "PANVK_KBASE_MTK_BOOST=0"
assert_contains "active env DDR boost 0" "$BUNDLE/20-active-env.txt" "PANVK_KBASE_DDR_BOOST=0"
assert_contains "active env MEM_GROUP 0" "$BUNDLE/20-active-env.txt" "PANVK_KBASE_MEM_GROUP=0"
assert_contains "active env PanVK debug noafbc" "$BUNDLE/20-active-env.txt" "PANVK_DEBUG=noafbc"
assert_contains "active env PanVK BC_EXACT" "$BUNDLE/20-active-env.txt" "PANVK_BC_EXACT=1"
assert_contains "active env PanVK TRACE_ON_FAULT" "$BUNDLE/20-active-env.txt" "PANVK_TRACE_ON_FAULT=1"
assert_contains "active env DXVK_HUD" "$BUNDLE/20-active-env.txt" "DXVK_HUD=devinfo,fps"
assert_contains "active env BOX64_SHOWSEGV" "$BUNDLE/20-active-env.txt" "BOX64_SHOWSEGV=1"
assert_contains "active env LIBGL_KOPPER_DISABLE_X11" "$BUNDLE/20-active-env.txt" "LIBGL_KOPPER_DISABLE_X11=1"
assert_contains "active env allow_rgb10_configs" "$BUNDLE/20-active-env.txt" "allow_rgb10_configs=false"
assert_contains "anland summary sync flag" "$BUNDLE/21-anland-sync.txt" "ANLAND_SKIP_IMPLICIT_SYNC_WAIT=1"
assert_contains "anland summary unset flag" "$BUNDLE/21-anland-sync.txt" "ANLAND_PRESENT_BACKEND=<unset>"
assert_contains "summary MTK profile off" "$BUNDLE/21-anland-sync.txt" "PANVK_KBASE_MTK_PROFILE=off"
assert_contains "summary MTK boost 0" "$BUNDLE/21-anland-sync.txt" "PANVK_KBASE_MTK_BOOST=0"
assert_contains "summary DDR boost 0" "$BUNDLE/21-anland-sync.txt" "PANVK_KBASE_DDR_BOOST=0"
assert_contains "summary MEM_GROUP 0" "$BUNDLE/21-anland-sync.txt" "PANVK_KBASE_MEM_GROUP=0"
assert_contains "summary powerd unset" "$BUNDLE/21-anland-sync.txt" "PANVK_KBASE_POWERD=<unset> (ok on XRING O1)"
assert_contains "summary MTK disabled audit" "$BUNDLE/21-anland-sync.txt" "MTK powerd/profile disabled"
assert_contains "summary debug hints env" "$BUNDLE/21-anland-sync.txt" "PANVK_DEBUG=noafbc"
assert_contains "summary LIBGL_KOPPER flag" "$BUNDLE/21-anland-sync.txt" "LIBGL_KOPPER_DISABLE_X11=1"
assert_contains "summary allow_rgb10 flag" "$BUNDLE/21-anland-sync.txt" "allow_rgb10_configs=false"
assert_contains "file caps section header" "$BUNDLE/22-file-caps.txt" "== File capabilities on desktop/GPU binaries (getcap) =="
if grep -qaE 'WARNING: file capabilities present|no candidate desktop binaries found' "$BUNDLE/22-file-caps.txt"; then
    ok "file caps section reports warning or no candidates"
else
    bad "file caps section content unexpected"
fi
assert_contains "debug hints noafbc" "$BUNDLE/95-debug-hints.txt" "PANVK_DEBUG=noafbc"
assert_contains "debug hints BC_EXACT" "$BUNDLE/95-debug-hints.txt" "PANVK_BC_EXACT=1"
assert_contains "debug hints TRACE_ON_FAULT" "$BUNDLE/95-debug-hints.txt" "PANVK_TRACE_ON_FAULT=1"
assert_contains "debug hints DXVK_HUD" "$BUNDLE/95-debug-hints.txt" "DXVK_HUD=devinfo,fps,frametimes,memory"
assert_contains "debug hints BOX64_SHOWSEGV" "$BUNDLE/95-debug-hints.txt" "BOX64_SHOWSEGV=1"
assert_contains "debug hints LIBGL_KOPPER" "$BUNDLE/95-debug-hints.txt" "LIBGL_KOPPER_DISABLE_X11=1"
assert_contains "debug hints allow_rgb10" "$BUNDLE/95-debug-hints.txt" "allow_rgb10_configs=false"
assert_contains "debug hints getcap" "$BUNDLE/95-debug-hints.txt" "getcap"
assert_contains "debug hints LD_LIBRARY_PATH risk" "$BUNDLE/95-debug-hints.txt" "LD_LIBRARY_PATH/LD_PRELOAD"
assert_contains "debug hints MaliShim CS fault" "$BUNDLE/95-debug-hints.txt" "DATA_INVALID_FAULT"
assert_contains "debug hints MTK powerd disable" "$BUNDLE/95-debug-hints.txt" "PANVK_KBASE_POWERD"
assert_contains "debug hints thermal contract" "$BUNDLE/95-debug-hints.txt" "resume <= 72 C"
assert_contains "glxinfo captured" "$BUNDLE/30-icd-egl-gl.txt" "Mali-G925-Immortalis MC16"
assert_contains "eglinfo captured" "$BUNDLE/30-icd-egl-gl.txt" "EGL vendor: Mesa Project"
assert_contains "vulkaninfo captured" "$BUNDLE/30-icd-egl-gl.txt" "Vulkan Instance Version: 1.4.363"
assert_contains "wayland-info captured" "$BUNDLE/30-icd-egl-gl.txt" "zwp_linux_dmabuf_v1"
assert_contains "xwayland client captured" "$BUNDLE/40-xwayland.txt" "electron"
assert_contains "dmesg gpu line captured" "$BUNDLE/50-dmesg-gpu.txt" "mali_kbase"
assert_contains "dmesg serial redacted" "$BUNDLE/50-dmesg-gpu.txt" "serial=<redacted>"
assert_contains "dmesg mac redacted" "$BUNDLE/50-dmesg-gpu.txt" "<mac>"
assert_contains "dmesg ip redacted" "$BUNDLE/50-dmesg-gpu.txt" "<ip>"
assert_contains "dmesg home redacted" "$BUNDLE/50-dmesg-gpu.txt" "/home/<user>/secret"
assert_contains "xlsclients hostname redacted" "$BUNDLE/40-xwayland.txt" "<host>"
assert_contains "email redacted" "$BUNDLE/10-gpu-stack-status.txt" "<email>"

# Global privacy assertions across the entire extracted bundle.
for secret in supersecrettoken123 "$TEST_EMAIL" "$FAKE_HOME" \
              "$FAKE_SERIAL" aabbccddeeff 192.168.1.42 hunter2; do
    if grep -RqaF -- "$secret" "$EXTRACT" 2>/dev/null; then
        bad "bundle leaks secret: $secret"
    else
        ok "bundle does not leak: $secret"
    fi
done
if grep -Rqa 'aa:bb:cc:dd:ee:ff' "$EXTRACT" 2>/dev/null; then
    bad "bundle leaks MAC address"
else
    ok "bundle does not leak MAC address"
fi
if grep -RqaE '^USER=|^HOME=' "$BUNDLE/20-active-env.txt" 2>/dev/null; then
    bad "bundle includes HOME/USER env"
else
    ok "bundle excludes HOME/USER env"
fi
if grep -RqaF -- "$(home_path_test=$(getent passwd "$(id -u)" 2>/dev/null | cut -d: -f6 || true); printf '%s' "${home_path_test}")" "$EXTRACT" 2>/dev/null; then
    bad "bundle leaks current user home path"
else
    ok "bundle does not leak current user home path"
fi

if "$DIAG" --help >/dev/null; then ok "diag --help exits 0"; else bad "diag --help exits 0"; fi
TIPS_OUT="$TMP/tips.out"
TIPS_BUNDLE="$TMP/tips-should-not-exist.tar.gz"
if "$DIAG" --tips -o "$TIPS_BUNDLE" > "$TIPS_OUT"; then ok "diag --tips exits 0"; else bad "diag --tips exits 0"; fi
assert_contains "diag --tips prints noafbc hint" "$TIPS_OUT" "PANVK_DEBUG=noafbc"
assert_contains "diag --tips prints getcap hint" "$TIPS_OUT" "getcap"
assert_contains "diag --tips prints DXVK_HUD hint" "$TIPS_OUT" "DXVK_HUD=devinfo,fps,frametimes,memory"
assert_contains "diag --tips prints BOX64_SHOWSEGV hint" "$TIPS_OUT" "BOX64_SHOWSEGV=1"
assert_ok "diag --tips does not create a bundle" test ! -e "$TIPS_BUNDLE"
if "$DIAG" --bogus >/dev/null 2>&1; then bad "diag rejects unknown args"; else ok "diag rejects unknown args"; fi
if grep -Eq '(^|[;&|[:space:]])(sudo|apt|apt-get)[[:space:]]' "$DIAG"; then
    bad "diag contains no privileged/modifying package commands"
else
    ok "diag contains no privileged/modifying package commands"
fi

echo
echo "================ tests: $pass passed, $fail failed ================"
[ "$fail" -eq 0 ]

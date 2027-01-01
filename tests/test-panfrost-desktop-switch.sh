#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test-panfrost-desktop-switch.sh — offline regression checks for the unified
# Native Panfrost OpenGL 4.6 desktop stack (/opt/u2604-panvk).
#
# Covers:
#   * script syntax and shellcheck for the four GPU-stack scripts
#   * ubuntu2604-desktop-session prefix resolution and fallback order:
#       unified /opt/u2604-panvk -> legacy /opt/u2604-panfrost-exp -> panvk -> bridge
#   * panfrost branch env exports (GALLIUM_DRIVER, PANFROST_ROOT, PANVK_ROOT, ...)
#   * u2604-gpu-stack panfrost validation for unified and legacy prefixes
#   * panfrost-run unified prefix preference and forced Panfrost GL env
#   * Xwayland auto-glamor for both panvk and panfrost stacks
#   * zero host home path leaks in the changed scripts and this test
#
# Runs entirely on the PC in a temp dir; never touches a device or system path.

set -euo pipefail

ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SESSION="$ROOT/container/desktop-config/usr/local/bin/ubuntu2604-desktop-session"
GPU_STACK="$ROOT/container/panvk/u2604-gpu-stack"
PANFROST_RUN="$ROOT/container/panvk/panfrost-run"
XWAYLAND="$ROOT/container/xwayland/Xwayland"
SELF="$ROOT/tests/test-panfrost-desktop-switch.sh"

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
assert_line() {
    local file=$1 line=$2 desc=$3
    if grep -qxF -- "$line" "$file"; then ok "$desc"; else bad "$desc (missing: $line)"; fi
}
assert_contains() {
    local file=$1 needle=$2 desc=$3
    if grep -Fq -- "$needle" "$file"; then ok "$desc"; else bad "$desc (missing: $needle)"; fi
}
assert_not_contains() {
    local file=$1 needle=$2 desc=$3
    if grep -Fq -- "$needle" "$file"; then bad "$desc (unexpected: $needle)"; else ok "$desc"; fi
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-panfrost-switch-test.XXXXXX")
trap 'rm -rf -- "$TMP"' EXIT

echo "== 0. syntax / shellcheck =="
for f in "$SESSION" "$GPU_STACK" "$PANFROST_RUN" "$XWAYLAND" "$SELF"; do
    base=$(basename "$f")
    if bash -n "$f"; then ok "bash -n $base"; else bad "bash -n $base"; fi
done
if command -v shellcheck >/dev/null 2>&1; then
    for f in "$SESSION" "$GPU_STACK" "$PANFROST_RUN" "$XWAYLAND" "$SELF"; do
        base=$(basename "$f")
        if shellcheck -S warning "$f" >/dev/null 2>&1; then
            ok "shellcheck -S warning $base"
        else
            bad "shellcheck -S warning $base"
        fi
    done
else
    echo "  [info] shellcheck not installed"
fi

echo "== 1. static contract checks =="
assert_contains "$SESSION" '/opt/u2604-panvk/lib/libgallium-26.3.0-devel.so' "session checks unified libgallium"
assert_contains "$SESSION" '/opt/u2604-panvk/lib/dri/panfrost_dri.so' "session checks unified panfrost_dri.so"
assert_contains "$SESSION" '/opt/u2604-panfrost-exp/lib/libgallium-26.3.0-devel.so' "session checks legacy libgallium"
assert_contains "$SESSION" '/opt/u2604-panfrost-exp/lib/dri/panfrost_dri.so' "session checks legacy panfrost_dri.so"
assert_contains "$SESSION" 'export GALLIUM_DRIVER="panfrost"' "session panfrost branch exports GALLIUM_DRIVER=panfrost"
assert_contains "$SESSION" 'export MESA_LOADER_DRIVER_OVERRIDE="panfrost"' "session panfrost branch exports loader override"
assert_contains "$SESSION" 'export PANFROST_KBASE_GL_DEFAULT="panfrost"' "session panfrost branch exports GL default"
assert_contains "$SESSION" 'export GSK_RENDERER="${GSK_RENDERER:-gl}"' "session exports GSK_RENDERER=gl for GTK4"
assert_contains "$SESSION" 'GSK_RENDERER' "session ENV_VARS imports GSK_RENDERER"
assert_contains "$SESSION" 'export PANFROST_ROOT="${PANFROST_PREFIX:-/opt/u2604-panvk}"' \
    "session panfrost branch exports PANFROST_ROOT"
assert_contains "$SESSION" 'export PANVK_ROOT="/opt/u2604-panvk"' "session panfrost branch exports PANVK_ROOT"
assert_contains "$SESSION" 'PANFROST_ROOT PANVK_ROOT PANFROST_KBASE_DEVICE PANFROST_KBASE_GL_DEFAULT' \
    "session ENV_VARS imports PANFROST_ROOT/PANVK_ROOT"
assert_not_contains "$SESSION" 'unset-environment PANVK_ROOT GALLIUM_DRIVER' \
    "session panfrost branch does not unset PANVK_ROOT/GALLIUM_DRIVER"
assert_not_contains "$SESSION" 'unset GALLIUM_DRIVER' "session never unsets GALLIUM_DRIVER"
assert_contains "$SESSION" 'export PANVK_KBASE_MTK_PROFILE="off"' "session keeps MTK_PROFILE disable"

assert_contains "$GPU_STACK" '/opt/u2604-panvk/lib/libgallium-26.3.0-devel.so' "gpu-stack validates unified libgallium"
assert_contains "$GPU_STACK" '/opt/u2604-panvk/lib/dri/panfrost_dri.so' "gpu-stack validates unified panfrost_dri.so"
assert_contains "$GPU_STACK" '/opt/u2604-panfrost-exp/lib/dri/panfrost_dri.so' "gpu-stack validates legacy fallback"
if grep -Eq '7e6aeeb|d840285' "$GPU_STACK"; then
    bad "gpu-stack header has no obsolete commit IDs"
else
    ok "gpu-stack header has no obsolete commit IDs"
fi

assert_contains "$PANFROST_RUN" '/opt/u2604-panvk/lib/dri/panfrost_dri.so' "panfrost-run prefers unified prefix"
assert_contains "$PANFROST_RUN" 'export GALLIUM_DRIVER=panfrost' "panfrost-run exports GALLIUM_DRIVER=panfrost"
assert_contains "$PANFROST_RUN" 'export MESA_LOADER_DRIVER_OVERRIDE=panfrost' "panfrost-run exports loader override"
assert_contains "$PANFROST_RUN" 'export PANFROST_KBASE_GL_DEFAULT=panfrost' "panfrost-run exports GL default"
assert_contains "$PANFROST_RUN" 'export GSK_RENDERER="${GSK_RENDERER:-gl}"' "panfrost-run exports GSK_RENDERER=gl"
assert_not_contains "$PANFROST_RUN" 'unset GALLIUM_DRIVER' "panfrost-run never unsets GALLIUM_DRIVER"
if grep -Eq '7e6aeeb|d840285' "$PANFROST_RUN"; then
    bad "panfrost-run has no obsolete commit IDs"
else
    ok "panfrost-run has no obsolete commit IDs"
fi

assert_contains "$XWAYLAND" 'panvk)' "Xwayland auto mode handles panvk"
assert_contains "$XWAYLAND" 'panfrost)' "Xwayland auto mode handles panfrost"
assert_contains "$XWAYLAND" '/opt/u2604-panvk/lib/dri/panfrost_dri.so' "Xwayland panfrost auto checks unified GL"
assert_contains "$XWAYLAND" '/opt/u2604-panfrost-exp/lib/dri/panfrost_dri.so' "Xwayland panfrost auto checks legacy GL"

echo "== 2. host home path leak scan =="
HOME_LEAK="/ho""me/hu"
HOME_ANY="/ho""me/"
for f in "$SESSION" "$GPU_STACK" "$PANFROST_RUN" "$XWAYLAND" "$SELF"; do
    base=$(basename "$f")
    if grep -Fq -- "$HOME_LEAK" "$f"; then
        bad "$base has zero host-home user leaks"
    else
        ok "$base has zero host-home user leaks"
    fi
    if grep -Fq -- "$HOME_ANY" "$f"; then
        bad "$base contains no absolute host home path"
    else
        ok "$base contains no absolute host home path"
    fi
done

echo "== 3. fake prefixes =="
UNIFIED="$TMP/unified"
LEGACY="$TMP/legacy"
make_full_root() {
    local root=$1
    mkdir -p "$root/lib/dri" "$root/lib/gbm" "$root/share/glvnd/egl_vendor.d"
    : > "$root/lib/libgallium-26.3.0-devel.so"
    : > "$root/lib/dri/panfrost_dri.so"
    : > "$root/lib/libvulkan_panfrost.so"
    : > "$root/lib/gbm/dri_gbm.so"
    : > "$root/share/glvnd/egl_vendor.d/50_mesa.json"
    printf '{"ICD":{"library_path":"%s/lib/libvulkan_panfrost.so"}}\n' "$root" \
        > "$root/panfrost_icd.aarch64.json"
}
reset_roots() {
    rm -rf -- "$UNIFIED" "$LEGACY"
    mkdir -p "$UNIFIED" "$LEGACY"
}
rewrite_paths() {
    local src=$1 dst=$2
    sed \
        -e "s|/opt/u2604-panvk|$UNIFIED|g" \
        -e "s|/opt/u2604-panfrost-exp|$LEGACY|g" \
        -e "s|/dev/mali0|/dev/null|g" \
        -e "s|/dev/dri/card0|/dev/null|g" \
        -e "s|/opt/mb-sock/mali.sock|$TMP/mali.sock|g" \
        -e "s|/opt/mali-stack/current/mesa/kopper/usr/lib|$TMP/mali-stack/current/mesa/kopper/usr/lib|g" \
        "$src" > "$dst"
}

echo "== 4. ubuntu2604-desktop-session behavioral probes =="
awk '
    /^# Native Panfrost prefix resolution:/ { p=1 }
    /^# Degrade in dependency order:/ { p=0 }
    p { print }
' "$SESSION" > "$TMP/session-resolve.orig"
awk '
    /^# Degrade in dependency order:/ { p=1 }
    /^if \[ "\$GPU_STACK" != "bridge" \] && \[ ! -c \/dev\/mali0 \]; then$/ { p=0 }
    p { print }
' "$SESSION" > "$TMP/session-degrade.orig"
awk '
    /^if \[ "\$GPU_STACK" = "panvk" \]; then$/ { p=1 }
    /^export WEBKIT_DISABLE_DMABUF_RENDERER=1$/ { if (p) exit }
    p { print }
' "$SESSION" > "$TMP/session-branches.orig"
rewrite_paths "$TMP/session-resolve.orig" "$TMP/session-resolve.sh"
rewrite_paths "$TMP/session-degrade.orig" "$TMP/session-degrade.sh"
rewrite_paths "$TMP/session-branches.orig" "$TMP/session-branches.sh"

cat > "$TMP/run-session.sh" <<'EOS'
#!/usr/bin/env bash
set -euo pipefail
systemctl() { :; }
GPU_STACK="${1:?}"
# shellcheck disable=SC1090
. "$2"
# shellcheck disable=SC1090
. "$3"
# shellcheck disable=SC1090
. "$4"
printf 'GPU_STACK=%s\n' "$GPU_STACK"
for k in \
    PANFROST_ROOT PANVK_ROOT LD_LIBRARY_PATH LIBGL_DRIVERS_PATH GBM_BACKENDS_PATH \
    __EGL_VENDOR_LIBRARY_FILENAMES __GLX_VENDOR_LIBRARY_NAME GALLIUM_DRIVER \
    MESA_LOADER_DRIVER_OVERRIDE PANFROST_KBASE_GL_DEFAULT PANFROST_KBASE_DEVICE \
    GSK_RENDERER PANVK_KBASE_DEVICE PAN_KMOD_RESTRICT_TO_BACKENDS VK_DRIVER_FILES \
    VK_ICD_FILENAMES VKBRIDGE_SOCKET PANVK_KBASE_DRI3_IDLE_FENCE \
    PANVK_KBASE_MTK_PROFILE PANVK_KBASE_MTK_BOOST PANVK_KBASE_DDR_BOOST \
    PANVK_KBASE_MEM_GROUP PANVK_KBASE_POWERD PANVK_KBASE_POWERD_SOCKET \
    PANVK_KBASE_POWERD_VERBOSE; do
    if [[ -v $k ]]; then
        printf '%s=%s\n' "$k" "${!k}"
    else
        printf '%s=<unset>\n' "$k"
    fi
done
EOS
chmod +x "$TMP/run-session.sh"

run_session_probe() {
    local stack=$1 out=$2
    env -i PATH="$PATH" HOME="$TMP" \
        bash "$TMP/run-session.sh" "$stack" \
        "$TMP/session-resolve.sh" "$TMP/session-degrade.sh" "$TMP/session-branches.sh" \
        > "$out"
}

# 4a. Unified prefix preferred over legacy.
reset_roots
make_full_root "$UNIFIED"
make_full_root "$LEGACY"
run_session_probe panfrost "$TMP/session-unified.out"
assert_line "$TMP/session-unified.out" "GPU_STACK=panfrost" "session unified: stays panfrost"
assert_line "$TMP/session-unified.out" "PANFROST_ROOT=$UNIFIED" "session unified: PANFROST_ROOT=unified"
assert_line "$TMP/session-unified.out" "PANVK_ROOT=$UNIFIED" "session unified: PANVK_ROOT=unified"
assert_line "$TMP/session-unified.out" "LD_LIBRARY_PATH=$UNIFIED/lib" "session unified: LD_LIBRARY_PATH"
assert_line "$TMP/session-unified.out" "LIBGL_DRIVERS_PATH=$UNIFIED/lib/dri" "session unified: LIBGL_DRIVERS_PATH"
assert_line "$TMP/session-unified.out" "GBM_BACKENDS_PATH=$UNIFIED/lib/gbm" "session unified: GBM_BACKENDS_PATH"
assert_line "$TMP/session-unified.out" "__EGL_VENDOR_LIBRARY_FILENAMES=$UNIFIED/share/glvnd/egl_vendor.d/50_mesa.json" \
    "session unified: EGL vendor json"
assert_line "$TMP/session-unified.out" "__GLX_VENDOR_LIBRARY_NAME=mesa" "session unified: GLX vendor mesa"
assert_line "$TMP/session-unified.out" "GALLIUM_DRIVER=panfrost" "session unified: GALLIUM_DRIVER=panfrost"
assert_line "$TMP/session-unified.out" "MESA_LOADER_DRIVER_OVERRIDE=panfrost" "session unified: loader override"
assert_line "$TMP/session-unified.out" "PANFROST_KBASE_GL_DEFAULT=panfrost" "session unified: GL default panfrost"
assert_line "$TMP/session-unified.out" "GSK_RENDERER=gl" "session unified: GSK_RENDERER=gl"
assert_line "$TMP/session-unified.out" "PANFROST_KBASE_DEVICE=/dev/null" "session unified: PANFROST device"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_DEVICE=/dev/null" "session unified: PANVK device"
assert_line "$TMP/session-unified.out" "PAN_KMOD_RESTRICT_TO_BACKENDS=kbase" "session unified: restrict kbase"
assert_line "$TMP/session-unified.out" "VK_DRIVER_FILES=$UNIFIED/panfrost_icd.aarch64.json" "session unified: VK_DRIVER_FILES"
assert_line "$TMP/session-unified.out" "VK_ICD_FILENAMES=$UNIFIED/panfrost_icd.aarch64.json" "session unified: VK_ICD_FILENAMES"
assert_line "$TMP/session-unified.out" "VKBRIDGE_SOCKET=$TMP/mali.sock" "session unified: VKBRIDGE_SOCKET"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_DRI3_IDLE_FENCE=1" "session unified: DRI3 idle fence"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_MTK_PROFILE=off" "session unified: MTK_PROFILE=off"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_MTK_BOOST=0" "session unified: MTK_BOOST=0"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_DDR_BOOST=0" "session unified: DDR_BOOST=0"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_MEM_GROUP=0" "session unified: MEM_GROUP=0"
assert_line "$TMP/session-unified.out" "PANVK_KBASE_POWERD=<unset>" "session unified: powerd unset"

# 4b. Unified lacks Panfrost GL -> legacy fallback, PanVK root still unified.
reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/lib/libgallium-26.3.0-devel.so" "$UNIFIED/lib/dri/panfrost_dri.so"
make_full_root "$LEGACY"
run_session_probe panfrost "$TMP/session-legacy.out"
assert_line "$TMP/session-legacy.out" "GPU_STACK=panfrost" "session legacy fallback: stays panfrost"
assert_line "$TMP/session-legacy.out" "PANFROST_ROOT=$LEGACY" "session legacy fallback: PANFROST_ROOT=legacy"
assert_line "$TMP/session-legacy.out" "PANVK_ROOT=$UNIFIED" "session legacy fallback: PANVK_ROOT=unified"
assert_line "$TMP/session-legacy.out" "LD_LIBRARY_PATH=$LEGACY/lib" "session legacy fallback: LD_LIBRARY_PATH"
assert_line "$TMP/session-legacy.out" "GALLIUM_DRIVER=panfrost" "session legacy fallback: GALLIUM_DRIVER=panfrost"
assert_line "$TMP/session-legacy.out" "VK_DRIVER_FILES=$UNIFIED/panfrost_icd.aarch64.json" \
    "session legacy fallback: VK uses unified ICD"

# 4c. Unified has only one of the two GL files -> legacy fallback.
reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/lib/dri/panfrost_dri.so"
make_full_root "$LEGACY"
run_session_probe panfrost "$TMP/session-partial.out"
assert_line "$TMP/session-partial.out" "PANFROST_ROOT=$LEGACY" "session partial unified falls back to legacy"

# 4d. No Panfrost GL anywhere but unified PanVK ICD exists -> panvk.
reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/lib/libgallium-26.3.0-devel.so" "$UNIFIED/lib/dri/panfrost_dri.so"
run_session_probe panfrost "$TMP/session-panvk.out"
assert_line "$TMP/session-panvk.out" "GPU_STACK=panvk" "session degrades panfrost -> panvk"
assert_line "$TMP/session-panvk.out" "GALLIUM_DRIVER=zink" "session panvk fallback: GALLIUM_DRIVER=zink"
assert_line "$TMP/session-panvk.out" "PANVK_ROOT=$UNIFIED" "session panvk fallback: PANVK_ROOT=unified"
assert_line "$TMP/session-panvk.out" "PANFROST_ROOT=<unset>" "session panvk fallback: PANFROST_ROOT unset"
assert_line "$TMP/session-panvk.out" "GSK_RENDERER=gl" "session panvk fallback: GSK_RENDERER=gl"

# 4e. Neither Panfrost GL nor PanVK ICD -> bridge.
reset_roots
run_session_probe panfrost "$TMP/session-bridge.out"
assert_line "$TMP/session-bridge.out" "GPU_STACK=bridge" "session degrades panfrost -> panvk -> bridge"
assert_line "$TMP/session-bridge.out" "GALLIUM_DRIVER=zink" "session bridge fallback: GALLIUM_DRIVER=zink"
assert_line "$TMP/session-bridge.out" "VK_DRIVER_FILES=/usr/share/vulkan/icd.d/90-droidbridge.json" \
    "session bridge fallback: VK droidbridge"

echo "== 5. u2604-gpu-stack behavioral probes =="
awk '/^write_gpu_stack\(\) \{/ { p=1 } p { print } p && /^\}$/ { exit }' "$GPU_STACK" \
    > "$TMP/gpu-stack-fn.orig"
sed \
    -e "s|/opt/u2604-panvk|$UNIFIED|g" \
    -e "s|/opt/u2604-panfrost-exp|$LEGACY|g" \
    "$TMP/gpu-stack-fn.orig" > "$TMP/gpu-stack-fn.sh"
cat > "$TMP/run-gpu-stack.sh" <<'EOS'
#!/usr/bin/env bash
set -euo pipefail
CONF="${TEST_CONF:?}"
restart_desktop_clean() { :; }
# shellcheck disable=SC1090
. "${1:?}"
write_gpu_stack "${2:?}"
EOS
chmod +x "$TMP/run-gpu-stack.sh"
run_gpu_stack() {
    local target=$1 out=$2
    env -i PATH="$PATH" TEST_CONF="$TMP/desktop.conf" \
        bash "$TMP/run-gpu-stack.sh" "$TMP/gpu-stack-fn.sh" "$target" > "$out" 2>&1
}

reset_roots
make_full_root "$UNIFIED"
make_full_root "$LEGACY"
: > "$TMP/desktop.conf"
if run_gpu_stack panfrost "$TMP/gs-unified.out"; then
    ok "gpu-stack accepts unified panfrost prefix"
else
    bad "gpu-stack accepts unified panfrost prefix"
fi
assert_contains "$TMP/desktop.conf" "GPU_STACK=panfrost" "gpu-stack writes GPU_STACK=panfrost (unified)"

reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/lib/libgallium-26.3.0-devel.so" "$UNIFIED/lib/dri/panfrost_dri.so"
make_full_root "$LEGACY"
if run_gpu_stack panfrost "$TMP/gs-legacy.out"; then
    ok "gpu-stack accepts legacy panfrost fallback"
else
    bad "gpu-stack accepts legacy panfrost fallback"
fi
assert_contains "$TMP/desktop.conf" "GPU_STACK=panfrost" "gpu-stack writes GPU_STACK=panfrost (legacy)"

reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/lib/libgallium-26.3.0-devel.so" "$UNIFIED/lib/dri/panfrost_dri.so"
if run_gpu_stack panfrost "$TMP/gs-missing.out"; then
    bad "gpu-stack rejects missing panfrost GL libs"
else
    ok "gpu-stack rejects missing panfrost GL libs"
fi
assert_contains "$TMP/gs-missing.out" "ERROR:" "gpu-stack missing GL prints ERROR"

reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/panfrost_icd.aarch64.json"
if run_gpu_stack panfrost "$TMP/gs-noicd.out"; then
    bad "gpu-stack rejects missing PanVK ICD"
else
    ok "gpu-stack rejects missing PanVK ICD"
fi
assert_contains "$TMP/gs-noicd.out" "ERROR:" "gpu-stack missing ICD prints ERROR"

echo "== 6. panfrost-run behavioral probes =="
sed \
    -e "s|/opt/u2604-panvk|$UNIFIED|g" \
    -e "s|/opt/u2604-panfrost-exp|$LEGACY|g" \
    "$PANFROST_RUN" > "$TMP/panfrost-run.sh"
chmod +x "$TMP/panfrost-run.sh"
cat > "$TMP/probe-env.sh" <<'EOS'
#!/usr/bin/env bash
for k in \
    PF_ROOT PANFROST_ROOT PANVK_ROOT GSK_RENDERER LD_LIBRARY_PATH LIBGL_DRIVERS_PATH GBM_BACKENDS_PATH \
    __EGL_VENDOR_LIBRARY_FILENAMES __GLX_VENDOR_LIBRARY_NAME GALLIUM_DRIVER \
    MESA_LOADER_DRIVER_OVERRIDE PANFROST_KBASE_GL_DEFAULT PANFROST_KBASE_DEVICE \
    PANVK_KBASE_DEVICE PAN_KMOD_RESTRICT_TO_BACKENDS VK_DRIVER_FILES \
    VK_ICD_FILENAMES VKBRIDGE_SOCKET PANVK_KBASE_DRI3_IDLE_FENCE \
    PANVK_KBASE_MTK_PROFILE PANVK_KBASE_MTK_BOOST PANVK_KBASE_DDR_BOOST \
    PANVK_KBASE_MEM_GROUP PANVK_KBASE_POWERD PANVK_KBASE_POWERD_SOCKET \
    PANVK_KBASE_POWERD_VERBOSE; do
    if [[ -v $k ]]; then
        printf '%s=%s\n' "$k" "${!k}"
    else
        printf '%s=<unset>\n' "$k"
    fi
done
EOS
chmod +x "$TMP/probe-env.sh"

reset_roots
make_full_root "$UNIFIED"
make_full_root "$LEGACY"
env -i PATH="$PATH" \
    LD_LIBRARY_PATH="$UNIFIED/lib:$LEGACY/lib:/custom/extra" \
    GALLIUM_DRIVER=zink MESA_LOADER_DRIVER_OVERRIDE=zink PANFROST_KBASE_GL_DEFAULT=zink \
    PANVK_KBASE_MTK_PROFILE=auto PANVK_KBASE_MTK_BOOST=1 PANVK_KBASE_DDR_BOOST=1 \
    PANVK_KBASE_MEM_GROUP=6 PANVK_KBASE_POWERD=/bad PANVK_KBASE_POWERD_SOCKET=bad \
    PANVK_KBASE_POWERD_VERBOSE=1 \
    "$TMP/panfrost-run.sh" "$TMP/probe-env.sh" > "$TMP/pr-unified.out"
assert_line "$TMP/pr-unified.out" "PF_ROOT=$UNIFIED" "panfrost-run unified: PF_ROOT"
assert_line "$TMP/pr-unified.out" "PANFROST_ROOT=$UNIFIED" "panfrost-run unified: PANFROST_ROOT"
assert_line "$TMP/pr-unified.out" "PANVK_ROOT=$UNIFIED" "panfrost-run unified: PANVK_ROOT"
assert_line "$TMP/pr-unified.out" "LD_LIBRARY_PATH=$UNIFIED/lib:/custom/extra" "panfrost-run unified: clean LD path"
assert_line "$TMP/pr-unified.out" "LIBGL_DRIVERS_PATH=$UNIFIED/lib/dri" "panfrost-run unified: LIBGL_DRIVERS_PATH"
assert_line "$TMP/pr-unified.out" "GBM_BACKENDS_PATH=$UNIFIED/lib/gbm" "panfrost-run unified: GBM_BACKENDS_PATH"
assert_line "$TMP/pr-unified.out" "__EGL_VENDOR_LIBRARY_FILENAMES=$UNIFIED/share/glvnd/egl_vendor.d/50_mesa.json" \
    "panfrost-run unified: EGL vendor json"
assert_line "$TMP/pr-unified.out" "GALLIUM_DRIVER=panfrost" "panfrost-run unified: overrides GALLIUM_DRIVER"
assert_line "$TMP/pr-unified.out" "MESA_LOADER_DRIVER_OVERRIDE=panfrost" "panfrost-run unified: loader override"
assert_line "$TMP/pr-unified.out" "PANFROST_KBASE_GL_DEFAULT=panfrost" "panfrost-run unified: GL default"
assert_line "$TMP/pr-unified.out" "GSK_RENDERER=gl" "panfrost-run unified: GSK_RENDERER=gl"
assert_line "$TMP/pr-unified.out" "PANFROST_KBASE_DEVICE=/dev/mali0" "panfrost-run unified: Panfrost device"
assert_line "$TMP/pr-unified.out" "PANVK_KBASE_DEVICE=/dev/mali0" "panfrost-run unified: PanVK device"
assert_line "$TMP/pr-unified.out" "PAN_KMOD_RESTRICT_TO_BACKENDS=kbase" "panfrost-run unified: restrict kbase"
assert_line "$TMP/pr-unified.out" "VK_DRIVER_FILES=$UNIFIED/panfrost_icd.aarch64.json" "panfrost-run unified: VK ICD"
assert_line "$TMP/pr-unified.out" "PANVK_KBASE_MTK_PROFILE=off" "panfrost-run unified: MTK_PROFILE=off"
assert_line "$TMP/pr-unified.out" "PANVK_KBASE_MTK_BOOST=0" "panfrost-run unified: MTK_BOOST=0"
assert_line "$TMP/pr-unified.out" "PANVK_KBASE_DDR_BOOST=0" "panfrost-run unified: DDR_BOOST=0"
assert_line "$TMP/pr-unified.out" "PANVK_KBASE_MEM_GROUP=0" "panfrost-run unified: MEM_GROUP=0"
assert_line "$TMP/pr-unified.out" "PANVK_KBASE_POWERD=<unset>" "panfrost-run unified: powerd unset"

reset_roots
make_full_root "$UNIFIED"
rm -f "$UNIFIED/lib/libgallium-26.3.0-devel.so" "$UNIFIED/lib/dri/panfrost_dri.so"
make_full_root "$LEGACY"
env -i PATH="$PATH" "$TMP/panfrost-run.sh" "$TMP/probe-env.sh" > "$TMP/pr-legacy.out"
assert_line "$TMP/pr-legacy.out" "PF_ROOT=$LEGACY" "panfrost-run legacy fallback: PF_ROOT"
assert_line "$TMP/pr-legacy.out" "LD_LIBRARY_PATH=$LEGACY/lib" "panfrost-run legacy fallback: LD_LIBRARY_PATH"
assert_line "$TMP/pr-legacy.out" "GALLIUM_DRIVER=panfrost" "panfrost-run legacy fallback: GALLIUM_DRIVER"
assert_line "$TMP/pr-legacy.out" "VK_DRIVER_FILES=$UNIFIED/panfrost_icd.aarch64.json" \
    "panfrost-run legacy fallback: VK uses unified ICD"

echo "== 7. Xwayland auto-glamor behavioral probes =="
cat > "$TMP/fake-real" <<'EOS'
#!/usr/bin/env bash
printf 'ARGS=%s\n' "$*"
printf 'DISPLAY=%s\n' "${DISPLAY-<unset>}"
printf 'NODEVICE_SELECT=%s\n' "${NODEVICE_SELECT-<unset>}"
EOS
chmod +x "$TMP/fake-real"
sed \
    -e "s|^REAL=/usr/bin/Xwayland.real$|REAL=\"$TMP/fake-real\"|" \
    -e "s|/usr/bin/Xwayland.bin|$TMP/fake-real|g" \
    -e "s|/opt/u2604-panvk|$UNIFIED|g" \
    -e "s|/opt/u2604-panfrost-exp|$LEGACY|g" \
    "$XWAYLAND" > "$TMP/xwayland.sh"
chmod +x "$TMP/xwayland.sh"

run_xwayland() {
    local out=$1
    shift
    env -i PATH="$PATH" "$@" "$TMP/xwayland.sh" :0 -rootless > "$out"
}

reset_roots
make_full_root "$UNIFIED"
run_xwayland "$TMP/xw-panvk.out" U2604_ACTIVE_GPU_STACK=panvk DISPLAY=:0
assert_line "$TMP/xw-panvk.out" "ARGS=:0 -rootless" "Xwayland panvk auto: glamor (no -shm)"
assert_line "$TMP/xw-panvk.out" "DISPLAY=<unset>" "Xwayland unsets DISPLAY"
assert_line "$TMP/xw-panvk.out" "NODEVICE_SELECT=1" "Xwayland exports NODEVICE_SELECT=1"

run_xwayland "$TMP/xw-panfrost-unified.out" U2604_ACTIVE_GPU_STACK=panfrost
assert_line "$TMP/xw-panfrost-unified.out" "ARGS=:0 -rootless" \
    "Xwayland panfrost unified auto: glamor (no -shm)"

rm -f "$UNIFIED/lib/libgallium-26.3.0-devel.so" "$UNIFIED/lib/dri/panfrost_dri.so"
make_full_root "$LEGACY"
run_xwayland "$TMP/xw-panfrost-legacy.out" U2604_ACTIVE_GPU_STACK=panfrost
assert_line "$TMP/xw-panfrost-legacy.out" "ARGS=:0 -rootless" \
    "Xwayland panfrost legacy auto: glamor (no -shm)"

rm -f "$LEGACY/lib/libgallium-26.3.0-devel.so" "$LEGACY/lib/dri/panfrost_dri.so"
run_xwayland "$TMP/xw-panfrost-missing.out" U2604_ACTIVE_GPU_STACK=panfrost
assert_line "$TMP/xw-panfrost-missing.out" "ARGS=:0 -rootless -shm" \
    "Xwayland panfrost without GL libs: falls back to -shm"

reset_roots
make_full_root "$UNIFIED"
run_xwayland "$TMP/xw-bridge.out" U2604_ACTIVE_GPU_STACK=bridge
assert_line "$TMP/xw-bridge.out" "ARGS=:0 -rootless -shm" "Xwayland bridge auto: -shm"

run_xwayland "$TMP/xw-panvk-force-shm.out" U2604_ACTIVE_GPU_STACK=panvk U2604_XWAYLAND_SHM=1
assert_line "$TMP/xw-panvk-force-shm.out" "ARGS=:0 -rootless -shm" "Xwayland explicit SHM=1: -shm"

run_xwayland "$TMP/xw-bridge-force-glamor.out" U2604_ACTIVE_GPU_STACK=bridge U2604_XWAYLAND_SHM=0
assert_line "$TMP/xw-bridge-force-glamor.out" "ARGS=:0 -rootless" "Xwayland explicit SHM=0: glamor"

rm -f "$UNIFIED/lib/libvulkan_panfrost.so"
run_xwayland "$TMP/xw-panvk-missing.out" U2604_ACTIVE_GPU_STACK=panvk
assert_line "$TMP/xw-panvk-missing.out" "ARGS=:0 -rootless -shm" \
    "Xwayland panvk without PanVK lib: falls back to -shm"

echo
echo "================ tests: $pass passed, $fail failed ================"
[ "$fail" -eq 0 ]

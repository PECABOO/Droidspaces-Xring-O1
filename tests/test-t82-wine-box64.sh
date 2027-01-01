#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test-t82-wine-box64.sh — verifies wine64-box PanVK defaults, Box64 v0.4.5
# binary selection, ARMv9.2/VA39 Dynarec profiles, DXVK_STATE_CACHE, and
# user env-override precedence. Pure mock test; never touches a device.

set -euo pipefail

REPO_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
WINE64_BOX="$REPO_ROOT/container/wine/bin/wine64-box"
WINE_MALI="$REPO_ROOT/container/wine/bin/wine-mali"
README="$REPO_ROOT/container/wine/box64/README-u2604.md"
TEST_SELF="$REPO_ROOT/tests/test-t82-wine-box64.sh"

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
assert_eq() {
    local desc=$1 got=$2 want=$3
    if [ "$got" = "$want" ]; then
        ok "$desc"
    else
        bad "$desc (got='$got' want='$want')"
    fi
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t82-test.XXXXXX")
trap 'rm -rf -- "$TMP"' EXIT

echo "== 0. syntax / shellcheck / privacy =="
for f in "$WINE64_BOX" "$WINE_MALI" "$TEST_SELF"; do
    if bash -n "$f"; then ok "bash -n $(basename "$f")"; else bad "bash -n $(basename "$f")"; fi
done
if command -v shellcheck >/dev/null 2>&1; then
    for f in "$WINE64_BOX" "$WINE_MALI" "$TEST_SELF"; do
        if shellcheck -S warning "$f"; then
            ok "shellcheck -S warning $(basename "$f")"
        else
            bad "shellcheck -S warning $(basename "$f")"
        fi
    done
else
    echo "  [info] shellcheck not installed"
fi

LEAK_PAT='/ho''me/hu'
for f in "$WINE64_BOX" "$WINE_MALI" "$README"; do
    if grep -q "$LEAK_PAT" "$f"; then
        bad "$(basename "$f") contains host home path"
    else
        ok "$(basename "$f") has zero host home paths"
    fi
done

# Create mock PanVK root, fake box64 binary that dumps env + args, fake wine.
MOCK_PANVK="$TMP/panvk"
mkdir -p "$MOCK_PANVK/lib/dri" "$MOCK_PANVK/share/vulkan/icd.d" "$TMP/home" "$TMP/cache"
echo '{}' > "$MOCK_PANVK/share/vulkan/icd.d/panfrost_icd.aarch64.json"
ln -s share/vulkan/icd.d/panfrost_icd.aarch64.json "$MOCK_PANVK/panfrost_icd.aarch64.json"

MOCK_BOX64="$TMP/mock-box64"
cat > "$MOCK_BOX64" <<'EOF'
#!/usr/bin/env bash
printf 'BOX64_BIN_USED=%s\n' "$0"
printf 'EXEC_ARGS=%s\n' "$*"
env | sort
EOF
chmod +x "$MOCK_BOX64"

MOCK_BOX64_ALT="$TMP/mock-box64-alt"
cp "$MOCK_BOX64" "$MOCK_BOX64_ALT"

MOCK_WINE="$TMP/mock-wine"
touch "$MOCK_WINE"

run_mock() {
    env -i \
        PATH=/usr/bin:/bin \
        HOME="$TMP/home" \
        XDG_CACHE_HOME="$TMP/cache" \
        PANVK_ROOT="$MOCK_PANVK" \
        U2604_BOX64_BIN="$MOCK_BOX64" \
        WINE_X64_BIN="$MOCK_WINE" \
        "$@" \
        bash "$WINE64_BOX" hello.exe --flag
}

get_var() {
    local out=$1 key=$2
    printf '%s\n' "$out" | awk -F= -v k="$key" '$1 == k { print substr($0, length(k) + 2); exit }'
}

echo "== 1. default (balanced) PanVK & DXVK cache resolution =="
OUT=$(run_mock)
assert_eq "default VK_DRIVER_FILES is panfrost ICD" \
    "$(get_var "$OUT" VK_DRIVER_FILES)" "$MOCK_PANVK/panfrost_icd.aarch64.json"
assert_eq "default VK_ICD_FILENAMES is panfrost ICD" \
    "$(get_var "$OUT" VK_ICD_FILENAMES)" "$MOCK_PANVK/panfrost_icd.aarch64.json"
assert_eq "default LD_LIBRARY_PATH is panvk lib" \
    "$(get_var "$OUT" LD_LIBRARY_PATH)" "$MOCK_PANVK/lib"
assert_eq "default LIBGL_DRIVERS_PATH is panvk dri" \
    "$(get_var "$OUT" LIBGL_DRIVERS_PATH)" "$MOCK_PANVK/lib/dri"
assert_eq "default OpenGL driver is Native Panfrost" \
    "$(get_var "$OUT" GALLIUM_DRIVER)" "panfrost"
assert_eq "default Mesa loader override is Native Panfrost" \
    "$(get_var "$OUT" MESA_LOADER_DRIVER_OVERRIDE)" "panfrost"
assert_eq "default PANFROST_KBASE_GL_DEFAULT is panfrost" \
    "$(get_var "$OUT" PANFROST_KBASE_GL_DEFAULT)" "panfrost"
assert_eq "default PANFROST_ROOT is PanVK unified root" \
    "$(get_var "$OUT" PANFROST_ROOT)" "$MOCK_PANVK"
assert_eq "default PANFROST_KBASE_DEVICE is /dev/mali0" \
    "$(get_var "$OUT" PANFROST_KBASE_DEVICE)" "/dev/mali0"
assert_eq "default DXVK_STATE_CACHE=1" "$(get_var "$OUT" DXVK_STATE_CACHE)" "1"
assert_eq "default DXVK_STATE_CACHE_PATH" \
    "$(get_var "$OUT" DXVK_STATE_CACHE_PATH)" "$TMP/cache/dxvk-state-cache"
if [ -d "$TMP/cache/dxvk-state-cache" ]; then
    ok "DXVK_STATE_CACHE_PATH directory created"
else
    bad "DXVK_STATE_CACHE_PATH directory created"
fi
assert_eq "default MESA_SHADER_CACHE_MAX_SIZE=2G" \
    "$(get_var "$OUT" MESA_SHADER_CACHE_MAX_SIZE)" "2G"
assert_eq "no legacy BOX64_SSE41 exported" "$(get_var "$OUT" BOX64_SSE41)" ""
assert_eq "default BOX64_SSE42=1" "$(get_var "$OUT" BOX64_SSE42)" "1"
assert_eq "balanced STRONGMEM=1" "$(get_var "$OUT" BOX64_DYNAREC_STRONGMEM)" "1"
assert_eq "balanced BIGBLOCK=2" "$(get_var "$OUT" BOX64_DYNAREC_BIGBLOCK)" "2"
assert_eq "balanced CALLRET=1" "$(get_var "$OUT" BOX64_DYNAREC_CALLRET)" "1"
assert_eq "balanced FORWARD=512" "$(get_var "$OUT" BOX64_DYNAREC_FORWARD)" "512"
assert_eq "balanced SAFEFLAGS=1" "$(get_var "$OUT" BOX64_DYNAREC_SAFEFLAGS)" "1"
assert_eq "balanced NATIVEFLAGS=1" "$(get_var "$OUT" BOX64_DYNAREC_NATIVEFLAGS)" "1"
assert_eq "balanced FASTNAN=1" "$(get_var "$OUT" BOX64_DYNAREC_FASTNAN)" "1"
assert_eq "balanced FASTROUND=1" "$(get_var "$OUT" BOX64_DYNAREC_FASTROUND)" "1"
assert_eq "balanced WAIT=1" "$(get_var "$OUT" BOX64_DYNAREC_WAIT)" "1"
assert_eq "balanced ALIGNED_ATOMICS=0" "$(get_var "$OUT" BOX64_DYNAREC_ALIGNED_ATOMICS)" "0"
assert_eq "BOX64_MMAP32 left unset for VA39 64-bit" "$(get_var "$OUT" BOX64_MMAP32)" ""
assert_eq "args forwarded to wine" "$(get_var "$OUT" EXEC_ARGS)" "$MOCK_WINE hello.exe --flag"
assert_eq "wine64-box exports BOX64 matching resolved binary" "$(get_var "$OUT" BOX64)" "$MOCK_BOX64"

# Verify wineserver-box honors BOX64 and U2604_BOX64_BIN
WINESERVER_BOX="$REPO_ROOT/container/wine/bin/wineserver-box"
WS_MOCK="$TMP/mock-wineserver"
touch "$WS_MOCK"
chmod +x "$WS_MOCK"
WS_OUT=$(env -i PATH=/usr/bin:/bin U2604_BOX64_BIN="$MOCK_BOX64" WINESERVER_BIN="$WS_MOCK" sh "$WINESERVER_BOX" -p0)
assert_eq "wineserver-box honors U2604_BOX64_BIN" "$(get_var "$WS_OUT" BOX64_BIN_USED)" "$MOCK_BOX64"
WS_OUT2=$(env -i PATH=/usr/bin:/bin BOX64="$MOCK_BOX64_ALT" WINESERVER_BIN="$WS_MOCK" sh "$WINESERVER_BOX" -w)
assert_eq "wineserver-box honors exported BOX64" "$(get_var "$WS_OUT2" BOX64_BIN_USED)" "$MOCK_BOX64_ALT"

if printf '%s\n' "$OUT" | grep -Eq '90-droidbridge|/opt/mali-stack|kopper'; then
    bad "default output must not reference 90-droidbridge, /opt/mali-stack, or kopper"
else
    ok "default output free of legacy 90-droidbridge / mali-stack / kopper"
fi

echo "== 2. profiles: perf, compat, raw, invalid =="
OUT_PERF=$(run_mock U2604_BOX64_PROFILE=perf)
assert_eq "perf STRONGMEM=0" "$(get_var "$OUT_PERF" BOX64_DYNAREC_STRONGMEM)" "0"
assert_eq "perf BIGBLOCK=3" "$(get_var "$OUT_PERF" BOX64_DYNAREC_BIGBLOCK)" "3"
assert_eq "perf FORWARD=1024" "$(get_var "$OUT_PERF" BOX64_DYNAREC_FORWARD)" "1024"
assert_eq "perf SAFEFLAGS=0" "$(get_var "$OUT_PERF" BOX64_DYNAREC_SAFEFLAGS)" "0"
assert_eq "perf ALIGNED_ATOMICS=1" "$(get_var "$OUT_PERF" BOX64_DYNAREC_ALIGNED_ATOMICS)" "1"

OUT_COMPAT=$(run_mock U2604_BOX64_PROFILE=compat)
assert_eq "compat STRONGMEM=1" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_STRONGMEM)" "1"
assert_eq "compat BIGBLOCK=1" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_BIGBLOCK)" "1"
assert_eq "compat CALLRET=0" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_CALLRET)" "0"
assert_eq "compat FORWARD=128" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_FORWARD)" "128"
assert_eq "compat SAFEFLAGS=2" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_SAFEFLAGS)" "2"
assert_eq "compat NATIVEFLAGS=0" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_NATIVEFLAGS)" "0"
assert_eq "compat FASTNAN=0" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_FASTNAN)" "0"
assert_eq "compat FASTROUND=0" "$(get_var "$OUT_COMPAT" BOX64_DYNAREC_FASTROUND)" "0"

OUT_RAW=$(run_mock U2604_BOX64_PROFILE=raw)
assert_eq "raw leaves BOX64_DYNAREC_BIGBLOCK unset" "$(get_var "$OUT_RAW" BOX64_DYNAREC_BIGBLOCK)" ""
assert_eq "raw leaves BOX64_DYNAREC_STRONGMEM unset" "$(get_var "$OUT_RAW" BOX64_DYNAREC_STRONGMEM)" ""
assert_eq "raw keeps BOX64_DYNAREC=1" "$(get_var "$OUT_RAW" BOX64_DYNAREC)" "1"

if run_mock U2604_BOX64_PROFILE=bogus >/dev/null 2>&1; then
    bad "invalid U2604_BOX64_PROFILE should exit non-zero"
else
    ok "invalid U2604_BOX64_PROFILE rejected"
fi

echo "== 3. caller env-override precedence =="
OUT_OVR=$(run_mock \
    VK_DRIVER_FILES=/custom/icd.json \
    VK_ICD_FILENAMES=/custom/icd2.json \
    LD_LIBRARY_PATH=/custom/lib \
    DXVK_STATE_CACHE=0 \
    DXVK_STATE_CACHE_PATH=/custom/dxvk-cache \
    MESA_SHADER_CACHE_MAX_SIZE=512M \
    U2604_BOX64_PROFILE=perf \
    BOX64_DYNAREC_STRONGMEM=2 \
    BOX64_DYNAREC_BIGBLOCK=1 \
    BOX64_BIN="$MOCK_BOX64_ALT" \
    U2604_BOX64_BIN="$MOCK_BOX64_ALT")
assert_eq "VK_DRIVER_FILES override wins" "$(get_var "$OUT_OVR" VK_DRIVER_FILES)" "/custom/icd.json"
assert_eq "VK_ICD_FILENAMES override wins" "$(get_var "$OUT_OVR" VK_ICD_FILENAMES)" "/custom/icd2.json"
assert_eq "LD_LIBRARY_PATH prepends panvk lib and preserves caller path" \
    "$(get_var "$OUT_OVR" LD_LIBRARY_PATH)" "$MOCK_PANVK/lib:/custom/lib"
assert_eq "DXVK_STATE_CACHE override wins" "$(get_var "$OUT_OVR" DXVK_STATE_CACHE)" "0"
assert_eq "DXVK_STATE_CACHE_PATH override wins" \
    "$(get_var "$OUT_OVR" DXVK_STATE_CACHE_PATH)" "/custom/dxvk-cache"
assert_eq "MESA_SHADER_CACHE_MAX_SIZE override wins" \
    "$(get_var "$OUT_OVR" MESA_SHADER_CACHE_MAX_SIZE)" "512M"
assert_eq "BOX64_DYNAREC_STRONGMEM override wins over perf" \
    "$(get_var "$OUT_OVR" BOX64_DYNAREC_STRONGMEM)" "2"
assert_eq "BOX64_DYNAREC_BIGBLOCK override wins over perf" \
    "$(get_var "$OUT_OVR" BOX64_DYNAREC_BIGBLOCK)" "1"
assert_eq "U2604_BOX64_BIN override wins" "$(get_var "$OUT_OVR" BOX64_BIN_USED)" "$MOCK_BOX64_ALT"

OUT_GL_OVR=$(run_mock GALLIUM_DRIVER=zink MESA_LOADER_DRIVER_OVERRIDE=zink \
    PANFROST_KBASE_GL_DEFAULT=zink PANFROST_ROOT=/custom/panfrost)
assert_eq "GALLIUM_DRIVER override wins" "$(get_var "$OUT_GL_OVR" GALLIUM_DRIVER)" "zink"
assert_eq "MESA_LOADER_DRIVER_OVERRIDE override wins" \
    "$(get_var "$OUT_GL_OVR" MESA_LOADER_DRIVER_OVERRIDE)" "zink"
assert_eq "PANFROST_KBASE_GL_DEFAULT override wins" \
    "$(get_var "$OUT_GL_OVR" PANFROST_KBASE_GL_DEFAULT)" "zink"
assert_eq "PANFROST_ROOT override wins" "$(get_var "$OUT_GL_OVR" PANFROST_ROOT)" "/custom/panfrost"

echo "== 4. fallback ICD path under share/vulkan/icd.d =="
rm -f "$MOCK_PANVK/panfrost_icd.aarch64.json"
OUT_FB=$(run_mock)
assert_eq "fallback ICD resolves to share/vulkan/icd.d/panfrost_icd.aarch64.json" \
    "$(get_var "$OUT_FB" VK_DRIVER_FILES)" \
    "$MOCK_PANVK/share/vulkan/icd.d/panfrost_icd.aarch64.json"

echo "== 5. static guard on wine64-box (no legacy defaults) =="
if grep -v '^[[:space:]]*#' "$WINE64_BOX" | grep -Eq '90-droidbridge|/opt/mali-stack|kopper|BOX64_SSE41='; then
    bad "wine64-box contains legacy default reference"
else
    ok "wine64-box free of legacy 90-droidbridge / mali-stack / kopper / BOX64_SSE41 defaults"
fi
if grep -v '^[[:space:]]*#' "$WINE_MALI" | grep -Eq '90-droidbridge|/opt/mali-stack|kopper|GALLIUM_DRIVER=zink|MESA_LOADER_DRIVER_OVERRIDE=zink'; then
    bad "wine-mali contains legacy bridge/Zink defaults"
else
    ok "wine-mali routes OpenGL to Native Panfrost while keeping PanVK Vulkan"
fi

echo "== Summary: $pass passed, $fail failed =="
[ "$fail" -eq 0 ]

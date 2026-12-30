#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test-t84-t94-gpu-chromium.sh — PC verification for:
# - T94: Chromium dynamic /dev/shm guard (container/desktop-config/etc/chromium.d/u2604-wayland)
# - T84: Headless ABBA GPU benchmark harness (container/panvk/u2604-gpu-bench-ab.sh)

set -euo pipefail

REPO_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
CHROMIUM_CFG="$REPO_ROOT/container/desktop-config/etc/chromium.d/u2604-wayland"
BENCH_SH="$REPO_ROOT/container/panvk/u2604-gpu-bench-ab.sh"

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
    if [ "$got" = "$want" ]; then ok "$desc"; else bad "$desc (got=$got want=$want)"; fi
}
assert_contains() {
    local desc=$1 haystack=$2 needle=$3
    if printf '%s' "$haystack" | grep -qF -- "$needle"; then ok "$desc"; else bad "$desc (missing '$needle' in '$haystack')"; fi
}
assert_not_contains() {
    local desc=$1 haystack=$2 needle=$3
    if printf '%s' "$haystack" | grep -qF -- "$needle"; then bad "$desc (unexpected '$needle' in '$haystack')"; else ok "$desc"; fi
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-t84-t94.XXXXXX")
trap 'rm -rf -- "$TMP"' EXIT

echo "== 0. Syntax & lint =="
sh -n "$CHROMIUM_CFG" && ok "sh -n u2604-wayland" || bad "sh -n u2604-wayland"
if command -v dash >/dev/null 2>&1; then
    dash -n "$CHROMIUM_CFG" && ok "dash -n u2604-wayland" || bad "dash -n u2604-wayland"
fi
bash -n "$BENCH_SH" && ok "bash -n u2604-gpu-bench-ab.sh" || bad "bash -n u2604-gpu-bench-ab.sh"
if command -v shellcheck >/dev/null 2>&1; then
    shellcheck -s sh -S warning -e SC1113 "$CHROMIUM_CFG" && ok "shellcheck -s sh u2604-wayland" || bad "shellcheck -s sh u2604-wayland"
    shellcheck -S warning "$BENCH_SH" && ok "shellcheck u2604-gpu-bench-ab.sh" || bad "shellcheck u2604-gpu-bench-ab.sh"
fi

echo "== 1. T94 Chromium dynamic /dev/shm guard (POSIX sh) =="
SHM_OK="$TMP/shm-ok"
mkdir -p "$SHM_OK"
DF_MOCK="$TMP/df-bin"
mkdir -p "$DF_MOCK"

write_mock_df() {
    local mode=$1 val=${2:-0}
    cat > "$DF_MOCK/df" <<EOF
#!/bin/sh
if [ "$mode" = "fail" ]; then
    exit 1
fi
printf 'Filesystem 1048576-blocks Used Available Capacity Mounted on\n'
printf 'tmpfs 2048 100 %s 5%% /dev/shm\n' "$val"
EOF
    chmod +x "$DF_MOCK/df"
}

run_chromium_cfg() {
    local shm_dir=$1 override=${2:-} min_mb=${3:-}
    env -i PATH="$DF_MOCK:/usr/bin:/bin" CHROMIUM_FLAGS="" \
        U2604_CHROMIUM_PANVK=0 \
        U2604_CHROMIUM_SHM_DIR="$shm_dir" \
        ${override:+U2604_CHROMIUM_DISABLE_DEV_SHM="$override"} \
        ${min_mb:+U2604_CHROMIUM_SHM_MIN_MB="$min_mb"} \
        sh -c ". \"$CHROMIUM_CFG\" && printf '%s' \"\$CHROMIUM_FLAGS\""
}

write_mock_df ok 1024
flags=$(run_chromium_cfg "$SHM_OK")
assert_not_contains "healthy /dev/shm (1024 MiB) omits --disable-dev-shm-usage" "$flags" "--disable-dev-shm-usage"
assert_contains "preserves --ozone-platform=wayland" "$flags" "--ozone-platform=wayland"
assert_contains "preserves ANGLE-Vulkan flags" "$flags" "--use-angle=vulkan"

write_mock_df ok 512
flags=$(run_chromium_cfg "$SHM_OK")
assert_not_contains "exact threshold (512 MiB) omits --disable-dev-shm-usage" "$flags" "--disable-dev-shm-usage"

write_mock_df ok 511
flags=$(run_chromium_cfg "$SHM_OK")
assert_contains "below threshold (511 MiB) adds --disable-dev-shm-usage" "$flags" "--disable-dev-shm-usage"

write_mock_df fail
flags=$(run_chromium_cfg "$SHM_OK")
assert_contains "df failure falls back to --disable-dev-shm-usage" "$flags" "--disable-dev-shm-usage"

write_mock_df ok 1024
flags=$(run_chromium_cfg "$TMP/does-not-exist")
assert_contains "missing /dev/shm falls back to --disable-dev-shm-usage" "$flags" "--disable-dev-shm-usage"

write_mock_df ok 256
flags=$(run_chromium_cfg "$SHM_OK" "" 200)
assert_not_contains "custom min_mb=200 with 256 MiB omits flag" "$flags" "--disable-dev-shm-usage"

write_mock_df ok 1024
flags=$(run_chromium_cfg "$SHM_OK" 1)
assert_contains "explicit U2604_CHROMIUM_DISABLE_DEV_SHM=1 forces flag" "$flags" "--disable-dev-shm-usage"

write_mock_df ok 64
flags=$(run_chromium_cfg "$SHM_OK" 0)
assert_not_contains "explicit U2604_CHROMIUM_DISABLE_DEV_SHM=0 omits flag" "$flags" "--disable-dev-shm-usage"

echo "== 2. T84 GPU ABBA benchmark harness =="
dry_out=$("$BENCH_SH" --dry-run --repeats 1)
assert_contains "dry-run includes gl-zink-vs-panfrost" "$dry_out" "gl-zink-vs-panfrost"
assert_contains "dry-run includes PANFROST_KBASE_SYNC_FD=1" "$dry_out" "PANFROST_KBASE_SYNC_FD=1"
assert_contains "dry-run includes PANFROST_KBASE_FAST_BATCH_4K=1" "$dry_out" "PANFROST_KBASE_FAST_BATCH_4K=1"
assert_contains "dry-run includes PANVK_KBASE_MSRTSS=1" "$dry_out" "PANVK_KBASE_MSRTSS=1"
assert_contains "dry-run includes PANVK_KBASE_WLS_PAD=0" "$dry_out" "PANVK_KBASE_WLS_PAD=0"

MOCK_BENCH="$TMP/mock-bench"
OUT_DIR="$TMP/bench-out"
ENV_LOG="$TMP/env.log"
mkdir -p "$MOCK_BENCH" "$OUT_DIR"
: > "$ENV_LOG"

cat > "$MOCK_BENCH/glmark2" <<EOF
#!/bin/sh
echo "GL|GALLIUM=\${GALLIUM_DRIVER:-}|MLDO=\${MESA_LOADER_DRIVER_OVERRIDE:-}|DEF=\${PANFROST_KBASE_GL_DEFAULT:-}|SYNC=\${PANFROST_KBASE_SYNC_FD:-}|FB4K=\${PANFROST_KBASE_FAST_BATCH_4K:-}|MSRTSS=\${PANVK_KBASE_MSRTSS:-}" >> "$ENV_LOG"
if [ "\${GALLIUM_DRIVER:-}" = "panfrost" ]; then
    echo "glmark2 Score: 1200"
else
    echo "glmark2 Score: 1000"
fi
EOF
chmod +x "$MOCK_BENCH/glmark2"

cat > "$MOCK_BENCH/vkmark" <<EOF
#!/bin/sh
echo "VK|MSRTSS=\${PANVK_KBASE_MSRTSS:-}|WLSPAD=\${PANVK_KBASE_WLS_PAD:-}|GALLIUM=\${GALLIUM_DRIVER:-}|MLDO=\${MESA_LOADER_DRIVER_OVERRIDE:-}" >> "$ENV_LOG"
if [ "\${PANVK_KBASE_MSRTSS:-}" = "1" ]; then
    echo "vkmark Score: 2200"
elif [ "\${PANVK_KBASE_WLS_PAD:-}" = "0" ]; then
    echo "vkmark Score: 1900"
else
    echo "vkmark Score: 2000"
fi
EOF
chmod +x "$MOCK_BENCH/vkmark"

# Pre-pollute caller env to prove strict env isolation per trial
GALLIUM_DRIVER=llvmpipe MESA_LOADER_DRIVER_OVERRIDE=zink PANVK_KBASE_MSRTSS=99 PANVK_KBASE_WLS_PAD=99 \
    "$BENCH_SH" --mock-bin-dir "$MOCK_BENCH" --gl-bin glmark2 --vk-bin vkmark --out-dir "$OUT_DIR" --repeats 1 >/dev/null

[ -f "$OUT_DIR/report.md" ] && ok "report.md generated" || bad "report.md generated"
[ -f "$OUT_DIR/report.json" ] && ok "report.json generated" || bad "report.json generated"

python3 - "$OUT_DIR/report.json" "$ENV_LOG" <<'PY'
import json, sys
report = json.load(open(sys.argv[1]))
gl = report["matrices"]["gl-zink-vs-panfrost"]["variants"]
assert gl["zink"]["median"] == 1000.0, gl
assert gl["native-panfrost"]["median"] == 1200.0, gl
assert gl["native-panfrost"]["delta_pct"] == 20.0, gl
vk_m = report["matrices"]["vk-default-vs-msrtss1"]["variants"]
assert vk_m["panvk-default"]["median"] == 2000.0, vk_m
assert vk_m["panvk-msrtss1"]["delta_pct"] == 10.0, vk_m
vk_w = report["matrices"]["vk-default-vs-wlspad0"]["variants"]
assert vk_w["panvk-wlspad0"]["delta_pct"] == -5.0, vk_w

env_lines = [l.strip() for l in open(sys.argv[2]) if l.strip()]
# ABBA order: 4 GL + 4 VK(msrtss) + 4 VK(wlspad) = 12 trials
assert len(env_lines) == 12, len(env_lines)
assert env_lines[0] == "GL|GALLIUM=zink|MLDO=zink|DEF=zink|SYNC=|FB4K=|MSRTSS=", env_lines[0]
assert env_lines[1] == "GL|GALLIUM=panfrost|MLDO=panfrost|DEF=panfrost|SYNC=1|FB4K=1|MSRTSS=", env_lines[1]
assert env_lines[2] == "GL|GALLIUM=panfrost|MLDO=panfrost|DEF=panfrost|SYNC=1|FB4K=1|MSRTSS=", env_lines[2]
assert env_lines[3] == "GL|GALLIUM=zink|MLDO=zink|DEF=zink|SYNC=|FB4K=|MSRTSS=", env_lines[3]
assert env_lines[4] == "VK|MSRTSS=|WLSPAD=|GALLIUM=|MLDO=", env_lines[4]
assert env_lines[5] == "VK|MSRTSS=1|WLSPAD=|GALLIUM=|MLDO=", env_lines[5]
assert env_lines[8] == "VK|MSRTSS=|WLSPAD=|GALLIUM=|MLDO=", env_lines[8]
assert env_lines[9] == "VK|MSRTSS=|WLSPAD=0|GALLIUM=|MLDO=", env_lines[9]
PY
ok "ABBA env isolation, ordering, and delta% math verified"

# Verify non-zero failure when benchmark binary fails
cat > "$MOCK_BENCH/vkmark-fail" <<'EOF'
#!/bin/sh
echo "boom" >&2
exit 42
EOF
chmod +x "$MOCK_BENCH/vkmark-fail"
if "$BENCH_SH" --mock-bin-dir "$MOCK_BENCH" --suite vk --vk-bin vkmark-fail >/dev/null 2>&1; then
    bad "failing benchmark binary should exit non-zero"
else
    ok "failing benchmark binary exits non-zero"
fi

# Verify non-zero failure on unparseable score
cat > "$MOCK_BENCH/vkmark-garbage" <<'EOF'
#!/bin/sh
echo "no score here"
EOF
chmod +x "$MOCK_BENCH/vkmark-garbage"
if "$BENCH_SH" --mock-bin-dir "$MOCK_BENCH" --suite vk --vk-bin vkmark-garbage >/dev/null 2>&1; then
    bad "unparseable score should exit non-zero"
else
    ok "unparseable score exits non-zero"
fi

echo "== 3. Zero host home-path leaks in owned files =="
HOME_NEEDLE='/home/''hu'
if grep -rnF "$HOME_NEEDLE" "$CHROMIUM_CFG" "$BENCH_SH" "$REPO_ROOT/tests/test-t84-t94-gpu-chromium.sh" >/dev/null 2>&1; then
    bad "found host home-path leak in owned files"
else
    ok "zero host home-path leaks in owned files"
fi

echo
printf 'T84+T94 summary: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]

#!/usr/bin/env bash
#
# test-mtk-disable.sh — verifies that the XRING O1 desktop session and
# panvk-run / panfrost-run wrappers explicitly disable MediaTek-only Mesa
# powerd / sysfs probing:
#   PANVK_KBASE_MTK_PROFILE=off
#   PANVK_KBASE_MTK_BOOST=0
#   PANVK_KBASE_DDR_BOOST=0
#   PANVK_KBASE_MEM_GROUP=0
#   PANVK_KBASE_POWERD{,_SOCKET,_VERBOSE} unset
#
# Behavioral checks execute a probe under panvk-run / panfrost-run and under
# the extracted GPU_STACK branches of ubuntu2604-desktop-session. Runs on PC
# in a temp dir; never touches a device or system path.

set -euo pipefail

STAGE_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
SESSION="$STAGE_ROOT/container/desktop-config/usr/local/bin/ubuntu2604-desktop-session"
PANVK_RUN="$STAGE_ROOT/container/panvk/panvk-run"
PANFROST_RUN="$STAGE_ROOT/container/panvk/panfrost-run"
TEST_SELF="$STAGE_ROOT/tests/test-mtk-disable.sh"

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
assert_count() {
    local desc=$1 got=$2 want=$3
    if [ "$got" = "$want" ]; then ok "$desc"; else bad "$desc (got=$got want=$want)"; fi
}

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-mtk-disable-test.XXXXXX")
trap 'rm -rf -- "$TMP"' EXIT

echo "== 0. syntax / shellcheck =="
for f in "$SESSION" "$PANVK_RUN" "$PANFROST_RUN" "$TEST_SELF"; do
    if bash -n "$f"; then ok "bash -n $(basename "$f")"; else bad "bash -n $(basename "$f")"; fi
done
if command -v shellcheck >/dev/null 2>&1; then
    for f in "$SESSION" "$PANVK_RUN" "$PANFROST_RUN" "$TEST_SELF"; do
        if shellcheck -S warning "$f"; then
            ok "shellcheck -S warning $(basename "$f")"
        else
            bad "shellcheck -S warning $(basename "$f")"
        fi
    done
else
    echo "  [info] shellcheck not installed"
fi

echo "== 1. static contract in all three scripts =="
for f in "$SESSION" "$PANVK_RUN" "$PANFROST_RUN"; do
    base=$(basename "$f")
    if grep -Eq '^[[:space:]]*export PANVK_KBASE_MTK_PROFILE=["'\'']?off["'\'']?[[:space:]]*$' "$f"; then
        ok "$base sets PANVK_KBASE_MTK_PROFILE=off"
    else
        bad "$base sets PANVK_KBASE_MTK_PROFILE=off"
    fi
    if grep -Eq '^[[:space:]]*export PANVK_KBASE_MTK_BOOST=["'\'']?0["'\'']?[[:space:]]*$' "$f"; then
        ok "$base sets PANVK_KBASE_MTK_BOOST=0"
    else
        bad "$base sets PANVK_KBASE_MTK_BOOST=0"
    fi
    if grep -Eq '^[[:space:]]*export PANVK_KBASE_DDR_BOOST=["'\'']?0["'\'']?[[:space:]]*$' "$f"; then
        ok "$base sets PANVK_KBASE_DDR_BOOST=0"
    else
        bad "$base sets PANVK_KBASE_DDR_BOOST=0"
    fi
    if grep -Eq '^[[:space:]]*export PANVK_KBASE_MEM_GROUP=["'\'']?0["'\'']?[[:space:]]*$' "$f"; then
        ok "$base sets PANVK_KBASE_MEM_GROUP=0"
    else
        bad "$base sets PANVK_KBASE_MEM_GROUP=0"
    fi
    if grep -q 'unset PANVK_KBASE_POWERD' "$f" || grep -q 'PANVK_KBASE_POWERD PANVK_KBASE_POWERD_SOCKET' "$f"; then
        ok "$base unsets/clears PANVK_KBASE_POWERD*"
    else
        bad "$base unsets/clears PANVK_KBASE_POWERD*"
    fi
done
assert_count "desktop session has 2 panvk/panfrost MTK_PROFILE exports" \
    "$(grep -Ec '^[[:space:]]*export PANVK_KBASE_MTK_PROFILE=["'\'']?off' "$SESSION")" "2"
assert_count "desktop session has 2 panvk/panfrost MEM_GROUP exports" \
    "$(grep -Ec '^[[:space:]]*export PANVK_KBASE_MEM_GROUP=["'\'']?0' "$SESSION")" "2"
assert_count "desktop session ENV_VARS spreads MTK vars in 2 branches" \
    "$(grep -Ec '^[[:space:]]+PANVK_KBASE_MTK_PROFILE PANVK_KBASE_MTK_BOOST PANVK_KBASE_DDR_BOOST$' "$SESSION")" "2"
if grep -q 'systemctl --user unset-environment' "$SESSION" &&
   grep -q 'PANVK_KBASE_POWERD_SOCKET' "$SESSION"; then
    ok "desktop session clears stale powerd vars from systemd user env"
else
    bad "desktop session clears stale powerd vars from systemd user env"
fi

echo "== 2. behavioral probe helper =="
PROBE="$TMP/probe"
cat > "$PROBE" <<'EOS'
#!/usr/bin/env bash
for k in \
    PANVK_KBASE_MTK_PROFILE PANVK_KBASE_MTK_BOOST PANVK_KBASE_DDR_BOOST \
    PANVK_KBASE_MEM_GROUP PANVK_KBASE_POWERD PANVK_KBASE_POWERD_SOCKET \
    PANVK_KBASE_POWERD_VERBOSE PANVK_KBASE_DEVICE \
    PAN_KMOD_RESTRICT_TO_BACKENDS PANVK_KBASE_DRI3_IDLE_FENCE \
    PANFROST_KBASE_DEVICE PANFROST_KBASE_GL_DEFAULT GALLIUM_DRIVER MESA_LOADER_DRIVER_OVERRIDE \
    VK_DRIVER_FILES; do
    if [[ -v $k ]]; then
        printf '%s=%s\n' "$k" "${!k}"
    else
        printf '%s=<unset>\n' "$k"
    fi
done
EOS
chmod +x "$PROBE"

DIRTY_ENV=(
    PANVK_KBASE_MTK_PROFILE=auto
    PANVK_KBASE_MTK_BOOST=1
    PANVK_KBASE_DDR_BOOST=1
    PANVK_KBASE_MEM_GROUP=6
    PANVK_KBASE_POWERD=/nonexistent/panvk-kbase-powerd
    PANVK_KBASE_POWERD_SOCKET=stale-sock
    PANVK_KBASE_POWERD_VERBOSE=1
    GALLIUM_DRIVER=zink
)

echo "== 3. panvk-run behavioral probe =="
env "${DIRTY_ENV[@]}" "$PANVK_RUN" "$PROBE" > "$TMP/panvk.out"
assert_line "$TMP/panvk.out" "PANVK_KBASE_MTK_PROFILE=off" "panvk-run MTK_PROFILE=off"
assert_line "$TMP/panvk.out" "PANVK_KBASE_MTK_BOOST=0" "panvk-run MTK_BOOST=0"
assert_line "$TMP/panvk.out" "PANVK_KBASE_DDR_BOOST=0" "panvk-run DDR_BOOST=0"
assert_line "$TMP/panvk.out" "PANVK_KBASE_MEM_GROUP=0" "panvk-run MEM_GROUP=0"
assert_line "$TMP/panvk.out" "PANVK_KBASE_POWERD=<unset>" "panvk-run powerd unset"
assert_line "$TMP/panvk.out" "PANVK_KBASE_POWERD_SOCKET=<unset>" "panvk-run powerd socket unset"
assert_line "$TMP/panvk.out" "PANVK_KBASE_POWERD_VERBOSE=<unset>" "panvk-run powerd verbose unset"
assert_line "$TMP/panvk.out" "PANVK_KBASE_DEVICE=/dev/mali0" "panvk-run device=/dev/mali0"
assert_line "$TMP/panvk.out" "PAN_KMOD_RESTRICT_TO_BACKENDS=kbase" "panvk-run restrict=kbase"
assert_line "$TMP/panvk.out" "GALLIUM_DRIVER=zink" "panvk-run GALLIUM_DRIVER=zink"
assert_line "$TMP/panvk.out" "MESA_LOADER_DRIVER_OVERRIDE=zink" "panvk-run MESA_LOADER_DRIVER_OVERRIDE=zink"
assert_line "$TMP/panvk.out" "PANFROST_KBASE_GL_DEFAULT=zink" "panvk-run PANFROST_KBASE_GL_DEFAULT=zink"

echo "== 4. panfrost-run behavioral probe =="
env "${DIRTY_ENV[@]}" "$PANFROST_RUN" "$PROBE" > "$TMP/panfrost.out"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_MTK_PROFILE=off" "panfrost-run MTK_PROFILE=off"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_MTK_BOOST=0" "panfrost-run MTK_BOOST=0"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_DDR_BOOST=0" "panfrost-run DDR_BOOST=0"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_MEM_GROUP=0" "panfrost-run MEM_GROUP=0"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_POWERD=<unset>" "panfrost-run powerd unset"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_POWERD_SOCKET=<unset>" "panfrost-run powerd socket unset"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_POWERD_VERBOSE=<unset>" "panfrost-run powerd verbose unset"
assert_line "$TMP/panfrost.out" "PANFROST_KBASE_DEVICE=/dev/mali0" "panfrost-run panfrost device=/dev/mali0"
assert_line "$TMP/panfrost.out" "PANVK_KBASE_DEVICE=/dev/mali0" "panfrost-run PanVK device=/dev/mali0"
assert_line "$TMP/panfrost.out" "PAN_KMOD_RESTRICT_TO_BACKENDS=kbase" "panfrost-run restrict=kbase"
assert_line "$TMP/panfrost.out" "MESA_LOADER_DRIVER_OVERRIDE=panfrost" "panfrost-run MESA_LOADER_DRIVER_OVERRIDE=panfrost"
assert_line "$TMP/panfrost.out" "PANFROST_KBASE_GL_DEFAULT=panfrost" "panfrost-run PANFROST_KBASE_GL_DEFAULT=panfrost"
assert_line "$TMP/panfrost.out" "GALLIUM_DRIVER=<unset>" "panfrost-run GALLIUM_DRIVER unset"
assert_line "$TMP/panfrost.out" "VK_DRIVER_FILES=/opt/u2604-panvk/panfrost_icd.aarch64.json" "panfrost-run Vulkan ICD is PanVK"

echo "== 5. ubuntu2604-desktop-session branch behavioral probes =="
awk '
    /^if \[ "\$GPU_STACK" = "panvk" \]; then$/ { p=1; next }
    /^elif \[ "\$GPU_STACK" = "panfrost" \]; then$/ { p=0 }
    p { print }
' "$SESSION" > "$TMP/session-panvk.sh"
awk '
    /^elif \[ "\$GPU_STACK" = "panfrost" \]; then$/ { p=1; next }
    /^else$/ { if (p) exit }
    p { print }
' "$SESSION" > "$TMP/session-panfrost.sh"
for branch in panvk panfrost; do
    {
        printf 'set -euo pipefail\n'
        printf 'GPU_STACK=%s\n' "$branch"
        printf 'PANVK_KBASE_POWERD=/nonexistent/panvk-kbase-powerd\n'
        printf 'PANVK_KBASE_POWERD_SOCKET=stale-sock\n'
        printf 'PANVK_KBASE_POWERD_VERBOSE=1\n'
        cat "$TMP/session-$branch.sh"
        printf 'env | grep -E "^(PANVK_KBASE_MTK_PROFILE|PANVK_KBASE_MTK_BOOST|PANVK_KBASE_DDR_BOOST|PANVK_KBASE_MEM_GROUP|PANVK_KBASE_POWERD|PANFROST_KBASE_DEVICE|PANFROST_KBASE_GL_DEFAULT|PANVK_KBASE_DEVICE|PAN_KMOD_RESTRICT_TO_BACKENDS|GALLIUM_DRIVER|MESA_LOADER_DRIVER_OVERRIDE)=" | LC_ALL=C sort\n'
        printf 'for k in PANVK_KBASE_POWERD PANVK_KBASE_POWERD_SOCKET PANVK_KBASE_POWERD_VERBOSE; do if [[ -v $k ]]; then echo "$k=SET"; else echo "$k=<unset>"; fi; done\n'
    } > "$TMP/run-$branch.sh"
    if env -u PANVK_KBASE_POWERD -u PANVK_KBASE_POWERD_SOCKET -u PANVK_KBASE_POWERD_VERBOSE \
        bash "$TMP/run-$branch.sh" > "$TMP/session-$branch.out"; then
        ok "desktop-session $branch branch executes cleanly"
    else
        bad "desktop-session $branch branch executes cleanly"
    fi
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_MTK_PROFILE=off" "session $branch MTK_PROFILE=off"
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_MTK_BOOST=0" "session $branch MTK_BOOST=0"
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_DDR_BOOST=0" "session $branch DDR_BOOST=0"
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_MEM_GROUP=0" "session $branch MEM_GROUP=0"
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_POWERD=<unset>" "session $branch powerd unset"
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_POWERD_SOCKET=<unset>" "session $branch powerd socket unset"
    assert_line "$TMP/session-$branch.out" "PANVK_KBASE_POWERD_VERBOSE=<unset>" "session $branch powerd verbose unset"
    assert_line "$TMP/session-$branch.out" "PAN_KMOD_RESTRICT_TO_BACKENDS=kbase" "session $branch restrict=kbase"
done
assert_line "$TMP/session-panvk.out" "PANVK_KBASE_DEVICE=/dev/mali0" "session panvk device=/dev/mali0"
assert_line "$TMP/session-panvk.out" "GALLIUM_DRIVER=zink" "session panvk GALLIUM_DRIVER=zink"
assert_line "$TMP/session-panvk.out" "MESA_LOADER_DRIVER_OVERRIDE=zink" "session panvk loader override=zink"
assert_line "$TMP/session-panvk.out" "PANFROST_KBASE_GL_DEFAULT=zink" "session panvk PANFROST_KBASE_GL_DEFAULT=zink"
assert_line "$TMP/session-panfrost.out" "PANFROST_KBASE_DEVICE=/dev/mali0" "session panfrost device=/dev/mali0"
assert_line "$TMP/session-panfrost.out" "MESA_LOADER_DRIVER_OVERRIDE=panfrost" "session panfrost loader override=panfrost"
assert_line "$TMP/session-panfrost.out" "PANFROST_KBASE_GL_DEFAULT=panfrost" "session panfrost PANFROST_KBASE_GL_DEFAULT=panfrost"
if grep -q '^GALLIUM_DRIVER=' "$TMP/session-panfrost.out"; then
    bad "session panfrost GALLIUM_DRIVER unset"
else
    ok "session panfrost GALLIUM_DRIVER unset"
fi

echo
echo "================ tests: $pass passed, $fail failed ================"
[ "$fail" -eq 0 ]

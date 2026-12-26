#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# test-electron-autowrap.sh — offline unit tests for u2604-electron-autowrap
# and the --refresh-backup upgrade path of u2604-electron-run.
#
# Runs entirely on the PC in a temporary directory; never touches a device,
# never modifies system files, never executes target binaries.

set -euo pipefail

STAGE_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
RUN="$STAGE_ROOT/container/desktop-config/usr/local/bin/u2604-electron-run"
AUTOWRAP="$STAGE_ROOT/container/desktop-config/usr/local/bin/u2604-electron-autowrap"
TEST_SELF="$STAGE_ROOT/tests/test-electron-autowrap.sh"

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

TMP=$(mktemp -d "${TMPDIR:-/tmp}/u2604-autowrap-test.XXXXXX")
trap 'rm -rf -- "$TMP"' EXIT

ROOT="$TMP/root"
mkdir -p "$ROOT"
EMPTY_IGNORE="$TMP/empty.ignore"
: > "$EMPTY_IGNORE"
NO_SENTINEL="$TMP/no-sentinel"

COMMON_ARGS=(--runner "$RUN" --root "$ROOT" --sentinel-file "$NO_SENTINEL" --quiet)

make_binary() {
    local path=$1
    mkdir -p "$(dirname -- "$path")"
    printf '\177ELF\000\000\000fixture-binary\000' > "$path"
    chmod 0755 "$path"
}

make_script() {
    local path=$1
    shift
    mkdir -p "$(dirname -- "$path")"
    printf '%s\n' "$@" > "$path"
    chmod 0755 "$path"
}

make_desktop() {
    local path=$1 exec_value=$2
    shift 2
    {
        printf '[Desktop Entry]\n'
        printf 'Type=Application\n'
        printf 'Name=Test %s\n' "$(basename -- "$path")"
        printf 'Exec=%s\n' "$exec_value"
        local line
        for line in "$@"; do
            printf '%s\n' "$line"
        done
    } > "$path"
}

echo "== 0. static checks =="
for script in "$RUN" "$AUTOWRAP" "$TEST_SELF"; do
    if bash -n "$script"; then ok "bash -n $(basename -- "$script")"; else bad "bash -n $(basename -- "$script")"; fi
done
if command -v shellcheck >/dev/null 2>&1; then
    for script in "$RUN" "$AUTOWRAP" "$TEST_SELF"; do
        if shellcheck -S warning "$script"; then
            ok "shellcheck -S warning $(basename -- "$script")"
        else
            bad "shellcheck -S warning $(basename -- "$script")"
        fi
    done
else
    echo "  [info] shellcheck not installed; syntax tests still run"
fi
assert_ok "autowrap is executable" test -x "$AUTOWRAP"
assert_ok "autowrap --help exits 0" "$AUTOWRAP" --help

echo "== 1. direct Electron binary wrapping + idempotency =="
APPS1="$TMP/apps-direct"
mkdir -p "$APPS1"
make_binary "$ROOT/opt/direct-electron/electron"
mkdir -p "$ROOT/opt/direct-electron/resources"
: > "$ROOT/opt/direct-electron/resources/app.asar"
DIRECT_DESK="$APPS1/direct.desktop"
make_desktop "$DIRECT_DESK" "/opt/direct-electron/electron --foo %U" "Terminal=false"
cp -- "$DIRECT_DESK" "$TMP/direct.orig"

"$AUTOWRAP" --dir "$APPS1" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "direct Electron wrapped" grep -qF -- "$RUN /opt/direct-electron/electron --foo %U" "$DIRECT_DESK"
assert_ok "direct backup created" test -f "${DIRECT_DESK}.u2604-bak"
assert_ok "direct backup is original" cmp -s "$TMP/direct.orig" "${DIRECT_DESK}.u2604-bak"
assert_contains "wrapped line retains Exec prefix" "$DIRECT_DESK" "Exec=$RUN /opt/direct-electron/electron"

MTIME_BEFORE=$(stat -c '%y' "$DIRECT_DESK")
"$AUTOWRAP" --dir "$APPS1" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
MTIME_AFTER=$(stat -c '%y' "$DIRECT_DESK")
assert_ok "second run leaves wrapped file mtime unchanged" test "$MTIME_BEFORE" = "$MTIME_AFTER"

echo "== 2. shell-wrapper Electron applications =="
APPS2="$TMP/apps-wrappers"
mkdir -p "$APPS2"
BILI_BASE="$ROOT/opt/apps/io.github.msojocs.bilibili/files"
make_script "$BILI_BASE/bin/bilibili" \
    '#!/bin/sh' \
    'exec /opt/apps/io.github.msojocs.bilibili/files/libexec/bilibili-bin "$@"'
make_binary "$BILI_BASE/libexec/bilibili-bin"
mkdir -p "$BILI_BASE/libexec/resources"
: > "$BILI_BASE/libexec/resources/app.asar"
BILI_DESK="$APPS2/bilibili.desktop"
make_desktop "$BILI_DESK" "/opt/apps/io.github.msojocs.bilibili/files/bin/bilibili %U"

make_script "$ROOT/usr/share/code/bin/code" \
    '#!/bin/sh' \
    'exec /usr/share/code/code "$@"'
make_binary "$ROOT/usr/share/code/code"
mkdir -p "$ROOT/usr/share/code/resources/app"
printf '{}\n' > "$ROOT/usr/share/code/resources/app/package.json"
mkdir -p "$ROOT/usr/bin"
ln -s /usr/share/code/bin/code "$ROOT/usr/bin/code"
VSC_DESK="$APPS2/code.desktop"
make_desktop "$VSC_DESK" "/usr/bin/code --unity-launch %F"

"$AUTOWRAP" --dir "$APPS2" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "Bilibili shell wrapper wrapped" grep -qF -- "$RUN /opt/apps/io.github.msojocs.bilibili/files/bin/bilibili %U" "$BILI_DESK"
assert_ok "Bilibili backup created" test -f "${BILI_DESK}.u2604-bak"
assert_ok "VS Code symlink wrapper wrapped" grep -qF -- "$RUN /usr/bin/code --unity-launch %F" "$VSC_DESK"
assert_ok "VS Code backup created" test -f "${VSC_DESK}.u2604-bak"

echo "== 3. package-upgrade backup refresh =="
UPGRADED_ORIG="$TMP/direct-upgraded.orig"
make_desktop "$UPGRADED_ORIG" "/opt/direct-electron/electron --upgraded %U" "Terminal=false"
cp -- "$UPGRADED_ORIG" "$DIRECT_DESK"

"$AUTOWRAP" --dir "$APPS1" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "upgraded desktop re-wrapped" grep -qF -- "$RUN /opt/direct-electron/electron --upgraded %U" "$DIRECT_DESK"
assert_ok "upgraded backup refreshed to new unwrapped file" cmp -s "$UPGRADED_ORIG" "${DIRECT_DESK}.u2604-bak"

REFRESH_DESK="$TMP/refresh-direct.desktop"
make_desktop "$REFRESH_DESK" "/opt/direct-electron/electron --new %U"
cp -- "$REFRESH_DESK" "$TMP/refresh-new.orig"
printf 'stale backup\n' > "${REFRESH_DESK}.u2604-bak"
cp -- "${REFRESH_DESK}.u2604-bak" "$TMP/refresh-stale.orig"
if "$RUN" --wrap-desktop --runner "$RUN" "$REFRESH_DESK" >/dev/null 2>&1; then
    bad "default wrap refuses existing backup"
else
    ok "default wrap refuses existing backup"
fi
assert_ok "refused default wrap keeps target unchanged" cmp -s "$TMP/refresh-new.orig" "$REFRESH_DESK"
assert_ok "refused default wrap keeps stale backup" cmp -s "$TMP/refresh-stale.orig" "${REFRESH_DESK}.u2604-bak"
if "$RUN" --wrap-desktop --refresh-backup --runner "$RUN" "$REFRESH_DESK" >/dev/null 2>&1; then
    ok "--refresh-backup rewraps with existing regular backup"
else
    bad "--refresh-backup rewraps with existing regular backup"
fi
assert_ok "--refresh-backup refreshed backup to target" cmp -s "$TMP/refresh-new.orig" "${REFRESH_DESK}.u2604-bak"
assert_ok "--refresh-backup wrapped target" grep -qF -- "$RUN /opt/direct-electron/electron --new %U" "$REFRESH_DESK"

SYM_BAK_DESK="$TMP/symlink-bak.desktop"
make_desktop "$SYM_BAK_DESK" "/opt/direct-electron/electron --symbak %U"
cp -- "$SYM_BAK_DESK" "$TMP/symlink-bak.orig"
SYM_BAK_TARGET="$TMP/symlink-bak-target"
printf 'do not touch\n' > "$SYM_BAK_TARGET"
ln -s "$SYM_BAK_TARGET" "${SYM_BAK_DESK}.u2604-bak"
if "$RUN" --wrap-desktop --refresh-backup --runner "$RUN" "$SYM_BAK_DESK" >/dev/null 2>&1; then
    bad "--refresh-backup refuses symlink backup"
else
    ok "--refresh-backup refuses symlink backup"
fi
assert_ok "symlink-backup target unchanged" grep -qxF 'do not touch' "$SYM_BAK_TARGET"
assert_ok "symlink-backup desktop unchanged" cmp -s "$TMP/symlink-bak.orig" "$SYM_BAK_DESK"
assert_ok "symlink backup remains a symlink" test -L "${SYM_BAK_DESK}.u2604-bak"

echo "== 4. strict non-Electron exclusions =="
APPS4="$TMP/apps-excluded"
mkdir -p "$APPS4"

make_binary "$ROOT/usr/bin/obs"
mkdir -p "$ROOT/usr/lib/x86_64-linux-gnu"
: > "$ROOT/usr/lib/x86_64-linux-gnu/libQt6Core.so.6"
: > "$ROOT/usr/lib/x86_64-linux-gnu/libGL.so.1"
make_desktop "$APPS4/com.obsproject.Studio.desktop" "/usr/bin/obs %U"

make_binary "$ROOT/usr/lib/chromium/chromium"
: > "$ROOT/usr/lib/chromium/icudtl.dat"
: > "$ROOT/usr/lib/chromium/resources.pak"
: > "$ROOT/usr/lib/chromium/libffmpeg.so"
make_desktop "$APPS4/chromium.desktop" "/usr/lib/chromium/chromium %U"

make_binary "$ROOT/usr/lib/firefox/firefox"
: > "$ROOT/usr/lib/firefox/icudtl.dat"
: > "$ROOT/usr/lib/firefox/resources.pak"
: > "$ROOT/usr/lib/firefox/libffmpeg.so"
make_desktop "$APPS4/firefox.desktop" "/usr/lib/firefox/firefox %u"

make_binary "$ROOT/usr/bin/tauri-app"
: > "$ROOT/usr/lib/libwebkit2gtk-4.1.so.0"
make_desktop "$APPS4/tauri.desktop" "/usr/bin/tauri-app"

make_binary "$ROOT/usr/bin/gtk-app"
: > "$ROOT/usr/lib/libgtk-3.so.0"
make_desktop "$APPS4/gtk.desktop" "/usr/bin/gtk-app"

make_binary "$ROOT/usr/bin/wine"
make_desktop "$APPS4/wine.desktop" "/usr/bin/wine /opt/windows/app.exe"

make_binary "$ROOT/opt/term-electron/electron"
mkdir -p "$ROOT/opt/term-electron/resources"
: > "$ROOT/opt/term-electron/resources/app.asar"
make_desktop "$APPS4/terminal-electron.desktop" "/opt/term-electron/electron %U" "Terminal=true"

make_desktop "$TMP/external-electron.desktop" "/opt/direct-electron/electron %U"
cp -- "$TMP/external-electron.desktop" "$TMP/external-electron.orig"
ln -s "$TMP/external-electron.desktop" "$APPS4/linked.desktop"

cp -- "$APPS4/com.obsproject.Studio.desktop" "$TMP/obs.orig"
cp -- "$APPS4/chromium.desktop" "$TMP/chromium.orig"
cp -- "$APPS4/firefox.desktop" "$TMP/firefox.orig"
cp -- "$APPS4/tauri.desktop" "$TMP/tauri.orig"
cp -- "$APPS4/gtk.desktop" "$TMP/gtk.orig"
cp -- "$APPS4/wine.desktop" "$TMP/wine.orig"
cp -- "$APPS4/terminal-electron.desktop" "$TMP/terminal-electron.orig"

"$AUTOWRAP" --dir "$APPS4" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "OBS Studio untouched" cmp -s "$TMP/obs.orig" "$APPS4/com.obsproject.Studio.desktop"
assert_ok "Chromium untouched even with runtime markers" cmp -s "$TMP/chromium.orig" "$APPS4/chromium.desktop"
assert_ok "Firefox untouched even with runtime markers" cmp -s "$TMP/firefox.orig" "$APPS4/firefox.desktop"
assert_ok "Tauri/WebKitGTK untouched" cmp -s "$TMP/tauri.orig" "$APPS4/tauri.desktop"
assert_ok "GTK untouched" cmp -s "$TMP/gtk.orig" "$APPS4/gtk.desktop"
assert_ok "Wine untouched" cmp -s "$TMP/wine.orig" "$APPS4/wine.desktop"
assert_ok "Terminal=true Electron untouched" cmp -s "$TMP/terminal-electron.orig" "$APPS4/terminal-electron.desktop"
assert_ok "symlink .desktop target untouched" cmp -s "$TMP/external-electron.orig" "$TMP/external-electron.desktop"
assert_ok "symlink .desktop stays a symlink" test -L "$APPS4/linked.desktop"
assert_ok "no backups created for excluded apps" test -z "$(find "$APPS4" -maxdepth 1 -name '*.u2604-bak' -print)"
assert_ok "no backup created for symlink target" test ! -e "$TMP/external-electron.desktop.u2604-bak"

echo "== 5. ignore list =="
APPS5="$TMP/apps-ignore"
mkdir -p "$APPS5"
IGNORE_FILE="$TMP/electron.ignore"
{
    printf '# ignored Electron launchers\n'
    printf '\n'
    printf 'ignored-electron.desktop\n'
    printf 'glob-*.desktop\n'
} > "$IGNORE_FILE"
make_desktop "$APPS5/ignored-electron.desktop" "/opt/direct-electron/electron %U"
make_desktop "$APPS5/glob-one.desktop" "/opt/direct-electron/electron %U"
make_desktop "$APPS5/keep-electron.desktop" "/opt/direct-electron/electron %U"
cp -- "$APPS5/ignored-electron.desktop" "$TMP/ignored.orig"
cp -- "$APPS5/glob-one.desktop" "$TMP/glob-one.orig"

"$AUTOWRAP" --dir "$APPS5" --ignore-file "$IGNORE_FILE" "${COMMON_ARGS[@]}"
assert_ok "exact ignore basename skips Electron" cmp -s "$TMP/ignored.orig" "$APPS5/ignored-electron.desktop"
assert_ok "exact ignore creates no backup" test ! -e "$APPS5/ignored-electron.desktop.u2604-bak"
assert_ok "glob ignore skips Electron" cmp -s "$TMP/glob-one.orig" "$APPS5/glob-one.desktop"
assert_ok "glob ignore creates no backup" test ! -e "$APPS5/glob-one.desktop.u2604-bak"
assert_ok "non-ignored Electron still wrapped" grep -qF -- "$RUN /opt/direct-electron/electron %U" "$APPS5/keep-electron.desktop"

echo "== 6. global opt-out sentinel =="
APPS6="$TMP/apps-sentinel"
mkdir -p "$APPS6"
SENTINEL="$TMP/no-electron-autowrap"
make_desktop "$APPS6/sentinel-electron.desktop" "/opt/direct-electron/electron %U"
cp -- "$APPS6/sentinel-electron.desktop" "$TMP/sentinel.orig"
: > "$SENTINEL"
"$AUTOWRAP" --dir "$APPS6" --ignore-file "$EMPTY_IGNORE" \
    --runner "$RUN" --root "$ROOT" --sentinel-file "$SENTINEL" --quiet
assert_ok "sentinel skips Electron wrapping" cmp -s "$TMP/sentinel.orig" "$APPS6/sentinel-electron.desktop"
assert_ok "sentinel creates no backup" test ! -e "$APPS6/sentinel-electron.desktop.u2604-bak"

APPS6B="$TMP/apps-sentinel-rollback"
mkdir -p "$APPS6B"
make_desktop "$APPS6B/rollback-electron.desktop" "/opt/direct-electron/electron %U"
"$AUTOWRAP" --dir "$APPS6B" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "fixture wrapped before sentinel rollback check" test -f "$APPS6B/rollback-electron.desktop.u2604-bak"
cp -- "$APPS6B/rollback-electron.desktop" "$TMP/sentinel-rollback-wrapped.orig"
"$AUTOWRAP" --dir "$APPS6B" --rollback-all --ignore-file "$EMPTY_IGNORE" \
    --runner "$RUN" --root "$ROOT" --sentinel-file "$SENTINEL" --quiet
assert_ok "sentinel blocks --rollback-all changes" cmp -s "$TMP/sentinel-rollback-wrapped.orig" "$APPS6B/rollback-electron.desktop"
assert_ok "sentinel rollback keeps backup" test -f "$APPS6B/rollback-electron.desktop.u2604-bak"

echo "== 7. dry-run makes zero modifications =="
APPS7="$TMP/apps-dry-run"
mkdir -p "$APPS7"
make_desktop "$APPS7/dry-electron.desktop" "/opt/direct-electron/electron %U"
cp -- "$APPS7/dry-electron.desktop" "$TMP/dry.orig"
"$AUTOWRAP" --dir "$APPS7" --dry-run \
    --runner "$RUN" --root "$ROOT" --sentinel-file "$NO_SENTINEL" \
    --ignore-file "$EMPTY_IGNORE" > "$TMP/dry-run.out"
assert_contains "dry-run reports would wrap" "$TMP/dry-run.out" "would wrap: $APPS7/dry-electron.desktop"
assert_ok "dry-run leaves target unchanged" cmp -s "$TMP/dry.orig" "$APPS7/dry-electron.desktop"
assert_ok "dry-run creates no backup" test ! -e "$APPS7/dry-electron.desktop.u2604-bak"

"$AUTOWRAP" --dir "$APPS7" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
cp -- "$APPS7/dry-electron.desktop" "$TMP/dry-wrapped.orig"
"$AUTOWRAP" --dir "$APPS7" --rollback-all --dry-run \
    --runner "$RUN" --root "$ROOT" --sentinel-file "$NO_SENTINEL" \
    --ignore-file "$EMPTY_IGNORE" > "$TMP/dry-rollback.out"
assert_contains "dry-run rollback reports would rollback" "$TMP/dry-rollback.out" "would rollback: $APPS7/dry-electron.desktop"
assert_ok "dry-run rollback leaves wrapped file unchanged" cmp -s "$TMP/dry-wrapped.orig" "$APPS7/dry-electron.desktop"
assert_ok "dry-run rollback keeps backup" test -f "$APPS7/dry-electron.desktop.u2604-bak"

echo "== 8. rollback-all restores verbatim =="
APPS8="$TMP/apps-rollback"
mkdir -p "$APPS8"
make_desktop "$APPS8/direct-rb.desktop" "/opt/direct-electron/electron --rb %U"
make_desktop "$APPS8/bili-rb.desktop" "/opt/apps/io.github.msojocs.bilibili/files/bin/bilibili %U"
make_desktop "$APPS8/plain.desktop" "/usr/bin/obs %U"
cp -- "$APPS8/direct-rb.desktop" "$TMP/direct-rb.orig"
cp -- "$APPS8/bili-rb.desktop" "$TMP/bili-rb.orig"
cp -- "$APPS8/plain.desktop" "$TMP/plain.orig"

"$AUTOWRAP" --dir "$APPS8" --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "rollback fixture direct wrapped" test -f "$APPS8/direct-rb.desktop.u2604-bak"
assert_ok "rollback fixture Bilibili wrapped" test -f "$APPS8/bili-rb.desktop.u2604-bak"
assert_ok "rollback fixture plain untouched" cmp -s "$TMP/plain.orig" "$APPS8/plain.desktop"

"$AUTOWRAP" --dir "$APPS8" --rollback-all --ignore-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "rollback-all restores direct desktop verbatim" cmp -s "$TMP/direct-rb.orig" "$APPS8/direct-rb.desktop"
assert_ok "rollback-all restores Bilibili desktop verbatim" cmp -s "$TMP/bili-rb.orig" "$APPS8/bili-rb.desktop"
assert_ok "rollback-all removes direct backup" test ! -e "$APPS8/direct-rb.desktop.u2604-bak"
assert_ok "rollback-all removes Bilibili backup" test ! -e "$APPS8/bili-rb.desktop.u2604-bak"
assert_ok "rollback-all leaves plain desktop untouched" cmp -s "$TMP/plain.orig" "$APPS8/plain.desktop"

echo "== 9. already-wrapped check precedes Electron detection =="
APPS9="$TMP/apps-already-wrapped"
mkdir -p "$APPS9"
make_binary "$ROOT/usr/local/bin/u2604-electron-run"
ALREADY_DESK="$APPS9/already.desktop"
make_desktop "$ALREADY_DESK" "/usr/local/bin/u2604-electron-run /opt/not-electron/app %U"
cp -- "$ALREADY_DESK" "$TMP/already.orig"
"$AUTOWRAP" --dir "$APPS9" --ignore-file "$EMPTY_IGNORE" \
    --gpu-comp-file "$EMPTY_IGNORE" --runner /usr/local/bin/u2604-electron-run \
    --root "$ROOT" --sentinel-file "$NO_SENTINEL" --verbose \
    > "$TMP/already-verbose.out"
assert_contains "already-wrapped desktop reports already wrapped" \
    "$TMP/already-verbose.out" "already wrapped: $ALREADY_DESK"
assert_not_contains "already-wrapped desktop avoids skip non-Electron" \
    "$TMP/already-verbose.out" "skip non-Electron application"
assert_ok "already-wrapped desktop unchanged" cmp -s "$TMP/already.orig" "$ALREADY_DESK"
assert_ok "already-wrapped desktop gets no backup" test ! -e "${ALREADY_DESK}.u2604-bak"

echo "== 10. Bilibili bin/bin Electron directory layout =="
APPS10="$TMP/apps-bilibili-layout"
mkdir -p "$APPS10"
BILI_LAYOUT_BASE="$ROOT/opt/apps/io.github.msojocs.bilibili/files/bin"
make_binary "$BILI_LAYOUT_BASE/bin/bilibili"
mkdir -p "$BILI_LAYOUT_BASE/app" "$BILI_LAYOUT_BASE/electron"
: > "$BILI_LAYOUT_BASE/app/app.asar"
make_binary "$BILI_LAYOUT_BASE/electron/electron"
: > "$BILI_LAYOUT_BASE/electron/icudtl.dat"
BILI_LAYOUT_DESK="$APPS10/io.github.msojocs.bilibili.desktop"
make_desktop "$BILI_LAYOUT_DESK" \
    "/opt/apps/io.github.msojocs.bilibili/files/bin/bin/bilibili %U"
cp -- "$BILI_LAYOUT_DESK" "$TMP/bilibili-layout.orig"
"$AUTOWRAP" --dir "$APPS10" --ignore-file "$EMPTY_IGNORE" \
    --gpu-comp-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "Bilibili bin/bin layout detected and wrapped" \
    grep -qF -- "$RUN /opt/apps/io.github.msojocs.bilibili/files/bin/bin/bilibili %U" "$BILI_LAYOUT_DESK"
assert_ok "Bilibili bin/bin layout backup created" test -f "${BILI_LAYOUT_DESK}.u2604-bak"
assert_ok "Bilibili bin/bin backup is original" cmp -s "$TMP/bilibili-layout.orig" "${BILI_LAYOUT_DESK}.u2604-bak"

echo "== 11. per-app gpu-compositing list =="
APPS11="$TMP/apps-gpu-comp"
mkdir -p "$APPS11"
GPU_LIST="$TMP/electron.gpu-comp"
{
    printf '# per-app GPU compositing\n'
    printf '\n'
    printf 'gpu-selected.desktop\n'
    printf 'glob-gpu-*.desktop\n'
} > "$GPU_LIST"
GPU_SEL="$APPS11/gpu-selected.desktop"
GPU_GLOB="$APPS11/glob-gpu-one.desktop"
GPU_PLAIN="$APPS11/plain-electron.desktop"
make_desktop "$GPU_SEL" "/opt/direct-electron/electron --gpu %U"
make_desktop "$GPU_GLOB" "/opt/direct-electron/electron --glob %U"
make_desktop "$GPU_PLAIN" "/opt/direct-electron/electron --plain %U"
cp -- "$GPU_SEL" "$TMP/gpu-selected.orig"
cp -- "$GPU_GLOB" "$TMP/gpu-glob.orig"
cp -- "$GPU_PLAIN" "$TMP/gpu-plain.orig"

"$AUTOWRAP" --dir "$APPS11" --ignore-file "$EMPTY_IGNORE" \
    --gpu-comp-file "$GPU_LIST" "${COMMON_ARGS[@]}"
assert_ok "gpu-comp exact basename wraps with --gpu-compositing" \
    grep -qF -- "$RUN --gpu-compositing /opt/direct-electron/electron --gpu %U" "$GPU_SEL"
assert_ok "gpu-comp glob basename wraps with --gpu-compositing" \
    grep -qF -- "$RUN --gpu-compositing /opt/direct-electron/electron --glob %U" "$GPU_GLOB"
assert_ok "gpu-comp leaves non-matching Electron in default mode" \
    grep -qF -- "$RUN /opt/direct-electron/electron --plain %U" "$GPU_PLAIN"
assert_not_contains "non-matching Electron has no --gpu-compositing" \
    "$GPU_PLAIN" "--gpu-compositing"
assert_ok "gpu-comp backup is original" cmp -s "$TMP/gpu-selected.orig" "${GPU_SEL}.u2604-bak"

GPU_SEL_MTIME=$(stat -c '%y' "$GPU_SEL")
GPU_SEL_BAK_MTIME=$(stat -c '%y' "${GPU_SEL}.u2604-bak")
GPU_GLOB_MTIME=$(stat -c '%y' "$GPU_GLOB")
GPU_PLAIN_MTIME=$(stat -c '%y' "$GPU_PLAIN")
"$AUTOWRAP" --dir "$APPS11" --ignore-file "$EMPTY_IGNORE" \
    --gpu-comp-file "$GPU_LIST" "${COMMON_ARGS[@]}"
assert_ok "gpu-comp exact-mode re-run makes zero writes (mtime)" \
    test "$GPU_SEL_MTIME" = "$(stat -c '%y' "$GPU_SEL")"
assert_ok "gpu-comp re-run does not refresh backup (mtime)" \
    test "$GPU_SEL_BAK_MTIME" = "$(stat -c '%y' "${GPU_SEL}.u2604-bak")"
assert_ok "gpu-comp glob re-run makes zero writes (mtime)" \
    test "$GPU_GLOB_MTIME" = "$(stat -c '%y' "$GPU_GLOB")"
assert_ok "non-matching re-run makes zero writes (mtime)" \
    test "$GPU_PLAIN_MTIME" = "$(stat -c '%y' "$GPU_PLAIN")"

APPS11B="$TMP/apps-gpu-comp-upgrade"
mkdir -p "$APPS11B"
GPU_UP="$APPS11B/upgrade-gpu.desktop"
make_desktop "$GPU_UP" "/opt/direct-electron/electron --up %U"
cp -- "$GPU_UP" "$TMP/gpu-up.orig"
"$AUTOWRAP" --dir "$APPS11B" --ignore-file "$EMPTY_IGNORE" \
    --gpu-comp-file "$EMPTY_IGNORE" "${COMMON_ARGS[@]}"
assert_ok "upgrade fixture initially default-wrapped" \
    grep -qF -- "$RUN /opt/direct-electron/electron --up %U" "$GPU_UP"
GPU_UP_LIST="$TMP/upgrade.gpu-comp"
printf 'upgrade-gpu.desktop\n' > "$GPU_UP_LIST"
"$AUTOWRAP" --dir "$APPS11B" --ignore-file "$EMPTY_IGNORE" \
    --gpu-comp-file "$GPU_UP_LIST" "${COMMON_ARGS[@]}"
assert_ok "gpu-comp upgrades already-wrapped default app to GPU mode" \
    grep -qF -- "$RUN --gpu-compositing /opt/direct-electron/electron --up %U" "$GPU_UP"
assert_ok "gpu-comp upgrade keeps original backup" cmp -s "$TMP/gpu-up.orig" "${GPU_UP}.u2604-bak"

echo "== 12. user-mode default gpu-comp file =="
XDG_CFG="$TMP/xdg-config"
XDG_DATA="$TMP/xdg-data"
mkdir -p "$XDG_CFG/u2604" "$XDG_DATA/applications"
printf '# user gpu list\nuser-gpu.desktop\n' > "$XDG_CFG/u2604/electron-autowrap.gpu-comp"
make_desktop "$XDG_DATA/applications/user-gpu.desktop" \
    "/opt/direct-electron/electron --user-gpu %U"
XDG_CONFIG_HOME="$XDG_CFG" XDG_DATA_HOME="$XDG_DATA" \
    "$AUTOWRAP" --user --ignore-file "$EMPTY_IGNORE" \
    --runner "$RUN" --root "$ROOT" --sentinel-file "$NO_SENTINEL" --quiet
assert_ok "user default gpu-comp file wraps with --gpu-compositing" \
    grep -qF -- "$RUN --gpu-compositing /opt/direct-electron/electron --user-gpu %U" \
    "$XDG_DATA/applications/user-gpu.desktop"

echo
echo "================ tests: $pass passed, $fail failed ================"
[ "$fail" -eq 0 ]

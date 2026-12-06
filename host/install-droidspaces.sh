#!/system/bin/sh
# install-droidspaces.sh — clean, parameterized Droidspaces v7.2.0 + Anland v5.24
# installer for Xiaomi Pad 7 Ultra (jinghu / XRING O1), plus daemon verification.
#
# Runs ON DEVICE as root (adb shell su -c '...' or a root terminal).
#
# WHAT IT DOES
#   1. stages droidspaces-aarch64 + busybox-aarch64 into /data/local/Droidspaces
#   2. installs the Droidspaces boot module into /data/adb/modules/droidspaces
#   3. installs the Anland v5.24 consumer APK
#   4. whitelists both packages against MIUI/HyperOS SmartPower (deviceidle)
#   5. verifies the daemon: process, SELinux label, enforcing mode, version
#
# It never touches boot/init_boot, never edits SELinux policy, and never writes
# outside /data/local/Droidspaces + /data/adb/modules/droidspaces.
#
# Usage:
#   install-droidspaces.sh --stage /data/local/tmp/ds-install \
#                          [--anland-apk /data/local/tmp/Anland-v5.24.apk] \
#                          [--skip-apk] [--no-whitelist]
#
# --stage must contain:
#   droidspaces-aarch64            (from Droidspaces-universal-v7.2.0 APK assets/binaries/)
#   busybox-aarch64                (same APK, assets/binaries/)
#   boot-module/                   (module.prop, service.sh, post-fs-data.sh, sepolicy.rule, ...)
set -eu

PROG=$(basename "$0")

DS_DIR=${DS_DIR:-/data/local/Droidspaces}
MOD_DIR=${MOD_DIR:-/data/adb/modules/droidspaces}
STAGE=""
ANLAND_APK=""
SKIP_APK=0
DO_WHITELIST=1

usage() {
    sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

die() { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)        STAGE=${2:?}; shift 2 ;;
        --anland-apk)   ANLAND_APK=${2:?}; shift 2 ;;
        --skip-apk)     SKIP_APK=1; shift ;;
        --no-whitelist) DO_WHITELIST=0; shift ;;
        -h|--help)      usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

[ -n "$STAGE" ] || die "--stage is required"
[ -d "$STAGE" ] || die "stage dir not found: $STAGE"

# --------------------------------------------------------------- 0. preflight
say "preflight"
[ "$(id -u)" = "0" ] || die "must run as root"
[ -f "$STAGE/droidspaces-aarch64" ] || die "missing $STAGE/droidspaces-aarch64"
[ -f "$STAGE/busybox-aarch64" ]     || die "missing $STAGE/busybox-aarch64"
[ -d "$STAGE/boot-module" ]         || die "missing $STAGE/boot-module/"
printf '   kernel  : %s\n' "$(uname -r)"
printf '   selinux : %s\n' "$(getenforce 2>/dev/null || echo unknown)"
printf '   VA bits : %s\n' "$(zcat /proc/config.gz 2>/dev/null | sed -n 's/^CONFIG_ARM64_VA_BITS=//p' | head -1)"

# --------------------------------------------------- 1. binaries & data layout
say "installing binaries into $DS_DIR"
mkdir -p "$DS_DIR/bin" "$DS_DIR/Logs" "$DS_DIR/Containers"
cp -f "$STAGE/droidspaces-aarch64" "$DS_DIR/bin/droidspaces"
cp -f "$STAGE/busybox-aarch64"     "$DS_DIR/bin/busybox"
chmod 755 "$DS_DIR/bin/droidspaces" "$DS_DIR/bin/busybox"

# .daemon_mode=1 selects the always-on daemon (droidspacesd) rather than the
# one-shot CLI path. Required for `enable_anland` containers to keep their
# display broker alive across adb disconnects.
echo "1" > "$DS_DIR/.daemon_mode"

# ------------------------------------------------------------- 2. boot module
say "installing boot module into $MOD_DIR"
rm -rf "$MOD_DIR"
mkdir -p "$MOD_DIR/system/bin"
cp -f "$STAGE/boot-module/"* "$MOD_DIR/"
chmod 755 "$MOD_DIR/"*.sh 2>/dev/null || true
chmod 644 "$MOD_DIR/module.prop" 2>/dev/null || true
[ -f "$MOD_DIR/sepolicy.rule" ] && chmod 644 "$MOD_DIR/sepolicy.rule"
ln -sf "$DS_DIR/bin/droidspaces" "$MOD_DIR/system/bin/droidspaces"

# ------------------------------------------------------------- 3. Anland APK
if [ "$SKIP_APK" = "0" ]; then
    if [ -n "$ANLAND_APK" ] && [ -f "$ANLAND_APK" ]; then
        say "installing Anland consumer APK: $ANLAND_APK"
        pm install -r -d "$ANLAND_APK" || say "WARN: pm install failed (install manually)"
    else
        say "WARN: no --anland-apk given; install Anland v5.24 by hand"
    fi
else
    say "skipping APK install (--skip-apk)"
fi

# --------------------------------------------------- 4. SmartPower whitelist
# MIUI/HyperOS reaps background processes aggressively. Both the Droidspaces
# app and the Anland consumer must be whitelisted or the display broker dies
# when the screen locks.
if [ "$DO_WHITELIST" = "1" ]; then
    say "whitelisting against deviceidle (SmartPower)"
    cmd deviceidle whitelist +com.droidspaces.app  >/dev/null 2>&1 || say "   (droidspaces.app not installed yet)"
    cmd deviceidle whitelist +com.anland.consumer  >/dev/null 2>&1 || say "   (anland.consumer not installed yet)"
else
    say "skipping whitelist (--no-whitelist)"
fi

# ------------------------------------------------------- 5. daemon verification
say "verifying droidspacesd"
if [ -f "$DS_DIR/Logs/boot-module.log" ]; then
    printf -- '--- boot-module.log ---\n'
    tail -n 20 "$DS_DIR/Logs/boot-module.log" || true
fi

printf -- '--- daemon process & SELinux label ---\n'
ps -AZ 2>/dev/null | grep '[d]roidspaces' || say "   WARN: no droidspaces process yet (reboot to let the module start it)"
ls -Z "$DS_DIR/bin/droidspaces" 2>/dev/null || ls -l "$DS_DIR/bin/droidspaces"

printf -- '--- version ---\n'
"$DS_DIR/bin/droidspaces" version 2>&1 || true

printf -- '--- show ---\n'
"$DS_DIR/bin/droidspaces" show 2>&1 || true

printf -- '--- SELinux mode ---\n'
getenforce 2>/dev/null || echo unknown

printf -- '--- kernel capability check ---\n'
"$DS_DIR/bin/droidspaces" check 2>&1 || say "   WARN: 'check' reported a problem (see above)"

say "DS_INSTALL_OK"
cat <<'EOF'

Next: reboot once so the boot module starts droidspacesd under the right
SELinux context, then re-run:

    /data/local/Droidspaces/bin/droidspaces check

Expect 10/10 [MUST HAVE], 9/10 [RECOMMENDED] (devtmpfs missing) and
9/9 [OPTIONAL] on the noksu-ds kernel.
EOF

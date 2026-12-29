#!/usr/bin/env bash
# setup-mali-stack.sh — install the O3 Mali GPU stack inside the Ubuntu 26.04
# container and make Vulkan + Zink OpenGL work on Mali-G925-Immortalis MC16.
#
# Runs INSIDE the container as root (droidspaces -n ubuntu2604 run -- bash ...).
#
# WHAT IT DOES
#   1. creates /dev/dri/card0 (XRING O1 has no renderD*) via xring-card0.service
#   2. sets up the desktop user `ubuntu` (groups, sudo, linger)
#   3. apt-installs GPU + build tooling from the configured mirror
#   4. unpacks xring-o3-mali-stack-<ver>.tar.zst to /opt/mali-stack/<ver>
#   5. REBUILDS libgbm.so.1 from libgbm-shim/shim.c (the shipped one dlopen()s
#      an Arch build path that does not exist on Ubuntu)
#   6. installs an ABSOLUTE-PATH Vulkan ICD at /usr/share/vulkan/icd.d/90-droidbridge.json
#   7. verifies vulkaninfo + eglinfo
#
# Usage:
#   setup-mali-stack.sh [--stage /opt/mb-sock] [--stack-version 2026.11.12-v1]
#                       [--desktop-user ubuntu] [--skip-apt] [--skip-verify]
#
# --stage must contain:
#   xring-o3-mali-stack-2026.11.12-v1.tar.zst
#   shim.c                     (from this repo: container/libgbm-shim/shim.c)
set -euo pipefail

PROG=$(basename "$0")

STAGE=${STAGE:-/opt/mb-sock}
STACK_VERSION=${STACK_VERSION:-2026.11.12-v1}
DESKTOP_USER=${DESKTOP_USER:-ubuntu}
GPU_GROUP=${GPU_GROUP:-droidspaces-gpu}
SKIP_APT=0
SKIP_VERIFY=0

STACK_ROOT=/opt/mali-stack
STACK_DIR=$STACK_ROOT/$STACK_VERSION
CURRENT=$STACK_ROOT/current
SOCK_DIR=/opt/mb-sock
REAL_GBM=${REAL_GBM:-/usr/lib/aarch64-linux-gnu/libgbm.so.1}
ICD_ABS=/usr/share/vulkan/icd.d/90-droidbridge.json

usage() { sed -n '2,28p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
die()   { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say()   { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)         STAGE=${2:?}; shift 2 ;;
        --stack-version) STACK_VERSION=${2:?}; shift 2 ;;
        --desktop-user)  DESKTOP_USER=${2:?}; shift 2 ;;
        --skip-apt)      SKIP_APT=1; shift ;;
        --skip-verify)   SKIP_VERIFY=1; shift ;;
        -h|--help)       usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

TARBALL=$STAGE/xring-o3-mali-stack-$STACK_VERSION.tar.zst
STACK_DIR=$STACK_ROOT/$STACK_VERSION

# --------------------------------------------------------------- 0. preflight
say "preflight"
[ "$(id -u)" = "0" ] || die "must run as root inside the container"
[ -f "$TARBALL" ] || die "missing stack bundle: $TARBALL"
[ -f "$STAGE/shim.c" ] || die "missing shim source: $STAGE/shim.c (copy container/libgbm-shim/shim.c there)"
[ -c /dev/mali0 ] || say "   WARN: /dev/mali0 not visible; the bridge cannot work without it"
printf '   stack   : %s\n' "$STACK_VERSION"
printf '   stage   : %s\n' "$STAGE"
printf '   realgbm : %s\n' "$REAL_GBM"

# ------------------------------------------- 1. /dev/dri/card0 for XRING O1
# This SoC exposes ONLY /dev/dri/card0 (226:0). There is no renderD* node, and
# Droidspaces' --gpu mirror table scans /dev/dri for the "renderD" prefix only,
# so card0 is never mirrored in. We create it ourselves at every boot.
say "installing xring-card0.service"
cat > /usr/local/sbin/xring-card0.sh <<'CARD0'
#!/bin/sh
# xring-card0.sh — create the missing GPU device nodes inside the
# Droidspaces ubuntu2604 container (XRING O1 has no renderD*; every GBM/EGL/
# DRM client opens /dev/dri/card0 directly, and PanVK/Panfrost need /dev/mali0).
#
# v7.6.0-compatible update (SPDX-License-Identifier: LicenseRef-MITNC-1.0):
#   * fails soft. `mknod` needs the host's root, so an unprivileged
#     container (Droidspaces v7.6.0 user-namespace mode) always gets EPERM
#     here. The old script died with a non-zero status, which marked the
#     `xring-card0.service` unit failed and, through `desktop-session.service`
#     `Requires=`, took the whole boot down with it. Now the reason is printed
#     and the unit stays green; the desktop session still waits for the Anland
#     socket and degrades on its own if the GPU stack cannot come up.
#   * on kernels without devtmpfs (droidspaces check reports devtmpfs=0, the
#     container /dev falls back to tmpfs), droidspacesd may not mirror
#     /dev/mali0 (char 10:295). Recreate it here as a best-effort fallback,
#     alongside /dev/dri/card0 (char 226:0), with the same soft-fail policy.
#
# Runs INSIDE the container as root (systemd unit `xring-card0.service`).

set -u

CARD=${U2604_CARD0_NODE:-/dev/dri/card0}
MALI=${U2604_MALI0_NODE:-/dev/mali0}
LOG=${U2604_CARD0_LOG:-/run/u2604-card0.log}

log() {
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$$" "$*" >> "$LOG" 2>/dev/null
    printf '%s\n' "$*"
}

ensure_node() {
    _path=$1
    _major=$2
    _minor=$3
    _what=$4
    mkdir -p "$(dirname "$_path")" 2>/dev/null || log "WARN cannot create $(dirname "$_path"): $?"
    if [ -c "$_path" ]; then
        # Idempotent: the unit is RemainAfterExit, but a manual re-run must not
        # clobber a node something else already created with the right numbers.
        chmod 0666 "$_path" 2>/dev/null || true
        chgrp droidspaces-gpu "$_path" 2>/dev/null || true
        log "$_path ($_what) already present"
        return 0
    fi
    [ -e "$_path" ] && rm -f "$_path" 2>/dev/null
    mknod "$_path" c "$_major" "$_minor" 2>/dev/null
    _rc=$?
    if [ "$_rc" -eq 0 ]; then
        chmod 0666 "$_path" 2>/dev/null || true
        chgrp droidspaces-gpu "$_path" 2>/dev/null || true
        log "created $_path (char $_major:$_minor, $_what)"
        return 0
    fi
    log "WARN mknod $_path failed (rc=$_rc): mknod needs the host's root, so an"
    log "WARN unprivileged (user-namespace) container cannot create it; the GPU"
    log "WARN stack will not come up. Keep the container privileged for PanVK."
    return 1
}

_soft=0
ensure_node "$CARD" 226 0 "card0" || _soft=1
ensure_node "$MALI" 10 295 "mali0, devtmpfs=0 fallback" || _soft=1
if [ "$_soft" -ne 0 ]; then
    log "WARN GPU device node creation incomplete; see the reasons above"
fi
# Soft-fail: never mark xring-card0.service failed on a privileged-only mknod.
exit 0
CARD0
chmod 755 /usr/local/sbin/xring-card0.sh
/usr/local/sbin/xring-card0.sh

cat > /etc/systemd/system/xring-card0.service <<'UNIT'
[Unit]
Description=Create /dev/dri/card0 node for XRING O1
Documentation=https://github.com/PECABOO/Droidspaces-Xring-O1
DefaultDependencies=no
After=local-fs.target
Before=graphical.target

[Service]
Type=oneshot
ExecStart=/usr/local/sbin/xring-card0.sh
RemainAfterExit=yes

[Install]
WantedBy=multi-user.target
UNIT
systemctl daemon-reload || true
systemctl enable xring-card0.service || true

# ------------------------------------------------------ 2. desktop user setup
say "configuring desktop user: $DESKTOP_USER"
if id "$DESKTOP_USER" >/dev/null 2>&1; then
    usermod -aG "sudo,video,render,audio,input,$GPU_GROUP" "$DESKTOP_USER" 2>/dev/null \
        || say "   WARN: some supplementary groups do not exist yet"
    printf '%s ALL=(ALL) NOPASSWD:ALL\n' "$DESKTOP_USER" > "/etc/sudoers.d/90-$DESKTOP_USER-nopasswd"
    chmod 440 "/etc/sudoers.d/90-$DESKTOP_USER-nopasswd"
    loginctl enable-linger "$DESKTOP_USER" 2>/dev/null || true
else
    say "   WARN: user $DESKTOP_USER missing; create it or pass --desktop-user"
fi

# -------------------------------------------------------------- 3. apt deps
if [ "$SKIP_APT" = "0" ]; then
    say "installing GPU + build dependencies"
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq
    apt-get install -y --no-install-recommends \
        zstd ca-certificates curl git sudo build-essential pkg-config \
        vulkan-tools mesa-utils mesa-utils-bin mesa-vulkan-drivers \
        libegl1 libgles2 libgbm1 libgbm-dev libwayland-client0 libwayland-egl1 \
        wayland-utils jq python3
else
    say "skipping apt (--skip-apt)"
fi

# --------------------------------------------------- 4. unpack the O3 stack
say "unpacking Mali stack into $STACK_DIR"
mkdir -p "$STACK_DIR"
zstd -dc "$TARBALL" | tar -xf - -C "$STACK_DIR"
ln -sfn "$STACK_DIR" "$CURRENT"
printf '   manifest:\n'
sed 's/^/     /' "$CURRENT/manifest.env" 2>/dev/null | head -12 || true

# ------------------------------------------------- 5. rebuild libgbm.so.1
# The shipped libgbm.so.1 dlopen()s a hardcoded Arch build path. Rebuild the
# shim against the distro's own libgbm so gbm_create_device() actually works.
say "rebuilding libgbm.so.1 shim (real lib: $REAL_GBM)"
[ -f "$REAL_GBM" ] || die "real libgbm not found: $REAL_GBM (install libgbm1)"
[ -f "$CURRENT/lib/libgbm.so.1" ] && [ ! -f "$CURRENT/lib/libgbm.so.1.bak-o3" ] \
    && cp "$CURRENT/lib/libgbm.so.1" "$CURRENT/lib/libgbm.so.1.bak-o3"

gcc -shared -fPIC -O2 -Wall -Wextra \
    -Wl,-soname,libgbm.so.1 \
    -DGBM_REAL_LIB="\"$REAL_GBM\"" \
    -o "$CURRENT/lib/libgbm.so.1" \
    "$STAGE/shim.c" -ldl -lpthread
chmod 755 "$CURRENT/lib/libgbm.so.1"

printf '   exported symbols: %s\n' "$(nm -D --defined-only "$CURRENT/lib/libgbm.so.1" | wc -l)"
printf '   soname          : %s\n' "$(readelf -d "$CURRENT/lib/libgbm.so.1" | sed -n 's/.*SONAME.*\[\(.*\)\]/\1/p')"
printf '   real lib string : %s\n' "$(strings "$CURRENT/lib/libgbm.so.1" | grep -m1 '^/usr/lib/.*libgbm' || echo '(not embedded as plain string)')"

# ------------------------------------------- 6. absolute-path Vulkan ICD
# CRITICAL: the ICD JSON shipped in the bundle uses a RELATIVE library_path
# ("../../../vkbridge/libvulkan_droidbridge.so"). The Vulkan loader resolves
# relative paths against the loader's CWD, not against the JSON's directory, so
# it works from one directory and fails from everywhere else. Always install an
# ABSOLUTE-path ICD into the system ICD dir.
say "installing absolute-path Vulkan ICD"
mkdir -p /usr/share/vulkan/icd.d
cat > "$ICD_ABS" <<ICD
{
    "file_format_version": "1.0.0",
    "ICD": {
        "library_path": "$CURRENT/vkbridge/libvulkan_droidbridge.so",
        "api_version": "1.4.341"
    }
}
ICD
chmod 644 "$ICD_ABS"
printf '   %s\n' "$ICD_ABS"
sed 's/^/     /' "$ICD_ABS"

# Convenience CLI symlinks shipped with the stack
ln -sfn "$CURRENT/bin/zc-run" /usr/local/bin/zc-run 2>/dev/null || true
ln -sfn "$CURRENT/bin/mbctl"  /usr/local/bin/mbctl  2>/dev/null || true

# -------------------------------------------------------------- 7. verify
if [ "$SKIP_VERIFY" = "1" ]; then
    say "skipping verification (--skip-verify)"
    say "MALI_STACK_SETUP_OK"
    exit 0
fi

say "verifying Vulkan and Zink GL"
ls -la /dev/dri/card0 /dev/mali0 "$SOCK_DIR/mali.sock" 2>&1 || true

run_as_user() {
    if id "$DESKTOP_USER" >/dev/null 2>&1; then
        su - "$DESKTOP_USER" -c "$1"
    else
        bash -lc "$1"
    fi
}

run_as_user '
    export VK_DRIVER_FILES='"$ICD_ABS"'
    export VKBRIDGE_SOCKET='"$SOCK_DIR"'/mali.sock
    export LD_LIBRARY_PATH='"$CURRENT"'/mesa/kopper/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}
    export LIBGL_DRIVERS_PATH='"$CURRENT"'/mesa/kopper/usr/lib/dri
    export GALLIUM_DRIVER=zink
    export MESA_LOADER_DRIVER_OVERRIDE=zink
    export PANFROST_KBASE_GL_DEFAULT=zink

    echo "--- vulkaninfo --summary ---"
    vulkaninfo --summary 2>&1 | grep -E "GPU|deviceName|apiVersion|driverName|driverInfo|ERROR" | head -20

    echo "--- eglinfo -B (zink on kopper Mesa) ---"
    eglinfo -B 2>&1 | grep -iE "platform|vendor|renderer|version|zink|mali|error" | head -25 || true
' || say "   WARN: verification reported errors (see above)"

say "MALI_STACK_SETUP_OK"
cat <<'EOF'

Expected on success:

  vulkaninfo --summary
    deviceName  = Mali-G925-Immortalis
    apiVersion  = 1.3.278
    driverInfo  = r49p1

  eglinfo -B
    OpenGL core profile version string: 4.6 (Core Profile) Mesa ... (zink)
    OpenGL ES profile version string:   3.2 Mesa ... (zink)

EOF

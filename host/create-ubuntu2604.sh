#!/system/bin/sh
# shellcheck shell=sh disable=SC2012,SC2016
# create-ubuntu2604.sh — build a sparse ext4 Ubuntu 26.04 (resolute) ARM64
# rootfs for Droidspaces, apply the official post_extract_fixes.sh, point apt
# at a configurable mirror, write the container config, and start the container.
#
# v7.6.0-compatible update (SPDX-License-Identifier: LicenseRef-MITNC-1.0):
#   * accepts BOTH the v7.4.0 and the v7.6.0 post_extract_fixes.sh. The v7.6.0
#     script runs inside the app's rootfs_jail and takes a machine-id argument
#     (it no longer reads /proc or runs anything from the archive); the old
#     v7.4.0 script is called the way it always was. The helper detects the
#     script generation by looking for the machine-id parameter it expects.
#   * writes an explicit `unprivileged=0` (v7.4.0 keeps it verbatim as an
#     unknown key, v7.6.0 manages it) and leaves `uuid`/`static_nat_ip` to
#     Droidspaces instead of shipping literal placeholders that break the
#     first start.
#   * keeps `bind_mounts=` option-free: v7.6.0 refuses bind options it does
#     not know, v7.4.0 ignores them.
#
# Usage:
#   create-ubuntu2604.sh --stage /data/local/tmp/ds-u2604-stage \
#                        [--name ubuntu2604] [--size-gb 64] \
#                        [--mirror https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports] \
#                        [--hw-access 1] [--no-start]
#
# --stage must contain:
#   rootfs.tar.xz            (ubuntu 26.04 resolute arm64, from linuxcontainers.org mirror)
#   post_extract_fixes.sh    (from a Droidspaces APK: assets/post_extract_fixes.sh,
#                             v7.4.0 or v7.6.0, both accepted)

set -eu

PROG=$(basename "$0")

BB=${BB:-/data/local/Droidspaces/bin/busybox}
DS=${DS:-/data/local/Droidspaces/bin/droidspaces}
STAGE=""
CTR=${CTR:-ubuntu2604}
SIZE_GB=${SIZE_GB:-64}
MIRROR=${MIRROR:-https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports}
HW_ACCESS=${HW_ACCESS:-1}
NET_MODE=${NET_MODE:-nat}
DO_START=1

usage() {
    sed -n '2,36p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

die() { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)     STAGE=${2:?}; shift 2 ;;
        --name)      CTR=${2:?}; shift 2 ;;
        --size-gb)   SIZE_GB=${2:?}; shift 2 ;;
        --mirror)    MIRROR=${2:?}; shift 2 ;;
        --hw-access) HW_ACCESS=${2:?}; shift 2 ;;
        --net-mode)  NET_MODE=${2:?}; shift 2 ;;
        --no-start)  DO_START=0; shift ;;
        -h|--help)   usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

[ -n "$STAGE" ] || die "--stage is required"

CTR_DIR=/data/local/Droidspaces/Containers/$CTR
IMG=$CTR_DIR/rootfs.img
CFG=$CTR_DIR/container.config
MNT=/data/local/tmp/ds-mnt-$CTR
SOCK_HOST=/data/local/tmp/mb-sock-$CTR
LOOP=""

cleanup() {
    set +e
    if mount 2>/dev/null | grep -q " $MNT "; then
        umount "$MNT" 2>/dev/null || umount -l "$MNT" 2>/dev/null
    fi
    if [ -n "$LOOP" ]; then
        losetup -d "$LOOP" 2>/dev/null || true
    fi
}
trap cleanup EXIT

# --------------------------------------------------------------- 0. preflight
say "preflight"
[ "$(id -u)" = "0" ] || die "must run as root"
[ -x "$BB" ] || die "busybox not executable: $BB"
[ -x "$DS" ] || die "droidspaces not executable: $DS"
[ -f "$STAGE/rootfs.tar.xz" ] || die "missing $STAGE/rootfs.tar.xz"
[ -f "$STAGE/post_extract_fixes.sh" ] || die "missing $STAGE/post_extract_fixes.sh"
[ -e /dev/loop-control ] || die "/dev/loop-control missing (CONFIG_BLK_DEV_LOOP required)"
printf '   name    : %s\n' "$CTR"
printf '   size    : %s GB (sparse)\n' "$SIZE_GB"
printf '   mirror  : %s\n' "$MIRROR"

# -------------------------------------------- 1. sparse image + ext4 + label
say "creating ${SIZE_GB}G sparse ext4 image"
mkdir -p "$CTR_DIR" "$MNT" "$SOCK_HOST"
chmod 1777 "$SOCK_HOST"

if [ -f "$IMG" ]; then
    die "$IMG already exists; refusing to overwrite (remove it by hand if intended)"
fi

"$BB" truncate -s "${SIZE_GB}G" "$IMG"
/system/bin/mke2fs -t ext4 -F -L "$CTR" "$IMG" >/dev/null
chcon u:object_r:vold_data_file:s0 "$IMG" 2>/dev/null || say "   WARN: chcon unavailable, continuing"

# ------------------------------------------------- 2. mount & extract rootfs
say "mounting and extracting rootfs"
LOOP=$(/system/bin/losetup -f) || die "no free loop device"
/system/bin/losetup "$LOOP" "$IMG" || die "losetup failed on $LOOP"
mount -t ext4 "$LOOP" "$MNT" || die "mount failed"

"$BB" xzcat "$STAGE/rootfs.tar.xz" | "$BB" tar -xpf - -C "$MNT" || die "rootfs extraction failed"
printf '   extracted top level: %s\n' "$(ls "$MNT" | tr '\n' ' ')"

# ------------------------------- 3. official Droidspaces post-extract fixes
# The v7.6.0 script expects to run inside the app's rootfs_jail with a
# machine-id argument and no /proc; the v7.4.0 script reads /proc itself.
# Detection is by what the script does with its arguments, not by version.
say "applying official post_extract_fixes.sh"
if grep -qE 'MACHINE_ID=.*"?\$2"?' "$STAGE/post_extract_fixes.sh" 2>/dev/null \
   && ! grep -q 'cat /proc/sys/kernel/random/uuid' "$STAGE/post_extract_fixes.sh"; then
    say "   v7.6.0-style post_extract_fixes.sh (machine-id argument, no /proc)"
    MACHINE_ID=$("$BB" tr -d '-\n' < /proc/sys/kernel/random/uuid)
    [ -n "$MACHINE_ID" ] || die "could not generate a machine-id"
    BUSYBOX_PATH="$BB" sh "$STAGE/post_extract_fixes.sh" "$MNT" "$MACHINE_ID" \
        || die "post_extract_fixes.sh failed"
else
    say "   v7.4.0-style post_extract_fixes.sh (chroot path)"
    BUSYBOX_PATH="$BB" sh "$STAGE/post_extract_fixes.sh" "$MNT" \
        || die "post_extract_fixes.sh failed"
fi

# ------------------------------------- 4. mountpoints, apt mirror, resolv.conf
say "configuring mountpoints and apt mirror"
mkdir -p "$MNT/opt/mb-sock" "$MNT/opt/mali-stack"
chmod 777 "$MNT/opt/mb-sock"

if [ -f "$MNT/etc/apt/sources.list.d/ubuntu.sources" ]; then
    cp "$MNT/etc/apt/sources.list.d/ubuntu.sources" \
       "$MNT/etc/apt/sources.list.d/ubuntu.sources.bak-orig"
    "$BB" sed -i "s|http://ports.ubuntu.com/ubuntu-ports|$MIRROR|g" \
        "$MNT/etc/apt/sources.list.d/ubuntu.sources"
    printf '   mirror applied to ubuntu.sources\n'
else
    say "   WARN: ubuntu.sources not found; leaving apt config untouched"
fi

if [ ! -e "$MNT/etc/resolv.conf" ] || [ -L "$MNT/etc/resolv.conf" ]; then
    rm -f "$MNT/etc/resolv.conf"
    printf 'nameserver 223.5.5.5\nnameserver 8.8.8.8\n' > "$MNT/etc/resolv.conf"
    printf '   resolv.conf written\n'
fi

# ------------------------------------------------------ 5. unmount & sync
say "unmounting and syncing"
sync
umount "$MNT" || die "umount failed"
losetup -d "$LOOP" || true
LOOP=""
chcon u:object_r:vold_data_file:s0 "$IMG" 2>/dev/null || true
sync

# --------------------------------------------------------- 6. container.config
say "writing $CFG"
# No literal uuid/static_nat_ip placeholder: the runtime refuses both, so the
# lines stay commented and Droidspaces fills them in on first start.
cat > "$CFG.new" <<EOF
# Droidspaces container configuration
# Target: Xiaomi Pad 7 Ultra (jinghu / XRING O1), GKI 6.18.21, 4K pages

name=$CTR
hostname=$CTR
rootfs_path=$IMG

net_mode=$NET_MODE
disable_ipv6=0

enable_android_storage=1
enable_hw_access=$HW_ACCESS
enable_gpu_mode=1
enable_x11=0
enable_virgl=0
enable_pulseaudio=0
enable_anland=1

selinux_permissive=0
allow_sandboxing=1
allow_vts=0
memory_limit=8589934592
allow_swap=1
volatile_mode=0
unprivileged=0
force_cgroupv1=0
foreground=0

# static_nat_ip=172.28.0.10
# uuid=<GENERATED_BY_DROIDSPACES_ON_FIRST_START>

bind_mounts=$SOCK_HOST:/opt/mb-sock,/dev/dma_heap:/dev/dma_heap

run_at_boot=0

use_sparse_image=1
sparse_image_size_gb=$SIZE_GB
EOF
chmod 644 "$CFG.new"
sync
mv -f "$CFG.new" "$CFG"
sync

# ------------------------------------------------------------- 7. start it
if [ "$DO_START" = "1" ]; then
    say "starting $CTR"
    "$DS" -C "$CFG" start || die "container start failed"
    sleep 4
    "$DS" show || true

    say "in-container verification"
    "$DS" -n "$CTR" run -- /bin/bash -lc '
        echo "OS      : $(grep PRETTY_NAME /etc/os-release)"
        echo "PID1    : $(ps -p 1 -o comm=)"
        echo "systemd : $(systemctl is-system-running 2>&1 || true)"
        echo "anland  : $(ls -l /run/display.sock 2>&1)"
        echo "nodes   :"
        ls -ld /dev/mali0 /dev/dma_heap/system /opt/mb-sock /dev/dri 2>&1 || true
        echo "userns  : $(unshare -U true && echo OK || echo FAIL)"
        echo "dns     : $(getent hosts ports.ubuntu.com | head -1 || echo DNS_FAIL)"
    ' || say "   WARN: in-container verification had errors"
    say "CONTAINER_START_OK"
else
    say "container config written; start it with:"
    printf '   %s -C %s start\n' "$DS" "$CFG"
fi

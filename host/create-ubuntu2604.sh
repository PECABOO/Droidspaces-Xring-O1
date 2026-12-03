#!/system/bin/sh
# create-ubuntu2604.sh — build a 32 GB sparse ext4 Ubuntu 26.04 (resolute) ARM64
# rootfs for Droidspaces, apply the official post_extract_fixes.sh, point apt at
# a configurable mirror, write the container config, and start the container.
#
# Runs ON DEVICE as root.
#
# WHAT IT DOES
#   1. truncate a sparse 32 GB image + mke2fs -t ext4, relabel for vold
#   2. losetup + mount, extract rootfs.tar.xz
#   3. run Droidspaces' official post_extract_fixes.sh against the mountpoint
#   4. configure mountpoints (mb-sock, mali-stack), apt mirror, resolv.conf
#   5. unmount, fsync, write container.config, start, verify
#
# The image is SPARSE: 32 GB of address space, only the real rootfs (~2 GB)
# occupies disk. `du -h` shows actual usage, `ls -lh` shows apparent size.
#
# Usage:
#   create-ubuntu2604.sh --stage /data/local/tmp/ds-u2604-stage \
#                        [--name ubuntu2604] [--size-gb 32] \
#                        [--mirror https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports] \
#                        [--no-start]
#
# --stage must contain:
#   rootfs.tar.xz            (ubuntu 26.04 resolute arm64, from linuxcontainers.org mirror)
#   post_extract_fixes.sh    (from Droidspaces-universal-v7.2.0 APK, assets/post_extract_fixes.sh)
set -eu

PROG=$(basename "$0")

BB=${BB:-/data/local/Droidspaces/bin/busybox}
DS=${DS:-/data/local/Droidspaces/bin/droidspaces}
STAGE=""
CTR=${CTR:-ubuntu2604}
SIZE_GB=${SIZE_GB:-32}
MIRROR=${MIRROR:-https://mirrors.tuna.tsinghua.edu.cn/ubuntu-ports}
DO_START=1

usage() {
    sed -n '2,32p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

die() { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)    STAGE=${2:?}; shift 2 ;;
        --name)     CTR=${2:?}; shift 2 ;;
        --size-gb)  SIZE_GB=${2:?}; shift 2 ;;
        --mirror)   MIRROR=${2:?}; shift 2 ;;
        --no-start) DO_START=0; shift ;;
        -h|--help)  usage ;;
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
chmod 777 "$SOCK_HOST"

if [ -f "$IMG" ]; then
    die "$IMG already exists; refusing to overwrite (remove it by hand if intended)"
fi

"$BB" truncate -s "${SIZE_GB}G" "$IMG"
/system/bin/mke2fs -t ext4 -L "$CTR" -F "$IMG" >/dev/null
# vold_data_file is the context SELinux expects for a file under /data/local;
# without it the container's own SELinux domain may be denied on the image.
chcon u:object_r:vold_data_file:s0 "$IMG" 2>/dev/null || say "   WARN: chcon unavailable, continuing"

# ------------------------------------------------- 2. mount & extract rootfs
say "mounting and extracting rootfs"
LOOP=$(/system/bin/losetup -f) || die "no free loop device"
/system/bin/losetup "$LOOP" "$IMG" || die "losetup failed on $LOOP"
mount -t ext4 "$LOOP" "$MNT" || die "mount failed"

"$BB" xzcat "$STAGE/rootfs.tar.xz" | "$BB" tar -xpf - -C "$MNT" || die "rootfs extraction failed"
printf '   extracted top level: %s\n' "$(ls "$MNT" | tr '\n' ' ')"

# ------------------------------- 3. official Droidspaces post-extract fixes
say "applying official post_extract_fixes.sh"
BUSYBOX_PATH="$BB" sh "$STAGE/post_extract_fixes.sh" "$MNT" || die "post_extract_fixes.sh failed"

# ------------------------------------- 4. mountpoints, apt mirror, resolv.conf
say "configuring mountpoints and apt mirror"
mkdir -p "$MNT/opt/mb-sock" "$MNT/opt/mali-stack"
chmod 777 "$MNT/opt/mb-sock"

# Ubuntu 26.04 uses the deb822 .sources format, not the classic one-line list.
if [ -f "$MNT/etc/apt/sources.list.d/ubuntu.sources" ]; then
    cp "$MNT/etc/apt/sources.list.d/ubuntu.sources" \
       "$MNT/etc/apt/sources.list.d/ubuntu.sources.bak-orig"
    "$BB" sed -i "s|http://ports.ubuntu.com/ubuntu-ports|$MIRROR|g" \
        "$MNT/etc/apt/sources.list.d/ubuntu.sources"
    printf '   mirror applied to ubuntu.sources\n'
else
    say "   WARN: ubuntu.sources not found; leaving apt config untouched"
fi

# resolv.conf is usually a symlink to systemd-resolved's stub in the image;
# inside the container that stub is not running, so replace it with real DNS.
if [ ! -e "$MNT/etc/resolv.conf" ] || [ -L "$MNT/etc/resolv.conf" ]; then
    rm -f "$MNT/etc/resolv.conf"
    printf 'nameserver 223.5.5.5\nnameserver 8.8.8.8\n' > "$MNT/etc/resolv.conf"
    printf '   resolv.conf written\n'
fi

# --------------------------------------------------------- 5. unmount & sync
say "unmounting and syncing"
sync
umount "$MNT" || die "umount failed"
losetup -d "$LOOP" || true
LOOP=""
chcon u:object_r:vold_data_file:s0 "$IMG" 2>/dev/null || true
sync
printf '   apparent size : %s\n' "$(ls -lh "$IMG" | awk '{print $5}')"
printf '   disk usage    : %s\n' "$(du -h "$IMG" | awk '{print $1}')"

# ------------------------------------------------------ 6. container.config
say "writing $CFG"
cat > "$CFG.new" <<EOF
# Droidspaces container configuration
# Target: Xiaomi Pad 7 Ultra (jinghu / XRING O1), GKI 6.18.21, 4K pages, VA_BITS=39

name=$CTR
hostname=$CTR
rootfs_path=$IMG

# Host networking keeps the container on the same netns as Android; the
# XRING O1 vendor stack has no macvlan support we can rely on.
net_mode=host
disable_ipv6=0

# Android storage passthrough (/sdcard etc.)
enable_android_storage=1

# enable_hw_access=0 because we deliberately do NOT want the whole devtmpfs;
# enable_gpu_mode=1 mirrors /dev/mali0 and /dev/dma_heap only.
# /dev/dri/card0 does NOT exist on this SoC and is created inside the
# container by xring-card0.service (mknod c 226 0).
enable_hw_access=0
enable_gpu_mode=1

enable_x11=0
enable_virgl=0
enable_pulseaudio=0

# Keep SELinux enforcing: the container runs in its own domain and the
# droidspacesd daemon was verified under Enforcing.
selinux_permissive=0
allow_sandboxing=1

volatile_mode=0

# mb-sock carries the MaliBridge vkbridge-server unix socket;
# /dev/dma_heap is needed by the dma-buf import experiment.
bind_mounts=$SOCK_HOST:/opt/mb-sock,/dev/dma_heap:/dev/dma_heap

run_at_boot=0
enable_anland=1
force_cgroupv1=0

use_sparse_image=1
sparse_image_size_gb=$SIZE_GB
allow_swap=1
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
        echo "glibc   : $(ldd --version | head -1)"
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

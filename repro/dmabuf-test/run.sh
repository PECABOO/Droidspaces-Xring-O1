#!/usr/bin/env bash
# run.sh — reproduce the dma-buf -> container VkImage import experiment end to end.
#
#   Android host (root)                       Droidspaces container
#   -------------------                       ---------------------
#   sender: /dev/dma_heap alloc,              importer: recv fd, VkInstance via
#   BGRA pattern, SCM_RIGHTS of the fd   ->   libvulkan_droidbridge.so,
#   over a socket inside the container's      vkCreateImage +
#   /opt/mb-sock bind mount                   vkGetMemoryFdPropertiesKHR +
#                                             VkImportMemoryFdInfoKHR + vkBindImageMemory,
#                                             copy + sample through a pipeline, compare.
#
# WHAT IS WRITTEN
#   host   : /data/local/tmp/dmabuf-test/*  (build artifacts, logs)
#   container: /root/dmabuf-test/*          (compiled importer, SPIR-V)
#   repo   : repro/dmabuf-test/build/*      (logs)
#   Nothing else. No presenter, no ICD, no module, no X server is touched.
#
# PREREQUISITES
#   * a running Droidspaces container with enable_gpu_mode=1 and
#     bind_mounts=...:/opt/mb-sock,/dev/dma_heap:/dev/dma_heap
#     (see host/create-ubuntu2604.sh)
#   * MaliBridge vkbridge-server running on the host
#     (see host/ksu-module/u2604_mali_host/)
#   * an Android NDK for the host-side sender
#
# usage:
#   bash repro/dmabuf-test/run.sh
#   W=256 H=128 bash repro/dmabuf-test/run.sh
#   CTR=ubuntu2604 ADB="adb -s <SERIAL>" bash repro/dmabuf-test/run.sh
#
# env:
#   ADB, NDK, CTR, DS, W, H, STRIDE, BYTES, HEAP, TIMEOUT, RETRIES,
#   VKDB_MODE, VKDB_OLDL, VKDB_IMPORT, VKDB_GPUCLEAR
set -uo pipefail

# No hardcoded serial: with exactly one device attached, `adb` works bare.
# For multi-device setups, export ADB="adb -s <SERIAL>".
ADB=${ADB:-adb}

NDK=${NDK:-/tmp/android-ndk-r27c}
CC=${CC:-$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android30-clang}

CTR=${CTR:-ubuntu2604}
DS=${DS:-/data/local/Droidspaces/bin/droidspaces}

HERE=$(cd "$(dirname "$0")" && pwd)
BUILD=${BUILD:-$HERE/build}

# Host-side staging (adb shell user can write here).
AND_DIR=/data/local/tmp/dmabuf-test
# Container-side paths. /opt/mb-sock is the Droidspaces bind mount, visible from
# both sides; the sender creates its listening socket there.
SOCK_HOST=/data/local/tmp/mb-sock-$CTR/dmabuf-test.sock
SOCK_CT=/opt/mb-sock/dmabuf-test.sock
CT_WORK=/root/dmabuf-test
LOG=/data/local/tmp/mb-sock-$CTR/server.log

W=${W:-64}
H=${H:-64}
STRIDE=${STRIDE:-$((W * 4))}
BYTES=${BYTES:-0}
HEAP=${HEAP:-system-uncached}
TIMEOUT=${TIMEOUT:-90}
RETRIES=${RETRIES:-2}

mkdir -p "$BUILD"
say() { printf '== %s\n' "$*"; }

# Run a command inside the container as root.
in_ct() {
    $ADB shell "su -c '$DS -n $CTR run -- /bin/bash -lc \"$1\"'"
}

# ---------------------------------------------------------------- 1. build sender
say "building the Android sender with $CC"
[ -x "$CC" ] || { echo "no NDK compiler at $CC (set NDK=)"; exit 1; }
"$CC" -O2 -Wall -o "$BUILD/sender" "$HERE/android-dmabuf-sender.c" -I"$HERE" || exit 1
ls -l "$BUILD/sender"

# ---------------------------------------------------------------- 2. push sources
say "pushing sources to the device"
# adb push runs as the shell user: /data/local/tmp is writable, but the container
# work dir needs root, so sources land in AND_DIR and one `su cp` moves them in.
$ADB shell "su -c 'mkdir -p $AND_DIR/ct/shaders && chmod 777 $AND_DIR $AND_DIR/ct $AND_DIR/ct/shaders; true'" || exit 1
$ADB push "$BUILD/sender" "$AND_DIR/sender" >/dev/null || { echo "push sender failed"; exit 1; }

for f in container-dmabuf-import.c vkdb_proto.h build-in-ct.sh \
         shaders/fullscreen.vert shaders/fs_sample.frag shaders/fs_texelfetch.frag; do
    $ADB push "$HERE/$f" "$AND_DIR/ct/$f" >/dev/null || { echo "push $f failed"; exit 1; }
done

$ADB shell "su -c '
    chmod 755 $AND_DIR/sender
    mkdir -p $CT_WORK/shaders
    cp -f $AND_DIR/ct/*.c $AND_DIR/ct/*.h $AND_DIR/ct/*.sh $CT_WORK/
    cp -f $AND_DIR/ct/shaders/* $CT_WORK/shaders/
    chmod -R a+r $CT_WORK
    ls -l $CT_WORK $CT_WORK/shaders
'" || exit 1

# ------------------------------------------------- 3. build importer in container
say "building the importer inside container $CTR"
$ADB shell "su -c '$DS -n $CTR run -- /bin/sh $CT_WORK/build-in-ct.sh'" 2>&1 | tee "$BUILD/build-in-ct.log"
grep -q "^build: done" "$BUILD/build-in-ct.log" || { echo "in-container build failed"; exit 1; }

# ------------------------------------------------------ 4. remember log offset
OFF=$($ADB shell "su -c 'stat -c %s $LOG 2>/dev/null || echo 0'" | tr -d '\r')
say "server log starts at byte $OFF"

# ------------------------------------------------------------- 5. round trip
attempt=0
final_log=""
while : ; do
    attempt=$((attempt + 1))
    snd="$BUILD/sender-$attempt.log"
    imp="$BUILD/import-$attempt.log"
    say "attempt $attempt: sender ${W}x${H} stride $STRIDE heap $HEAP bytes ${BYTES:-0}"

    # The sender listens on the host side of the bind mount; the importer connects
    # through the container view of the same file.
    $ADB shell "su -c '$AND_DIR/sender $SOCK_HOST $W $H $STRIDE $HEAP $TIMEOUT $BYTES'" >"$snd" 2>&1 &
    spid=$!

    up=0
    for _ in $(seq 1 60); do
        if $ADB shell "su -c 'test -S $SOCK_HOST && echo up'" 2>/dev/null | grep -q up; then
            up=1
            break
        fi
        sleep 0.25
    done
    if [ "$up" != 1 ]; then
        say "the sender never listened; its log:"
        sed 's/^/   /' "$snd"
        kill $spid 2>/dev/null
        exit 1
    fi

    cat > "$BUILD/in-ct-$attempt.sh" <<EOF
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/90-droidbridge.json
export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/90-droidbridge.json
export VKBRIDGE_SOCKET=/opt/mb-sock/mali.sock
export VKDB_MODE='${VKDB_MODE:-}'
export VKDB_OLDL='${VKDB_OLDL:-undefined}'
export VKDB_IMPORT='${VKDB_IMPORT:-plain}'
export VKDB_GPUCLEAR='${VKDB_GPUCLEAR:-}'
cd $CT_WORK || exit 1
exec ./import $SOCK_CT $CT_WORK/spv/fullscreen.vert.spv $CT_WORK/spv/fs_sample.frag.spv \\
    $CT_WORK/spv/fs_texelfetch.frag.spv
EOF

    $ADB push "$BUILD/in-ct-$attempt.sh" "$AND_DIR/in-ct.sh" >/dev/null
    $ADB shell "su -c '$DS -n $CTR run -- /bin/bash $AND_DIR/in-ct.sh'" 2>&1 | tee "$imp"
    rc=${PIPESTATUS[0]}
    wait $spid
    say "importer exit $rc, sender exit $?"

    final_log=$imp
    pitch=$(sed -n 's/^##RESTRIDE \([0-9]*\) \([0-9]*\)$/\1 \2/p' "$imp" | head -1)
    if [ -n "$pitch" ] && [ "$attempt" -le "$RETRIES" ]; then
        STRIDE=${pitch% *}
        BYTES=${pitch#* }
        say "the image wants stride $STRIDE and $BYTES bytes; rerunning the sender with those"
        continue
    fi
    break
done

# ---------------------------------------------------- 6. server log for this run
$ADB shell "su -c 'tail -c +$((OFF + 1)) $LOG'" > "$BUILD/server-tail.log" 2>&1
say "server log lines added by this run: $(wc -l < "$BUILD/server-tail.log")"
grep -iE "dma-buf|dmaheap|import|external|device .* created|LINEAR modifier" \
    "$BUILD/server-tail.log" | tail -40

# -------------------------------------------------------------- 7. verdict
say "result"
grep -E "^(import: (== RESULT|--- content|.*: .* pixels differ)|##RESTRIDE)" "$final_log" || true
echo
echo "artifacts: $BUILD/{sender-*,import-*,server-tail.log}"

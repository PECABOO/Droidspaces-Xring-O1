#!/bin/sh
# build-in-ct.sh — runs INSIDE the container (pushed then executed by run.sh):
# compiles the importer and the three shaders. Sources arrive in /root/dmabuf-test;
# nothing outside /root/dmabuf-test is written.
set -u
SRC=${SRC:-/root/dmabuf-test}
OUT=${OUT:-/root/dmabuf-test}
mkdir -p "$OUT/spv"

# Vulkan headers used by the rest of the container tests (no libvulkan-dev here)
INC=
for d in /root/vkheaders /usr/include; do
    [ -f "$d/vulkan/vulkan.h" ] && INC="$INC -I$d"
done
if [ -z "$INC" ]; then
    echo "build: no vulkan headers found" >&2
    exit 1
fi
LIB=/usr/lib/aarch64-linux-gnu/libvulkan.so.1
[ -f "$LIB" ] || LIB=/usr/lib/aarch64-linux-gnu/libvulkan.so

echo "build: gcc -O2 $INC -o $OUT/import $SRC/container-dmabuf-import.c $LIB"
gcc -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers $INC -I"$SRC" -o "$OUT/import" "$SRC/container-dmabuf-import.c" "$LIB" || exit 1
echo "build: importer ok ($(stat -c %s "$OUT/import") bytes)"

# glslangValidator ships in glslang-tools_11.8.0+1.3.204.0-1_arm64.deb; extract it once, locally
G="$OUT/tools/usr/bin/glslangValidator"
if [ ! -x "$G" ]; then
    DEB=$(ls /root/glslang-tools_*.deb 2>/dev/null | head -1)
    if [ -z "$DEB" ]; then
        ( cd /root && apt-get download glslang-tools >/dev/null 2>&1 )
        DEB=$(ls /root/glslang-tools_*.deb 2>/dev/null | head -1)
    fi
    [ -n "$DEB" ] && dpkg-deb -x "$DEB" "$OUT/tools"
fi
if [ -x "$G" ]; then
    "$G" -V -o "$OUT/spv/fullscreen.vert.spv" "$SRC/shaders/fullscreen.vert" || exit 1
    "$G" -V -o "$OUT/spv/fs_sample.frag.spv" "$SRC/shaders/fs_sample.frag" || exit 1
    "$G" -V -o "$OUT/spv/fs_texelfetch.frag.spv" "$SRC/shaders/fs_texelfetch.frag" || exit 1
    echo "build: shaders ok: $(ls -l $OUT/spv/*.spv | tr '\n' ' ')"
else
    echo "build: no glslangValidator, cannot build the shaders" >&2
    exit 1
fi

echo "build: done"

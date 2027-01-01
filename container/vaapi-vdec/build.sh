#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# Build script for T74 Phase 2 pure-userspace VA-API 1.23 driver and optional
# DRM render-node LD_PRELOAD shim.
#   Host x86_64 : $BUILD_DIR/host/{u2604_drv_video.so,libu2604_dri_render.so,test_vaapi_host}
#   ARM64 Linux : $BUILD_DIR/arm64/{u2604_drv_video.so,libu2604_dri_render.so}
#
# Environment:
#   BUILD_DIR       output directory (default: ./build next to this script)
#   VDEC_PROTO_DIR  Phase 1 protocol header dir
#                   (default: ../../host/vdec-bridge)
#   VENC_PROTO_DIR  T86 encode protocol header dir
#                   (default: ../../host/venc-bridge)
#   HOST_ONLY=1     build only host x86_64 artifacts
#   SANITIZE=1      build host artifacts with ASan/UBSan
#   SYSROOT_INC     libva + libdrm header root (default: auto-detect
#                   /usr/include / /usr/local/include when libva-dev is
#                   installed; otherwise pass SYSROOT_INC=/path/to/usr/include)
#   CXX / CC / ARM_CXX / ARM_CC / ARM_STRIP  toolchain overrides

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
mkdir -p "$BUILD_DIR"
BUILD_DIR="$(cd -- "$BUILD_DIR" && pwd)"
HOST_DIR="$BUILD_DIR/host"
ARM_DIR="$BUILD_DIR/arm64"

VDEC_PROTO_DIR="${VDEC_PROTO_DIR:-$SCRIPT_DIR/../../host/vdec-bridge}"
if [[ ! -f "$VDEC_PROTO_DIR/u2604_vdec_proto.h" ]]; then
    echo "error: missing Phase 1 protocol header under $VDEC_PROTO_DIR" >&2
    exit 1
fi
VDEC_PROTO_DIR="$(cd -- "$VDEC_PROTO_DIR" && pwd)"

VENC_PROTO_DIR="${VENC_PROTO_DIR:-$SCRIPT_DIR/../../host/venc-bridge}"
if [[ ! -f "$VENC_PROTO_DIR/u2604_venc_proto.h" ]]; then
    echo "error: missing T86 encode protocol header under $VENC_PROTO_DIR" >&2
    exit 1
fi
VENC_PROTO_DIR="$(cd -- "$VENC_PROTO_DIR" && pwd)"

SYSROOT_INC="${SYSROOT_INC:-}"
if [[ -z "$SYSROOT_INC" ]]; then
    for cand in /usr/include /usr/local/include; do
        if [[ -f "$cand/va/va.h" ]] && [[ -f "$cand/libdrm/drm_fourcc.h" ]]; then
            SYSROOT_INC="$cand"
            break
        fi
    done
fi
if [[ -z "$SYSROOT_INC" || ! -f "$SYSROOT_INC/va/va.h" ]]; then
    echo "error: missing VA-API headers (install libva-dev or set SYSROOT_INC=/path/to/usr/include)" >&2
    exit 1
fi
if [[ ! -f "$SYSROOT_INC/libdrm/drm_fourcc.h" && ! -f "$SYSROOT_INC/drm_fourcc.h" ]]; then
    echo "error: missing libdrm headers (install libdrm-dev or set SYSROOT_INC=/path/to/usr/include)" >&2
    exit 1
fi
SYSROOT_INC="$(cd -- "$SYSROOT_INC" && pwd)"
# System headers live under /usr/include (with libdrm under libdrm/); add
# $SYSROOT_INC/libdrm as well for callers that include <drm_fourcc.h>.
VA_INCLUDE_DIRS=("-I$SYSROOT_INC")
if [[ -d "$SYSROOT_INC/libdrm" ]]; then
    VA_INCLUDE_DIRS+=("-I$SYSROOT_INC/libdrm")
fi

HOST_CXX="${CXX:-g++}"
HOST_CC="${CC:-gcc}"
ARM_CXX="${ARM_CXX:-aarch64-linux-gnu-g++}"
ARM_CC="${ARM_CC:-aarch64-linux-gnu-gcc}"
ARM_STRIP="${ARM_STRIP:-aarch64-linux-gnu-strip}"

for tool in "$HOST_CXX" "$HOST_CC" "$ARM_CXX" "$ARM_CC" "$ARM_STRIP"; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "error: required toolchain program not found: $tool" >&2
        exit 1
    fi
done

for src in h264_bitstream.h hevc_bitstream.h av1_bitstream.h nv12_copy.h \
           u2604_drv_video.cpp libu2604_dri_render.c test_vaapi_host.cpp; do
    if [[ ! -f "$SCRIPT_DIR/$src" ]]; then
        echo "error: missing source file: $SCRIPT_DIR/$src" >&2
        exit 1
    fi
done

mkdir -p "$HOST_DIR" "$ARM_DIR"

cat > "$BUILD_DIR/u2604_drv_video.map" <<'EOF'
{
  global:
    __vaDriverInit_1_23;
    __vaDriverInit_1_22;
  local:
    *;
};
EOF

cat > "$BUILD_DIR/libu2604_dri_render.map" <<'EOF'
{
  global:
    open;
    open64;
    openat;
    openat64;
    access;
    stat;
    lstat;
  local:
    *;
};
EOF

COMMON_CPPFLAGS=(
    -std=c++17
    -O2
    -Wall
    -Wextra
    -Werror
    -fPIC
    -fvisibility=hidden
    -fno-plt
    -ffunction-sections
    -fdata-sections
        "-ffile-prefix-map=$SCRIPT_DIR=."
        "-fmacro-prefix-map=$SCRIPT_DIR=."
        "-fdebug-prefix-map=$SCRIPT_DIR=."
        "-fdebug-prefix-map=$PWD=."
        "-ffile-prefix-map=$VDEC_PROTO_DIR=."
        "-fmacro-prefix-map=$VDEC_PROTO_DIR=."
        "-fdebug-prefix-map=$VDEC_PROTO_DIR=."
        "-ffile-prefix-map=$VENC_PROTO_DIR=."
        "-fmacro-prefix-map=$VENC_PROTO_DIR=."
        "-fdebug-prefix-map=$VENC_PROTO_DIR=."
        "-I$SCRIPT_DIR"
        "${VA_INCLUDE_DIRS[@]}"
        "-I$VDEC_PROTO_DIR"
        "-I$VENC_PROTO_DIR"
)
COMMON_CFLAGS=(
    -std=c11
    -O2
    -Wall
    -Wextra
    -Werror
    -fPIC
    -fvisibility=hidden
    -fno-plt
    -ffunction-sections
    -fdata-sections
    "-ffile-prefix-map=$SCRIPT_DIR=."
    "-fmacro-prefix-map=$SCRIPT_DIR=."
    "-fdebug-prefix-map=$PWD=."
)

HOST_SAN_FLAGS=()
if [[ "${SANITIZE:-0}" == "1" ]]; then
    HOST_SAN_FLAGS+=("-fsanitize=address,undefined" -fno-omit-frame-pointer -g)
fi

echo "[build] host u2604_drv_video.so"
"$HOST_CXX" "${COMMON_CPPFLAGS[@]}" "${HOST_SAN_FLAGS[@]}" -shared \
    -Wl,-soname,u2604_drv_video.so \
    -Wl,--version-script="$BUILD_DIR/u2604_drv_video.map" \
    -Wl,--gc-sections \
    -Wl,--no-undefined \
    "${HOST_SAN_FLAGS[@]}" \
    -pthread \
    -o "$HOST_DIR/u2604_drv_video.so" \
    "$SCRIPT_DIR/u2604_drv_video.cpp"

echo "[build] host libu2604_dri_render.so"
"$HOST_CC" "${COMMON_CFLAGS[@]}" -shared \
    -Wl,-soname,libu2604_dri_render.so \
    -Wl,--version-script="$BUILD_DIR/libu2604_dri_render.map" \
    -Wl,--gc-sections \
    -o "$HOST_DIR/libu2604_dri_render.so" \
    "$SCRIPT_DIR/libu2604_dri_render.c"

echo "[build] host test_vaapi_host"
"$HOST_CXX" -std=c++17 -O2 -Wall -Wextra -Werror "${HOST_SAN_FLAGS[@]}" \
    -ffunction-sections -fdata-sections \
    "-ffile-prefix-map=$SCRIPT_DIR=." \
    "-fmacro-prefix-map=$SCRIPT_DIR=." \
    "-fdebug-prefix-map=$SCRIPT_DIR=." \
    "-fdebug-prefix-map=$PWD=." \
    "-ffile-prefix-map=$VDEC_PROTO_DIR=." \
    "-fmacro-prefix-map=$VDEC_PROTO_DIR=." \
    "-fdebug-prefix-map=$VDEC_PROTO_DIR=." \
    "-ffile-prefix-map=$VENC_PROTO_DIR=." \
    "-fmacro-prefix-map=$VENC_PROTO_DIR=." \
    "-fdebug-prefix-map=$VENC_PROTO_DIR=." \
    "-I$SCRIPT_DIR" "${VA_INCLUDE_DIRS[@]}" "-I$VDEC_PROTO_DIR" \
    "-I$VENC_PROTO_DIR" \
    -Wl,--gc-sections \
    -pthread \
    -o "$HOST_DIR/test_vaapi_host" \
    "$SCRIPT_DIR/test_vaapi_host.cpp"

if [[ "${HOST_ONLY:-0}" != "1" ]]; then
    echo "[build] arm64 u2604_drv_video.so"
    "$ARM_CXX" "${COMMON_CPPFLAGS[@]}" -shared \
        -Wl,-soname,u2604_drv_video.so \
        -Wl,--version-script="$BUILD_DIR/u2604_drv_video.map" \
        -Wl,--gc-sections \
        -Wl,--no-undefined \
        -Wl,--as-needed \
        -static-libstdc++ \
        -static-libgcc \
        -pthread \
        -o "$ARM_DIR/u2604_drv_video.so" \
        "$SCRIPT_DIR/u2604_drv_video.cpp"
    "$ARM_STRIP" --strip-all "$ARM_DIR/u2604_drv_video.so"

    echo "[build] arm64 libu2604_dri_render.so"
    "$ARM_CC" "${COMMON_CFLAGS[@]}" -shared \
        -Wl,-soname,libu2604_dri_render.so \
        -Wl,--version-script="$BUILD_DIR/libu2604_dri_render.map" \
        -Wl,--gc-sections \
        -Wl,--as-needed \
        -static-libgcc \
        -o "$ARM_DIR/libu2604_dri_render.so" \
        "$SCRIPT_DIR/libu2604_dri_render.c"
    "$ARM_STRIP" --strip-all "$ARM_DIR/libu2604_dri_render.so"
fi

echo "[build] done"
ls -l "$HOST_DIR/u2604_drv_video.so" "$HOST_DIR/libu2604_dri_render.so" \
    "$HOST_DIR/test_vaapi_host"
if [[ "${HOST_ONLY:-0}" != "1" ]]; then
    ls -l "$ARM_DIR/u2604_drv_video.so" "$ARM_DIR/libu2604_dri_render.so"
fi

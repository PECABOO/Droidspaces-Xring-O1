#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# Build T86 hardware video encode bridge deliverables into BUILD_DIR
# (default: ./build):
#   1. Host x86_64 mock daemon  (u2604-vencd-host-mock)
#   2. Host x86_64 client       (u2604-venc-client-host)
#   3. Android ARM64 API 35 daemon (u2604-vencd-aarch64)
#   4. Linux ARM64 glibc client    (u2604-venc-client-linux-aarch64)
#
# Environment:
#   BUILD_DIR       output directory (default: ./build)
#   HOST_ONLY=1     build only the two host binaries
#   SANITIZE=1      add ASan/UBSan to the host binaries
#   ANDROID_NDK_HOME / NDK_ROOT  Android NDK r27c root
#
# No compiled binary is tracked in git.  Every binary is checked for stripped
# metadata, required NEEDED libraries, and absence of build-host home paths.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
mkdir -p "$BUILD_DIR"
BUILD_DIR="$(cd -- "$BUILD_DIR" && pwd)"

HOST_DAEMON="$BUILD_DIR/u2604-vencd-host-mock"
HOST_CLIENT="$BUILD_DIR/u2604-venc-client-host"
ANDROID_DAEMON="$BUILD_DIR/u2604-vencd-aarch64"
LINUX_CLIENT="$BUILD_DIR/u2604-venc-client-linux-aarch64"

HOST_CXX="${HOST_CXX:-g++}"
ARM_CXX="${ARM_CXX:-aarch64-linux-gnu-g++}"
ARM_STRIP="${ARM_STRIP:-aarch64-linux-gnu-strip}"
NDK="${ANDROID_NDK_HOME:-${NDK_ROOT:-${HOME:-}/opt/android/android-ndk-r27c}}"
NDK_BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
ANDROID_CXX="$NDK_BIN/aarch64-linux-android35-clang++"
ANDROID_STRIP="$NDK_BIN/llvm-strip"

if ! command -v "$HOST_CXX" >/dev/null 2>&1; then
    echo "error: required tool not found: $HOST_CXX" >&2
    exit 1
fi
if [[ "${HOST_ONLY:-0}" != "1" ]]; then
    for tool in "$ARM_CXX" "$ARM_STRIP"; do
        if ! command -v "$tool" >/dev/null 2>&1; then
            echo "error: required tool not found: $tool" >&2
            exit 1
        fi
    done
    if [[ ! -x "$ANDROID_CXX" ]]; then
        echo "error: Android NDK compiler not found: $ANDROID_CXX" >&2
        echo "       set ANDROID_NDK_HOME or NDK_ROOT to the NDK root" >&2
        exit 1
    fi
    if [[ ! -x "$ANDROID_STRIP" ]]; then
        echo "error: Android NDK llvm-strip not found: $ANDROID_STRIP" >&2
        exit 1
    fi
fi

for src in u2604_venc_proto.h u2604-vencd.cpp u2604-venc-client.cpp; do
    if [[ ! -f "$src" ]]; then
        echo "error: source file not found: $src" >&2
        exit 1
    fi
done

HOST_FLAGS=(
    -O2
    -std=c++17
    -Wall
    -Wextra
    -Werror
    -pthread
    "-ffile-prefix-map=$SCRIPT_DIR=."
    "-fmacro-prefix-map=$SCRIPT_DIR=."
    -I.
)
if [[ "${SANITIZE:-0}" == "1" ]]; then
    HOST_FLAGS+=("-fsanitize=address,undefined" -fno-omit-frame-pointer -g)
fi

echo "==> Build directory: $BUILD_DIR"

echo "==> Compiling host x86_64 mock daemon"
"$HOST_CXX" "${HOST_FLAGS[@]}" -DU2604_VENC_MOCK_BACKEND=1 \
    u2604-vencd.cpp -o "$HOST_DAEMON"

echo "==> Compiling host x86_64 client"
"$HOST_CXX" "${HOST_FLAGS[@]}" \
    u2604-venc-client.cpp -o "$HOST_CLIENT"

if [[ "${HOST_ONLY:-0}" != "1" ]]; then
    echo "==> Compiling Android ARM64 API 35 daemon"
    "$ANDROID_CXX" -O2 -std=c++17 -Wall -Wextra -Werror \
        -DU2604_VENC_MOCK_BACKEND=0 -I. \
        "-ffile-prefix-map=$SCRIPT_DIR=." \
        "-fmacro-prefix-map=$SCRIPT_DIR=." \
        "-ffile-prefix-map=$NDK=android-ndk" \
        "-fmacro-prefix-map=$NDK=android-ndk" \
        -fPIE -pie -static-libstdc++ \
        u2604-vencd.cpp -o "$ANDROID_DAEMON" \
        -Wl,--no-as-needed -lmediandk -Wl,--as-needed

    echo "==> Stripping Android ARM64 daemon"
    "$ANDROID_STRIP" --strip-all "$ANDROID_DAEMON"

    echo "==> Compiling Linux ARM64 glibc client"
    "$ARM_CXX" -O2 -std=c++17 -Wall -Wextra -Werror -pthread \
        -static-libstdc++ -static-libgcc \
        "-ffile-prefix-map=$SCRIPT_DIR=." \
        "-fmacro-prefix-map=$SCRIPT_DIR=." \
        -I. u2604-venc-client.cpp -o "$LINUX_CLIENT"

    echo "==> Stripping Linux ARM64 client"
    "$ARM_STRIP" --strip-all "$LINUX_CLIENT"
fi

check_no_home_path() {
    local bin="$1"
    if [[ -n "${HOME:-}" ]] &&
        strings -a "$bin" | grep -Fq "${HOME}/"; then
        echo "error: binary contains build-host home path string: $bin" >&2
        exit 1
    fi
    if strings -a "$bin" | grep -Eq '/home/[h]u'; then
        echo "error: binary contains home path string: $bin" >&2
        exit 1
    fi
}

echo "==> Verifying host x86_64 binaries"
for bin in "$HOST_DAEMON" "$HOST_CLIENT"; do
    file "$bin"
    check_no_home_path "$bin"
done

if [[ "${HOST_ONLY:-0}" != "1" ]]; then
    echo "==> Verifying Android ARM64 daemon"
    android_file="$(file "$ANDROID_DAEMON")"
    printf '%s\n' "$android_file"
    if [[ "$android_file" != *"ARM aarch64"* ]]; then
        echo "error: Android daemon is not ARM aarch64" >&2
        exit 1
    fi
    if [[ "$android_file" != *"stripped"* ]]; then
        echo "error: Android daemon was not stripped" >&2
        exit 1
    fi
    android_needed="$(readelf -d "$ANDROID_DAEMON" | grep -F 'NEEDED' || true)"
    printf '%s\n' "$android_needed"
    if ! grep -Fq "libmediandk.so" <<<"$android_needed"; then
        echo "error: Android daemon missing NEEDED library: libmediandk.so" >&2
        exit 1
    fi
    if grep -Fq "libc++_shared.so" <<<"$android_needed"; then
        echo "error: Android daemon unexpectedly depends on libc++_shared.so" >&2
        exit 1
    fi
    check_no_home_path "$ANDROID_DAEMON"

    echo "==> Verifying Linux ARM64 glibc client"
    linux_file="$(file "$LINUX_CLIENT")"
    printf '%s\n' "$linux_file"
    if [[ "$linux_file" != *"ARM aarch64"* ]]; then
        echo "error: Linux ARM64 client is not ARM aarch64" >&2
        exit 1
    fi
    if [[ "$linux_file" != *"stripped"* ]]; then
        echo "error: Linux ARM64 client was not stripped" >&2
        exit 1
    fi
    linux_needed="$(readelf -d "$LINUX_CLIENT" | grep -F 'NEEDED' || true)"
    printf '%s\n' "$linux_needed"
    if ! grep -Fq "libc.so.6" <<<"$linux_needed"; then
        echo "error: Linux ARM64 client missing NEEDED library: libc.so.6" >&2
        exit 1
    fi
    if grep -Fq "libstdc++.so" <<<"$linux_needed"; then
        echo "error: Linux ARM64 client unexpectedly depends on libstdc++.so" >&2
        exit 1
    fi
    if grep -Fq "libgcc_s.so" <<<"$linux_needed"; then
        echo "error: Linux ARM64 client unexpectedly depends on libgcc_s.so" >&2
        exit 1
    fi
    check_no_home_path "$LINUX_CLIENT"
fi

echo "==> Sizes and SHA-256"
for bin in "$HOST_DAEMON" "$HOST_CLIENT" "$ANDROID_DAEMON" "$LINUX_CLIENT"; do
    if [[ -f "$bin" ]]; then
        printf 'binary=%s size_bytes=%s\n' "$bin" "$(stat -c '%s' "$bin")"
        sha256sum "$bin"
    fi
done

echo "==> Build complete (0 warnings)"

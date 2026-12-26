#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# Build T74 Phase 1 deliverables into BUILD_DIR (default: ./build):
#   1. Host x86_64 mock daemon (u2604-vdecd-host-mock)
#   2. Host x86_64 client      (u2604-vdec-client-host)
#   3. Android ARM64 API 35 daemon (u2604-vdecd-aarch64)
#   4. Linux ARM64 glibc client    (u2604-vdec-client-linux-aarch64)
#
# NDK auto-detection: ANDROID_NDK_HOME, then NDK_ROOT, then
# ${HOME}/opt/android/android-ndk-r27c.
#
# Verifies metadata, NEEDED libraries, stripping, and absence of build-host
# home paths in every compiled binary. No compiled binary is tracked in git.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cd "$SCRIPT_DIR"

BUILD_DIR="${BUILD_DIR:-$SCRIPT_DIR/build}"
mkdir -p "$BUILD_DIR"
BUILD_DIR="$(cd -- "$BUILD_DIR" && pwd)"

HOST_DAEMON="$BUILD_DIR/u2604-vdecd-host-mock"
HOST_CLIENT="$BUILD_DIR/u2604-vdec-client-host"
ANDROID_DAEMON="$BUILD_DIR/u2604-vdecd-aarch64"
LINUX_CLIENT="$BUILD_DIR/u2604-vdec-client-linux-aarch64"

HOST_CXX="${HOST_CXX:-g++}"
ARM_CXX="${ARM_CXX:-aarch64-linux-gnu-g++}"
ARM_STRIP="${ARM_STRIP:-aarch64-linux-gnu-strip}"
NDK="${ANDROID_NDK_HOME:-${NDK_ROOT:-${HOME:-}/opt/android/android-ndk-r27c}}"
NDK_BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
ANDROID_CXX="$NDK_BIN/aarch64-linux-android35-clang++"
ANDROID_STRIP="$NDK_BIN/llvm-strip"

for tool in "$HOST_CXX" "$ARM_CXX" "$ARM_STRIP"; do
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

for src in u2604_vdec_proto.h u2604-vdecd.cpp u2604-vdec-client.cpp; do
    if [[ ! -f "$src" ]]; then
        echo "error: source file not found: $src" >&2
        exit 1
    fi
done

echo "==> Build directory: $BUILD_DIR"
echo "==> Android NDK: $NDK"

echo "==> Compiling host x86_64 mock daemon"
"$HOST_CXX" -O2 -std=c++17 -Wall -Wextra -Werror -pthread \
    -DU2604_VDEC_MOCK_BACKEND=1 -I. \
    u2604-vdecd.cpp -o "$HOST_DAEMON"

echo "==> Compiling host x86_64 client"
"$HOST_CXX" -O2 -std=c++17 -Wall -Wextra -Werror -pthread -I. \
    u2604-vdec-client.cpp -o "$HOST_CLIENT"

echo "==> Compiling Android ARM64 API 35 daemon"
"$ANDROID_CXX" -O2 -std=c++17 -Wall -Wextra -Werror \
    -DU2604_VDEC_MOCK_BACKEND=0 -I. \
    -fPIE -pie -static-libstdc++ \
    u2604-vdecd.cpp -o "$ANDROID_DAEMON" \
    -Wl,--no-as-needed -lmediandk -landroid -lnativewindow -Wl,--as-needed

echo "==> Stripping Android ARM64 daemon"
"$ANDROID_STRIP" --strip-all "$ANDROID_DAEMON"

echo "==> Compiling Linux ARM64 glibc client"
"$ARM_CXX" -O2 -std=c++17 -Wall -Wextra -Werror -pthread \
    -static-libstdc++ -static-libgcc -I. \
    u2604-vdec-client.cpp -o "$LINUX_CLIENT"

echo "==> Stripping Linux ARM64 client"
"$ARM_STRIP" --strip-all "$LINUX_CLIENT"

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
for lib in libmediandk.so libandroid.so libnativewindow.so; do
    if ! grep -Fq "$lib" <<<"$android_needed"; then
        echo "error: Android daemon missing NEEDED library: $lib" >&2
        exit 1
    fi
done
if grep -Fq "libc++_shared.so" <<<"$android_needed"; then
    echo "error: Android daemon unexpectedly depends on libc++_shared.so" >&2
    exit 1
fi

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

echo "==> Checking all binaries for build-host home path leaks"
for bin in "$HOST_DAEMON" "$HOST_CLIENT" "$ANDROID_DAEMON" "$LINUX_CLIENT"; do
    if [[ -n "${HOME:-}" ]] && strings -a "$bin" | grep -Fq "${HOME}/"; then
        echo "error: binary contains build-host home path string: $bin" >&2
        exit 1
    fi
done

echo "==> Sizes and SHA-256"
for bin in "$HOST_DAEMON" "$HOST_CLIENT" "$ANDROID_DAEMON" "$LINUX_CLIENT"; do
    printf 'binary=%s size_bytes=%s\n' "$bin" "$(stat -c '%s' "$bin")"
    sha256sum "$bin"
done

echo "==> Build complete (0 warnings)"

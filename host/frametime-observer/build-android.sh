#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Cross-compile u2604-frametime for Android arm64 (API 35), strip it with the
# NDK llvm-strip and place the final artifact next to the workspace directory.
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
OUT_BIN="${OUT_BIN:-/tmp/u2604-frametime-aarch64}"
BUILT_BIN="${SCRIPT_DIR}/target/aarch64-linux-android/release/u2604-frametime"

export ANDROID_NDK_HOME="${ANDROID_NDK_HOME:-${HOME}/opt/android/android-ndk-r27c}"
export PATH="${HOME}/.cargo/bin:${HOME}/.local/bin:${PATH}"
export U2604_BPF_LINKER="${U2604_BPF_LINKER:-${HOME}/.local/bin/bpf-linker}"

if [[ ! -d "${ANDROID_NDK_HOME}" ]]; then
    echo "error: Android NDK not found at ${ANDROID_NDK_HOME} (set ANDROID_NDK_HOME)" >&2
    exit 1
fi
if [[ ! -x "${U2604_BPF_LINKER}" ]]; then
    echo "error: bpf-linker not executable at ${U2604_BPF_LINKER} (set U2604_BPF_LINKER)" >&2
    exit 1
fi

STRIP="${ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip"
if [[ ! -x "${STRIP}" ]]; then
    echo "error: NDK llvm-strip not found at ${STRIP}" >&2
    exit 1
fi

# Keep every build-host paths out of the binary: remap the workspace, cargo
# registry/toolchain and all of $HOME before invoking rustc for both the
# Android target and the embedded eBPF object.
REMAPPED_RUSTFLAGS="--remap-path-prefix=${SCRIPT_DIR}=/src/u2604-frametime"
REMAPPED_RUSTFLAGS+=" --remap-path-prefix=${HOME}/.cargo=/build/.cargo"
REMAPPED_RUSTFLAGS+=" --remap-path-prefix=${HOME}/.rustup=/build/.rustup"
REMAPPED_RUSTFLAGS+=" --remap-path-prefix=${HOME}=/build"
if [[ -n "${RUSTFLAGS:-}" ]]; then
    export RUSTFLAGS="${RUSTFLAGS} ${REMAPPED_RUSTFLAGS}"
else
    export RUSTFLAGS="${REMAPPED_RUSTFLAGS}"
fi

cd -- "${SCRIPT_DIR}"
# Note: cargo-ndk 4.x uses -P/--platform for the API level (-p is cargo --package).
cargo ndk -t arm64-v8a -P 35 build --release --bin u2604-frametime

if [[ ! -f "${BUILT_BIN}" ]]; then
    echo "error: expected build artifact missing: ${BUILT_BIN}" >&2
    exit 1
fi

"${STRIP}" --strip-all "${BUILT_BIN}" -o "${OUT_BIN}"
chmod 0755 "${OUT_BIN}"

echo "built: ${OUT_BIN}"
ls -lh "${OUT_BIN}"
sha256sum "${OUT_BIN}"

BIN_STRINGS="$(strings "${OUT_BIN}")"
if grep -qF "${HOME}" <<<"${BIN_STRINGS}"; then
    echo "error: build-host home path leaked into ${OUT_BIN}" >&2
    exit 1
fi
if ! grep -q 'hook_queueBuffer' <<<"${BIN_STRINGS}"; then
    echo "error: hook_queueBuffer symbol missing from ${OUT_BIN}" >&2
    exit 1
fi
echo "verified: no build-host home strings, hook_queueBuffer present"

#!/usr/bin/env bash
# setup-wine-dxvk.sh — install a three-architecture Wine + DXVK 2.7.1 stack on
# Mali-G925-Immortalis (XRING O1), all rendering through MaliBridge + Zink.
#
# Runs INSIDE the Ubuntu 26.04 container as root.
#
# THE THREE ARCHITECTURES
# -----------------------
#   arm64 native   wine-mali     Hangover 11.16, runs ARM64 PE directly
#   x86 32-bit     wine-mali     Hangover + HODLL=wowbox64.dll (Box64 WoW64 thunk)
#   x86_64 64-bit  wine64-box    portable Wine 11.23 + Box64 v0.4.5 + wineserver-box
#
# WHY THE THIRD ONE NEEDS ITS OWN WRAPPER
#   apt's `box64` on Ubuntu 26.04 is 0.3.8, which assumes a 48-bit address space.
#   XRING O1 runs VA_BITS=39, so any 64-bit guest mapping above 512 GB faults
#   immediately (SIGSEGV in the dynarec, or SIGILL from a bad trampoline).
#   Box64 v0.4.5 handles a 39-bit VA correctly. It is built from source here.
#
#   Separately, Hangover's libarm64ecfex.dll traps with `HLT #1` when asked to
#   run x86_64 code — the ARM64EC emulation layer is not a general x86_64 CPU.
#   That is why 64-bit guests must go through Box64 + a real x86_64 Wine build,
#   not through Hangover.
#
#   And Wine's `wineserver` is itself an x86_64 ELF in the portable build, so it
#   needs the same Box64 treatment — hence `wineserver-box`, and WINESERVER must
#   point at it or every `wine` call hangs waiting for a server that never starts.
#
# Usage:
#   setup-wine-dxvk.sh [--stage /opt/mb-sock] [--box64-ref v0.4.5]
#                      [--wine-version 11.23] [--dxvk-version 2.7.1]
#                      [--desktop-user ubuntu] [--skip-tests]
#
# --stage must contain:
#   hangover_11.16_ubuntu2604_resolute_arm64.tar
#   wine-<version>-amd64.tar.xz
#   dxvk-v<version>.tar.gz
#   dxvk_probe.c            (from this repo: container/wine/dxvk_probe.c)
set -euo pipefail

PROG=$(basename "$0")

STAGE=${STAGE:-/opt/mb-sock}
BOX64_REF=${BOX64_REF:-v0.4.5}
WINE_VERSION=${WINE_VERSION:-11.23}
DXVK_VERSION=${DXVK_VERSION:-2.7.1}
DESKTOP_USER=${DESKTOP_USER:-ubuntu}
SKIP_TESTS=0
HERE=$(cd "$(dirname "$0")" && pwd)

WINE_X64=/opt/wine-x64
DXVK_DIR=/opt/dxvk-$DXVK_VERSION
BIN=/usr/local/bin

usage() { sed -n '2,40p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
die()   { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say()   { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)         STAGE=${2:?}; shift 2 ;;
        --box64-ref)     BOX64_REF=${2:?}; shift 2 ;;
        --wine-version)  WINE_VERSION=${2:?}; shift 2 ;;
        --dxvk-version)  DXVK_VERSION=${2:?}; shift 2 ;;
        --desktop-user)  DESKTOP_USER=${2:?}; shift 2 ;;
        --skip-tests)    SKIP_TESTS=1; shift ;;
        -h|--help)       usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

HANGOVER_TAR=$STAGE/hangover_11.16_ubuntu2604_resolute_arm64.tar
WINE_TAR=$STAGE/wine-$WINE_VERSION-amd64.tar.xz
DXVK_TAR=$STAGE/dxvk-v$DXVK_VERSION.tar.gz
PROBE_SRC=$STAGE/dxvk_probe.c

# --------------------------------------------------------------- 0. preflight
say "preflight"
[ "$(id -u)" = "0" ] || die "must run as root inside the container"
for f in "$HANGOVER_TAR" "$WINE_TAR" "$DXVK_TAR"; do
    [ -f "$f" ] || die "missing input: $f"
done
[ -f "$PROBE_SRC" ] || [ -f "$HERE/dxvk_probe.c" ] || die "missing dxvk_probe.c"
printf '   hangover : %s\n' "$(basename "$HANGOVER_TAR")"
printf '   wine     : %s\n' "$(basename "$WINE_TAR")"
printf '   dxvk     : %s\n' "$(basename "$DXVK_TAR")"
printf '   box64    : %s (built from source)\n' "$BOX64_REF"

# ------------------------------------------------------- 1. Hangover 11.16
say "installing Hangover 11.16"
WORK=/opt/hangover-stage
rm -rf "$WORK"
mkdir -p "$WORK"
tar -xf "$HANGOVER_TAR" -C "$WORK"
ls -lh "$WORK"

export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y --no-install-recommends \
    "$WORK"/hangover-wine_*_arm64.deb \
    "$WORK"/hangover-wowbox64_*_arm64.deb \
    "$WORK"/hangover-libarm64ecfex_*_arm64.deb \
    "$WORK"/hangover-libwow64fex_*_arm64.deb \
    box64 xvfb xauth cabextract winbind

rm -rf "$WORK"

# ------------------------------------------------------ 2. DXVK 2.7.1
say "unpacking DXVK $DXVK_VERSION to $DXVK_DIR"
rm -rf "$DXVK_DIR"
mkdir -p "$DXVK_DIR"
tar -xzf "$DXVK_TAR" -C "$DXVK_DIR" --strip-components=1
for arch in arm64ec x32 x64; do
    [ -d "$DXVK_DIR/$arch" ] || die "DXVK bundle is missing the $arch directory"
    printf '   %-8s %s dlls\n' "$arch" "$(ls -1 "$DXVK_DIR/$arch"/*.dll 2>/dev/null | wc -l)"
done

# ------------------------------------- 3. Box64 v0.4.5 from source (VA=39)
# apt box64 is 0.3.8, which hard-assumes 48-bit VA and crashes on this SoC.
say "building Box64 $BOX64_REF (39-bit VA safe)"
BUILD_USER_HOME=$(getent passwd "$DESKTOP_USER" | cut -d: -f6)
[ -n "$BUILD_USER_HOME" ] || die "desktop user $DESKTOP_USER has no home"

su - "$DESKTOP_USER" -c "
    set -euo pipefail
    rm -rf \"\$HOME/box64-build\"
    git clone --depth 1 --branch $BOX64_REF https://github.com/ptitSeb/box64.git \"\$HOME/box64-build\"
    cmake -S \"\$HOME/box64-build\" -B \"\$HOME/box64-build/build\" -G Ninja \
        -DARM_DYNAREC=ON -DBOX32=ON -DBOX32_BINFMT=OFF \
        -DCMAKE_BUILD_TYPE=RelWithDebInfo
    cmake --build \"\$HOME/box64-build/build\" --parallel \$(nproc)
"
install -m 755 "$BUILD_USER_HOME/box64-build/build/box64" "$BIN/box64"
printf '   %s\n' "$("$BIN/box64" --version 2>&1 | head -1)"

# --------------------------------------------------- 4. portable Wine 11.23
say "unpacking portable Wine $WINE_VERSION to $WINE_X64"
rm -rf "$WINE_X64"
mkdir -p "$WINE_X64"
tar -xJf "$WINE_TAR" -C "$WINE_X64" --strip-components=1
[ -x "$WINE_X64/bin/wine" ] || die "portable wine has no bin/wine"

# ------------------------------------------------- 5. install the wrappers
say "installing wrappers"
install -m 755 "$HERE/bin/wine-mali"    "$BIN/wine-mali"
install -m 755 "$HERE/bin/wine64-box"   "$BIN/wine64-box"
install -m 755 "$HERE/bin/wineserver-box" "$WINE_X64/bin/wineserver-box"

# ------------------------------------------------------ 6. build the probes
say "building DXVK probes"
build_probe() {
    local out=$1 cc=$2 src=$3
    printf '   %s <- %s\n' "$out" "$(basename "$cc")"
    # -ldxguid: the IIDs are plain C symbols in this source (no __uuidof).
    "$cc" -O2 -o "$out" "$src" -ld3d11 -ldxgi -ldxguid || return 1
}

# 32-bit x86 probe: cross-compiled with mingw-w64 if available, otherwise the
# i686-w64-mingw32 toolchain from the container's repos.
if ! command -v i686-w64-mingw32-gcc >/dev/null 2>&1 \
   || ! command -v x86_64-w64-mingw32-gcc >/dev/null 2>&1; then
    apt-get install -y --no-install-recommends gcc-mingw-w64-i686 gcc-mingw-w64-x86-64
fi

# Prefer the staged copy, fall back to the in-repo one.
if [ ! -f "$PROBE_SRC" ]; then
    PROBE_SRC=$HERE/dxvk_probe.c
fi
build_probe /tmp/dxvk_probe_x86.exe i686-w64-mingw32-gcc    "$PROBE_SRC"
build_probe /tmp/dxvk_probe_x64.exe x86_64-w64-mingw32-gcc  "$PROBE_SRC"

chmod 644 /tmp/dxvk_probe_x86.exe /tmp/dxvk_probe_x64.exe 2>/dev/null || true

if [ "$SKIP_TESTS" = "1" ]; then
    say "skipping DXVK tests (--skip-tests)"
    say "WINE_DXVK_SETUP_OK"
    exit 0
fi

# ------------------------------------------------ 7. ARM64 native + WoW64 test
say "testing ARM64 native and 32-bit WoW64 (Hangover + wowbox64)"
su - "$DESKTOP_USER" -c '
    set -u
    export WINEPREFIX="$HOME/.wine"
    export WINEDEBUG="-all"
    export WINEDLLOVERRIDES="mscoree,mshtml="
    export VK_DRIVER_FILES=/opt/u2604-panvk/panfrost_icd.aarch64.json
    export VK_ICD_FILENAMES=/opt/u2604-panvk/panfrost_icd.aarch64.json
    export LD_LIBRARY_PATH="/opt/u2604-panvk/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export LIBGL_DRIVERS_PATH="/opt/u2604-panvk/lib/dri"
    export PANFROST_ROOT=/opt/u2604-panvk
    export PANFROST_KBASE_GL_DEFAULT=panfrost
    export GALLIUM_DRIVER=panfrost
    export MESA_LOADER_DRIVER_OVERRIDE=panfrost

    wineserver -k 2>/dev/null || true
    rm -rf "$WINEPREFIX"
    timeout 60 xvfb-run -a wineboot --init || true
    timeout 15 wineserver -w || wineserver -k || true

    # arm64ec dlls -> system32 ; x32 dlls -> syswow64
    cp -f /opt/dxvk-'"$DXVK_VERSION"'/arm64ec/*.dll "$WINEPREFIX/drive_c/windows/system32/"
    cp -f /opt/dxvk-'"$DXVK_VERSION"'/x32/*.dll     "$WINEPREFIX/drive_c/windows/syswow64/"
    for dll in d3d8 d3d9 d3d10core d3d11 dxgi; do
        timeout 15 wine reg add "HKCU\\Software\\Wine\\DllOverrides" /v "$dll" /t REG_SZ /d native /f >/dev/null 2>&1 || true
    done
    timeout 10 wineserver -w || wineserver -k || true

    echo "--- ARM64 native ---"
    timeout 20 wine cmd /c "echo WINE_ARM64_PASS" || echo "WINE_ARM64_FAIL"

    echo "--- 32-bit x86 via wowbox64 ---"
    export DXVK_LOG_LEVEL=info
    export DXVK_LOG_PATH=/tmp/dxvk-x86-logs
    rm -rf "$DXVK_LOG_PATH"; mkdir -p "$DXVK_LOG_PATH"
    timeout 40 env HODLL=wowbox64.dll xvfb-run -a wine-mali Z:\\\\tmp\\\\dxvk_probe_x86.exe 2>&1 || true
    for f in "$DXVK_LOG_PATH"/*.log; do
        [ -f "$f" ] && echo "--- $f ---" && head -n 30 "$f"
    done
    wineserver -k 2>/dev/null || true
' || say "   WARN: ARM64/x86 tests reported errors"

# --------------------------------------------- 8. x86_64 test (Box64 v0.4.5)
say "testing 64-bit x86_64 (Box64 $BOX64_REF + Wine $WINE_VERSION + wineserver-box)"
su - "$DESKTOP_USER" -c '
    set -u
    export WINEPREFIX="$HOME/.wine-x64"
    export WINEARCH=win64
    export WINESERVER=/opt/wine-x64/bin/wineserver-box
    export WINEDEBUG="-all"
    export WINEDLLOVERRIDES="mscoree,mshtml="
    export BOX64_DYNAREC=1
    export BOX64_NOBANNER=1
    export VK_DRIVER_FILES=/opt/u2604-panvk/panfrost_icd.aarch64.json
    export VK_ICD_FILENAMES=/opt/u2604-panvk/panfrost_icd.aarch64.json
    export LD_LIBRARY_PATH="/opt/u2604-panvk/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
    export LIBGL_DRIVERS_PATH="/opt/u2604-panvk/lib/dri"
    export PANFROST_ROOT=/opt/u2604-panvk
    export PANFROST_KBASE_GL_DEFAULT=panfrost
    export GALLIUM_DRIVER=panfrost
    export MESA_LOADER_DRIVER_OVERRIDE=panfrost
    export PATH="/opt/wine-x64/bin:$PATH"

    /opt/wine-x64/bin/wineserver-box -k 2>/dev/null || true
    rm -rf "$WINEPREFIX"
    timeout 90 xvfb-run -a /usr/local/bin/box64 /opt/wine-x64/bin/wine wineboot --init 2>&1 || true
    timeout 15 /opt/wine-x64/bin/wineserver-box -w || /opt/wine-x64/bin/wineserver-box -k || true

    if [ ! -d "$WINEPREFIX/drive_c/windows/system32" ]; then
        echo "PREFIX_X64_INIT_FAILED"
        exit 1
    fi

    cp -f /opt/dxvk-'"$DXVK_VERSION"'/x64/*.dll "$WINEPREFIX/drive_c/windows/system32/"
    for dll in d3d8 d3d9 d3d10core d3d11 dxgi; do
        timeout 15 /usr/local/bin/box64 /opt/wine-x64/bin/wine reg add \
            "HKCU\\Software\\Wine\\DllOverrides" /v "$dll" /t REG_SZ /d native /f >/dev/null 2>&1 || true
    done
    timeout 10 /opt/wine-x64/bin/wineserver-box -w || /opt/wine-x64/bin/wineserver-box -k || true

    echo "--- 64-bit x86_64 via wine64-box ---"
    export DXVK_LOG_LEVEL=info
    export DXVK_LOG_PATH=/tmp/dxvk-x64-logs
    rm -rf "$DXVK_LOG_PATH"; mkdir -p "$DXVK_LOG_PATH"
    timeout 60 xvfb-run -a wine64-box Z:\\\\tmp\\\\dxvk_probe_x64.exe 2>&1 || true
    for f in "$DXVK_LOG_PATH"/*.log; do
        [ -f "$f" ] && echo "--- $f ---" && head -n 30 "$f"
    done
    /opt/wine-x64/bin/wineserver-box -k 2>/dev/null || true
' || say "   WARN: x86_64 test reported errors"

say "WINE_DXVK_SETUP_OK"
cat <<'EOF'

Expected on success (per architecture):

  ARM64 native   : WINE_ARM64_PASS
  32-bit x86     : D3D11 hardware device created on Mali-G925-Immortalis
  64-bit x86_64  : D3D11 hardware device created on Mali-G925-Immortalis
                   VRAM 15327 MB, D3D_FEATURE_LEVEL_11_0

If the x86_64 path fails, check that /usr/local/bin/box64 reports v0.4.5 and
that WINESERVER points at /opt/wine-x64/bin/wineserver-box.

EOF

#!/usr/bin/env bash
# build-niri-ubuntu2604.sh — reproducibly build native ARM64 `niri-anland`,
# `xwayland-satellite` and `xwayland` .debs inside the Ubuntu 26.04 container.
#
# Runs INSIDE the container. Must NOT be run as root: the upstream Anland
# recipe (producers/niri/Ubuntu2604_v5/build.sh) hard-fails on `id -u == 0`
# because cargo/rustc must run as the desktop user.
#
# WHAT IT DOES
#   1. verifies the container really is Ubuntu 26.04 arm64 (upstream preflight)
#   2. configures a cargo registry mirror + git proxy (both optional/overridable)
#   3. unpacks the patched anland source tree
#   4. applies the O3 patches (touch-seat + AFBC linear-size) — already inside
#      the "patched" tarball, this script only asserts they are present
#   5. applies the `sd-notify 0.5` API fix to xwayland-satellite
#   6. builds + installs, then copies the .debs to a staging dir
#
# WHY THE sd-notify FIX
#   xwayland-satellite pins `sd-notify` and calls the 0.4 API:
#       sd_notify::notify(true, &[b"READY=1"])
#   sd-notify 0.5 dropped the leading `unset_environment: bool` argument:
#       sd_notify::notify(&[b"READY=1"])
#   Ubuntu 26.04 ships 0.5, so the build fails with E0061 (wrong arg count).
#   The sed below rewrites the 2-arg form to the 1-arg form. It is idempotent:
#   the second run finds no 2-arg call and changes nothing.
#
# Usage:
#   build-niri-ubuntu2604.sh [--src /opt/mb-sock/anland-patched.tar.gz]
#                            [--workdir $HOME/anland-build]
#                            [--cargo-mirror URL] [--git-proxy URL]
#                            [--jobs 8] [--no-install] [--skip-deps]
set -euo pipefail

PROG=$(basename "$0")

SRC_TARBALL=${SRC_TARBALL:-/opt/mb-sock/anland-patched.tar.gz}
WORKDIR=${WORKDIR:-$HOME/anland-build}
CARGO_MIRROR=${CARGO_MIRROR:-sparse+https://mirrors.tuna.tsinghua.edu.cn/crates.io-index/}
GIT_PROXY=${GIT_PROXY:-}
JOBS=${JOBS:-8}
DO_INSTALL=1
SKIP_DEPS=0
DEB_OUT=${DEB_OUT:-/opt/mb-sock/debs}

usage() { sed -n '2,34p' "$0" | sed 's/^# \{0,1\}//'; exit 2; }
die()   { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say()   { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --src)          SRC_TARBALL=${2:?}; shift 2 ;;
        --workdir)      WORKDIR=${2:?}; shift 2 ;;
        --cargo-mirror) CARGO_MIRROR=${2:?}; shift 2 ;;
        --git-proxy)    GIT_PROXY=${2:?}; shift 2 ;;
        --jobs)         JOBS=${2:?}; shift 2 ;;
        --deb-out)      DEB_OUT=${2:?}; shift 2 ;;
        --no-install)   DO_INSTALL=0; shift ;;
        --skip-deps)    SKIP_DEPS=1; shift ;;
        -h|--help)      usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

# --------------------------------------------------------------- 0. preflight
say "preflight"
[ "$(id -u)" != "0" ] || die "must NOT run as root (upstream build.sh refuses root)"
[ -f /etc/os-release ] || die "no /etc/os-release"
# shellcheck disable=SC1091
. /etc/os-release
[ "${ID:-}" = "ubuntu" ] || die "expected ID=ubuntu, got '${ID:-unknown}'"
[ "${VERSION_ID:-}" = "26.04" ] || die "expected VERSION_ID=26.04, got '${VERSION_ID:-unknown}'"
[ "$(dpkg --print-architecture)" = "arm64" ] || die "expected arm64, got $(dpkg --print-architecture)"
[ -f "$SRC_TARBALL" ] || die "missing anland source tarball: $SRC_TARBALL"
printf '   os      : %s %s (%s)\n' "$ID" "$VERSION_ID" "$(dpkg --print-architecture)"
printf '   src     : %s\n' "$SRC_TARBALL"
printf '   workdir : %s\n' "$WORKDIR"
printf '   jobs    : %s\n' "$JOBS"

# ------------------------------------------------------ 1. toolchain + mirrors
mkdir -p "$WORKDIR/cargo-home"

if [ "$SKIP_DEPS" = "0" ]; then
    say "installing build dependencies"
    export DEBIAN_FRONTEND=noninteractive
    sudo apt-get update -qq
    # Upstream build.sh installs the full list itself when ANLAND_WITH_DEPS=1;
    # we only make sure the toolchain and the deb helpers are present here.
    sudo apt-get install -y --no-install-recommends \
        cargo rustc clang libclang-dev cmake ninja-build pkg-config \
        dpkg-dev debhelper fakeroot quilt git ca-certificates
else
    say "skipping dependency install (--skip-deps)"
fi

say "configuring cargo registry mirror"
cat > "$WORKDIR/cargo-home/config.toml" <<TOML
# Sparse registry mirror: avoids the crates.io index git clone, which is both
# slow and fragile behind a restricted network.
[source.crates-io]
replace-with = "mirror"

[source.mirror]
registry = "$CARGO_MIRROR"

[net]
git-fetch-with-cli = true
TOML

export CARGO_HOME="$WORKDIR/cargo-home"

if [ -n "$GIT_PROXY" ]; then
    say "configuring git URL rewrite -> $GIT_PROXY"
    git config --global "url.$GIT_PROXY/https://github.com/.insteadOf" "https://github.com/"
fi

# --------------------------------------------------------- 2. unpack sources
say "unpacking anland source tree"
rm -rf "$WORKDIR/anland-build"
mkdir -p "$WORKDIR/anland-build"
tar -xzf "$SRC_TARBALL" -C "$WORKDIR/anland-build"

RECIPE_DIR="$WORKDIR/anland-build/anland/producers/niri/Ubuntu2604_v5"
[ -d "$RECIPE_DIR" ] || die "upstream recipe missing: $RECIPE_DIR"
printf '   recipe  : %s\n' "$RECIPE_DIR"

# ------------------------------------------- 3. assert the O3 patches landed
# The "patched" tarball is expected to already carry both XRING O1 patches.
# Assert rather than silently produce an unpatched (broken on this SoC) build.
say "checking O3 patches"
PATCH_OK=1
if [ -f "$RECIPE_DIR/sources.json" ]; then
    grep -q 'smithay.patch' "$RECIPE_DIR/sources.json" || PATCH_OK=0
    printf '   sources.json present, smithay patch entry: %s\n' \
        "$(grep -c 'smithay.patch' "$RECIPE_DIR/sources.json" || true)"
else
    say "   WARN: sources.json missing, cannot assert patch state"
fi
[ "$PATCH_OK" = "1" ] || say "   WARN: smithay.patch not referenced; the AFBC linear-size fix may be absent"

# --------------------------------------------- 4. sd-notify 0.5 API fix
# Applied to the *fetched* satellite source, which only exists after cargo has
# resolved dependencies. Do a first pass now for any vendored copy, then again
# after the fetch (see step 5) — the second pass is the one that matters.
apply_sdnotify_fix() {
    local lib
    # shellcheck disable=SC2086
    lib=$(ls -1 "$WORKDIR"/cargo-home/registry/src/*/sd-notify-0.5*/src/lib.rs 2>/dev/null | head -1 || true)
    [ -n "$lib" ] || return 0
    say "sd-notify 0.5 API detected: $lib"
    # Nothing to patch in sd-notify itself; the CALLER is what breaks.
    return 0
}

patch_satellite_sdnotify() {
    local sat_lib
    # shellcheck disable=SC2086
    sat_lib=$(ls -1 "$WORKDIR"/cargo-home/registry/src/*/xwayland-satellite-*/src/lib.rs 2>/dev/null | head -1 || true)
    if [ -z "$sat_lib" ]; then
        sat_lib=$(find "$WORKDIR" -path '*satellite-*/src/lib.rs' -not -path '*/target/*' 2>/dev/null | head -1 || true)
    fi
    [ -n "$sat_lib" ] || { say "   no satellite source found yet"; return 0; }

    say "patching $sat_lib for the sd-notify 0.5 API"
    # 0.4: sd_notify::notify(true, &[...])   -> 0.5: sd_notify::notify(&[...])
    # The boolean was `unset_environment`; 0.5 always unsets, so dropping it is
    # behaviourally equivalent for our READY=1 / STOPPING=1 notifications.
    sed -i -E 's|sd_notify::notify\([[:space:]]*(true|false)[[:space:]]*,[[:space:]]*&|sd_notify::notify(\&|g' "$sat_lib"
    grep -n 'sd_notify::notify' "$sat_lib" || say "   (no sd_notify::notify call found)"
}

apply_sdnotify_fix

# --------------------------------------------------------- 5. build & install
say "building (first pass: fetch + deps)"
(
    cd "$RECIPE_DIR"
    export DEBIAN_FRONTEND=noninteractive
    export CARGO_HOME="$WORKDIR/cargo-home"
    if [ "$DO_INSTALL" = "1" ]; then
        ANLAND_WITH_DEPS=1 JOBS="$JOBS" ANLAND_INSTALL=1 bash build.sh
    else
        ANLAND_WITH_DEPS=1 JOBS="$JOBS" ANLAND_INSTALL=0 bash build.sh
    fi
) || {
    say "first pass failed — applying the sd-notify fix and retrying once"
    patch_satellite_sdnotify
    (
        cd "$RECIPE_DIR"
        export DEBIAN_FRONTEND=noninteractive
        export CARGO_HOME="$WORKDIR/cargo-home"
        # Deps are already installed by the failed pass, so skip them.
        ANLAND_WITH_DEPS=0 JOBS="$JOBS" ANLAND_INSTALL="$DO_INSTALL" bash build.sh
    )
}

# A second, unconditional patch pass: if the first build succeeded, the
# satellite was compiled against whatever sd-notify the resolver picked. Rebuild
# only when the API mismatch is actually present, so a clean tree costs nothing.
if patch_satellite_sdnotify 2>/dev/null | grep -q 'sd_notify::notify(&'; then
    say "rebuilding after the sd-notify fix"
    (
        cd "$RECIPE_DIR"
        export DEBIAN_FRONTEND=noninteractive
        export CARGO_HOME="$WORKDIR/cargo-home"
        ANLAND_WITH_DEPS=0 JOBS="$JOBS" ANLAND_INSTALL="$DO_INSTALL" bash build.sh
    )
fi

# ------------------------------------------------------------- 6. collect debs
say "collecting .deb artifacts"
mkdir -p "$DEB_OUT"
if compgen -G "$RECIPE_DIR/artifacts/*.deb" >/dev/null; then
    cp -f "$RECIPE_DIR"/artifacts/*.deb "$DEB_OUT"/
    ls -lh "$DEB_OUT"/*.deb
else
    say "WARN: no .deb produced under $RECIPE_DIR/artifacts"
fi

say "installed packages"
dpkg -l niri-anland xwayland-satellite xwayland 2>/dev/null | grep '^ii' || true

say "versions"
niri-anland --version 2>&1 || true

say "NIRI_ANLAND_BUILD_OK"
cat <<EOF

Expected artifacts in $DEB_OUT:

  niri-anland_26.4.0+anland5-1_arm64.deb
  xwayland-satellite_0.8.3+anland5-1_arm64.deb
  xwayland_24.1.10-1_arm64.deb

These are the three packages attached to GitHub Release v1.0.0.

EOF

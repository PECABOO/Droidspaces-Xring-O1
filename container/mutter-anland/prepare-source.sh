#!/bin/bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# =============================================================================
# prepare-source.sh — build the patched mutter-anland source tree
#
# Produces a mutter source tree that carries, on top of the Ubuntu
# mutter 50.1-0ubuntu2.5 source package:
#
#   1. the Anland backend          (upstream SuperTurtleDev/anland)
#      - mutter.patch  (27 files: Anland option, symbols, backend glue)
#      - anland_backend overlay    (backends/anland/** + libdisplay_producer)
#   2. u2604-anland-scroll-invert.patch
#   3. u2604-touchpad-seat-wrappers.patch
#   4. u2604-touchpad-bridge-client.patch
#   5. u2604-anland-ondemand-present.patch
#   6. u2604-kbd-bridge-client.patch
#   7. u2604-anland-freeze-hardening.patch
#   8. u2604-anland-partial-redraw-pacing.patch
#   9. u2604-x11-moveresize-hidpi-fallback.patch
#  10. u2604-anland-reconnect-backoff.patch
#
# Run on any Linux aarch64/x86_64 box with dpkg-dev + quilt + patch.
# The resulting tree is then handed to mutter-anland-rebuild.sh inside the
# container (tarball it up, or bind-mount it).
#
# NO binaries are produced or shipped by this script.
#
# Upstream attribution:
#   - mutter 50.1-0ubuntu2.5        : Ubuntu archive, GPL-2.0-or-later
#   - mutter.patch / anland_backend : SuperTurtleDev/anland, GPL-3.0
#   - u2604-*.patch                 : this repository, GPL-2.0-or-later
# =============================================================================
set -euo pipefail

# ---- inputs ----------------------------------------------------------------
MUTTER_VERSION="${MUTTER_VERSION:-50.1-0ubuntu2.5}"
ANLAND_REPO="${ANLAND_REPO:-https://github.com/SuperTurtleDev/anland.git}"
# ANLAND_REF is pinned by default to the verified legacy HEAD commit used for
# the v1.x builds (manifest `source_commit=3e7eb528…`, see
# docs/userspace-architecture-report.md). Override it freely, e.g.
#   ANLAND_REF=main ./prepare-source.sh
ANLAND_REF="${ANLAND_REF:-3e7eb52890726f735609b249467f2477d00dccea}"
WORKDIR="${WORKDIR:-$PWD/mutter-anland-src}"
PATCH_DIR="${PATCH_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)}"
JOBS="${JOBS:-$(nproc)}"

log()  { printf '\n==> %s\n' "$*"; }
die()  { printf '[error] %s\n' "$*" >&2; exit 1; }

command -v dpkg-source >/dev/null || die "dpkg-source missing (install dpkg-dev)"
command -v quilt       >/dev/null || die "quilt missing"
command -v patch       >/dev/null || die "patch missing"
command -v git         >/dev/null || die "git missing"

mkdir -p "$WORKDIR"
cd "$WORKDIR"

# ---- 1. fetch the Ubuntu source package ------------------------------------
log "1. fetching mutter $MUTTER_VERSION source from the Ubuntu archive"
DSC="mutter_${MUTTER_VERSION}.dsc"
if [ ! -f "$DSC" ]; then
  # dget pulls the .dsc plus every referenced orig/debian tarball and verifies
  # their checksums. Adjust the mirror if you are not on ports.ubuntu.com.
  dget "http://ports.ubuntu.com/ubuntu-ports/pool/main/m/mutter/$DSC" \
    || die "dget failed — check the version and mirror"
fi

rm -rf "mutter-${MUTTER_VERSION%-*}"
dpkg-source -x --skip-patches "$DSC"
TREE=$(find . -maxdepth 1 -type d -name 'mutter-*' | head -n1)
[ -n "$TREE" ] || die "unpacked tree not found"
log "   unpacked: $TREE"

# ---- 2. apply the Debian quilt series --------------------------------------
log "2. applying the Debian patch series"
( cd "$TREE" && QUILT_PATCHES=debian/patches quilt push -a )

# ---- 3. Anland backend: patch + overlay -----------------------------------
log "3. applying the Anland backend (SuperTurtleDev/anland)"
if [ ! -d anland ]; then
  if [ -n "${ANLAND_REF}" ]; then
    # Fast path: tags / branches can be cloned shallowly via --branch.
    git clone --depth 1 --branch "$ANLAND_REF" "$ANLAND_REPO" anland \
      || {
        # Raw commit SHAs are not valid for clone --branch: fall back to a full
        # clone and detach onto the pinned commit.
        log "   --branch clone failed; falling back to full clone + checkout"
        rm -rf anland
        git clone "$ANLAND_REPO" anland || die "anland clone failed"
        git -C anland checkout --detach "$ANLAND_REF" || die "anland checkout $ANLAND_REF failed"
      }
  else
    git clone --depth 1 "$ANLAND_REPO" anland || die "anland clone failed"
  fi
fi
ANLAND_GNOME="$WORKDIR/anland/producers/gnome"
ANLAND_PATCH="$ANLAND_GNOME/Ubuntu2604_v5/mutter.patch"
ANLAND_OVERLAY="$ANLAND_GNOME/anland_backend/mutter"
[ -f "$ANLAND_PATCH" ]   || die "anland mutter.patch not found at $ANLAND_PATCH"
[ -d "$ANLAND_OVERLAY" ] || die "anland overlay not found at $ANLAND_OVERLAY"

( cd "$TREE" && patch -p1 --no-backup-if-mismatch -F3 < "$ANLAND_PATCH" ) \
  || die "anland mutter.patch did not apply cleanly"

# -L is required: the backend tree is reached through overlay symlinks, and a
# plain -a would stage dangling links instead of the shared sources.
( cd "$TREE" && cp -aL "$ANLAND_OVERLAY/." . ) || die "anland overlay merge failed"

# ---- 4. apply the nine u2604 patches, in this exact order -----------------
# Order matters: the scroll-invert, touchpad-bridge and keyboard-bridge patches
# touch the same file, the bridge clients add their protocol headers, the
# partial-redraw/pacing patch extends the on-demand present state, and the
# reconnect-backoff patch builds on freeze-hardening's reconnect paths.
log "4. applying the nine u2604 patches"
U2604_PATCHES=(
  u2604-anland-scroll-invert.patch
  u2604-touchpad-seat-wrappers.patch
  u2604-touchpad-bridge-client.patch
  u2604-anland-ondemand-present.patch
  u2604-kbd-bridge-client.patch
  u2604-anland-freeze-hardening.patch
  u2604-anland-partial-redraw-pacing.patch
  u2604-x11-moveresize-hidpi-fallback.patch
  u2604-anland-reconnect-backoff.patch
)
for p in "${U2604_PATCHES[@]}"; do
  [ -f "$PATCH_DIR/$p" ] || die "missing patch: $PATCH_DIR/$p"
  log "   $p"
  ( cd "$TREE" && patch -p1 --no-backup-if-mismatch < "$PATCH_DIR/$p" ) \
    || die "patch failed: $p"
done

# ---- 5. sanity markers -----------------------------------------------------
log "5. verifying patch markers in the source tree"
for s in ANLAND_ON_DEMAND_PRESENT ANLAND_IDLE_KEEPALIVE_MS anland-rotating-target \
         ANLAND_INVERT_HSCROLL u2604-touchpad-mutter.sock TP_EV_RELEASE_ALL \
         trailing_release_ticks u2604-kbd-mutter.sock \
         ANLAND_DISABLE_KBD_BRIDGE ANLAND_FRAME_WATCHDOG_MS \
         ANLAND_TRAILING_TICKS ANLAND_KEEPALIVE_MODE \
         ANLAND_PARTIAL_REDRAW u2604-x11-moveresize-dip-fallback \
         ANLAND_RECONNECT_MAX_MS; do
  n=$(grep -rl -- "$s" "$TREE/src" 2>/dev/null | wc -l)
  printf '   %-32s -> %s file(s)\n' "$s" "$n"
  [ "$n" -gt 0 ] || die "marker not found in source: $s"
done

# ---- 6. package for transport ----------------------------------------------
log "6. packaging the tree"
TARBALL="$WORKDIR/mutter-anland-src.tar.gz"
tar czf "$TARBALL" -C "$WORKDIR" "$TREE"
ls -lh "$TARBALL"

cat <<EOF

Done.

  tree    : $WORKDIR/$TREE
  tarball : $TARBALL

Next (inside the ubuntu2604 container, as root):

  tar xzf mutter-anland-src.tar.gz -C /home/ubuntu/mutter-anland-build/build-mutter
  SRC_TREE=/home/ubuntu/mutter-anland-build/build-mutter/$TREE \\
    bash mutter-anland-rebuild.sh

Remember: mutter-anland-rebuild.sh configures with --prefix=/usr
--libdir=lib/aarch64-linux-gnu on purpose. Dropping the prefix makes
MUTTER_LIBEXECDIR point at /usr/local/libexec, mutter-x11-frames can no
longer be launched and gnome-shell crashes with signal 11 on the first X11
window.
EOF

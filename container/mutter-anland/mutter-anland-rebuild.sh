#!/bin/bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# =============================================================================
# mutter-anland-rebuild.sh — container-side rebuild + atomic deploy + verify
#
# Rebuilds libmutter-18.so.0.0.0 for the Anland (XRING O1 / Droidspaces) desktop
# from an already-patched source tree and atomically replaces the installed
# library, then restarts the desktop session and runs acceptance checks.
#
# The source tree is expected to be produced by prepare-source.sh. This script
# only does:
#   A. build deps + meson setup  (MUST carry --prefix=/usr, see below)
#   B. ninja + marker check + atomic install + desktop restart + acceptance
#
# CRITICAL — the prefix is NOT optional:
#   Without --prefix=/usr the meson default prefix (/usr/local) makes
#   MUTTER_LIBEXECDIR resolve to /usr/local/libexec. Mutter then cannot find
#   /usr/libexec/mutter-x11-frames, logs "Could not launch X11 frames client"
#   and gnome-shell dies with signal 11 (windowManager.js) as soon as an X11
#   window appears. Always configure with:
#       --prefix=/usr --libdir=lib/aarch64-linux-gnu
#
# Run as root inside the ubuntu2604 container. Idempotent.
#
# Upstream attribution:
#   - Anland backend + mutter.patch : SuperTurtleDev/anland (GPL-3.0)
#   - mutter 50.1-0ubuntu2.5 source : Ubuntu archive (GPL-2.0-or-later)
#   - u2604-* patches                : this repository (GPL-2.0-or-later)
# =============================================================================
set -uo pipefail

# ---- knobs -----------------------------------------------------------------
SRC_TREE="${SRC_TREE:-/home/ubuntu/mutter-anland-build/build-mutter/mutter}"
BUILD="${BUILD:-$SRC_TREE/obj-aarch64-linux-gnu}"
BUILT="$BUILD/src/libmutter-18.so.0.0.0"
BUILT_CLUTTER="$BUILD/clutter/clutter/libmutter-clutter-18.so.0.0.0"
TARGET="${TARGET:-/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0}"
TARGET_CLUTTER="${TARGET_CLUTTER:-/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0}"
BACKUP="${BACKUP:-/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-u2604}"
BACKUP_CLUTTER="${BACKUP_CLUTTER:-/opt/u2604-panvk/backup/libmutter-clutter-18.so.0.0.0.pre-u2604}"
LOG="${LOG:-/var/log/u2604-mutter-rebuild.log}"
SESSION_USER="${SESSION_USER:-ubuntu}"
UID_NUM="${UID_NUM:-1000}"
DESKTOP_UNIT="${DESKTOP_UNIT:-desktop-session.service}"
BRIDGE_UNIT="${BRIDGE_UNIT:-u2604-touchpad-bridge.service}"

# Meson options for the Anland build. Keep in sync with the Anland build.sh.
MESON_OPTS=(
  -Dauto_features=enabled
  -Degl_device=true
  -Dremote_desktop=true
  -Dwayland_eglstream=true
  -Danland=enabled
  -Dc_args=-DANLAND_MUTTER_50
  -Dtests=disabled -Dmutter_tests=false -Dclutter_tests=false -Dcogl_tests=false
  -Ddocs=false -Dinstalled_tests=false -Dintrospection=false
  -Dudev=true -Dprofiler=false
  --buildtype=debugoptimized
)

# String markers that MUST be present in the freshly built library. Each one
# corresponds to one of the nine u2604 patches shipped in this directory.
MARKERS=(
  ANLAND_ON_DEMAND_PRESENT      # u2604-anland-ondemand-present.patch
  ANLAND_IDLE_KEEPALIVE_MS      # u2604-anland-ondemand-present.patch
  anland-rotating-target        # u2604-anland-ondemand-present.patch
  ANLAND_INVERT_HSCROLL         # u2604-anland-scroll-invert.patch
  u2604-touchpad-mutter.sock    # u2604-touchpad-bridge-client.patch
  u2604-kbd-mutter.sock         # u2604-kbd-bridge-client.patch
  ANLAND_DISABLE_KBD_BRIDGE     # u2604-kbd-bridge-client.patch
  ANLAND_FRAME_WATCHDOG_MS      # u2604-anland-freeze-hardening.patch
  ANLAND_TRAILING_TICKS         # u2604-anland-partial-redraw-pacing.patch
  ANLAND_KEEPALIVE_MODE         # u2604-anland-partial-redraw-pacing.patch
  ANLAND_PARTIAL_REDRAW         # u2604-anland-partial-redraw-pacing.patch
  u2604-x11-moveresize-dip-fallback # u2604-x11-moveresize-hidpi-fallback.patch
  ANLAND_RECONNECT_MAX_MS       # u2604-anland-reconnect-backoff.patch
)

exec >>"$LOG" 2>&1
say() { printf '\n=== [%s] %s ===\n' "$(date -Is)" "$*"; }

say "mutter-anland rebuild START"
echo "src=$SRC_TREE"
echo "build=$BUILD"
echo "target=$TARGET"

[ -d "$SRC_TREE" ] || { echo "FATAL: source tree missing: $SRC_TREE"; exit 1; }

# ---------------------------------------------------------------- A. build deps
say "A1. build dependencies"
export DEBIAN_FRONTEND=noninteractive
if ! grep -rqsE '^deb-src |^Types:.*deb-src' /etc/apt/sources.list /etc/apt/sources.list.d/ 2>/dev/null; then
  if [ -f /etc/apt/sources.list.d/ubuntu.sources ]; then
    sed -i 's/^Types: deb$/Types: deb deb-src/' /etc/apt/sources.list.d/ubuntu.sources
  else
    sed -i 's|^deb \(.*\)$|deb \1\ndeb-src \1|' /etc/apt/sources.list
  fi
fi
apt-get update -qq || echo "[warn] apt-get update reported issues"
apt-get build-dep -y mutter || echo "[warn] build-dep mutter reported issues"
apt-get install -y --no-install-recommends \
  meson ninja-build pkgconf build-essential debhelper \
  libglib2.0-dev libinput-dev libgbm-dev libdrm-dev \
  wayland-protocols libxkbcommon-dev || echo "[warn] extra apt install reported issues"

# ---------------------------------------------------------------- A2. meson setup
say "A2. meson setup (--prefix=/usr is MANDATORY)"
cd "$SRC_TREE" || exit 1
if [ -d "$BUILD" ]; then
  meson setup --reconfigure "$BUILD" . \
    --prefix=/usr --libdir=lib/aarch64-linux-gnu \
    "${MESON_OPTS[@]}" || { echo "FATAL: meson reconfigure failed"; exit 1; }
else
  meson setup "$BUILD" . \
    --prefix=/usr --libdir=lib/aarch64-linux-gnu \
    "${MESON_OPTS[@]}" || { echo "FATAL: meson setup failed"; exit 1; }
fi

# ---------------------------------------------------------------- B1. ninja
say "B1. ninja libmutter-18.so.0.0.0 + libmutter-clutter-18.so.0.0.0"
ninja -C "$BUILD" src/libmutter-18.so.0.0.0 clutter/clutter/libmutter-clutter-18.so.0.0.0 \
  || { echo "FATAL: ninja failed"; exit 1; }
ls -lh "$BUILT" "$BUILT_CLUTTER"

# ---------------------------------------------------------------- B2. libexec check
say "B2. MUTTER_LIBEXECDIR must be /usr/libexec"
LIBEXEC=$(strings "$BUILT" | grep -oE '/usr(/local)?/libexec(/mutter-x11-frames)?' | sort -u)
echo "libexecdir_candidates=$LIBEXEC"
if ! printf '%s\n' "$LIBEXEC" | grep -E '^/usr/libexec(/mutter-x11-frames)?$' >/dev/null; then
  echo "FATAL: /usr/libexec not baked in — rebuild with --prefix=/usr"
  exit 1
fi

# ---------------------------------------------------------------- B3. markers
# Capture strings(1) once to avoid SIGPIPE (rc=141) under `set -o pipefail`
# when `grep -q` exits early on a match.
say "B3. patch markers in the freshly built library"
BUILT_STRINGS="/tmp/u2604-mutter-strings.$$"
strings "$BUILT" > "$BUILT_STRINGS" || { rm -f "$BUILT_STRINGS"; echo "FATAL: strings failed on $BUILT"; exit 1; }
MARK_FAIL=0
for s in "${MARKERS[@]}"; do
  if grep -qF -- "$s" "$BUILT_STRINGS"; then echo "  OK   $s"; else echo "  MISS $s"; MARK_FAIL=1; fi
done
rm -f "$BUILT_STRINGS"
[ "$MARK_FAIL" -eq 0 ] || { echo "FATAL: markers missing in built lib"; exit 1; }

# ---------------------------------------------------------------- B4. backup + install
# Note: keep backups under /opt/u2604-panvk/backup/ (NEVER under /usr/lib/aarch64-linux-gnu/),
# otherwise ldconfig can repoint libmutter-18.so.0 to a .bak file with matching SONAME.
say "B4. backup + atomic install (both libmutter-18 and mutter-18/libmutter-clutter-18)"
mkdir -p "$(dirname "$BACKUP")"
if [ ! -f "$BACKUP" ]; then
  cp -a "$TARGET" "$BACKUP"; echo "backup created: $BACKUP"
else
  echo "backup already present: $BACKUP"
fi
if [ ! -f "$BACKUP_CLUTTER" ] && [ -f "$TARGET_CLUTTER" ]; then
  cp -a "$TARGET_CLUTTER" "$BACKUP_CLUTTER"; echo "clutter backup created: $BACKUP_CLUTTER"
fi

# Stage libmutter-clutter-18 via meson install --no-rebuild so install RPATH
# (/usr/lib/aarch64-linux-gnu/mutter-18) is rewritten cleanly.
STAGE_DIR="/tmp/u2604-mutter-stage.$$"
rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR"
DESTDIR="$STAGE_DIR" meson install -C "$BUILD" --no-rebuild --only-changed >/dev/null 2>&1 || true
STAGED_CLUTTER="$STAGE_DIR/usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0"
[ -f "$STAGED_CLUTTER" ] || STAGED_CLUTTER="$BUILT_CLUTTER"

cp "$BUILT" "$TARGET.new"  || { echo "FATAL: cp failed"; exit 1; }
cp "$STAGED_CLUTTER" "$TARGET_CLUTTER.new" || { echo "FATAL: cp clutter failed"; exit 1; }
strip --strip-unneeded "$TARGET.new" "$TARGET_CLUTTER.new" || { echo "FATAL: strip failed"; exit 1; }
chmod 0644 "$TARGET.new" "$TARGET_CLUTTER.new"
mv -f "$TARGET.new" "$TARGET" || { echo "FATAL: mv failed"; exit 1; }
mv -f "$TARGET_CLUTTER.new" "$TARGET_CLUTTER" || { echo "FATAL: mv clutter failed"; exit 1; }
rm -rf "$STAGE_DIR"
ldconfig
ls -lh "$TARGET" "$TARGET_CLUTTER"
sha256sum "$TARGET" "$TARGET_CLUTTER"
file "$TARGET" "$TARGET_CLUTTER"

say "B4b. markers in the INSTALLED library"
TARGET_STRINGS="/tmp/u2604-mutter-target-strings.$$"
if strings "$TARGET" > "$TARGET_STRINGS"; then
  for s in "${MARKERS[@]}"; do
    if grep -qF -- "$s" "$TARGET_STRINGS"; then echo "  OK   $s"; else echo "  MISS $s"; fi
  done
else
  echo "[warn] strings failed on $TARGET"
fi
rm -f "$TARGET_STRINGS"

# ---------------------------------------------------------------- B5. restart
# Never use `pkill -f` / `killall` here: they match unrelated processes.
say "B5. restart bridge + desktop session"
systemctl restart "$BRIDGE_UNIT" || echo "[warn] bridge restart rc=$?"
systemctl kill -s SIGKILL "$DESKTOP_UNIT" 2>/dev/null || true
sleep 2
systemctl restart "$DESKTOP_UNIT" || echo "[warn] desktop restart rc=$?"
sleep 20

# ---------------------------------------------------------------- B6. acceptance
say "B6. gnome-shell"
pgrep -a gnome-shell || echo "NO GNOME-SHELL"
GS=$(pgrep -f 'gnome-shell --mode=ubuntu' | head -n1)
echo "GS_PID=${GS:-none}"
if [ -n "${GS:-}" ]; then
  echo "libmutter map refs: $(grep -c 'libmutter-18.so.0.0.0' "/proc/$GS/maps")"
  tr '\0' '\n' < "/proc/$GS/environ" \
    | grep -E '^(LANG|TZ|U2604_ACTIVE_GPU_STACK|ANLAND_INVERT_HSCROLL|ANLAND_INVERT_VSCROLL|ANLAND_TRAILING_TICKS|ANLAND_KEEPALIVE_MODE|ANLAND_PARTIAL_REDRAW)=' \
    | sort
fi

say "B7. crash scan since restart"
echo "crash_count=$(journalctl --since '-2 min' --no-pager 2>/dev/null \
  | grep -ciE 'segfault|crashed with signal|SIGSEGV|SIGBUS|core-dump|Fatal server error')"
journalctl --since '-2 min' --no-pager 2>/dev/null \
  | grep -iE 'crashed with signal|Could not launch X11 frames|x11-frames' | tail -5

say "B8. touchpad bridge consumer"
systemctl is-active "$BRIDGE_UNIT"
journalctl --since '-2 min' --no-pager 2>/dev/null \
  | grep -iE 'touchpad bridge connected|consumer connected' | tail -4

say "B9. enabled GNOME extensions"
su - "$SESSION_USER" -s /bin/bash -c \
  "export XDG_RUNTIME_DIR=/run/user/$UID_NUM DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$UID_NUM/bus WAYLAND_DISPLAY=wayland-anland; gnome-extensions list --enabled | sort" \
  || echo "[warn] extension list failed"

say "B10. 15s idle CPU of gnome-shell"
GS=$(pgrep -f 'gnome-shell --mode=ubuntu' | head -n1)
if [ -n "${GS:-}" ]; then
  G0=$(awk '{print $14+$15}' "/proc/$GS/stat"); S=$(date +%s)
  sleep 15
  G1=$(awk '{print $14+$15}' "/proc/$GS/stat"); E=$(date +%s)
  awk -v d=$((G1-G0)) -v t=$((E-S)) \
    'BEGIN{printf "gnome-shell CPU = %.2f%% over %ds\n", d/100.0/t*100.0, t}'
fi

say "mutter-anland rebuild DONE"

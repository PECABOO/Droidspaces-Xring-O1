#!/bin/bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# =============================================================================
# u2604-apps-arm64.sh — the 10 ARM64 non-Snap applications
#
# Installs the validated application set into a fresh ubuntu2604 container:
#
#    1. WeChat              (vendor .deb, arm64)
#    2. QQ                  (vendor .deb, arm64)
#    3. WPS Office          (vendor .deb, arm64)
#    4. VS Code             (vendor .deb, arm64)
#    5. Bilibili (ported)   (vendor .deb, arm64)
#    6. Chromium            (Debian trixie pinning, arm64, NO snap)
#    7. GNOME Software      (native .deb + PackageKit polkit rule)
#    8. CopyQ               (native .deb)
#    9. Extension Manager   (native .deb)
#   10. DING + Add to Desktop (native .deb GNOME extensions)
#
# NO .deb files are shipped in this repository. Vendor packages must be staged
# in $DEB_DIR beforehand (the exact filenames below are the ones validated on
# device); everything else comes from the configured apt mirrors.
#
# Run as root inside the container. Idempotent (apt skips installed packages).
# =============================================================================
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

DEB_DIR="${DEB_DIR:-/opt/mb-sock/apps-debs}"
SESSION_USER="${SESSION_USER:-ubuntu}"
UID_NUM="${UID_NUM:-1000}"
APT_OPTS=(-o Dpkg::Options::="--force-confdef" -o Dpkg::Options::="--force-confold")

say() { printf '\n=== [%s] %s ===\n' "$(date '+%H:%M:%S')" "$*"; }

# ---------------------------------------------------------------------------
say "0. pre-flight: snapd must be pinned out"
if ! [ -f /etc/apt/preferences.d/nosnap.pref ]; then
  echo "[warn] /etc/apt/preferences.d/nosnap.pref missing — run u2604-container-localization.sh first"
fi
apt-get update -qq

# ---------------------------------------------------------------------------
say "1. GNOME Software + PackageKit + CopyQ + Extension Manager + DING"
apt-get install -y --no-install-recommends "${APT_OPTS[@]}" \
    gnome-software packagekit appstream xdg-utils \
    debian-archive-keyring unzip \
    copyq gnome-shell-extension-manager gnome-shell-extension-desktop-icons-ng

# The snap plugin would re-advertise snap packages in the store UI.
apt-get remove -y gnome-software-plugin-snap 2>/dev/null || true

if [ -f /usr/share/applications/ubuntu-mimeapps.list ]; then
  sed -i 's|snap-store_snap-store.desktop;||g; s|x-scheme-handler/snap=.*||g' \
      /usr/share/applications/ubuntu-mimeapps.list
fi
update-desktop-database /usr/share/applications 2>/dev/null || true
systemctl daemon-reload
systemctl restart polkit packagekit 2>/dev/null || true
appstreamcli refresh --force 2>&1 || true

# ---------------------------------------------------------------------------
say "2. non-Snap native ARM64 Chromium via Debian trixie pinning"
cat > /etc/apt/sources.list.d/debian-trixie.list <<'EOF'
deb [signed-by=/usr/share/keyrings/debian-archive-keyring.gpg] https://deb.debian.org/debian trixie main
EOF

cat > /etc/apt/preferences.d/90-debian-chromium.pref <<'EOF'
Package: *
Pin: release o=Debian
Pin-Priority: -10

Package: chromium chromium-common chromium-l10n chromium-sandbox
Pin: release o=Debian
Pin-Priority: 500

Package: libjpeg62-turbo
Pin: release o=Debian
Pin-Priority: 500
EOF

apt-get update -qq
apt-get install -y --no-install-recommends "${APT_OPTS[@]}" \
    chromium chromium-common chromium-l10n chromium-sandbox libjpeg62-turbo

# Chromium must render through native Wayland at the panel's native 2x scale.
mkdir -p /etc/chromium.d
# Never clobber an existing /etc/chromium.d/u2604-wayland: the deployed one
# (container/desktop-config/etc/chromium.d/u2604-wayland) is the ANGLE-Vulkan /
# PanVK version and is newer than the minimal fallback snippet below.
if [ -s /etc/chromium.d/u2604-wayland ]; then
  echo "[skip] /etc/chromium.d/u2604-wayland already present (kept)"
else
cat > /etc/chromium.d/u2604-wayland <<'EOF'
# Native 2x Wayland Chromium on the Anland desktop.
# Do NOT add --force-device-scale-factor=2: the Anland output is already
# 3200x2136 with scale 2.0, and forcing it again double-scales the UI.
export CHROMIUM_WAYLAND=1
EOF
fi

# ---------------------------------------------------------------------------
say "3. vendor ARM64 .deb packages (WeChat, QQ, WPS Office, VS Code, Bilibili)"
DEBS=(
  "$DEB_DIR/WeChatLinux_arm64.deb"
  "$DEB_DIR/linuxqq_arm64.deb"
  "$DEB_DIR/wps-office_arm64.deb"
  "$DEB_DIR/vscode-arm64.deb"
  "$DEB_DIR/io.github.msojocs.bilibili_1.21.0-2_arm64.deb"
)
for deb in "${DEBS[@]}"; do
  if [ -f "$deb" ]; then
    echo "installing: $deb"
    apt-get install -y --no-install-recommends "${APT_OPTS[@]}" "$deb" \
      || echo "[warn] failed to install $deb"
  else
    echo "[skip] not staged: $deb"
  fi
done

# ---------------------------------------------------------------------------
say "4. GNOME Shell extensions that must stay enabled"
su - "$SESSION_USER" -s /bin/bash <<U_EOF || echo "[warn] extension enable failed"
export XDG_RUNTIME_DIR=/run/user/$UID_NUM
export DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$UID_NUM/bus
export WAYLAND_DISPLAY=wayland-anland
for ext in android-brightness@u2604 clock-left@u2604 snappy-swipe@u2604 capslock-led@u2604 \
           dsh-focus@local add-to-desktop@tommimon.github.com ding@rastersoft.com; do
  gnome-extensions enable "\$ext" 2>/dev/null || true
done
U_EOF

# ---------------------------------------------------------------------------
say "5. verification: all 10 applications"
dpkg-query -W -f='${Package}\t${Version}\t${Architecture}\t${Status}\n' \
    wechat linuxqq wps-office code chromium io.github.msojocs.bilibili \
    copyq gnome-software gnome-shell-extension-manager \
    gnome-shell-extension-desktop-icons-ng 2>&1 || true

echo "--- binaries on PATH ---"
for cmd in wechat qq wps code chromium bilibili copyq gnome-software extension-manager; do
  p=$(su - "$SESSION_USER" -s /bin/bash -c \
      "PATH=\$HOME/.local/bin:/usr/local/bin:/usr/bin:/bin command -v $cmd 2>/dev/null || true")
  printf '  %-20s -> %s\n' "$cmd" "${p:-NOT_IN_PATH}"
done

echo "--- zero snap ---"
dpkg -l snapd 2>&1 | tail -n 3 || true
apt-mark showhold 2>/dev/null | sed 's/^/  hold: /' || true

say "u2604-apps-arm64 DONE"

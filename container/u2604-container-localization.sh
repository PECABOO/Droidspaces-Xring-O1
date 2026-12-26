#!/bin/bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# =============================================================================
# u2604-container-recovery.md companion — container-localization.sh
#
# The three container-side pieces that a fresh ubuntu2604 image needs before it
# behaves like the validated one:
#
#   1. snapd lock-out     — /etc/apt/preferences.d/nosnap.pref
#   2. GNOME Software     — /etc/polkit-1/rules.d/50-u2604-packagekit.rules
#   3. zh_CN + Beijing    — locale.gen + /etc/localtime + /etc/timezone
#
# Run as root inside the container. Idempotent.
# =============================================================================
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

say() { printf '\n=== %s ===\n' "$*"; }

# ---------------------------------------------------------------- 1. snapd pin
say "1. snapd lock-out (nosnap.pref)"
mkdir -p /etc/apt/preferences.d
cat > /etc/apt/preferences.d/nosnap.pref <<'EOF'
# Block snapd from ever being pulled back in by apt.
# This container runs a pure native .deb desktop: snapd, snapd-glib and the
# /snap squashfs mounts were removed deliberately. Without this pin, any
# package that Depends/Recommends snapd (or a desktop meta-package update)
# would silently reinstall it and re-create /snap, /var/snap and the
# snapfuse mounts.
Package: snapd
Pin: release a=*
Pin-Priority: -10
EOF
echo "written: /etc/apt/preferences.d/nosnap.pref"

# ---------------------------------------------------------------- 2. polkit
say "2. GNOME Software / PackageKit authorization"
mkdir -p /etc/polkit-1/rules.d
cat > /etc/polkit-1/rules.d/50-u2604-packagekit.rules <<'EOF'
// /etc/polkit-1/rules.d/50-u2604-packagekit.rules
//
// GNOME Software / PackageKit authorization for the u2604 Droidspaces +
// Anland container session.
//
// Why this rule exists
// --------------------
// This desktop runs inside a Droidspaces (LXC-style) container. The graphical
// session is not registered on a logind seat:
//
//   loginctl show-session c1
//     Seat=            <- empty
//     Type=unspecified
//     Class=manager
//     Active=yes
//     Remote=no
//
// Polkit derives the subject flags "local" and "active" from logind. With no
// seat and Class=manager the session is neither seat-local nor a graphical
// user session, so polkit evaluates PackageKit actions against allow_any /
// allow_inactive instead of allow_active. Every one of those is auth_admin,
// and there is no polkit authentication agent bound to the session, so
// gnome-software gets an immediate "Not Authorized" instead of a password
// prompt:
//
//   PackageKit[...]: uid 1000 is trying to obtain
//     org.freedesktop.packagekit.system-sources-refresh auth (only_trusted:0)
//   PackageKit[...]: uid 1000 failed to obtain auth
//
// What this rule does
// -------------------
// Grants a plain YES for the PackageKit action namespace, but ONLY to
// subjects that are members of the "sudo" group. On this image that is the
// single admin account (uid 1000). Regular/unprivileged users get nothing and
// still fall through to the stock policy, so this does not open system
// package management to non-admins.
//
// Scope is deliberately narrow:
//   * action id must start with org.freedesktop.packagekit.
//   * subject must be in group sudo.
//   * action.lookup("user") is NOT trusted here; the group check is the
//     authoritative gate, matching Ubuntu's own 49-ubuntu-admin.rules model.

polkit.addRule(function(action, subject) {
    if (action.id.indexOf("org.freedesktop.packagekit.") !== 0)
        return polkit.Result.NOT_HANDLED;

    if (!subject.isInGroup("sudo"))
        return polkit.Result.NOT_HANDLED;

    // Belt and braces: never auto-authorize a subject that polkit has
    // explicitly flagged as remote. Container sessions report local=true,
    // remote=false; a genuinely remote session should still prompt.
    if (subject.remote === true)
        return polkit.Result.NOT_HANDLED;

    return polkit.Result.YES;
});
EOF
echo "written: /etc/polkit-1/rules.d/50-u2604-packagekit.rules"
systemctl reload polkit 2>/dev/null || systemctl restart polkit 2>/dev/null || true

# ---------------------------------------------------------------- 3. locale + TZ
say "3. Simplified Chinese + Asia/Shanghai"
apt-get install -y --no-install-recommends locales tzdata || true
sed -i 's/^# *\(zh_CN.UTF-8 UTF-8\)/\1/; s/^# *\(en_US.UTF-8 UTF-8\)/\1/' /etc/locale.gen
locale-gen zh_CN.UTF-8 en_US.UTF-8

update-locale LANG=zh_CN.UTF-8 LANGUAGE=zh_CN:zh 2>/dev/null || true

ln -snf /usr/share/zoneinfo/Asia/Shanghai /etc/localtime
printf 'Asia/Shanghai\n' > /etc/timezone
dpkg-reconfigure -f noninteractive tzdata >/dev/null 2>&1 || true

# ---------------------------------------------------------------- 4. verify
say "4. verification"
echo "--- nosnap pin ---"
apt-cache policy snapd 2>/dev/null | head -n 6 || true
echo "--- snapd installed? ---"
dpkg -l snapd 2>&1 | tail -n 2 || true
echo "--- locale ---"
locale 2>&1 | grep -E '^(LANG|LANGUAGE|LC_ALL)=' || true
echo "--- timezone ---"
date
timedatectl 2>/dev/null | head -n 5 || true
echo "--- polkit rule present ---"
ls -l /etc/polkit-1/rules.d/50-u2604-packagekit.rules

say "container-localization DONE"

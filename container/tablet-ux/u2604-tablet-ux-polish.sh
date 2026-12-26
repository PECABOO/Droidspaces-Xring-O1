#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# u2604-tablet-ux-polish.sh — reversible Ubuntu 26.04 / GNOME 50 tablet UX polish
#
# Scope: OS/userland layer only for the ubuntu2604 container (Xiaomi Pad 7 Ultra
# / Anland GNOME 50.1 desktop).  Nothing here touches adb, the tablet host,
# kernel/display/GPU stacks, PipeWire (T20), powersave (T22), sudo/polkit or
# apt mirrors (T27/T28), perf-trim (T35), or Electron wrappers (T38).
#
# Managed changes (all backed up under /var/lib/u2604-tablet-ux):
#   1. /etc/fonts/conf.d/99-u2604-tablet-fonts.conf
#        - grayscale AA + hintslight for non-GTK apps (matches GNOME defaults;
#          avoids subpixel fringes on the Anland/OLED tablet panel)
#        - Simplified-Chinese glyph preference for generic "zh" and "zh-hans"
#          tags that Ubuntu's 69/70 language-selector rules miss (no impact on
#          ja/ko/zh-tw/zh-hk).
#   2. /etc/chromium.d/60-u2604-tablet-ux
#        - adds only --disable-lcd-text to CHROMIUM_FLAGS; leaves
#          u2604-wayland (ANGLE/Vulkan/PanVK, Wayland IME) untouched.
#   3. /etc/ubuntu2604-touchpad.conf (existing file only)
#        - reconciled with the 3-finger touchpad overhaul (bridge + extension):
#          the new u2604-touchpad-bridge derives gesture units from raw MT
#          geometry (GAIN=2.5) and ignores legacy SWIPE_SCALE_X/Y with a
#          warning.  Remove the legacy SWIPE_SCALE_* keys to avoid double
#          scaling and pin SENSITIVITY_X=1.0 / SENSITIVITY_Y=1.0 (the bridge's
#          calibrated geometry defaults).
#   4. /etc/dconf/db/local.d/90-u2604-tablet-ux + /etc/dconf/profile/user
#        - snappy-swipe@u2604 defaults reconciled with the deployed extension
#          schema: touchpad-speed=0.4 (restores exact 1:1 full-travel
#          progress against the bridge's 2.5x geometry gain),
#          velocity-multiplier=1.15, cancel-threshold=0.12,
#          flick-threshold=0.0012, plus settle-ms=300 (matching the stock x86
#          Ubuntu 26.04 GNOME 50 workspace-switch pace, ease-out-cubic) and
#          interruptible=true.  enable-animations is managed separately and
#          must stay true so the 300 ms settle actually animates.
#   5. /home/ubuntu/.config/gtk-3.0/bookmarks
#        - adds a Nautilus bookmark for the Android shared-storage mount at
#          /home/ubuntu/sdcard (only when that directory exists).

set -euo pipefail

ROOT=/
ACTION=dry-run

FONTS_ABS=/etc/fonts/conf.d/99-u2604-tablet-fonts.conf
CHROMIUM_ABS=/etc/chromium.d/60-u2604-tablet-ux
TOUCHPAD_ABS=/etc/ubuntu2604-touchpad.conf
DCONF_KEY_ABS=/etc/dconf/db/local.d/90-u2604-tablet-ux
DCONF_PROFILE_ABS=/etc/dconf/profile/user
BOOKMARKS_ABS=/home/ubuntu/.config/gtk-3.0/bookmarks
SDCARD_ABS=/home/ubuntu/sdcard
IBUS_SERVICE_ABS=/home/ubuntu/.config/systemd/user/u2604-ibus-x11.service
STATE_REL=/var/lib/u2604-tablet-ux

TOUCHPAD_SENSITIVITY_X=1.0
TOUCHPAD_SENSITIVITY_Y=1.0
BOOKMARK_LINE='file:///home/ubuntu/sdcard Android 存储'

changes=0
need_dconf_update=0

usage() {
    cat <<'EOF'
u2604-tablet-ux-polish.sh — reversible tablet UX polish for Ubuntu 26.04 GNOME 50

Usage:
  u2604-tablet-ux-polish.sh [--dry-run|--apply|--rollback|--status] [--root DIR]

Actions:
  --dry-run     Show what would change (default; writes nothing)
  --apply       Apply the managed changes (idempotent; backs up originals)
  --rollback    Restore originals and remove files created by this script
  --status      Read-only status of each managed item

Options:
  --root DIR    Target root filesystem (default: /).  Use a temp dir for offline
                tests; live refresh hooks (dconf update) run only for --root /.
  -h, --help    Show this help

Managed changes:
  * /etc/fonts/conf.d/99-u2604-tablet-fonts.conf
      grayscale AA/hintslight + Simplified-Chinese fallback for zh/zh-hans
  * /etc/chromium.d/60-u2604-tablet-ux
      --disable-lcd-text drop-in (does not edit u2604-wayland)
  * /etc/ubuntu2604-touchpad.conf
      remove legacy SWIPE_SCALE_X/Y; pin SENSITIVITY_X/Y=1.0 (reconciled with
      the geometry-scaled 3-finger bridge)
  * /etc/dconf/db/local.d/90-u2604-tablet-ux + /etc/dconf/profile/user
      snappy-swipe@u2604 defaults: touchpad-speed=0.4,
      velocity-multiplier=1.15, cancel-threshold=0.12, flick-threshold=0.0012,
      settle-ms=300, interruptible=true, rearm-on-lift=true, enabled=true
  * /home/ubuntu/.config/gtk-3.0/bookmarks
      adds /home/ubuntu/sdcard Android-storage bookmark when that dir exists

Notes:
  * Run --apply as root on the live container; --dry-run and --status are
    read-only.  --root DIR never runs host commands.
  * Existing files are backed up once under /var/lib/u2604-tablet-ux.
  * Re-login (or start new apps) after --apply for GSettings/fontconfig/Chromium
    defaults; restart u2604-touchpad-bridge for the touchpad config change only
    when convenient (the new scale loads on next bridge start/reboot).
  * u2604-ibus-x11.service and the IBus/libpinyin/IME environment are not
    modified; GTK_IM_MODULE must stay unset on Wayland.
EOF
}

die() {
    printf 'u2604-tablet-ux-polish: %s\n' "$*" >&2
    exit 2
}

root_path() {
    local abs=$1
    if [ "$ROOT" = "/" ]; then
        printf '%s\n' "$abs"
    else
        printf '%s%s\n' "$ROOT" "$abs"
    fi
}

while [ "$#" -gt 0 ]; do
    case $1 in
        --dry-run) ACTION=dry-run ;;
        --apply) ACTION=apply ;;
        --rollback) ACTION=rollback ;;
        --status) ACTION=status ;;
        --root)
            shift
            [ "$#" -gt 0 ] || die "--root requires a directory"
            ROOT=$1
            ;;
        --root=*)
            ROOT=${1#--root=}
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            die "unknown option: $1 (use --help)"
            ;;
    esac
    shift
done

[ -n "$ROOT" ] || die "--root must not be empty"
[ -d "$ROOT" ] || die "root directory does not exist: $ROOT"
ROOT=$(cd -- "$ROOT" && pwd -P)
if [ "$ROOT" != "/" ]; then
    ROOT=${ROOT%/}
fi

if [ "$ROOT" = "/" ] && [ "$(id -u)" -ne 0 ] && { [ "$ACTION" = apply ] || [ "$ACTION" = rollback ]; }; then
    die "--apply/--rollback on / must run as root"
fi

STATE_DIR=$(root_path "$STATE_REL")

# ---------------------------------------------------------------------------
# Desired content generators
# ---------------------------------------------------------------------------

fonts_content() {
    cat <<'EOF'
<?xml version="1.0"?>
<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">
<!-- u2604-tablet-ux-polish: managed file; remove with u2604-tablet-ux-polish.sh rollback -->
<fontconfig>
  <!-- GNOME already defaults to grayscale/slight; match it for Chromium/Qt/Electron too. -->
  <match target="font">
    <edit name="rgba" mode="assign"><const>none</const></edit>
    <edit name="lcdfilter" mode="assign"><const>none</const></edit>
    <edit name="antialias" mode="assign"><bool>true</bool></edit>
    <edit name="hintstyle" mode="assign"><const>hintslight</const></edit>
  </match>

  <!-- Generic "zh" and "zh-hans" tags are not covered by Ubuntu's 69/70 SC rules. -->
  <match target="pattern">
    <test name="lang" compare="eq"><string>zh</string></test>
    <test qual="any" name="family"><string>sans-serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Sans CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-hans</string></test>
    <test qual="any" name="family"><string>sans-serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Sans CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-cn</string></test>
    <test qual="any" name="family"><string>sans-serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Sans CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-sg</string></test>
    <test qual="any" name="family"><string>sans-serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Sans CJK SC</string></edit>
  </match>

  <match target="pattern">
    <test name="lang" compare="eq"><string>zh</string></test>
    <test qual="any" name="family"><string>serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Serif CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-hans</string></test>
    <test qual="any" name="family"><string>serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Serif CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-cn</string></test>
    <test qual="any" name="family"><string>serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Serif CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-sg</string></test>
    <test qual="any" name="family"><string>serif</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Serif CJK SC</string></edit>
  </match>

  <match target="pattern">
    <test name="lang" compare="eq"><string>zh</string></test>
    <test qual="any" name="family"><string>monospace</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Sans Mono CJK SC</string></edit>
  </match>
  <match target="pattern">
    <test name="lang" compare="contains"><string>zh-hans</string></test>
    <test qual="any" name="family"><string>monospace</string></test>
    <edit name="family" mode="prepend" binding="strong"><string>Noto Sans Mono CJK SC</string></edit>
  </match>
</fontconfig>
EOF
}

chromium_content() {
    cat <<'EOF'
# u2604-tablet-ux-polish: managed file; rollback with u2604-tablet-ux-polish.sh --rollback
# Keep Chromium web text on the same grayscale pipeline as GNOME/fontconfig.
export CHROMIUM_FLAGS="$CHROMIUM_FLAGS --disable-lcd-text"
EOF
}

touchpad_content() {
    local rp=$1
    awk -v sx="$TOUCHPAD_SENSITIVITY_X" -v sy="$TOUCHPAD_SENSITIVITY_Y" '
        /^[[:space:]]*(SWIPE_SCALE|SWIPE_SCALE_X|SWIPE_SCALE_Y|SENSITIVITY|SENSITIVITY_X|SENSITIVITY_Y)[[:space:]]*=/ {
            next
        }
        /^[[:space:]]*SIZE_OVERRIDE[[:space:]]*=/ && !inserted {
            print "SENSITIVITY_X=" sx
            print "SENSITIVITY_Y=" sy
            inserted = 1
            print
            next
        }
        { print }
        END {
            if (!inserted) {
                print "SENSITIVITY_X=" sx
                print "SENSITIVITY_Y=" sy
            }
        }
    ' "$rp"
}

bookmarks_content() {
    local rp=$1
    if [ -f "$rp" ]; then
        cat -- "$rp"
        if grep -Eq '^file:///home/ubuntu/sdcard([[:space:]]|$)' "$rp"; then
            return 0
        fi
        if [ -s "$rp" ] && [ "$(tail -c 1 -- "$rp" | wc -l)" -eq 0 ]; then
            printf '\n'
        fi
        printf '%s\n' "$BOOKMARK_LINE"
    else
        printf '%s\n' "$BOOKMARK_LINE"
    fi
}

dconf_key_content() {
    cat <<'EOF'
# u2604-tablet-ux-polish: managed file; rollback with u2604-tablet-ux-polish.sh --rollback
# Reconciled with the 3-finger touchpad overhaul (dsh-night-touchpad-3fg-stage):
# the bridge emits geometry-derived units (GAIN=2.5, SENSITIVITY_X/Y=1.0) and
# the extension multiplies by touchpad-speed=0.4 for exact 1:1 full-travel
# progress.  velocity-multiplier/cancel-threshold/flick-threshold and
# settle-ms/interruptible/rearm-on-lift match the deployed gschema defaults.
# settle-ms=300 matches the stock x86 Ubuntu 26.04 GNOME 50 desktop
# workspace-switch pace (EASE_OUT_CUBIC); enable-animations must stay true.
[org/gnome/desktop/interface]
enable-animations=true

[org/gnome/shell/extensions/snappy-swipe-u2604]
enabled=true
settle-ms=300
interruptible=true
rearm-on-lift=true
touchpad-speed=0.4
velocity-multiplier=1.15
cancel-threshold=0.12
flick-threshold=0.0012
EOF
}

dconf_profile_content() {
    local rp=$1
    if [ -f "$rp" ]; then
        cat -- "$rp"
        if grep -Eq '^[[:space:]]*system-db:local([[:space:]]|$)' "$rp"; then
            return 0
        fi
        if [ -s "$rp" ] && [ "$(tail -c 1 -- "$rp" | wc -l)" -eq 0 ]; then
            printf '\n'
        fi
        printf 'system-db:local\n'
    else
        printf 'user-db:user\nsystem-db:local\n'
    fi
}

# ---------------------------------------------------------------------------
# Backup / atomic write / rollback helpers
# ---------------------------------------------------------------------------

manifest_has() {
    local abs=$1
    local manifest="$STATE_DIR/manifest.tsv"
    [ -f "$manifest" ] || return 1
    awk -F '\t' -v p="$abs" '$1 == p { found = 1 } END { exit(found ? 0 : 1) }' "$manifest"
}

record_backup() {
    local abs=$1
    local manifest="$STATE_DIR/manifest.tsv"
    local rp
    rp=$(root_path "$abs")
    if manifest_has "$abs"; then
        return 0
    fi
    mkdir -p -- "$STATE_DIR/backup"
    if [ -e "$rp" ] || [ -L "$rp" ]; then
        local brel="backup$abs"
        local bkp="$STATE_DIR/$brel"
        mkdir -p -- "$(dirname -- "$bkp")"
        cp -a -- "$rp" "$bkp"
        printf '%s\t1\t%s\n' "$abs" "$brel" >> "$manifest"
    else
        printf '%s\t0\t-\n' "$abs" >> "$manifest"
    fi
}

apply_generated() {
    local abs=$1
    local mode=$2
    local desc=$3
    local func=$4
    local rp
    rp=$(root_path "$abs")

    if [ -e "$rp" ] && [ ! -f "$rp" ]; then
        die "refusing to replace non-regular file: $abs"
    fi
    if [ -f "$rp" ] && "$func" "$rp" | cmp -s - "$rp"; then
        printf '  unchanged %s (%s)\n' "$abs" "$desc"
        return 0
    fi

    local verb=create
    if [ -e "$rp" ] || [ -L "$rp" ]; then
        verb=update
    fi
    if [ "$ACTION" = dry-run ]; then
        printf '  DRY-RUN would %s %s (%s)\n' "$verb" "$abs" "$desc"
        changes=$((changes + 1))
        return 0
    fi

    printf '  %s %s (%s)\n' "$verb" "$abs" "$desc"
    record_backup "$abs"
    local dir
    dir=$(dirname -- "$rp")
    mkdir -p -- "$dir"
    local tmp
    tmp=$(mktemp "$dir/.u2604-tux.XXXXXX")
    "$func" "$rp" > "$tmp"
    if [ -e "$rp" ]; then
        chmod --reference="$rp" "$tmp"
    else
        chmod "$mode" "$tmp"
    fi
    if [ "$(id -u)" -eq 0 ]; then
        if [ -e "$rp" ]; then
            chown --reference="$rp" "$tmp" 2>/dev/null || true
        elif [ "$abs" = "$BOOKMARKS_ABS" ] && id ubuntu >/dev/null 2>&1; then
            chown ubuntu:ubuntu "$tmp" 2>/dev/null || true
        fi
    fi
    mv -f -- "$tmp" "$rp"
    changes=$((changes + 1))
    case "$abs" in
        "$DCONF_KEY_ABS"|"$DCONF_PROFILE_ABS") need_dconf_update=1 ;;
    esac
}

# Content generators that need the target path use this wrapper signature.
fonts_desired() { fonts_content; }
chromium_desired() { chromium_content; }
dconf_key_desired() { dconf_key_content; }
touchpad_desired() { touchpad_content "$1"; }
bookmarks_desired() { bookmarks_content "$1"; }
dconf_profile_desired() { dconf_profile_content "$1"; }

live_dconf_update() {
    if [ "$ROOT" != "/" ] || [ "$need_dconf_update" != 1 ]; then
        return 0
    fi
    if command -v dconf >/dev/null 2>&1; then
        if dconf update; then
            printf '  refreshed dconf system database (dconf update)\n'
        else
            printf '  warning: dconf update failed; run "sudo dconf update" manually\n' >&2
        fi
    else
        printf '  warning: dconf CLI not found; run "sudo dconf update" manually\n' >&2
    fi
}

# ---------------------------------------------------------------------------
# Actions
# ---------------------------------------------------------------------------

run_apply_or_dry_run() {
    printf 'u2604-tablet-ux-polish: %s (root=%s)\n' "$ACTION" "$ROOT"

    apply_generated "$FONTS_ABS" 0644 "grayscale AA + zh/zh-hans SC fallback" fonts_desired
    apply_generated "$CHROMIUM_ABS" 0644 "disable LCD text" chromium_desired

    local tp
    tp=$(root_path "$TOUCHPAD_ABS")
    if [ -f "$tp" ]; then
        apply_generated "$TOUCHPAD_ABS" 0644 \
            "SENSITIVITY_X/Y=$TOUCHPAD_SENSITIVITY_X legacy SWIPE_SCALE removed" \
            touchpad_desired
    else
        printf '  skip %s (not present)\n' "$TOUCHPAD_ABS"
    fi

    local sdcard
    sdcard=$(root_path "$SDCARD_ABS")
    if [ -d "$sdcard" ]; then
        apply_generated "$BOOKMARKS_ABS" 0644 "Android storage bookmark" bookmarks_desired
    else
        printf '  skip %s (%s not present)\n' "$BOOKMARKS_ABS" "$SDCARD_ABS"
    fi

    apply_generated "$DCONF_KEY_ABS" 0644 \
        "snappy-swipe calibrated defaults (touchpad-speed=0.4 etc.)" \
        dconf_key_desired
    apply_generated "$DCONF_PROFILE_ABS" 0644 "dconf user profile loads system-db:local" dconf_profile_desired

    if [ "$ACTION" = apply ]; then
        live_dconf_update
        printf 'u2604-tablet-ux-polish: %d file(s) changed; backup state: %s\n' "$changes" "$STATE_DIR"
        printf '  re-login or start new apps to pick up fontconfig/Chromium/dconf defaults\n'
        printf '  touchpad config loads on next u2604-touchpad-bridge start/reboot\n'
    else
        printf 'u2604-tablet-ux-polish: dry-run complete (%d file(s) would change)\n' "$changes"
    fi
}

rollback_all() {
    printf 'u2604-tablet-ux-polish: rollback (root=%s)\n' "$ROOT"
    local manifest="$STATE_DIR/manifest.tsv"
    if [ ! -f "$manifest" ]; then
        printf '  nothing to roll back (no manifest at %s)\n' "$manifest"
        return 0
    fi

    local restored=0
    local removed=0
    local fail=0
    local abs existed brel rp bkp dir tmp
    while IFS=$'\t' read -r abs existed brel; do
        [ -n "$abs" ] || continue
        rp=$(root_path "$abs")
        case "$abs" in
            "$DCONF_KEY_ABS"|"$DCONF_PROFILE_ABS") need_dconf_update=1 ;;
        esac
        if [ "$existed" = "1" ]; then
            bkp="$STATE_DIR/$brel"
            if [ -e "$bkp" ] || [ -L "$bkp" ]; then
                dir=$(dirname -- "$rp")
                mkdir -p -- "$dir"
                tmp=$(mktemp "$dir/.u2604-tux.XXXXXX")
                rm -f -- "$tmp"
                cp -a -- "$bkp" "$tmp"
                mv -f -- "$tmp" "$rp"
                printf '  restored %s\n' "$abs"
                restored=$((restored + 1))
            else
                printf '  warning: missing backup for %s\n' "$abs" >&2
                fail=1
            fi
        else
            if [ -e "$rp" ] || [ -L "$rp" ]; then
                rm -f -- "$rp"
                printf '  removed %s\n' "$abs"
                removed=$((removed + 1))
            fi
        fi
    done < "$manifest"

    live_dconf_update
    if [ "$fail" -eq 0 ]; then
        rm -rf -- "$STATE_DIR"
    fi
    printf 'u2604-tablet-ux-polish: rollback complete (%d restored, %d removed)\n' "$restored" "$removed"
    [ "$fail" -eq 0 ]
}

check_generated() {
    local abs=$1
    local desc=$2
    local func=$3
    local rp
    rp=$(root_path "$abs")
    if [ -f "$rp" ] && "$func" "$rp" | cmp -s - "$rp"; then
        printf '  [OK] %s (%s)\n' "$abs" "$desc"
    elif [ -e "$rp" ]; then
        printf '  [--] %s exists but differs (%s)\n' "$abs" "$desc"
    else
        printf '  [--] %s not applied (%s)\n' "$abs" "$desc"
    fi
}

run_status() {
    printf 'u2604-tablet-ux-polish status (root=%s)\n' "$ROOT"

    check_generated "$FONTS_ABS" "fonts: grayscale AA + zh/zh-hans SC" fonts_desired
    check_generated "$CHROMIUM_ABS" "chromium: --disable-lcd-text" chromium_desired

    local tp
    tp=$(root_path "$TOUCHPAD_ABS")
    if [ -f "$tp" ]; then
        check_generated "$TOUCHPAD_ABS" \
            "touchpad SENSITIVITY_X/Y=$TOUCHPAD_SENSITIVITY_X (legacy SWIPE_SCALE removed)" \
            touchpad_desired
    else
        printf '  [--] %s not present\n' "$TOUCHPAD_ABS"
    fi

    local sdcard bm
    sdcard=$(root_path "$SDCARD_ABS")
    bm=$(root_path "$BOOKMARKS_ABS")
    if [ ! -d "$sdcard" ]; then
        printf '  [SKIP] %s (%s not present)\n' "$BOOKMARKS_ABS" "$SDCARD_ABS"
    elif [ -f "$bm" ] && grep -Eq '^file:///home/ubuntu/sdcard([[:space:]]|$)' "$bm"; then
        printf '  [OK] %s has Android storage bookmark\n' "$BOOKMARKS_ABS"
    else
        printf '  [--] %s missing Android storage bookmark\n' "$BOOKMARKS_ABS"
    fi

    check_generated "$DCONF_KEY_ABS" "snappy-swipe calibrated defaults (touchpad-speed=0.4 etc.)" dconf_key_desired
    check_generated "$DCONF_PROFILE_ABS" "dconf profile loads system-db:local" dconf_profile_desired

    local env_file gtk_forced=0
    for env_file in "$(root_path /etc/environment)" \
                    "$(root_path /etc/environment.d)"/*.conf \
                    "$(root_path /home/ubuntu/.pam_environment)"; do
        if [ -f "$env_file" ] && grep -Eq '^[[:space:]]*(export[[:space:]]+)?GTK_IM_MODULE=[^[:space:]]+' "$env_file"; then
            gtk_forced=1
        fi
    done
    if [ "$gtk_forced" -eq 0 ]; then
        printf '  [OK] IME guard: GTK_IM_MODULE not forced in env files (Wayland text-input-v3 intact)\n'
    else
        printf '  [WARN] IME guard: GTK_IM_MODULE is forced in an env file; remove it (breaks Wayland preedit)\n'
    fi
    if [ -f "$(root_path "$IBUS_SERVICE_ABS")" ]; then
        printf '  [OK] %s present (untouched)\n' "$IBUS_SERVICE_ABS"
    else
        printf '  [INFO] %s not found (untouched)\n' "$IBUS_SERVICE_ABS"
    fi

    if [ -f "$STATE_DIR/manifest.tsv" ]; then
        printf '  [OK] backup state %s (%s managed path(s))\n' "$STATE_DIR" \
            "$(wc -l < "$STATE_DIR/manifest.tsv" | tr -d ' ')"
    else
        printf '  [INFO] no backup state at %s (not applied)\n' "$STATE_DIR"
    fi
}

case "$ACTION" in
    dry-run|apply) run_apply_or_dry_run ;;
    rollback) rollback_all ;;
    status) run_status ;;
    *) die "unsupported action: $ACTION" ;;
esac

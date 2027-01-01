#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Offline simulation test suite for u2604-upgrade-to-v129.sh
# Builds realistic v1.1.0, v1.2.0, v1.2.1, v1.2.2, v1.2.3, v1.2.4, v1.2.5, v1.2.6, v1.2.7 and v1.2.8 mock rootfs trees, verifies dry-run/status
# make zero mutations, apply upgrades every managed path, idempotent re-apply
# preserves the backup, rollback restores exact pre-upgrade state, and all
# sentinel user files / credentials stay byte-identical.
set -euo pipefail

SELF_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
STAGE_DIR=$(CDPATH='' cd -- "$SELF_DIR/.." && pwd)
if [ -n "${U2604_UPGRADE_SCRIPT:-}" ]; then
    UPGRADER=$U2604_UPGRADE_SCRIPT
elif [ -x "$SELF_DIR/u2604-upgrade-to-v129.sh" ]; then
    UPGRADER="$SELF_DIR/u2604-upgrade-to-v129.sh"
else
    UPGRADER="$STAGE_DIR/u2604-upgrade-to-v129.sh"
fi

if [ -n "${U2604_UPGRADE_PAYLOAD:-}" ]; then
    PAYLOAD=$U2604_UPGRADE_PAYLOAD
elif [ -d "$SELF_DIR/payload" ]; then
    PAYLOAD="$SELF_DIR/payload"
else
    PAYLOAD="$STAGE_DIR/payload"
fi
P_ROOT="$PAYLOAD/rootfs"
P_MANIFEST="$PAYLOAD/manifest.tsv"
export U2604_UPGRADE_PAYLOAD="$PAYLOAD"

TMP_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/u2604-upgrader-test.XXXXXX")
cleanup() { rm -rf -- "$TMP_ROOT"; }
trap cleanup EXIT

PASS=0
FAIL=0
FAILED_NAMES=()
CASE_NAME=""

case_begin() {
    CASE_NAME=$1
    printf '\n=== %s ===\n' "$CASE_NAME"
}
pass() {
    PASS=$((PASS + 1))
    printf '  PASS  %s\n' "$1"
}
fail() {
    FAIL=$((FAIL + 1))
    FAILED_NAMES+=("$CASE_NAME: $1")
    printf '  FAIL  %s\n' "$1"
}
check() {
    local desc=$1
    shift
    if "$@" >/dev/null 2>&1; then
        pass "$desc"
    else
        fail "$desc"
    fi
}
check_eq() {
    local desc=$1 exp=$2 got=$3
    if [ "$exp" = "$got" ]; then
        pass "$desc"
    else
        fail "$desc (expected '$exp', got '$got')"
    fi
}
check_contains() {
    local desc=$1 file=$2 needle=$3
    if grep -Fq -- "$needle" "$file"; then
        pass "$desc"
    else
        fail "$desc (missing '$needle')"
    fi
}
check_not_contains() {
    local desc=$1 file=$2 needle=$3
    if grep -Fq -- "$needle" "$file"; then
        fail "$desc (unexpected '$needle')"
    else
        pass "$desc"
    fi
}
sha_of() { sha256sum -- "$1" | awk '{print $1}'; }

snapshot_tree() {
    local root=$1 out=$2 prune=${3:-} with_mtime=${4:-0}
    local fmt
    if [ "$with_mtime" = 1 ]; then
        fmt='%y\t%m\t%T@\t%P\t%l\n'
    else
        fmt='%y\t%m\t%P\t%l\n'
    fi
    (
        cd -- "$root" || exit 1
        if [ -n "$prune" ]; then
            find . -mindepth 1 \( -path "./$prune" -o -path "./$prune/*" \) -prune -o -printf "$fmt" | LC_ALL=C sort
            find . -mindepth 1 \( -path "./$prune" -o -path "./$prune/*" \) -prune -o -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum
        else
            find . -mindepth 1 -printf "$fmt" | LC_ALL=C sort
            find . -mindepth 1 -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum
        fi
    ) > "$out"
}

check_tree_equal() {
    local desc=$1 a=$2 b=$3
    if diff -r --no-dereference -- "$a" "$b" >/dev/null 2>&1; then
        pass "$desc"
    else
        fail "$desc (trees differ)"
        diff -r --no-dereference -- "$a" "$b" 2>&1 | head -20 || true
    fi
}

make_mock() {
    local root=$1 version=$2
    mkdir -p "$root"/etc/{chromium.d,libinput,fonts/conf.d,pipewire/pipewire.conf.d,dconf/profile,dconf/db/local.d,udev/rules.d,polkit-1/rules.d}
    mkdir -p "$root"/etc/systemd/{logind.conf.d,sleep.conf.d}
    mkdir -p "$root"/etc/systemd/system/{desktop-session.service.d,fstrim.service.d,fstrim.timer.d,user@1000.service.d,multi-user.target.wants}
    mkdir -p "$root"/etc/wireplumber/wireplumber.conf.d "$root"/etc/u2604-powersave/{active.d,idle.d}
    mkdir -p "$root"/usr/local/{bin,sbin,share/u2604} "$root"/usr/lib/aarch64-linux-gnu "$root"/usr/bin
    mkdir -p "$root"/var/lib/dpkg
    mkdir -p "$root"/home/ubuntu/{Documents,.ssh,.config/systemd/user/default.target.wants,.config/systemd/user/gnome-session-x11-services-ready.target.wants,.config/gtk-3.0,.local/share/gnome-shell/extensions}
    mkdir -p "$root"/home/ubuntu/sdcard
    mkdir -p "$root"/home/ubuntu/.local/share/gnome-shell/extensions/user-custom@example
    mkdir -p "$root"/home/ubuntu/.local/share/gnome-shell/extensions/dsh-focus@local
    mkdir -p "$root"/home/ubuntu/.local/share/gnome-shell/extensions/clock-left@u2604
    mkdir -p "$root"/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/schemas

    # Sentinel user files + credentials
    printf 'USER DATA SENTINEL: do not modify\n' > "$root/home/ubuntu/Documents/important.txt"
    printf '%s\n' 'SENTINEL_SSH_PRIVATE_KEY_DO_NOT_MODIFY' > "$root/home/ubuntu/.ssh/id_ed25519"
    chmod 0600 "$root/home/ubuntu/.ssh/id_ed25519"
    printf 'unrelated user config sentinel\n' > "$root/home/ubuntu/.config/unrelated.conf"
    printf 'file:///home/ubuntu/Documents\nfile:///home/ubuntu/Desktop\n' > "$root/home/ubuntu/.config/gtk-3.0/bookmarks"
    printf '{"uuid":"user-custom@example","name":"Custom"}\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/user-custom@example/metadata.json"
    printf '// user custom extension sentinel\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/user-custom@example/extension.js"
    printf '{"uuid":"dsh-focus@local","name":"DSH Focus Bridge"}\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/dsh-focus@local/metadata.json"
    printf '// focus bridge sentinel - must be preserved\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/dsh-focus@local/extension.js"
    printf '// old clock-left (user copy)\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/clock-left@u2604/extension.js"
    printf '{"uuid":"clock-left@u2604","name":"Clock Left of Notch","shell-version":["50"],"version":1}\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/clock-left@u2604/metadata.json"
    printf '// old snappy swipe extension (user copy)\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/extension.js"
    printf '{"uuid":"snappy-swipe@u2604","name":"Snappy Workspace Swipe","shell-version":["50"],"version":1}\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/metadata.json"
    printf '<!-- old schema -->\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/schemas/org.gnome.shell.extensions.snappy-swipe-u2604.gschema.xml"
    printf 'old compiled schema\n' > "$root/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/schemas/gschemas.compiled"

    printf '%s\n' 'root:*:20000:0:99999:7:::' 'ubuntu:$6$TESTSALT$SENTINELCUSTOMHASHVALUE:20000:0:99999:7:::' > "$root/etc/shadow"
    chmod 0640 "$root/etc/shadow"
    printf '%s\n' 'root:x:0:0:root:/root:/bin/bash' 'ubuntu:x:1000:1000:Ubuntu:/home/ubuntu:/bin/bash' > "$root/etc/passwd"
    printf '%s\n' 'root:x:0:' 'ubuntu:x:1000:' > "$root/etc/group"
    printf 'ubuntu2604-mock\n' > "$root/etc/hostname"
    printf '0123456789abcdef0123456789abcdef\n' > "$root/etc/machine-id"

    cat > "$root/var/lib/dpkg/status" <<'EOF'
Package: mutter
Status: hold ok installed
Architecture: arm64
Version: 50.1-0ubuntu2.5
Description: mock mutter package

Package: mutter-common
Status: install ok installed
Architecture: all
Version: 50.1-0ubuntu2.5
Description: mock mutter common

EOF

    # Pre-v1.2.6 releases shipped older libmutter/clutter builds than the T59
    # payload (same ELF/SONAME); v1.2.4 and v1.2.5 shipped d7e7008e... mutter.
    cp -a -- "$P_ROOT/$MUTTER_REL" "$root/$MUTTER_REL"
    chmod 0644 "$root/$MUTTER_REL"
    printf 'OLD_%s_PRE_V126_LIBMUTTER_MARKER\n' "$version" >> "$root/$MUTTER_REL"
    mkdir -p "$root/$(dirname -- "$CLUTTER_REL")"
    cp -a -- "$P_ROOT/$CLUTTER_REL" "$root/$CLUTTER_REL"
    chmod 0644 "$root/$CLUTTER_REL"
    printf 'OLD_%s_PRE_V126_CLUTTER_MARKER\n' "$version" >> "$root/$CLUTTER_REL"
    if [ "$version" = "v1.2.5" ]; then
        # A pre-existing v1.2.5 upgrader left a .bak-pre-v125 .so beside libmutter.
        printf 'LEGACY_V125_STRAY_SO_BACKUP_MARKER\n' > "$root/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.bak-pre-v125"
        chmod 0644 "$root/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.bak-pre-v125"
    fi

    # Old /opt stacks
    mkdir -p "$root/opt/u2604-panvk"
    printf 'old panvk marker\n' > "$root/opt/u2604-panvk/old-marker.txt"
    mkdir -p "$root/opt/u2604-panvk/lib"
    printf 'old panvk lib marker\n' > "$root/opt/u2604-panvk/lib/old-lib-marker.txt"
    printf 'old libvulkan_panfrost.so bytes\n' > "$root/opt/u2604-panvk/lib/libvulkan_panfrost.so"
    chmod 0755 "$root/opt/u2604-panvk/lib/libvulkan_panfrost.so"
    ln -s /usr/lib/aarch64-linux-gnu/libXxf86vm.so.1 "$root/opt/u2604-panvk/lib/libXxf86vm.so"
    ln -s /usr/lib/aarch64-linux-gnu/libxcb-glx.so.0 "$root/opt/u2604-panvk/lib/libxcb-glx.so"
    printf '#!/bin/sh\necho old-panvk-run\n' > "$root/opt/u2604-panvk/panvk-run"
    chmod 0755 "$root/opt/u2604-panvk/panvk-run"
    ln -s ../../../opt/u2604-panvk/panvk-run "$root/usr/local/bin/panvk-run"
    if [ "$version" = "v1.2.0" ]; then
        for d in u2604-panfrost-exp u2604-xwayland-kbase u2604-box64-exp; do
            mkdir -p "$root/opt/$d"
            printf 'old %s marker\n' "$d" > "$root/opt/$d/old-marker.txt"
        done
        printf '#!/bin/sh\necho old-panfrost-run\n' > "$root/usr/local/bin/panfrost-run"
        rm -f "$root/usr/local/bin/panvk-run"
        printf '#!/bin/sh\necho old-panvk-run\n' > "$root/usr/local/bin/panvk-run"
        chmod 0755 "$root/usr/local/bin/panvk-run"
    fi

    # Old binaries/scripts
    for f in u2604-touchpad-bridge ubuntu2604-desktop-session u2604-gpu-stack u2604-gpufreq-boost android-volume brightness; do
        printf '#!/bin/sh\necho old-%s\n' "$f" > "$root/usr/local/bin/$f"
        chmod 0755 "$root/usr/local/bin/$f"
    done
    printf '#!/bin/sh\necho old-u2604-gpu-diag\n' > "$root/usr/local/bin/u2604-gpu-diag"
    for f in wine-mali wine64-box wine-u2604 steam-panvk u2604-install-steam; do
        printf '#!/bin/sh\necho old-%s\n' "$f" > "$root/usr/local/bin/$f"
        chmod 0755 "$root/usr/local/bin/$f"
    done
    chmod 0755 "$root/usr/local/bin/u2604-gpu-diag"
    printf '#!/bin/bash\n# old Xwayland wrapper (shm-only)\nexec /usr/bin/Xwayland.real "$@" -shm\n' > "$root/usr/bin/Xwayland"
    chmod 0755 "$root/usr/bin/Xwayland"
    printf 'old container.config.template\n' > "$root/usr/local/share/u2604/container.config.template"
    chmod 0644 "$root/usr/local/share/u2604/container.config.template"
    if [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
        mkdir -p "$root/usr/lib/aarch64-linux-gnu/dri" "$root/usr/local/lib"
        printf 'OLD_%s_DRV_VIDEO_MARKER\n' "$version" > "$root/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so"
        chmod 0644 "$root/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so"
        printf 'OLD_%s_RENDER_SHIM_MARKER\n' "$version" > "$root/usr/local/lib/libu2604_dri_render.so"
        chmod 0644 "$root/usr/local/lib/libu2604_dri_render.so"
    fi
    printf '#!/bin/sh\necho old-xring-card0\n' > "$root/usr/local/sbin/xring-card0.sh"
    chmod 0755 "$root/usr/local/sbin/xring-card0.sh"
    printf '#!/usr/bin/env python3\n# old volume sync\n' > "$root/usr/local/bin/u2604-volume-sync"
    chmod 0755 "$root/usr/local/bin/u2604-volume-sync"
    if [ "$version" = "v1.2.0" ]; then
        printf '#!/bin/sh\necho old-kbd-bridge\n' > "$root/usr/local/bin/u2604-kbd-bridge"
        for f in u2604-powersave-agent.sh u2604-powersave-ctl u2604-powersave-devfreq; do
            printf '#!/bin/sh\necho old-%s\n' "$f" > "$root/usr/local/bin/$f"
        done
        chmod 0755 "$root/usr/local/bin/u2604-kbd-bridge" "$root/usr/local/bin/u2604-powersave-agent.sh" "$root/usr/local/bin/u2604-powersave-ctl" "$root/usr/local/bin/u2604-powersave-devfreq"
    fi

    # Old configs / units
    printf 'DESKTOP_SESSION=gnome\nGPU_STACK=panvk\n' > "$root/etc/ubuntu2604-desktop.conf"
    if [ "$version" = "v1.1.0" ]; then
        printf '%s\n' 'TAP_TO_CLICK=1' 'TAP_DRAG=1' 'NATURAL_SCROLL=1' 'DISABLE_WHILE_TYPING=0' 'ACCEL_SPEED=0.2' 'SWIPE_SCALE_X=5.24' 'SWIPE_SCALE_Y=5.24' 'SIZE_OVERRIDE=1' 'DEBUG=0' > "$root/etc/ubuntu2604-touchpad.conf"
        printf 'old chromium wayland config\n' > "$root/etc/chromium.d/u2604-wayland"
        printf '[Login]\nHandlePowerKey=poweroff\n' > "$root/etc/systemd/logind.conf.d/99-power-key.conf"
        printf '[Unit]\nDescription=old desktop session\n' > "$root/etc/systemd/system/desktop-session.service"
        printf '[Unit]\nDescription=old xring card0\n' > "$root/etc/systemd/system/xring-card0.service"
        printf '[Unit]\nDescription=old touchpad bridge\n' > "$root/etc/systemd/system/u2604-touchpad-bridge.service"
        printf '[Unit]\nDescription=legacy u2604 mali bridge\n' > "$root/etc/systemd/system/u2604-mali-bridge.service"
        ln -s ../u2604-mali-bridge.service "$root/etc/systemd/system/multi-user.target.wants/u2604-mali-bridge.service"
        printf '[Unit]\nDescription=old volume sync\n' > "$root/home/ubuntu/.config/systemd/user/u2604-volume-sync.service"
        printf '[Unit]\nDescription=old ibus x11\n' > "$root/home/ubuntu/.config/systemd/user/u2604-ibus-x11.service"
        ln -s ../u2604-volume-sync.service "$root/home/ubuntu/.config/systemd/user/default.target.wants/u2604-volume-sync.service"
        ln -s ../u2604-ibus-x11.service "$root/home/ubuntu/.config/systemd/user/default.target.wants/u2604-ibus-x11.service"
        mkdir -p "$root/etc/systemd/system/dbus-org.freedesktop.timesync1.service.d"
        printf '# legacy userns drop-in\n' > "$root/etc/systemd/system/dbus-org.freedesktop.timesync1.service.d/99-ds-no-exec-directory-idmap.conf"
        mkdir -p "$root/etc/tmpfiles.d"
        printf '# legacy userns tmpfiles\n' > "$root/etc/tmpfiles.d/droidspaces-exec-directories.conf"
        mkdir -p "$root/opt/mali-stack/2026.11.12-v1/bin"
        printf 'legacy stack marker\n' > "$root/opt/mali-stack/2026.11.12-v1/bin/mbctl"
        ln -s 2026.11.12-v1 "$root/opt/mali-stack/current"
    else
        printf '%s\n' 'TAP_ENABLED=1' 'TAP_DRAG=1' 'NATURAL_SCROLL=1' 'DISABLE_WHILE_TYPING=0' 'ACCEL_SPEED=0.2' 'SWIPE_SCALE_X=5.24' 'SWIPE_SCALE_Y=5.24' 'SIZE_OVERRIDE=1' 'DEBUG=0' > "$root/etc/ubuntu2604-touchpad.conf"
        printf 'old chromium wayland config\n' > "$root/etc/chromium.d/u2604-wayland"
        printf '[Login]\nHandlePowerKey=poweroff\n' > "$root/etc/systemd/logind.conf.d/99-power-key.conf"
        printf '[Unit]\nDescription=old desktop session\n' > "$root/etc/systemd/system/desktop-session.service"
        printf '[Unit]\nDescription=old xring card0\n' > "$root/etc/systemd/system/xring-card0.service"
        printf '[Unit]\nDescription=old touchpad bridge\n' > "$root/etc/systemd/system/u2604-touchpad-bridge.service"
        printf '[Service]\n# old powersave\n' > "$root/etc/systemd/system/u2604-powersave-agent.service"
        printf '[Unit]\nDescription=old kbd bridge\n' > "$root/home/ubuntu/.config/systemd/user/u2604-kbd-bridge.service"
        printf '[Unit]\nDescription=old volume sync\n' > "$root/home/ubuntu/.config/systemd/user/u2604-volume-sync.service"
        printf '[Unit]\nDescription=old ibus x11\n' > "$root/home/ubuntu/.config/systemd/user/u2604-ibus-x11.service"
        printf 'Serilog config\n' > "$root/etc/pipewire/pipewire.conf.d/60-u2604-48k-lowlatency.conf"
        printf 'DEBUG=1\n' > "$root/etc/ubuntu2604-kbd.conf"
        printf '[Sleep]\nAllowSuspend=yes\n' > "$root/etc/systemd/sleep.conf.d/99-container.conf"
        if [ "$version" = "v1.2.1" ] || [ "$version" = "v1.2.2" ] || [ "$version" = "v1.2.3" ] || [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
            printf '#!/bin/sh\necho old-electron-run\n' > "$root/usr/local/bin/u2604-electron-run"
            chmod 0755 "$root/usr/local/bin/u2604-electron-run"
        fi
        if [ "$version" = "v1.2.1" ]; then
            printf 'VERSION=1.2.1\nUPGRADED_FROM=v1.2.0\nUPGRADED_AT=2026-12-19T00:00:00Z\n' > "$root/etc/u2604-release"
            chmod 0644 "$root/etc/u2604-release"
        fi
        if [ "$version" = "v1.2.2" ] || [ "$version" = "v1.2.3" ] || [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
            mkdir -p "$root/usr/local/lib/systemd/system-generators"
            cp -a -- "$P_ROOT/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard" \
                "$root/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard"
            chmod 0755 "$root/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard"
            if [ "$version" = "v1.2.2" ]; then
                printf 'VERSION=1.2.2\nUPGRADED_FROM=v1.2.1\nUPGRADED_AT=2026-12-24T00:00:00Z\n' > "$root/etc/u2604-release"
            elif [ "$version" = "v1.2.3" ]; then
                printf 'VERSION=1.2.3\nUPGRADED_FROM=v1.2.2\nUPGRADED_AT=2026-12-24T15:00:00Z\n' > "$root/etc/u2604-release"
            elif [ "$version" = "v1.2.4" ]; then
                printf 'VERSION=1.2.4\nUPGRADED_FROM=v1.2.3\nUPGRADED_AT=2026-12-25T00:00:00Z\n' > "$root/etc/u2604-release"
            elif [ "$version" = "v1.2.5" ]; then
                printf 'VERSION=1.2.5\nUPGRADED_FROM=v1.2.4\nUPGRADED_AT=2026-12-25T12:00:00Z\n' > "$root/etc/u2604-release"
            elif [ "$version" = "v1.2.6" ]; then
                printf 'VERSION=1.2.6\nUPGRADED_FROM=v1.2.5\nUPGRADED_AT=2026-12-27T00:00:00Z\n' > "$root/etc/u2604-release"
            elif [ "$version" = "v1.2.7" ]; then
                printf 'VERSION=1.2.7\nUPGRADED_FROM=v1.2.6\nUPGRADED_AT=2026-12-29T00:00:00Z\n' > "$root/etc/u2604-release"
            else
                printf 'VERSION=1.2.8\nUPGRADED_FROM=v1.2.7\nUPGRADED_AT=2026-12-31T00:00:00Z\n' > "$root/etc/u2604-release"
            fi
            chmod 0644 "$root/etc/u2604-release"
        fi
        if [ "$version" = "v1.2.1" ] || [ "$version" = "v1.2.2" ] || [ "$version" = "v1.2.3" ] || [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
            mkdir -p "$root/etc/systemd/user/org.gnome.Shell@ubuntu.service.d"
            cat > "$root/etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf" <<'EOF'
[Service]
Environment=MALLOC_ARENA_MAX=2
Environment=MALLOC_TRIM_THRESHOLD_=131072
Environment=MALLOC_MMAP_THRESHOLD_=131072
Environment=MESA_SHADER_CACHE_MAX_SIZE=256M
Environment=ANLAND_IDLE_KEEPALIVE_MS=3200
EOF
            chmod 0644 "$root/etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf"
        fi
        if [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
            printf '[Unit]\nStartLimitIntervalSec=60\nStartLimitBurst=5\n\n[Service]\nRestart=always\nRestartSec=3\n' \
                > "$root/etc/systemd/system/desktop-session.service.d/30-self-heal.conf"
            chmod 0644 "$root/etc/systemd/system/desktop-session.service.d/30-self-heal.conf"
        fi
    fi
}

MUTTER_REL="usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0"
CLUTTER_REL="usr/lib/aarch64-linux-gnu/mutter-18/libmutter-clutter-18.so.0.0.0"
EXPECTED_DRV_SHA="100ec5eda7ee0a94a8e6538e065f4f55341a6a2261ed8889b1cce925b8234026"
EXPECTED_SHIM_SHA="cd23da3987700aa12472b61b238668287255b240c1be87a3aa9e70222f7a8a3f"

run_upgrader() {
    local out=$1
    shift
    local rc=0
    bash "$UPGRADER" "$@" >"$out" 2>&1 || rc=$?
    return "$rc"
}

verify_full_apply() {
    local root=$1 version=$2
    local pre_dir=$3
    local manifest="$P_MANIFEST"
    local payload_only="$root/var/backups/u2604-upgrade-pre-v129"
    local rel typ src dst

    # Stacks exact (panvk carries the required /opt/u2604-panvk/backup/ dir)
    local name
    check "panvk stack matches v1.2.9 payload (excluding backup/)" \
        diff -r --no-dereference --exclude=backup "$P_ROOT/opt/u2604-panvk" "$root/opt/u2604-panvk"
    for name in u2604-panfrost-exp u2604-xwayland-kbase u2604-box64-exp; do
        check_tree_equal "/opt/$name exact v1.2.9 payload" "$P_ROOT/opt/$name" "$root/opt/$name"
    done
    check "panvk old lib backed up under /opt/u2604-panvk/backup/lib-pre-v129" \
        diff -r --no-dereference -- "$pre_dir/opt/u2604-panvk/lib" "$root/opt/u2604-panvk/backup/lib-pre-v129"
    check "panvk libXxf86vm.so symlink preserved" \
        test "$(readlink -- "$root/opt/u2604-panvk/lib/libXxf86vm.so")" = "$(readlink -- "$pre_dir/opt/u2604-panvk/lib/libXxf86vm.so")"
    check "panvk libxcb-glx.so symlink preserved" \
        test "$(readlink -- "$root/opt/u2604-panvk/lib/libxcb-glx.so")" = "$(readlink -- "$pre_dir/opt/u2604-panvk/lib/libxcb-glx.so")"
    check "panvk old lib marker removed from new lib/" \
        test ! -e "$root/opt/u2604-panvk/lib/old-lib-marker.txt"

    # Every non-stack, non-mutter manifest entry installed
    local bad=0
    while IFS=$'\t' read -r typ _ rel; do
        [ -n "$typ" ] || continue
        case "$rel" in
            opt/u2604-panvk/*|opt/u2604-panfrost-exp/*|opt/u2604-xwayland-kbase/*|opt/u2604-box64-exp/*) continue ;;
            "$MUTTER_REL"|"$CLUTTER_REL") continue ;;
            etc/ubuntu2604-desktop.conf) continue ;;
        esac
        src="$P_ROOT/$rel"
        dst="$root/$rel"
        if [ "$typ" = l ]; then
            if [ ! -L "$dst" ] || [ "$(readlink -- "$dst")" != "$(readlink -- "$src")" ]; then
                fail "symlink not installed: $rel"
                bad=$((bad + 1))
            fi
        else
            if [ ! -f "$dst" ] || [ "$(sha_of "$src")" != "$(sha_of "$dst")" ]; then
                fail "file not installed identically: $rel"
                bad=$((bad + 1))
            fi
        fi
    done < "$manifest"
    if [ "$bad" -eq 0 ]; then
        pass "all payload files/symlinks installed identically"
    fi

    # T59 libmutter + clutter guarded upgrades; backups live under
    # /opt/u2604-panvk/backup/ and never as sibling .bak files.
    check "libmutter matches v1.2.9 payload bytes" cmp -s "$P_ROOT/$MUTTER_REL" "$root/$MUTTER_REL"
    check "clutter matches v1.2.9 payload bytes" cmp -s "$P_ROOT/$CLUTTER_REL" "$root/$CLUTTER_REL"
    check "no sibling .bak-pre-v129 for libmutter" test ! -e "$root/$MUTTER_REL.bak-pre-v129"
    check "no sibling .bak-pre-v129 for clutter" test ! -e "$root/$CLUTTER_REL.bak-pre-v129"
    local stray
    stray=$(find "$root/usr/lib/aarch64-linux-gnu" -name '*.bak*' -print 2>/dev/null || true)
    check "no stray .bak .so under /usr/lib/aarch64-linux-gnu" test -z "$stray"
    check "libmutter backup under /opt/u2604-panvk/backup" \
        cmp -s "$pre_dir/$MUTTER_REL" "$root/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-v129"
    check "clutter backup under /opt/u2604-panvk/backup" \
        cmp -s "$pre_dir/$CLUTTER_REL" "$root/opt/u2604-panvk/backup/libmutter-clutter-18.so.0.0.0.pre-v129"
    if [ "$version" = "v1.2.5" ]; then
        check "legacy v125 stray .bak moved under /opt/u2604-panvk/backup/legacy" \
            cmp -s "$pre_dir/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.bak-pre-v125" \
                "$root/opt/u2604-panvk/backup/legacy/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.bak-pre-v125"
    fi

    # desktop-session 30-self-heal.conf drop-in
    local sh_rel="etc/systemd/system/desktop-session.service.d/30-self-heal.conf"
    check "30-self-heal.conf installed identically" cmp -s "$P_ROOT/$sh_rel" "$root/$sh_rel"
    check "30-self-heal.conf mode 0644" test "$(stat -c '%a' "$root/$sh_rel")" = "644"
    check_contains "30-self-heal.conf has Restart=always" "$root/$sh_rel" "Restart=always"
    check_contains "30-self-heal.conf has StartLimitBurst=5" "$root/$sh_rel" "StartLimitBurst=5"

    # v1.2.6 T57 touchpad bridge priority
    local tp_svc="etc/systemd/system/u2604-touchpad-bridge.service"
    check "u2604-touchpad-bridge.service installed identically" cmp -s "$P_ROOT/$tp_svc" "$root/$tp_svc"
    check_contains "u2604-touchpad-bridge.service has Nice=-10" "$root/$tp_svc" "Nice=-10"

    # v1.2.6 T60 GNOME Shell perf-trim drop-in refresh for pre-existing installs
    if [ "$version" = "v1.2.1" ] || [ "$version" = "v1.2.2" ] || [ "$version" = "v1.2.3" ] || [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
        local gs_rel="etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf"
        check_contains "T60 drop-in MALLOC_TRIM_THRESHOLD_=1048576" "$root/$gs_rel" "Environment=MALLOC_TRIM_THRESHOLD_=1048576"
        check_contains "T60 drop-in MESA_SHADER_CACHE_MAX_SIZE=2G" "$root/$gs_rel" "Environment=MESA_SHADER_CACHE_MAX_SIZE=2G"
        check_not_contains "T60 drop-in removed 131072 threshold" "$root/$gs_rel" "131072"
        check_not_contains "T60 drop-in removed MALLOC_ARENA_MAX" "$root/$gs_rel" "MALLOC_ARENA_MAX"
        check_not_contains "T60 drop-in removed MALLOC_MMAP_THRESHOLD_" "$root/$gs_rel" "MALLOC_MMAP_THRESHOLD_"
        check_contains "T60 drop-in kept ANLAND_IDLE_KEEPALIVE_MS=3200" "$root/$gs_rel" "Environment=ANLAND_IDLE_KEEPALIVE_MS=3200"
        check "T60 drop-in mode 0644" test "$(stat -c '%a' "$root/$gs_rel")" = "644"
    fi

    # v1.2.9 safe desktop conf migration (default mock: gnome + panvk)
    check_contains "v1.2.9 desktop conf migrated to GPU_STACK=panfrost" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panfrost"
    check_contains "v1.2.9 desktop conf preserved DESKTOP_SESSION=gnome" \
        "$root/etc/ubuntu2604-desktop.conf" "DESKTOP_SESSION=gnome"
    check "v1.2.9 desktop conf prior file backed up" \
        cmp -s "$pre_dir/etc/ubuntu2604-desktop.conf" "$payload_only/pre/etc/ubuntu2604-desktop.conf"
    check_contains "v1.2.9 desktop conf backup retains GPU_STACK=panvk" \
        "$payload_only/pre/etc/ubuntu2604-desktop.conf" "GPU_STACK=panvk"

    # v1.2.6 T74 Phase 2 VA-API payload
    local vaapi_drv="usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so"
    local vaapi_shim="usr/local/lib/libu2604_dri_render.so"
    local vaapi_env="etc/profile.d/u2604-vaapi.sh"
    check "T74 VA-API driver installed identically" cmp -s "$P_ROOT/$vaapi_drv" "$root/$vaapi_drv"
    check "T74 VA-API driver readable 0644" test "$(stat -c '%a' "$root/$vaapi_drv")" = "644"
    check "T74 render shim installed identically" cmp -s "$P_ROOT/$vaapi_shim" "$root/$vaapi_shim"
    check "T74 render shim readable 0644" test "$(stat -c '%a' "$root/$vaapi_shim")" = "644"
    check "T74 profile.d u2604-vaapi.sh installed identically" cmp -s "$P_ROOT/$vaapi_env" "$root/$vaapi_env"
    check "T74 profile.d u2604-vaapi.sh mode 0644" test "$(stat -c '%a' "$root/$vaapi_env")" = "644"
    check_contains "u2604-vaapi.sh exports LIBVA_DRIVER_NAME=u2604" "$root/$vaapi_env" "LIBVA_DRIVER_NAME=u2604"

    # v1.2.9 Native Panfrost GL 4.6 default routing, VA-API encode + OBS wrappers
    local obs_rel="usr/local/bin/u2604-obs"
    local obs_entry="usr/local/bin/obs"
    local xwl_rel="usr/bin/Xwayland"
    local shim_lib_rel="usr/lib/aarch64-linux-gnu/libu2604_dri_render.so"
    check "v1.2.9 payload u2604_drv_video.so matches expected SHA-256" \
        test "$(sha_of "$P_ROOT/$vaapi_drv")" = "$EXPECTED_DRV_SHA"
    check "v1.2.9 payload usr/lib render shim matches expected SHA-256" \
        test "$(sha_of "$P_ROOT/$shim_lib_rel")" = "$EXPECTED_SHIM_SHA"
    check "v1.2.9 payload usr/local/lib render shim matches expected SHA-256" \
        test "$(sha_of "$P_ROOT/$vaapi_shim")" = "$EXPECTED_SHIM_SHA"
    check "v1.2.9 u2604_drv_video.so installed with new hash" \
        test "$(sha_of "$root/$vaapi_drv")" = "$EXPECTED_DRV_SHA"
    check "v1.2.9 u2604_drv_video.so mode 0644" test "$(stat -c '%a' "$root/$vaapi_drv")" = "644"
    check "v1.2.9 render shim installed at /usr/lib aarch64-linux-gnu" \
        cmp -s "$P_ROOT/$shim_lib_rel" "$root/$shim_lib_rel"
    check "v1.2.9 /usr/lib render shim mode 0644" test "$(stat -c '%a' "$root/$shim_lib_rel")" = "644"
    check "v1.2.9 render shim at /usr/local/lib updated hash" \
        test "$(sha_of "$root/$vaapi_shim")" = "$EXPECTED_SHIM_SHA"
    check "v1.2.9 u2604-obs installed identically" cmp -s "$P_ROOT/$obs_rel" "$root/$obs_rel"
    check "v1.2.9 u2604-obs mode 0755" test "$(stat -c '%a' "$root/$obs_rel")" = "755"
    check_contains "u2604-obs injects render shim" "$root/$obs_rel" "U2604_DRI_RENDER_SHIM=1"
    check_contains "u2604-obs sets LIBVA_DRIVER_NAME=u2604" "$root/$obs_rel" "export LIBVA_DRIVER_NAME=u2604"
    check "v1.2.9 obs entry point installed identically" cmp -s "$P_ROOT/$obs_entry" "$root/$obs_entry"
    check "v1.2.9 obs entry point mode 0755" test "$(stat -c '%a' "$root/$obs_entry")" = "755"
    check_contains "obs entry point delegates to u2604-obs" "$root/$obs_entry" 'exec "${U2604_OBS_WRAPPER:-/usr/local/bin/u2604-obs}" "$@"'
    check "v1.2.9 /usr/bin/Xwayland installed identically" cmp -s "$P_ROOT/$xwl_rel" "$root/$xwl_rel"
    check "v1.2.9 /usr/bin/Xwayland mode 0755" test "$(stat -c '%a' "$root/$xwl_rel")" = "755"
    check_contains "Xwayland wrapper handles panfrost stack" "$root/$xwl_rel" "panfrost)"
    check_contains "Xwayland wrapper handles panvk stack" "$root/$xwl_rel" "panvk)"
    check "v1.2.9 ubuntu2604-desktop-session matches payload" \
        cmp -s "$P_ROOT/usr/local/bin/ubuntu2604-desktop-session" "$root/usr/local/bin/ubuntu2604-desktop-session"
    check_contains "session prefers unified Native Panfrost prefix" \
        "$root/usr/local/bin/ubuntu2604-desktop-session" 'PANFROST_PREFIX="/opt/u2604-panvk"'
    check "v1.2.9 u2604-gpu-stack matches payload" \
        cmp -s "$P_ROOT/usr/local/bin/u2604-gpu-stack" "$root/usr/local/bin/u2604-gpu-stack"
    check "v1.2.9 panfrost-run matches payload" \
        cmp -s "$P_ROOT/usr/local/bin/panfrost-run" "$root/usr/local/bin/panfrost-run"
    check "v1.2.9 panvk-run matches payload" \
        cmp -s "$P_ROOT/usr/local/bin/panvk-run" "$root/usr/local/bin/panvk-run"
    check "v1.2.9 wine-mali matches payload" cmp -s "$P_ROOT/usr/local/bin/wine-mali" "$root/usr/local/bin/wine-mali"
    check "v1.2.9 wine64-box matches payload" cmp -s "$P_ROOT/usr/local/bin/wine64-box" "$root/usr/local/bin/wine64-box"
    check "v1.2.9 wine-u2604 matches payload" cmp -s "$P_ROOT/usr/local/bin/wine-u2604" "$root/usr/local/bin/wine-u2604"
    check "v1.2.9 steam-panvk matches payload" cmp -s "$P_ROOT/usr/local/bin/steam-panvk" "$root/usr/local/bin/steam-panvk"
    check "v1.2.9 u2604-install-steam matches payload" \
        cmp -s "$P_ROOT/usr/local/bin/u2604-install-steam" "$root/usr/local/bin/u2604-install-steam"
    check "v1.2.9 u2604-gpu-diag matches payload" \
        cmp -s "$P_ROOT/usr/local/bin/u2604-gpu-diag" "$root/usr/local/bin/u2604-gpu-diag"
    check_contains "v1.2.9 container.config.template has numeric memory_limit" \
        "$root/usr/local/share/u2604/container.config.template" "memory_limit=8589934592"
    if [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
        check "v1.2.9 old VA-API driver backed up" \
            cmp -s "$pre_dir/$vaapi_drv" "$payload_only/pre/$vaapi_drv"
        check "v1.2.9 old render shim backed up" \
            cmp -s "$pre_dir/$vaapi_shim" "$payload_only/pre/$vaapi_shim"
    fi

    # v1.2.6 Electron wrapper/autowrap + APT hook + systemd.path units
    local er_rel="usr/local/bin/u2604-electron-run"
    local ew_rel="usr/local/bin/u2604-electron-autowrap"
    local apt_rel="etc/apt/apt.conf.d/99-u2604-electron-autowrap"
    local sys_path="etc/systemd/system/u2604-electron-autowrap.path"
    local user_path="home/ubuntu/.config/systemd/user/u2604-electron-autowrap.path"
    check "u2604-electron-run updated from v1.2.9 payload" cmp -s "$P_ROOT/$er_rel" "$root/$er_rel"
    check "u2604-electron-run mode 0755" test "$(stat -c '%a' "$root/$er_rel")" = "755"
    check "u2604-electron-autowrap installed identically" cmp -s "$P_ROOT/$ew_rel" "$root/$ew_rel"
    check "u2604-electron-autowrap mode 0755" test "$(stat -c '%a' "$root/$ew_rel")" = "755"
    check "APT autowrap hook installed identically" cmp -s "$P_ROOT/$apt_rel" "$root/$apt_rel"
    check "system u2604-electron-autowrap.path installed" cmp -s "$P_ROOT/$sys_path" "$root/$sys_path"
    check "user u2604-electron-autowrap.path installed" cmp -s "$P_ROOT/$user_path" "$root/$user_path"
    check "system autowrap path enabled symlink" \
        test -L "$root/etc/systemd/system/multi-user.target.wants/u2604-electron-autowrap.path"
    check "user autowrap path enabled symlink" \
        test -L "$root/home/ubuntu/.config/systemd/user/default.target.wants/u2604-electron-autowrap.path"

    # Stamp
    check_contains "stamp VERSION=1.2.9" "$root/etc/u2604-release" "VERSION=1.2.9"
    check_contains "stamp UPGRADED_FROM=$version" "$root/etc/u2604-release" "UPGRADED_FROM=$version"
    check_contains "stamp has timestamp" "$root/etc/u2604-release" "UPGRADED_AT="

    # Backups
    check "backup state=applied" grep -q '^STATE=applied$' "$payload_only/state"
    check "backup manifest exists" test -s "$payload_only/manifest.tsv"
    if [ "$version" = "v1.1.0" ]; then
        check "legacy /opt/mali-stack moved to backup" test -d "$payload_only/legacy/opt/mali-stack"
        check "legacy /opt/mali-stack removed from live" test ! -e "$root/opt/mali-stack"
        check "legacy u2604-mali-bridge.service moved to backup" test -f "$payload_only/legacy/etc/systemd/system/u2604-mali-bridge.service"
        check "legacy u2604-mali-bridge.service removed from live" test ! -e "$root/etc/systemd/system/u2604-mali-bridge.service"
        check "legacy mali-bridge wants symlink removed" test ! -L "$root/etc/systemd/system/multi-user.target.wants/u2604-mali-bridge.service"
        check "legacy userns drop-in preserved when probe unavailable" test -f "$root/etc/systemd/system/dbus-org.freedesktop.timesync1.service.d/99-ds-no-exec-directory-idmap.conf"
        check "legacy userns tmpfiles preserved when probe unavailable" test -f "$root/etc/tmpfiles.d/droidspaces-exec-directories.conf"
    fi

    # User extensions
    for uuid in "clock-left@u2604" "snappy-swipe@u2604"; do
        check "old user extension $uuid removed from user dir" test ! -e "$root/home/ubuntu/.local/share/gnome-shell/extensions/$uuid"
        check "old user extension $uuid backed up as .bak-pre-v129" test -d "$payload_only/user-extensions/${uuid}.bak-pre-v129"
        check "old user extension $uuid backup content intact" cmp -s "$pre_dir/home/ubuntu/.local/share/gnome-shell/extensions/$uuid/extension.js" "$payload_only/user-extensions/${uuid}.bak-pre-v129/extension.js"
        check "system extension $uuid installed with latest extension.js" cmp -s "$P_ROOT/usr/share/gnome-shell/extensions/$uuid/extension.js" "$root/usr/share/gnome-shell/extensions/$uuid/extension.js"
    done
    check "system extension capslock-led@u2604 installed" cmp -s "$P_ROOT/usr/share/gnome-shell/extensions/capslock-led@u2604/extension.js" "$root/usr/share/gnome-shell/extensions/capslock-led@u2604/extension.js"
    check "ftun netns systemd generator installed" cmp -s "$P_ROOT/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard" "$root/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard"
    check "ftun netns systemd generator mode 0755" test "$(stat -c '%a' "$root/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard")" = "755"
    check "snappy swipe gschema compiled in system extension" test -s "$root/usr/share/gnome-shell/extensions/snappy-swipe@u2604/schemas/gschemas.compiled"
    check "unrelated user extension x5gvdxgw preserved" cmp -s "$pre_dir/home/ubuntu/.local/share/gnome-shell/extensions/dsh-focus@local/extension.js" "$root/home/ubuntu/.local/share/gnome-shell/extensions/dsh-focus@local/extension.js"
    check "unrelated user extension user-custom preserved" cmp -s "$pre_dir/home/ubuntu/.local/share/gnome-shell/extensions/user-custom@example/extension.js" "$root/home/ubuntu/.local/share/gnome-shell/extensions/user-custom@example/extension.js"
    check "bookmarks user file byte-identical" cmp -s "$pre_dir/home/ubuntu/.config/gtk-3.0/bookmarks" "$root/home/ubuntu/.config/gtk-3.0/bookmarks"

    # Ironclad sentinels
    local f
    for f in \
        home/ubuntu/Documents/important.txt \
        home/ubuntu/.ssh/id_ed25519 \
        home/ubuntu/.config/unrelated.conf \
        etc/shadow \
        etc/passwd \
        etc/group \
        etc/hostname \
        etc/machine-id; do
        if cmp -s "$pre_dir/$f" "$root/$f"; then
            pass "sentinel byte-identical: /$f"
        else
            fail "sentinel changed: /$f"
        fi
    done
    check "shadow mode preserved" test "$(stat -c '%a' "$root/etc/shadow")" = "640"
}

test_version() {
    local version=$1
    local root="$TMP_ROOT/mock-$version"
    local ref="$TMP_ROOT/ref-$version"
    local pre="$TMP_ROOT/pre-$version"
    local snap_before="$TMP_ROOT/snap-before-$version"
    local snap_after="$TMP_ROOT/snap-after-$version"
    local out="$TMP_ROOT/out.txt"
    local out2="$TMP_ROOT/out2.txt"

    case_begin "$version mock rootfs"
    make_mock "$root" "$version"
    cp -a -- "$root" "$ref"
    snapshot_tree "$root" "$pre" "" 0
    snapshot_tree "$root" "$snap_before" "" 1

    # --status
    check "status exits 0" run_upgrader "$out" --status --root "$root"
    check_contains "status detects $version" "$out" "Detected       : $version"
    check_contains "status reports target v1.2.9" "$out" "Target         : v1.2.9"

    # --dry-run
    check "dry-run exits 0" run_upgrader "$out" --dry-run --root "$root"
    check_contains "dry-run prints PLAN lines" "$out" "PLAN"
    check_contains "dry-run mentions libmutter guard or already match" "$out" "libmutter-18.so.0.0.0"
    check_contains "dry-run mentions PanVK main@cf5d55b6f4 + 6-patch Mesa libs" "$out" "PanVK main@cf5d55b6f4 + 6-patch Mesa libs"
    check_contains "dry-run mentions T59 clutter lib" "$out" "libmutter-clutter-18.so.0.0.0"
    check_contains "dry-run mentions T74 VA-API" "$out" "T74 Phase 2 VA-API"
    check_contains "dry-run mentions electron-autowrap" "$out" "u2604-electron-autowrap"
    check_contains "dry-run mentions v1.2.9 Native Panfrost GL 4.6 default" "$out" "Native Panfrost GL 4.6 default desktop"
    check_contains "dry-run mentions v1.2.9 OBS wrappers" "$out" "OBS VA-API wrappers /usr/local/bin/u2604-obs + /usr/local/bin/obs"
    check_contains "dry-run mentions v1.2.9 VA-API encode driver" "$out" "updated T86 Part 4 VA-API encode driver"
    check_contains "dry-run mentions v1.2.9 desktop conf migration" "$out" "migrate /etc/ubuntu2604-desktop.conf GPU_STACK=panvk -> panfrost"
    check_contains "dry-run offline perf-trim skipped" "$out" "offline root"
    run_upgrader "$out2" --dry-run --root "$root" --skip-perf-trim --skip-ux-polish
    check_contains "dry-run --skip-ux-polish honored" "$out2" "skip u2604-tablet-ux-polish.sh"
    check_contains "dry-run --skip-perf-trim honored" "$out2" "skip u2604-perf-trim.sh"
    snapshot_tree "$root" "$snap_after" "" 1
    check "status + dry-run caused 0 rootfs mutations" cmp -s "$snap_before" "$snap_after"
    check "dry-run did not create backup dir" test ! -e "$root/var/backups/u2604-upgrade-pre-v129"

    # --apply
    check "apply exits 0" run_upgrader "$out" --apply --root "$root"
    verify_full_apply "$root" "$version" "$ref"

    # --status after upgrade
    check "status after apply exits 0" run_upgrader "$out" --status --root "$root"
    check_contains "status detects v1.2.9 after apply" "$out" "Detected       : v1.2.9"
    check_contains "status reports backup applied" "$out" "state=applied"

    # idempotent second apply -> backup not clobbered
    local backup="$root/var/backups/u2604-upgrade-pre-v129"
    local backup_snap1="$TMP_ROOT/backup-snap1-$version"
    local backup_snap2="$TMP_ROOT/backup-snap2-$version"
    snapshot_tree "$backup" "$backup_snap1" "" 0
    check "second apply exits 0" run_upgrader "$out" --apply --root "$root"
    check_contains "second apply reports already upgraded" "$out" "already upgraded to v1.2.9"
    snapshot_tree "$backup" "$backup_snap2" "" 0
    check "second apply preserved backup untouched" cmp -s "$backup_snap1" "$backup_snap2"
    check "second apply preserved sentinel shadow" cmp -s "$ref/etc/shadow" "$root/etc/shadow"

    # --rollback
    check "rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    check_contains "rollback complete message" "$out" "rollback complete"
    local post_rb="$TMP_ROOT/snap-after-rollback-$version"
    snapshot_tree "$root" "$post_rb" "var/backups" 0
    check "rollback restores exact pre-upgrade tree (excluding backup)" cmp -s "$pre" "$post_rb"
    if [ "$version" = "v1.2.1" ]; then
        check "rollback restored v1.2.1 release stamp" grep -q '^VERSION=1.2.1$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.2" ]; then
        check "rollback restored v1.2.2 release stamp" grep -q '^VERSION=1.2.2$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.3" ]; then
        check "rollback restored v1.2.3 release stamp" grep -q '^VERSION=1.2.3$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.4" ]; then
        check "rollback restored v1.2.4 release stamp" grep -q '^VERSION=1.2.4$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.5" ]; then
        check "rollback restored v1.2.5 release stamp" grep -q '^VERSION=1.2.5$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.6" ]; then
        check "rollback restored v1.2.6 release stamp" grep -q '^VERSION=1.2.6$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.7" ]; then
        check "rollback restored v1.2.7 release stamp" grep -q '^VERSION=1.2.7$' "$root/etc/u2604-release"
    elif [ "$version" = "v1.2.8" ]; then
        check "rollback restored v1.2.8 release stamp" grep -q '^VERSION=1.2.8$' "$root/etc/u2604-release"
    else
        check "rollback removed release stamp" test ! -e "$root/etc/u2604-release"
    fi
    if [ "$version" = "v1.2.2" ] || [ "$version" = "v1.2.3" ] || [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
        check "rollback kept pre-existing ftun netns systemd generator" test -x "$root/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard"
    else
        check "rollback removed ftun netns systemd generator" test ! -e "$root/usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard"
    fi
    if [ "$version" = "v1.2.4" ] || [ "$version" = "v1.2.5" ] || [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
        check "rollback kept pre-existing 30-self-heal.conf" test -f "$root/etc/systemd/system/desktop-session.service.d/30-self-heal.conf"
    else
        check "rollback removed newly added 30-self-heal.conf" test ! -e "$root/etc/systemd/system/desktop-session.service.d/30-self-heal.conf"
    fi
    check "rollback restored shadow bytes" cmp -s "$ref/etc/shadow" "$root/etc/shadow"
    check "rollback restored user extensions" cmp -s "$ref/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/extension.js" "$root/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604/extension.js"
    check "rollback backup state=rolled_back" grep -q '^STATE=rolled_back$' "$backup/state"
    check "rollback restored libmutter original" cmp -s "$ref/$MUTTER_REL" "$root/$MUTTER_REL"
    check "rollback restored clutter original" cmp -s "$ref/$CLUTTER_REL" "$root/$CLUTTER_REL"
    check "rollback restored old panvk lib marker" test -f "$root/opt/u2604-panvk/lib/old-lib-marker.txt"
    check "rollback removed /opt/u2604-panvk/backup dir" test ! -e "$root/opt/u2604-panvk/backup"
    check_contains "rollback restored prior GPU_STACK=panvk" "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panvk"
    check_contains "rollback restored DESKTOP_SESSION=gnome" "$root/etc/ubuntu2604-desktop.conf" "DESKTOP_SESSION=gnome"
    check "rollback removed u2604-obs" test ! -e "$root/usr/local/bin/u2604-obs"
    check "rollback removed obs entry point" test ! -e "$root/usr/local/bin/obs"
    check "rollback removed new /usr/lib render shim" \
        test ! -e "$root/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so"
    check_contains "rollback restored old /usr/bin/Xwayland" "$root/usr/bin/Xwayland" "old Xwayland wrapper (shm-only)"
    check_contains "rollback restored old u2604-gpu-diag" "$root/usr/local/bin/u2604-gpu-diag" "old-u2604-gpu-diag"
    if [ "$version" = "v1.2.6" ] || [ "$version" = "v1.2.7" ] || [ "$version" = "v1.2.8" ]; then
        check "rollback restored old VA-API driver marker" \
            grep -q "OLD_${version}_DRV_VIDEO_MARKER" "$root/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so"
        check "rollback restored old render shim marker" \
            grep -q "OLD_${version}_RENDER_SHIM_MARKER" "$root/usr/local/lib/libu2604_dri_render.so"
    fi
    if [ "$version" = "v1.2.5" ]; then
        check "rollback restored legacy v125 stray .bak" \
            test -f "$root/usr/lib/aarch64-linux-gnu/libmutter-18.so.0.0.0.bak-pre-v125"
    fi
    if [ "$version" = "v1.1.0" ]; then
        check "rollback restored legacy mali-stack" test -d "$root/opt/mali-stack/2026.11.12-v1"
        check "rollback restored legacy mali-bridge unit" test -f "$root/etc/systemd/system/u2604-mali-bridge.service"
    fi

    # repeated rollback safe
    check "repeated rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    check_contains "repeated rollback reports already rolled back" "$out" "already rolled back"
}

test_guard_and_userns() {
    local root="$TMP_ROOT/mock-guard"
    local pre="$TMP_ROOT/pre-guard"
    local out="$TMP_ROOT/out-guard.txt"
    case_begin "libmutter guard skip + USER_NS probe cleanup"

    make_mock "$root" "v1.1.0"
    # Break mutter version guard (51.0) and force positive userns probe for offline test
    sed -i 's/^Version: 50\.1-0ubuntu2\.5$/Version: 51.0-0ubuntu1/' "$root/var/lib/dpkg/status"
    snapshot_tree "$root" "$pre" "" 0
    local old_mutter_sha
    old_mutter_sha=$(sha_of "$root/$MUTTER_REL")
    local old_clutter_sha
    old_clutter_sha=$(sha_of "$root/$CLUTTER_REL")

    local guard_rc=0
    env U2604_UPGRADE_USERNS_PROBE=ok bash "$UPGRADER" --apply --root "$root" >"$out" 2>&1 || guard_rc=$?
    check_eq "apply with 51.x mutter + probe override exits 0" "0" "$guard_rc"
    check_contains "guard warning printed for mutter 51.x" "$out" "skipping guarded"
    check "libmutter target untouched when guard fails" test "$old_mutter_sha" = "$(sha_of "$root/$MUTTER_REL")"
    check "clutter target untouched when guard fails" test "$old_clutter_sha" = "$(sha_of "$root/$CLUTTER_REL")"
    check "no .bak-pre-v129 created when guard fails" test ! -e "$root/$MUTTER_REL.bak-pre-v129"
    check "no libmutter backup created when guard fails" test ! -e "$root/opt/u2604-panvk/backup/libmutter-18.so.0.0.0.pre-v129"
    check "userns drop-in removed when probe OK" test ! -e "$root/etc/systemd/system/dbus-org.freedesktop.timesync1.service.d/99-ds-no-exec-directory-idmap.conf"
    check "userns drop-in backed up" test -f "$root/var/backups/u2604-upgrade-pre-v129/legacy/etc/systemd/system/dbus-org.freedesktop.timesync1.service.d/99-ds-no-exec-directory-idmap.conf"
    check "userns tmpfiles removed when probe OK" test ! -e "$root/etc/tmpfiles.d/droidspaces-exec-directories.conf"
    check_contains "stamp still v1.2.9 despite guarded libmutter skip" "$root/etc/u2604-release" "VERSION=1.2.9"

    check "rollback after guard/probe test exits 0" bash "$UPGRADER" --rollback --root "$root" >"$out" 2>&1
    local post="$TMP_ROOT/post-guard"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "rollback restores pre-state incl. userns drop-ins" cmp -s "$pre" "$post"
}

test_self_heal_replace_and_rollback() {
    local root="$TMP_ROOT/mock-selfheal"
    local pre="$TMP_ROOT/pre-selfheal"
    local out="$TMP_ROOT/out-selfheal.txt"
    local sh_rel="etc/systemd/system/desktop-session.service.d/30-self-heal.conf"
    case_begin "30-self-heal.conf replace + idempotency + rollback + v1.2.3 mutter guard"

    make_mock "$root" "v1.2.3"
    mkdir -p "$root/etc/systemd/system/desktop-session.service.d"
    printf '[Service]\nRestart=on-failure\nRestartSec=10\n' > "$root/$sh_rel"
    chmod 0640 "$root/$sh_rel"
    snapshot_tree "$root" "$pre" "" 0

    check "dry-run plans 30-self-heal.conf" bash -c "bash '$UPGRADER' --dry-run --root '$root' | grep -Fq '30-self-heal.conf'"
    check "apply exits 0" run_upgrader "$out" --apply --root "$root"
    check "30-self-heal.conf updated to v1.2.9 payload" cmp -s "$P_ROOT/$sh_rel" "$root/$sh_rel"
    check "30-self-heal.conf mode normalized to 0644" test "$(stat -c '%a' "$root/$sh_rel")" = "644"
    check "pre-existing 30-self-heal.conf backed up" test -f "$root/var/backups/u2604-upgrade-pre-v129/pre/$sh_rel"
    check_contains "backup retains old Restart=on-failure" "$root/var/backups/u2604-upgrade-pre-v129/pre/$sh_rel" "Restart=on-failure"

    local b1="$TMP_ROOT/sh-b1" b2="$TMP_ROOT/sh-b2"
    snapshot_tree "$root/var/backups/u2604-upgrade-pre-v129" "$b1" "" 0
    check "second apply idempotent" run_upgrader "$out" --apply --root "$root"
    snapshot_tree "$root/var/backups/u2604-upgrade-pre-v129" "$b2" "" 0
    check "second apply keeps backup intact" cmp -s "$b1" "$b2"

    check "rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    local post="$TMP_ROOT/post-selfheal"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "rollback restores original 30-self-heal.conf + mode + libmutter" cmp -s "$pre" "$post"
}

test_t60_perf_trim_dropin_update_and_rollback() {
    local root="$TMP_ROOT/mock-t60"
    local pre="$TMP_ROOT/pre-t60"
    local out="$TMP_ROOT/out-t60.txt"
    local gs_sys="etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf"
    local gs_usr="home/ubuntu/.config/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf"
    case_begin "T60 99-perf-trim.conf update (system + user drop-ins) + rollback"

    make_mock "$root" "v1.2.4"
    mkdir -p "$root/home/ubuntu/.config/systemd/user/org.gnome.Shell@ubuntu.service.d"
    cat > "$root/$gs_usr" <<'EOF'
[Service]
Environment=MALLOC_ARENA_MAX=2
Environment=MALLOC_TRIM_THRESHOLD_=131072
Environment=MALLOC_MMAP_THRESHOLD_=131072
Environment=MESA_SHADER_CACHE_MAX_SIZE=256M
Environment=ANLAND_IDLE_KEEPALIVE_MS=2500
EOF
    chmod 0644 "$root/$gs_usr"
    snapshot_tree "$root" "$pre" "" 0

    check "dry-run plans T60 drop-in update" bash -c "bash '$UPGRADER' --dry-run --root '$root' | grep -Fq 'T60 GNOME Shell allocator/cache settings'"
    check "apply exits 0" run_upgrader "$out" --apply --root "$root"
    check_contains "system drop-in updated to T60 1 MiB" "$root/$gs_sys" "Environment=MALLOC_TRIM_THRESHOLD_=1048576"
    check_contains "system drop-in updated to 2G shader cache" "$root/$gs_sys" "Environment=MESA_SHADER_CACHE_MAX_SIZE=2G"
    check_not_contains "system drop-in dropped 131072" "$root/$gs_sys" "131072"
    check_not_contains "system drop-in dropped MALLOC_ARENA_MAX" "$root/$gs_sys" "MALLOC_ARENA_MAX"
    check_not_contains "system drop-in dropped MALLOC_MMAP_THRESHOLD_" "$root/$gs_sys" "MALLOC_MMAP_THRESHOLD_"
    check_contains "system drop-in kept keepalive 3200" "$root/$gs_sys" "Environment=ANLAND_IDLE_KEEPALIVE_MS=3200"
    check "system drop-in mode 0644" test "$(stat -c '%a' "$root/$gs_sys")" = "644"
    check_contains "user drop-in updated to T60 1 MiB" "$root/$gs_usr" "Environment=MALLOC_TRIM_THRESHOLD_=1048576"
    check_contains "user drop-in updated to 2G shader cache" "$root/$gs_usr" "Environment=MESA_SHADER_CACHE_MAX_SIZE=2G"
    check_not_contains "user drop-in dropped 131072" "$root/$gs_usr" "131072"
    check_contains "user drop-in kept custom keepalive 2500" "$root/$gs_usr" "Environment=ANLAND_IDLE_KEEPALIVE_MS=2500"
    check "user drop-in mode 0644" test "$(stat -c '%a' "$root/$gs_usr")" = "644"

    local backup="$root/var/backups/u2604-upgrade-pre-v129"
    check "system drop-in old file backed up" test -f "$backup/pre/$gs_sys"
    check_contains "system drop-in backup has old 131072" "$backup/pre/$gs_sys" "MALLOC_TRIM_THRESHOLD_=131072"
    check "user drop-in old file backed up" test -f "$backup/pre/$gs_usr"
    check_contains "user drop-in backup has old 2500" "$backup/pre/$gs_usr" "ANLAND_IDLE_KEEPALIVE_MS=2500"

    local b1="$TMP_ROOT/t60-b1" b2="$TMP_ROOT/t60-b2"
    snapshot_tree "$backup" "$b1" "" 0
    check "second apply exits 0" run_upgrader "$out" --apply --root "$root"
    check_contains "second apply reports already upgraded" "$out" "already upgraded to v1.2.9"
    snapshot_tree "$backup" "$b2" "" 0
    check "second apply keeps backup intact" cmp -s "$b1" "$b2"

    check "rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    local post="$TMP_ROOT/post-t60"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "rollback restores exact pre-upgrade tree incl. old drop-ins" cmp -s "$pre" "$post"
    check_contains "rollback restored old system 131072" "$root/$gs_sys" "MALLOC_TRIM_THRESHOLD_=131072"
    check_contains "rollback restored old user 2500" "$root/$gs_usr" "ANLAND_IDLE_KEEPALIVE_MS=2500"

    local root2="$TMP_ROOT/mock-t60-useronly"
    local pre2="$TMP_ROOT/pre-t60-useronly"
    case_begin "T60 user-only drop-in update + rollback"
    make_mock "$root2" "v1.2.4"
    rm -f "$root2/$gs_sys"
    mkdir -p "$root2/home/ubuntu/.config/systemd/user/org.gnome.Shell@ubuntu.service.d"
    cat > "$root2/$gs_usr" <<'EOF'
[Service]
Environment=MALLOC_ARENA_MAX=2
Environment=MALLOC_TRIM_THRESHOLD_=131072
Environment=MALLOC_MMAP_THRESHOLD_=131072
Environment=MESA_SHADER_CACHE_MAX_SIZE=256M
Environment=ANLAND_IDLE_KEEPALIVE_MS=3200
EOF
    chmod 0644 "$root2/$gs_usr"
    snapshot_tree "$root2" "$pre2" "" 0
    check "apply exits 0 (user-only)" run_upgrader "$out" --apply --root "$root2"
    check "system drop-in not created when absent" test ! -e "$root2/$gs_sys"
    check_contains "user-only drop-in updated to T60 1 MiB" "$root2/$gs_usr" "Environment=MALLOC_TRIM_THRESHOLD_=1048576"
    check_contains "user-only drop-in updated to 2G shader cache" "$root2/$gs_usr" "Environment=MESA_SHADER_CACHE_MAX_SIZE=2G"
    check "rollback exits 0 (user-only)" run_upgrader "$out" --rollback --root "$root2"
    local post2="$TMP_ROOT/post-t60-useronly"
    snapshot_tree "$root2" "$post2" "var/backups" 0
    check "rollback restores exact pre-upgrade tree (user-only)" cmp -s "$pre2" "$post2"

    local root3="$TMP_ROOT/mock-t60-none"
    local pre3="$TMP_ROOT/pre-t60-none"
    case_begin "T60 no drop-in no-op"
    make_mock "$root3" "v1.2.4"
    rm -f "$root3/$gs_sys"
    snapshot_tree "$root3" "$pre3" "" 0
    check "apply exits 0 (no drop-in)" run_upgrader "$out" --apply --root "$root3"
    check "system drop-in not created" test ! -e "$root3/$gs_sys"
    check "user drop-in not created" test ! -e "$root3/$gs_usr"
    check "rollback exits 0 (no drop-in)" run_upgrader "$out" --rollback --root "$root3"
    local post3="$TMP_ROOT/post-t60-none"
    snapshot_tree "$root3" "$post3" "var/backups" 0
    check "rollback restores exact pre-upgrade tree (no drop-in)" cmp -s "$pre3" "$post3"
}

test_sdcard_mount_cleanup() {
    local root="$TMP_ROOT/mock-sdcard"
    local pre="$TMP_ROOT/pre-sdcard"
    local out="$TMP_ROOT/out-sdcard.txt"
    local unit="etc/systemd/system/home-ubuntu-sdcard.mount"
    local wants="etc/systemd/system/multi-user.target.wants/home-ubuntu-sdcard.mount"
    case_begin "obsolete home-ubuntu-sdcard.mount cleanup (sdcard symlink)"

    make_mock "$root" "v1.2.5"
    rm -rf "$root/home/ubuntu/sdcard"
    ln -s /mnt/android-storage "$root/home/ubuntu/sdcard"
    mkdir -p "$root/etc/systemd/system/multi-user.target.wants"
    cat > "$root/$unit" <<'EOF'
[Unit]
Description=Obsolete Android storage mount (replaced by symlink)
[Mount]
What=/dev/block/by-name/userdata
Where=/home/ubuntu/sdcard
Type=ext4
[Install]
WantedBy=multi-user.target
EOF
    chmod 0644 "$root/$unit"
    ln -s ../home-ubuntu-sdcard.mount "$root/$wants"
    snapshot_tree "$root" "$pre" "" 0

    check "dry-run exits 0 (sdcard symlink)" run_upgrader "$out" --dry-run --root "$root"
    check_contains "dry-run plans sdcard mount removal" "$out" "remove obsolete /$unit"
    check "dry-run kept sdcard mount unit" test -f "$root/$unit"
    check "dry-run did not create sdcard backup dir" test ! -e "$root/var/backups/u2604-upgrade-pre-v129"
    check "apply exits 0 (sdcard symlink)" run_upgrader "$out" --apply --root "$root"
    check "sdcard mount unit removed" test ! -e "$root/$unit"
    check "sdcard mount wants symlink removed" test ! -L "$root/$wants"
    check "sdcard symlink preserved" test "$(readlink -- "$root/home/ubuntu/sdcard")" = "/mnt/android-storage"
    check "sdcard mount unit backed up" test -f "$root/var/backups/u2604-upgrade-pre-v129/pre/$unit"
    check "sdcard mount wants symlink backed up" test -L "$root/var/backups/u2604-upgrade-pre-v129/pre/$wants"
    check "second apply exits 0 (sdcard symlink)" run_upgrader "$out" --apply --root "$root"
    check_contains "second apply reports already upgraded (sdcard)" "$out" "already upgraded to v1.2.9"
    check "rollback exits 0 (sdcard symlink)" run_upgrader "$out" --rollback --root "$root"
    local post="$TMP_ROOT/post-sdcard"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "rollback restores exact pre tree incl. sdcard mount unit" cmp -s "$pre" "$post"

    local root2="$TMP_ROOT/mock-sdcard-dir"
    local pre2="$TMP_ROOT/pre-sdcard-dir"
    local out2="$TMP_ROOT/out-sdcard-dir.txt"
    case_begin "home-ubuntu-sdcard.mount kept when sdcard is a directory"
    make_mock "$root2" "v1.2.5"
    mkdir -p "$root2/etc/systemd/system"
    printf '[Unit]\nDescription=keep when sdcard is a real directory\n' > "$root2/$unit"
    chmod 0644 "$root2/$unit"
    cp -a "$root2/$unit" "$TMP_ROOT/ref-sdcard-unit"
    snapshot_tree "$root2" "$pre2" "" 0
    check "apply exits 0 (sdcard directory)" run_upgrader "$out2" --apply --root "$root2"
    check "sdcard mount unit kept when sdcard is a directory" cmp -s "$TMP_ROOT/ref-sdcard-unit" "$root2/$unit"
    check "rollback exits 0 (sdcard directory)" run_upgrader "$out2" --rollback --root "$root2"
    local post2="$TMP_ROOT/post-sdcard-dir"
    snapshot_tree "$root2" "$post2" "var/backups" 0
    check "rollback restores exact pre tree (sdcard directory)" cmp -s "$pre2" "$post2"
}

test_desktop_conf_migration_variants() {
    local root pre post out
    case_begin "v1.2.9 desktop conf migration variants (niri / bridge / already panfrost / missing / commented)"

    root="$TMP_ROOT/mock-conf-niri"
    pre="$TMP_ROOT/pre-conf-niri"
    out="$TMP_ROOT/out-conf-niri.txt"
    make_mock "$root" "v1.2.8"
    cat > "$root/etc/ubuntu2604-desktop.conf" <<'EOF'
# user comment preserved
DESKTOP_SESSION=niri
GPU_STACK=panvk
CUSTOM_KEY=keep-me
EOF
    chmod 0640 "$root/etc/ubuntu2604-desktop.conf"
    snapshot_tree "$root" "$pre" "" 0
    check "desktop-conf niri: dry-run plans migration" \
        bash -c "bash '$UPGRADER' --dry-run --root '$root' | grep -Fq 'migrate /etc/ubuntu2604-desktop.conf GPU_STACK=panvk -> panfrost (preserve DESKTOP_SESSION=niri'"
    check "desktop-conf niri: apply exits 0" run_upgrader "$out" --apply --root "$root"
    check_contains "desktop-conf niri: DESKTOP_SESSION=niri preserved" \
        "$root/etc/ubuntu2604-desktop.conf" "DESKTOP_SESSION=niri"
    check_contains "desktop-conf niri: GPU_STACK=panfrost written" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panfrost"
    check_not_contains "desktop-conf niri: old GPU_STACK=panvk replaced" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panvk"
    check_contains "desktop-conf niri: comment preserved" \
        "$root/etc/ubuntu2604-desktop.conf" "# user comment preserved"
    check_contains "desktop-conf niri: custom key preserved" \
        "$root/etc/ubuntu2604-desktop.conf" "CUSTOM_KEY=keep-me"
    check "desktop-conf niri: mode preserved 0640" \
        test "$(stat -c '%a' "$root/etc/ubuntu2604-desktop.conf")" = "640"
    check_contains "desktop-conf niri: backup retains GPU_STACK=panvk" \
        "$root/var/backups/u2604-upgrade-pre-v129/pre/etc/ubuntu2604-desktop.conf" "GPU_STACK=panvk"
    check "desktop-conf niri: rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    post="$TMP_ROOT/post-conf-niri"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "desktop-conf niri: rollback exact pre tree" cmp -s "$pre" "$post"

    root="$TMP_ROOT/mock-conf-bridge"
    pre="$TMP_ROOT/pre-conf-bridge"
    out="$TMP_ROOT/out-conf-bridge.txt"
    make_mock "$root" "v1.2.8"
    printf 'DESKTOP_SESSION=gnome\nGPU_STACK=bridge\n' > "$root/etc/ubuntu2604-desktop.conf"
    snapshot_tree "$root" "$pre" "" 0
    check "desktop-conf bridge: apply exits 0" run_upgrader "$out" --apply --root "$root"
    check_contains "desktop-conf bridge: explicit bridge preserved" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=bridge"
    check_not_contains "desktop-conf bridge: not rewritten to panfrost" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panfrost"
    check "desktop-conf bridge: not backed up (not modified)" \
        test ! -e "$root/var/backups/u2604-upgrade-pre-v129/pre/etc/ubuntu2604-desktop.conf"
    check "desktop-conf bridge: rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    post="$TMP_ROOT/post-conf-bridge"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "desktop-conf bridge: rollback exact pre tree" cmp -s "$pre" "$post"

    root="$TMP_ROOT/mock-conf-pf"
    pre="$TMP_ROOT/pre-conf-pf"
    out="$TMP_ROOT/out-conf-pf.txt"
    make_mock "$root" "v1.2.8"
    printf 'DESKTOP_SESSION=niri\nGPU_STACK=panfrost\n' > "$root/etc/ubuntu2604-desktop.conf"
    cp -a "$root/etc/ubuntu2604-desktop.conf" "$TMP_ROOT/conf-pf-original"
    snapshot_tree "$root" "$pre" "" 0
    check "desktop-conf already-panfrost: dry-run exits 0" run_upgrader "$out" --dry-run --root "$root"
    check_not_contains "desktop-conf already-panfrost: no migration plan line" "$out" "migrate /etc/ubuntu2604-desktop.conf"
    check "desktop-conf already-panfrost: apply exits 0" run_upgrader "$out" --apply --root "$root"
    check "desktop-conf already-panfrost: file untouched" \
        cmp -s "$TMP_ROOT/conf-pf-original" "$root/etc/ubuntu2604-desktop.conf"
    check "desktop-conf already-panfrost: not backed up" \
        test ! -e "$root/var/backups/u2604-upgrade-pre-v129/pre/etc/ubuntu2604-desktop.conf"
    check "desktop-conf already-panfrost: rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    post="$TMP_ROOT/post-conf-pf"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "desktop-conf already-panfrost: rollback exact pre tree" cmp -s "$pre" "$post"

    root="$TMP_ROOT/mock-conf-missing"
    pre="$TMP_ROOT/pre-conf-missing"
    out="$TMP_ROOT/out-conf-missing.txt"
    make_mock "$root" "v1.2.8"
    rm -f "$root/etc/ubuntu2604-desktop.conf"
    snapshot_tree "$root" "$pre" "" 0
    check "desktop-conf missing: dry-run plans install" \
        bash -c "bash '$UPGRADER' --dry-run --root '$root' | grep -Fq 'install /etc/ubuntu2604-desktop.conf (default GPU_STACK=panfrost'"
    check "desktop-conf missing: apply exits 0" run_upgrader "$out" --apply --root "$root"
    check "desktop-conf missing: installed payload default" \
        cmp -s "$P_ROOT/etc/ubuntu2604-desktop.conf" "$root/etc/ubuntu2604-desktop.conf"
    check_contains "desktop-conf missing: default panfrost" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panfrost"
    check "desktop-conf missing: rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    post="$TMP_ROOT/post-conf-missing"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "desktop-conf missing: config removed again after rollback" \
        test ! -e "$root/etc/ubuntu2604-desktop.conf"
    check "desktop-conf missing: rollback exact pre tree" cmp -s "$pre" "$post"

    root="$TMP_ROOT/mock-conf-commented"
    pre="$TMP_ROOT/pre-conf-commented"
    out="$TMP_ROOT/out-conf-commented.txt"
    make_mock "$root" "v1.2.8"
    cat > "$root/etc/ubuntu2604-desktop.conf" <<'EOF'
# DESKTOP_SESSION=gnome
DESKTOP_SESSION=niri
# GPU_STACK=panvk
EOF
    snapshot_tree "$root" "$pre" "" 0
    check "desktop-conf commented: apply exits 0" run_upgrader "$out" --apply --root "$root"
    check_contains "desktop-conf commented: DESKTOP_SESSION=niri preserved" \
        "$root/etc/ubuntu2604-desktop.conf" "DESKTOP_SESSION=niri"
    check_contains "desktop-conf commented: active GPU_STACK=panfrost appended" \
        "$root/etc/ubuntu2604-desktop.conf" "GPU_STACK=panfrost"
    check_contains "desktop-conf commented: old comment preserved" \
        "$root/etc/ubuntu2604-desktop.conf" "# GPU_STACK=panvk"
    check "desktop-conf commented: rollback exits 0" run_upgrader "$out" --rollback --root "$root"
    post="$TMP_ROOT/post-conf-commented"
    snapshot_tree "$root" "$post" "var/backups" 0
    check "desktop-conf commented: rollback exact pre tree" cmp -s "$pre" "$post"
}

test_v129_payload_contract() {
    case_begin "v1.2.9 payload contract"
    check "payload u2604_drv_video.so matches expected SHA-256" \
        test "$(sha_of "$P_ROOT/usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so")" = "$EXPECTED_DRV_SHA"
    check "payload usr/lib render shim matches expected SHA-256" \
        test "$(sha_of "$P_ROOT/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so")" = "$EXPECTED_SHIM_SHA"
    check "payload usr/local/lib render shim matches expected SHA-256" \
        test "$(sha_of "$P_ROOT/usr/local/lib/libu2604_dri_render.so")" = "$EXPECTED_SHIM_SHA"
    check "payload has /usr/local/bin/u2604-obs executable" \
        test -x "$P_ROOT/usr/local/bin/u2604-obs"
    check "payload has /usr/local/bin/obs executable" test -x "$P_ROOT/usr/local/bin/obs"
    check "payload has /usr/bin/Xwayland executable" test -x "$P_ROOT/usr/bin/Xwayland"
    check_contains "payload desktop conf defaults to panfrost" \
        "$P_ROOT/etc/ubuntu2604-desktop.conf" "GPU_STACK=panfrost"
    check_contains "payload desktop conf keeps gnome default" \
        "$P_ROOT/etc/ubuntu2604-desktop.conf" "DESKTOP_SESSION=gnome"
    check_contains "payload container template has T17 memory_limit" \
        "$P_ROOT/usr/local/share/u2604/container.config.template" "memory_limit=8589934592"
    check_contains "payload panfrost-run prefers unified prefix" \
        "$P_ROOT/usr/local/bin/panfrost-run" "PF_ROOT=/opt/u2604-panvk"
    check_contains "payload opt panvk-run carries GSK_RENDERER" \
        "$P_ROOT/opt/u2604-panvk/panvk-run" "GSK_RENDERER"
    check_contains "payload opt panfrost-run updated to unified prefix" \
        "$P_ROOT/opt/u2604-panfrost-exp/panfrost-run" "PF_ROOT=/opt/u2604-panvk"
}

main() {
    if [ ! -x "$UPGRADER" ]; then
        echo "upgrader not executable: $UPGRADER" >&2
        exit 1
    fi
    if [ ! -f "$P_MANIFEST" ]; then
        echo "payload manifest missing: $P_MANIFEST" >&2
        exit 1
    fi
    test_version "v1.1.0"
    test_version "v1.2.0"
    test_version "v1.2.1"
    test_version "v1.2.2"
    test_version "v1.2.3"
    test_version "v1.2.4"
    test_version "v1.2.5"
    test_version "v1.2.6"
    test_version "v1.2.7"
    test_version "v1.2.8"
    test_self_heal_replace_and_rollback
    test_guard_and_userns
    test_t60_perf_trim_dropin_update_and_rollback
    test_sdcard_mount_cleanup
    test_desktop_conf_migration_variants
    test_v129_payload_contract
    check_contains "upgrader invokes ldconfig" "$UPGRADER" "ldconfig"
    check_contains "upgrader uses /opt/u2604-panvk/backup" "$UPGRADER" "/opt/u2604-panvk/backup"
    check_contains "upgrader performs desktop conf migration" "$UPGRADER" "apply_desktop_conf_migration"
    check_contains "upgrader writes GPU_STACK=panfrost" "$UPGRADER" 'GPU_STACK=panfrost'
    check_contains "upgrader installs OBS wrappers from payload" "$UPGRADER" "u2604-obs"
    check_contains "upgrader installs dual render shim paths" "$UPGRADER" "/usr/lib/aarch64-linux-gnu/libu2604_dri_render.so"
    printf '\n================ SUMMARY ================\n'
    printf 'PASS: %d  FAIL: %d\n' "$PASS" "$FAIL"
    if [ "$FAIL" -gt 0 ]; then
        printf 'Failed checks:\n'
        printf '  - %s\n' "${FAILED_NAMES[@]}"
        exit 1
    fi
    printf 'ALL TESTS PASSED\n'
}

main "$@"

#!/usr/bin/env bash
# u2604-perf-trim.sh — Aggressive, safe, 100% reversible RAM + CPU + GPU
# minimization kit for Droidspaces ubuntu2604 (GNOME 50 / mutter-anland / PanVK).
#
# Usage:
#   sudo bash u2604-perf-trim.sh --dry-run
#   sudo bash u2604-perf-trim.sh --apply [--disable-animations] [--keep-eager-xwayland] [--restart-desktop]
#   sudo bash u2604-perf-trim.sh --rollback [--restart-desktop] [--purge-backup]
#   sudo bash u2604-perf-trim.sh --status
#
# Hard safety invariants:
#   * Preserves GNOME 50 + mutter-anland 120Hz GPU_STACK=panvk, seat0 Polkit/sudo,
#     PipeWire 48kHz audio, kbd/touchpad bridges, brightness slider, Steam/Wine/Chromium,
#     accounts-daemon, udisks2, systemd-resolved, fstrim.timer, USB passthrough.
#   * Never uses pkill -f / killall, never overwrites live mapped .so with cp,
#     never plays audio, never calls runuser -u ubuntu -- sudo.
set -euo pipefail

ACTION=""
DRY_RUN=0
KEEP_ANIMATIONS=1
KEEP_EAGER_XWAYLAND=0
KEEP_COREDUMP=0
RESTART_DESKTOP=0
PURGE_BACKUP=0
GPU_CAP_FREQ=""
VOLSYNC_POLL="5.0"
POWERSAVE_TICK="15"
ANLAND_KEEPALIVE_MS="2000"

SESSION_USER="ubuntu"
SESSION_UID="1000"
STATE_ROOT="${U2604_PERF_TRIM_STATE_ROOT:-/var/lib/u2604-perf-trim}"
ACTIVE_LINK="${STATE_ROOT}/active-backup"
COREDUMP_CONF="${U2604_PERF_TRIM_COREDUMP_CONF:-/etc/systemd/coredump.conf.d/99-u2604-no-coredump.conf}"

# System units to stop + mask (no daily-desktop regressions)
SYSTEM_MASK_UNITS=(
    syslog.socket
    rsyslog.service
    networkd-dispatcher.service
    apport.service
    apport-autoreport.path
    apport-autoreport.timer
    apport-forward.socket
    whoopsie.path
    whoopsie.service
    ubuntu-advantage.service
    ua-reboot-cmds.service
    ua-timer.timer
    apt-news.service
    unattended-upgrades.service
    packagekit.service
    colord.service
    geoclue.service
    e2scrub_reap.service
    avahi-daemon.service
    avahi-daemon.socket
    cups.service
    cups-browsed.service
    ModemManager.service
    fwupd.service
    fwupd-refresh.timer
    bluetooth.service
    switcheroo-control.service
    thermald.service
)

# System timers to stop + disable (preserve fstrim.timer & systemd-tmpfiles-clean.timer)
SYSTEM_DISABLE_TIMERS=(
    apt-daily.timer
    apt-daily-upgrade.timer
    update-notifier-download.timer
    update-notifier-motd.timer
    motd-news.timer
    dpkg-db-backup.timer
    man-db.timer
    logrotate.timer
    e2scrub_all.timer
)

# User units to mask globally in /etc/systemd/user/ (only non-essential bloat)
USER_MASK_UNITS=(
    gnome-software.service
    localsearch-3.service
    localsearch-control-3.service
    localsearch-writeback-3.service
    tinysparql-xdg-portal-3.service
    evolution-alarm-notify.service
    evolution-addressbook-factory.service
    evolution-calendar-factory.service
    evolution-source-registry.service
    evolution-user-prompter.service
    gnome-disk-utility-notify.service
    update-notifier-crash.path
    update-notifier-crash.service
    update-notifier-livepatch.path
    update-notifier-livepatch.service
    update-notifier-release.path
    update-notifier-release.service
    filter-chain.service
    gvfs-afc-volume-monitor.service
    gvfs-gphoto2-volume-monitor.service
    gvfs-goa-volume-monitor.service
    launchpadlib-cache-clean.timer
    org.gnome.SettingsDaemon.PrintNotifications.service
    org.gnome.SettingsDaemon.PrintNotifications.target
    org.gnome.SettingsDaemon.Rfkill.service
    org.gnome.SettingsDaemon.Rfkill.target
    org.gnome.SettingsDaemon.Smartcard.service
    org.gnome.SettingsDaemon.Smartcard.target
    org.gnome.SettingsDaemon.Wwan.service
    org.gnome.SettingsDaemon.Wwan.target
    org.gnome.SettingsDaemon.Wacom.service
    org.gnome.SettingsDaemon.Wacom.target
    org.gnome.SettingsDaemon.Sharing.service
    org.gnome.SettingsDaemon.Sharing.target
    org.gnome.SettingsDaemon.UsbProtection.service
    org.gnome.SettingsDaemon.UsbProtection.target
    org.gnome.SettingsDaemon.Color.service
    org.gnome.SettingsDaemon.Color.target
    org.gnome.SettingsDaemon.Housekeeping.service
    org.gnome.SettingsDaemon.Housekeeping.target
    org.gnome.SettingsDaemon.Datetime.service
    org.gnome.SettingsDaemon.Datetime.target
)

XDG_AUTOSTART_HIDE=(
    localsearch-3.desktop
    org.gnome.SettingsDaemon.DiskUtilityNotify.desktop
    update-notifier.desktop
    ubuntu-advantage-notification.desktop
    geoclue-demo-agent.desktop
    gnome-software-service.desktop
)

usage() {
    cat <<'EOF'
Usage: u2604-perf-trim.sh <MODE> [OPTIONS]

Modes (choose one):
  --dry-run                Show exact planned changes with zero writes
  --apply                  Snapshot pre-trim state and apply all safe optimizations
  --rollback               Restore exact pre-trim state from snapshot
  --status                 Report current optimization state across all levers

Options:
  --disable-animations     Disable GNOME Shell animations (opt-in; animations
                           stay enabled by default to match stock desktop pace)
  --keep-animations        Explicitly keep GNOME Shell animations (default)
  --keep-eager-xwayland    Keep u2604-ibus-x11 on default.target (eager Xwayland)
  --keep-coredump          Do not suppress systemd-coredump storage
  --gpu-cap-freq HZ        Override T22 idle GPU cap (default: auto ~200 MHz step)
  --volsync-poll SEC       Override u2604-volume-sync poll interval (default: 5.0)
  --powersave-tick SEC     Override T22 agent safety tick (default: 15)
  --anland-keepalive MS    Override mutter-anland idle keepalive ms (default: 2000)
  --restart-desktop        Cleanly restart desktop-session.service after apply/rollback
  --purge-backup           Remove backup directory after successful --rollback
  -h, --help               Show this help
EOF
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --dry-run)             ACTION="dry-run"; DRY_RUN=1; shift ;;
        --apply)               ACTION="apply"; shift ;;
        --rollback)            ACTION="rollback"; shift ;;
        --status)              ACTION="status"; shift ;;
        --disable-animations)  KEEP_ANIMATIONS=0; shift ;;
        --keep-animations)     KEEP_ANIMATIONS=1; shift ;;
        --keep-eager-xwayland) KEEP_EAGER_XWAYLAND=1; shift ;;
        --keep-coredump)       KEEP_COREDUMP=1; shift ;;
        --gpu-cap-freq)        GPU_CAP_FREQ=${2:?missing freq}; shift 2 ;;
        --volsync-poll)        VOLSYNC_POLL=${2:?missing sec}; shift 2 ;;
        --powersave-tick)      POWERSAVE_TICK=${2:?missing sec}; shift 2 ;;
        --anland-keepalive)    ANLAND_KEEPALIVE_MS=${2:?missing ms}; shift 2 ;;
        --restart-desktop)     RESTART_DESKTOP=1; shift ;;
        --purge-backup)        PURGE_BACKUP=1; shift ;;
        -h|--help)             usage ;;
        *) printf 'Unknown argument: %s\n' "$1" >&2; exit 2 ;;
    esac
done

[ -n "$ACTION" ] || usage

# Strict numeric validation: these values are interpolated into generated
# Python source and systemd drop-ins, so anything but a plain positive number
# is refused (prevents code injection / corrupt drop-ins).
_need_num() {  # NAME VALUE KIND(int|float)
    case "$3" in
        int)   printf '%s' "$2" | grep -Eq '^[1-9][0-9]*$' ;;
        float) printf '%s' "$2" | grep -Eq '^([0-9]+\.?[0-9]*|\.[0-9]+)$' \
                   && printf '%s' "$2" | grep -Eq '[1-9]' ;;
    esac || { printf 'Invalid value for %s: %s (expected positive %s)\n' "$1" "$2" "$3" >&2; exit 2; }
}
[ -z "$GPU_CAP_FREQ" ] || _need_num --gpu-cap-freq "$GPU_CAP_FREQ" int
_need_num --volsync-poll "$VOLSYNC_POLL" float
_need_num --powersave-tick "$POWERSAVE_TICK" int
_need_num --anland-keepalive "$ANLAND_KEEPALIVE_MS" int

say()  { printf '[perf-trim] %s\n' "$*"; }
warn() { printf '[perf-trim] WARN: %s\n' "$*" >&2; }
die()  { printf '[perf-trim] ERROR: %s\n' "$*" >&2; exit 1; }

require_root() {
    [ "$(id -u)" -eq 0 ] || die "must run as root inside the container"
}

run_user_dbus() {
    local cmd=$1
    if [ "$(id -u)" -eq 0 ]; then
        runuser -u "$SESSION_USER" -- env \
            HOME="/home/${SESSION_USER}" \
            USER="$SESSION_USER" \
            LOGNAME="$SESSION_USER" \
            XDG_RUNTIME_DIR="/run/user/${SESSION_UID}" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${SESSION_UID}/bus" \
            WAYLAND_DISPLAY="wayland-anland" \
            bash -c "$cmd" 2>/dev/null || true
    elif [ "$(id -un)" = "$SESSION_USER" ]; then
        env \
            HOME="/home/${SESSION_USER}" \
            USER="$SESSION_USER" \
            LOGNAME="$SESSION_USER" \
            XDG_RUNTIME_DIR="/run/user/${SESSION_UID}" \
            DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/${SESSION_UID}/bus" \
            WAYLAND_DISPLAY="wayland-anland" \
            bash -c "$cmd" 2>/dev/null || true
    fi
}

resolve_gpu_cap_freq() {
    if [ -n "$GPU_CAP_FREQ" ]; then
        printf '%s' "$GPU_CAP_FREQ"
        return 0
    fi
    local avail_file="/sys/class/devfreq/gpufreq/available_frequencies"
    if [ -r "$avail_file" ]; then
        local chosen
        chosen=$(tr ' \t' '\n' < "$avail_file" | awk '/^[0-9]+$/ && $1 >= 180000000 { print $1 }' | sort -n | head -n 1 || true)
        if [ -n "$chosen" ]; then
            printf '%s' "$chosen"
            return 0
        fi
    fi
    # Fallback matching XRING O1 ~208.9 MHz OPP step (vs stock 441.6 MHz idle cap)
    printf '208900000'
}

unit_exists_sys() {
    local u=$1
    [ -e "/usr/lib/systemd/system/${u}" ] || [ -e "/lib/systemd/system/${u}" ] || [ -e "/etc/systemd/system/${u}" ]
}

unit_exists_usr() {
    local u=$1
    [ -e "/usr/lib/systemd/user/${u}" ] || [ -e "/etc/systemd/user/${u}" ]
}

BACKUP_DIR=""
MANIFEST=""

init_backup_dir() {
    if [ -L "$ACTIVE_LINK" ] && [ -d "$(readlink -f "$ACTIVE_LINK")" ]; then
        BACKUP_DIR=$(readlink -f "$ACTIVE_LINK")
        MANIFEST="${BACKUP_DIR}/manifest.tsv"
        say "Reusing existing pre-perftrim snapshot: $BACKUP_DIR"
        return 0
    fi
    local ts
    ts=$(date '+%Y%m%d-%H%M%S')
    BACKUP_DIR="${STATE_ROOT}/backup-${ts}"
    MANIFEST="${BACKUP_DIR}/manifest.tsv"
    mkdir -p "${BACKUP_DIR}/files"
    chmod 0700 "$STATE_ROOT" "$BACKUP_DIR"
    : > "$MANIFEST"
    ln -sfn "$BACKUP_DIR" "$ACTIVE_LINK"
    say "Created snapshot directory: $BACKUP_DIR"
}

manifest_has() {
    local kind=$1 key=$2
    [ -r "$MANIFEST" ] || return 1
    awk -F'\t' -v k="$kind" -v t="$key" '$1 == k && $2 == t { found=1; exit } END { exit !found }' "$MANIFEST"
}

record_manifest() {
    printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" >> "$MANIFEST"
}

backup_existing_file() {
    local target=$1
    if manifest_has "file_mod" "$target" || manifest_has "file_new" "$target"; then
        return 0
    fi
    if [ -e "$target" ] || [ -L "$target" ]; then
        local rel=${target#/}
        local bpath="${BACKUP_DIR}/files/${rel}"
        mkdir -p "$(dirname "$bpath")"
        cp -a "$target" "$bpath"
        if [ ! -e "${target}.bak-pre-perftrim" ] && [ ! -L "${target}.bak-pre-perftrim" ]; then
            cp -a "$target" "${target}.bak-pre-perftrim"
        fi
        local sum="symlink"
        if [ -f "$target" ] && [ ! -L "$target" ]; then
            sum=$(sha256sum "$target" | awk '{print $1}')
        fi
        record_manifest "file_mod" "$target" "$sum" "files/${rel}"
    else
        record_manifest "file_new" "$target" "-" "-"
    fi
}

write_managed_file() {
    local target=$1 mode=$2 owner=$3 content=$4
    if [ "$DRY_RUN" = "1" ]; then
        say "DRY-RUN write $target (mode=$mode owner=$owner)"
        return 0
    fi
    backup_existing_file "$target"
    mkdir -p "$(dirname "$target")"
    local tmp="${target}.perftrim-new.$$"
    printf '%s' "$content" > "$tmp"
    chmod "$mode" "$tmp"
    if [ -n "$owner" ]; then
        chown "$owner" "$tmp"
    fi
    mv -f "$tmp" "$target"
}

# ------------------------------------------------------------------ ACTIONS

do_apply() {
    require_root
    if [ "$DRY_RUN" = "0" ]; then
        init_backup_dir
    fi

    local cap_hz
    cap_hz=$(resolve_gpu_cap_freq)
    say "Resolved T22 idle GPU cap: ${cap_hz} Hz"

    # 1. System systemd services (stop + mask)
    say "--- 1. System services & timers ---"
    local u st act
    for u in "${SYSTEM_MASK_UNITS[@]}"; do
        unit_exists_sys "$u" || continue
        st=$(systemctl is-enabled "$u" 2>/dev/null | head -n 1 || true)
        [ -n "$st" ] || st="unknown"
        act=$(systemctl is-active "$u" 2>/dev/null | head -n 1 || true)
        [ -n "$act" ] || act="inactive"
        if [ "$st" = "masked" ] && [ "$act" != "active" ]; then
            if [ "$DRY_RUN" = "0" ]; then
                systemctl reset-failed "$u" 2>/dev/null || true
            fi
            continue
        fi
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN stop & mask system unit: $u (currently enabled=$st active=$act)"
        else
            if ! manifest_has "sys_unit" "$u"; then
                record_manifest "sys_unit" "$u" "$st" "$act"
            fi
            systemctl stop "$u" 2>/dev/null || true
            systemctl mask "$u" >/dev/null 2>&1 || true
            systemctl reset-failed "$u" 2>/dev/null || true
            say "Masked system unit: $u (was enabled=$st active=$act)"
        fi
    done

    for u in "${SYSTEM_DISABLE_TIMERS[@]}"; do
        unit_exists_sys "$u" || continue
        st=$(systemctl is-enabled "$u" 2>/dev/null | head -n 1 || true)
        [ -n "$st" ] || st="unknown"
        act=$(systemctl is-active "$u" 2>/dev/null | head -n 1 || true)
        [ -n "$act" ] || act="inactive"
        if [ "$st" = "disabled" ] && [ "$act" != "active" ]; then
            continue
        fi
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN stop & disable timer: $u (currently enabled=$st active=$act)"
        else
            if ! manifest_has "sys_timer" "$u"; then
                record_manifest "sys_timer" "$u" "$st" "$act"
            fi
            systemctl stop "$u" 2>/dev/null || true
            systemctl disable "$u" >/dev/null 2>&1 || true
            say "Disabled timer: $u (was enabled=$st active=$act)"
        fi
    done

    # 2. PackageKit idle exit timeout
    say "--- 2. PackageKit idle timeout ---"
    if [ -f /etc/PackageKit/PackageKit.conf ]; then
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN configure /etc/PackageKit/PackageKit.conf (ShutdownTimeout=15, KeepCache=false)"
        else
            backup_existing_file /etc/PackageKit/PackageKit.conf
            python3 - <<'PYPK'
p = "/etc/PackageKit/PackageKit.conf"
with open(p, "r", encoding="utf-8") as f:
    lines = f.readlines()
out = []
saw_sd = False
saw_kc = False
for line in lines:
    s = line.strip()
    if s.startswith("ShutdownTimeout=") or s.startswith("#ShutdownTimeout="):
        if not saw_sd:
            out.append("ShutdownTimeout=15\n")
            saw_sd = True
    elif s.startswith("KeepCache=") or s.startswith("#KeepCache="):
        if not saw_kc:
            out.append("KeepCache=false\n")
            saw_kc = True
    else:
        out.append(line)
if not saw_sd:
    out.append("ShutdownTimeout=15\n")
if not saw_kc:
    out.append("KeepCache=false\n")
with open(p + ".perftrim-new", "w", encoding="utf-8") as f:
    f.writelines(out)
PYPK
            mv -f /etc/PackageKit/PackageKit.conf.perftrim-new /etc/PackageKit/PackageKit.conf
            chmod 0644 /etc/PackageKit/PackageKit.conf
            say "Configured /etc/PackageKit/PackageKit.conf ShutdownTimeout=15"
        fi
    fi

    # 3. systemd-journald volatile RAM cap
    say "--- 3. systemd-journald RAM cap (16M) ---"
    local jconf
    jconf="[Journal]
Storage=volatile
RuntimeMaxUse=16M
RuntimeKeepFree=64M
RuntimeMaxFileSize=4M
Compress=yes
MaxLevelStore=info
"
    write_managed_file "/etc/systemd/journald.conf.d/99-perf-trim.conf" "0644" "root:root" "$jconf"
    if [ "$DRY_RUN" = "0" ]; then
        systemctl restart systemd-journald 2>/dev/null || true
        journalctl --vacuum-size=16M >/dev/null 2>&1 || true
    fi

    # 3b. systemd-coredump suppression (T91): prevents multi-GB stalls and
    #     sparse rootfs loop writes when Electron/Wine/Box64 processes crash.
    say "--- 3b. systemd-coredump suppression ---"
    if [ "$KEEP_COREDUMP" = "0" ]; then
        local cdconf
        cdconf="[Coredump]
Storage=none
ProcessSizeMax=0
"
        write_managed_file "$COREDUMP_CONF" "0644" "root:root" "$cdconf"
    else
        say "Keeping systemd-coredump enabled (--keep-coredump)"
    fi

    # 4. User units global mask (/etc/systemd/user/*.service -> /dev/null)
    say "--- 4. Systemd user bloat & unused gsd-* units ---"
    for u in "${USER_MASK_UNITS[@]}"; do
        unit_exists_usr "$u" || continue
        local link="/etc/systemd/user/${u}"
        if [ -L "$link" ] && [ "$(readlink "$link")" = "/dev/null" ]; then
            continue
        fi
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN mask user unit globally: $link -> /dev/null"
        else
            backup_existing_file "$link"
            mkdir -p /etc/systemd/user
            ln -sfn /dev/null "$link"
            run_user_dbus "systemctl --user stop '${u}' 2>/dev/null || true"
            say "Masked user unit: $u"
        fi
    done

    # 5. D-Bus user service overrides (prevent goa-daemon & PackageKit session activation of gnome-software)
    say "--- 5. D-Bus activation trims (GOA / session PackageKit) ---"
    if [ -f /usr/share/dbus-1/services/org.gnome.OnlineAccounts.service ]; then
        write_managed_file "/usr/local/share/dbus-1/services/org.gnome.OnlineAccounts.service" "0644" "root:root" \
"[D-BUS Service]
Name=org.gnome.OnlineAccounts
Exec=/bin/false
"
    fi
    if [ -f /usr/share/dbus-1/services/org.freedesktop.PackageKit.service ]; then
        write_managed_file "/usr/local/share/dbus-1/services/org.freedesktop.PackageKit.service" "0644" "root:root" \
"[D-BUS Service]
Name=org.freedesktop.PackageKit
Exec=/bin/false
"
    fi

    # Keep GNOME Software desktop launcher usable directly without DBusActivatable service
    if [ -f /usr/share/applications/org.gnome.Software.desktop ]; then
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN create /usr/local/share/applications/org.gnome.Software.desktop (DBusActivatable=false)"
        else
            local sw_content
            sw_content=$(sed 's/^DBusActivatable=true$/DBusActivatable=false/' /usr/share/applications/org.gnome.Software.desktop)
            write_managed_file "/usr/local/share/applications/org.gnome.Software.desktop" "0644" "root:root" "${sw_content}
"
        fi
    fi

    # 6. XDG Autostart overrides for user ubuntu
    say "--- 6. XDG autostart overrides ---"
    local autostart_dir="/home/${SESSION_USER}/.config/autostart"
    if [ "$DRY_RUN" = "0" ] && [ ! -d "$autostart_dir" ]; then
        mkdir -p "$autostart_dir"
        chown "${SESSION_USER}:${SESSION_USER}" "$autostart_dir"
        chmod 0755 "$autostart_dir"
    fi
    local d
    for d in "${XDG_AUTOSTART_HIDE[@]}"; do
        if [ -f "/etc/xdg/autostart/${d}" ]; then
            local dst="${autostart_dir}/${d}"
            write_managed_file "$dst" "0644" "${SESSION_USER}:${SESSION_USER}" \
"[Desktop Entry]
Type=Application
Name=Disabled by u2604-perf-trim
Hidden=true
"
        fi
    done

    # 7. GNOME Shell / Mutter / PanVK allocator & keepalive tuning
    # NOTE (T60): MALLOC_ARENA_MAX is intentionally left UNSET on gnome-shell
    # to avoid glibc arena lock contention at 120 Hz. Only background
    # xdg-desktop-portal* services cap MALLOC_ARENA_MAX=2 below.
    say "--- 7. GNOME Shell / Mutter / PanVK memory & keepalive ---"
    local gs_dropin
    gs_dropin="[Service]
Environment=MALLOC_TRIM_THRESHOLD_=1048576
Environment=MESA_SHADER_CACHE_MAX_SIZE=2G
Environment=ANLAND_IDLE_KEEPALIVE_MS=${ANLAND_KEEPALIVE_MS}
"
    write_managed_file "/etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf" "0644" "root:root" "$gs_dropin"

    local portal_dropin
    portal_dropin="[Service]
Environment=MALLOC_ARENA_MAX=2
Environment=MALLOC_TRIM_THRESHOLD_=131072
Environment=MALLOC_MMAP_THRESHOLD_=131072
"
    local punit
    for punit in xdg-desktop-portal.service xdg-desktop-portal-gnome.service xdg-desktop-portal-gtk.service; do
        if unit_exists_usr "$punit"; then
            write_managed_file "/etc/systemd/user/${punit}.d/99-perf-trim.conf" "0644" "root:root" "$portal_dropin"
        fi
    done

    # 8. On-demand Xwayland via u2604-ibus-x11.service trigger alignment
    say "--- 8. On-demand Xwayland (u2604-ibus-x11.service) ---"
    local ibus_svc="/home/${SESSION_USER}/.config/systemd/user/u2604-ibus-x11.service"
    local ibus_def_want="/home/${SESSION_USER}/.config/systemd/user/default.target.wants/u2604-ibus-x11.service"
    local ibus_x11_want="/home/${SESSION_USER}/.config/systemd/user/gnome-session-x11-services-ready.target.wants/u2604-ibus-x11.service"
    if [ "$KEEP_EAGER_XWAYLAND" = "0" ] && [ -f "$ibus_svc" ]; then
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN move u2604-ibus-x11.service from default.target to gnome-session-x11-services-ready.target"
        else
            backup_existing_file "$ibus_def_want"
            backup_existing_file "$ibus_x11_want"
            rm -f "$ibus_def_want"
            mkdir -p "$(dirname "$ibus_x11_want")"
            chown "${SESSION_USER}:${SESSION_USER}" "$(dirname "$ibus_x11_want")"
            ln -sfn "../u2604-ibus-x11.service" "$ibus_x11_want"
            chown -h "${SESSION_USER}:${SESSION_USER}" "$ibus_x11_want"
            write_managed_file "$ibus_svc" "0644" "${SESSION_USER}:${SESSION_USER}" \
"[Unit]
Description=u2604 IBus X11 (XIM) bridge for on-demand Xwayland
After=gnome-session-x11-services-ready.target
PartOf=gnome-session-x11-services-ready.target

[Service]
Type=simple
Environment=GDK_BACKEND=x11
ExecStart=/bin/bash -c 'for i in \$(seq 1 30); do XAUTH=\$(ls -1t /run/user/1000/.mutter-Xwaylandauth* 2>/dev/null | head -n 1); if [ -n \"\$XAUTH\" ] && [ -S /tmp/.X11-unix/X0 ]; then export DISPLAY=:0 XAUTHORITY=\"\$XAUTH\" GDK_BACKEND=x11; exec /usr/libexec/ibus-x11; fi; sleep 1; done; exit 0'
Restart=on-failure
RestartSec=3

[Install]
WantedBy=gnome-session-x11-services-ready.target
"
            say "Aligned u2604-ibus-x11.service to gnome-session-x11-services-ready.target"
        fi
    fi

    # 9. snappy-swipe@u2604 1s timer -> 30s
    say "--- 9. snappy-swipe@u2604 1s timer -> 30s ---"
    local snappy_js="/home/${SESSION_USER}/.local/share/gnome-shell/extensions/snappy-swipe@u2604/extension.js"
    if [ -f "$snappy_js" ]; then
        if grep -q 'GLib\.timeout_add_seconds(GLib\.PRIORITY_DEFAULT, 1,' "$snappy_js"; then
            if [ "$DRY_RUN" = "1" ]; then
                say "DRY-RUN throttle snappy-swipe@u2604 state timer from 1s to 30s in $snappy_js"
            else
                backup_existing_file "$snappy_js"
                sed 's/GLib\.timeout_add_seconds(GLib\.PRIORITY_DEFAULT, 1,/GLib.timeout_add_seconds(GLib.PRIORITY_DEFAULT, 30,/' "$snappy_js" > "${snappy_js}.perftrim-new"
                chown "${SESSION_USER}:${SESSION_USER}" "${snappy_js}.perftrim-new"
                chmod 0644 "${snappy_js}.perftrim-new"
                mv -f "${snappy_js}.perftrim-new" "$snappy_js"
                say "Throttled snappy-swipe@u2604 timer 1s -> 30s"
            fi
        else
            say "snappy-swipe@u2604 timer already throttled or different pattern; skipping"
        fi
    fi

    # 10. GNOME gsettings idle-redraw reductions
    say "--- 10. GNOME gsettings idle-redraw reductions ---"
    local gkeys=(
        "org.gnome.desktop.interface:clock-show-seconds:false"
        "org.gnome.desktop.interface:cursor-blink:false"
    )
    # Animations are preserved by default (matching the stock x86 GNOME
    # workspace-switch pace); only an explicit --disable-animations turns them
    # off.  T35 originally defaulted this to false, which collapsed the 3-finger
    # workspace settle to 0 ms.
    if [ "$KEEP_ANIMATIONS" = "0" ]; then
        gkeys+=("org.gnome.desktop.interface:enable-animations:false")
    fi
    local item schema key target_val cur_val
    for item in "${gkeys[@]}"; do
        IFS=':' read -r schema key target_val <<< "$item"
        cur_val=$(run_user_dbus "gsettings get ${schema} ${key}")
        if [ -z "$cur_val" ]; then
            warn "Cannot read gsetting ${schema} ${key} (session bus unavailable?); skipping"
            continue
        fi
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN gsettings set ${schema} ${key} ${target_val} (current=${cur_val})"
        else
            if ! manifest_has "gsetting" "${schema}:${key}"; then
                record_manifest "gsetting" "${schema}:${key}" "$cur_val" "$target_val"
            fi
            run_user_dbus "gsettings set ${schema} ${key} ${target_val}"
            say "Set gsetting ${schema} ${key} = ${target_val} (was ${cur_val})"
        fi
    done

    # 11. u2604-volume-sync poll & 0.25s spin elimination
    say "--- 11. u2604-volume-sync wakeup optimization ---"
    local vs_bin="/usr/local/bin/u2604-volume-sync"
    if [ -f "$vs_bin" ]; then
        if [ "$DRY_RUN" = "1" ]; then
            say "DRY-RUN optimize $vs_bin (POLL_INTERVAL=${VOLSYNC_POLL}s, wakeup-fd select instead of 0.25s loop)"
        else
            backup_existing_file "$vs_bin"
            python3 - "$vs_bin" "$VOLSYNC_POLL" <<'PYVS'
import os, py_compile, sys

path = sys.argv[1]
default_poll = sys.argv[2]

with open(path, "r", encoding="utf-8") as f:
    src = f.read()

changed = False

old_poll = "POLL_INTERVAL = 2.0        # HyperOS -> Ubuntu poll period (seconds)"
new_poll = f'POLL_INTERVAL = float(os.environ.get("U2604_VOLSYNC_POLL", "{default_poll}"))  # HyperOS -> Ubuntu poll period (seconds)'
if old_poll in src:
    src = src.replace(old_poll, new_poll, 1)
    changed = True

old_sel_init = """        sel = selectors.DefaultSelector()
        self.spawn_subscribe()
        if self.subscribe_proc:
            # select() on the raw fd: no Python-level buffering can hide data from it.
            sel.register(self.subscribe_proc.stdout.fileno(),
                         selectors.EVENT_READ, "pactl")"""

new_sel_init = """        sel = selectors.DefaultSelector()
        wake_r, wake_w = socket.socketpair()
        wake_r.setblocking(False)
        wake_w.setblocking(False)
        signal.set_wakeup_fd(wake_w.fileno(), warn_on_full_buffer=False)
        sel.register(wake_r.fileno(), selectors.EVENT_READ, "wakeup")
        self.spawn_subscribe()
        if self.subscribe_proc:
            # select() on the raw fd: no Python-level buffering can hide data from it.
            sel.register(self.subscribe_proc.stdout.fileno(),
                         selectors.EVENT_READ, "pactl")"""

if old_sel_init in src:
    src = src.replace(old_sel_init, new_sel_init, 1)
    changed = True

old_timeout = "            timeout = max(0.0, min(self.next_poll, now + 0.25) - now)"
new_timeout = """            deadline = self.next_poll
            if self.pending_event_at and self.pending_event_at < deadline:
                deadline = self.pending_event_at
            timeout = max(0.0, deadline - now)"""
if old_timeout in src:
    src = src.replace(old_timeout, new_timeout, 1)
    changed = True

old_loop = """            for key, _ in sel.select(timeout):
                saw_event, eof = self._drain_subscribe(key.fd)"""
new_loop = """            for key, _ in sel.select(timeout):
                if key.data == "wakeup":
                    try:
                        os.read(key.fd, 64)
                    except OSError:
                        pass
                    continue
                saw_event, eof = self._drain_subscribe(key.fd)"""
if old_loop in src:
    src = src.replace(old_loop, new_loop, 1)
    changed = True

if changed:
    tmp = path + ".perftrim-new"
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(src)
    py_compile.compile(tmp, doraise=True)
    os.chmod(tmp, 0o755)
    os.replace(tmp, path)
    print("PATCHED_VOLSYNC")
else:
    print("VOLSYNC_UNCHANGED")
PYVS
            run_user_dbus "systemctl --user restart u2604-volume-sync.service 2>/dev/null || true"
        fi
    fi

    # 12. T22 powersave-agent tick & lower GPU idle cap
    say "--- 12. T22 powersave-agent tick & GPU cap ---"
    if unit_exists_sys "u2604-powersave-agent.service"; then
        write_managed_file "/etc/systemd/system/u2604-powersave-agent.service.d/99-perf-trim.conf" "0644" "root:root" \
"[Service]
Environment=U2604_PS_TICK=${POWERSAVE_TICK}
Environment=U2604_PS_GPU_CAP=${cap_hz}
"
        if [ "$DRY_RUN" = "0" ]; then
            systemctl daemon-reload 2>/dev/null || true
            systemctl restart u2604-powersave-agent.service 2>/dev/null || true
        fi
    fi

    # 13. WirePlumber idle suspend + disable unused bluetooth profile
    say "--- 13. WirePlumber 5s idle node suspend & bluetooth monitor off ---"
    write_managed_file "/etc/wireplumber/wireplumber.conf.d/99-perf-trim.conf" "0644" "root:root" \
"# Applied by u2604-perf-trim: disable unused Bluetooth monitor & enforce 5s node suspend
wireplumber.profiles = {
  main = {
    hardware.bluetooth = disabled
  }
}

monitor.alsa.rules = [
  {
    matches = [
      { node.name = \"~.*\" }
    ]
    actions = {
      update-props = {
        session.suspend-timeout-seconds = 5
      }
    }
  }
]
"
    if [ "$DRY_RUN" = "0" ]; then
        run_user_dbus "systemctl --user restart wireplumber.service 2>/dev/null || true"
        systemctl daemon-reload 2>/dev/null || true
        run_user_dbus "systemctl --user daemon-reload 2>/dev/null || true"
    fi

    if [ "$DRY_RUN" = "0" ] && [ "$RESTART_DESKTOP" = "1" ]; then
        restart_desktop_clean
    elif [ "$DRY_RUN" = "0" ]; then
        say "Apply complete! Run with --restart-desktop (or restart desktop-session.service) so gnome-shell picks up allocator/Xwayland/extension changes."
    fi
}

restart_desktop_clean() {
    say "Cleanly restarting desktop-session.service..."
    run_user_dbus "systemctl --user stop gnome-session.target org.gnome.Shell@ubuntu.service 2>/dev/null || true"
    systemctl stop desktop-session.service 2>/dev/null || true
    local _i
    for _i in $(seq 1 20); do
        pgrep -x gnome-shell >/dev/null 2>&1 || break
        sleep 0.25
    done
    sleep 0.5
    systemctl start desktop-session.service
    for _i in $(seq 1 30); do
        pgrep -x gnome-shell >/dev/null 2>&1 && break
        sleep 0.5
    done
    say "desktop-session.service state: $(systemctl is-active desktop-session.service 2>/dev/null || true)"
}

do_rollback() {
    require_root
    [ -L "$ACTIVE_LINK" ] || die "no active perf-trim backup found at $ACTIVE_LINK"
    BACKUP_DIR=$(readlink -f "$ACTIVE_LINK")
    MANIFEST="${BACKUP_DIR}/manifest.tsv"
    [ -f "$MANIFEST" ] || die "missing manifest: $MANIFEST"

    say "Rolling back from snapshot: $BACKUP_DIR"

    # Reverse order rollback so symlinks/files/services restore cleanly
    while IFS=$'\t' read -r kind target arg1 arg2; do
        [ -n "$kind" ] || continue
        case "$kind" in
            gsetting)
                local schema=${target%%:*}
                local key=${target#*:}
                run_user_dbus "gsettings set ${schema} ${key} ${arg1}"
                say "Restored gsetting ${schema} ${key} = ${arg1}"
                ;;
            file_new)
                if [ -e "$target" ] || [ -L "$target" ]; then
                    rm -f "$target"
                    say "Removed added file: $target"
                fi
                ;;
            file_mod)
                local bsrc="${BACKUP_DIR}/${arg2}"
                if [ ! -e "$bsrc" ] && [ ! -L "$bsrc" ]; then
                    warn "Backup missing for $target ($bsrc); checking .bak-pre-perftrim"
                    bsrc="${target}.bak-pre-perftrim"
                fi
                if [ -e "$bsrc" ] || [ -L "$bsrc" ]; then
                    mkdir -p "$(dirname "$target")"
                    rm -f "$target"
                    cp -a "$bsrc" "$target"
                    if [ "$arg1" != "symlink" ] && [ -f "$target" ]; then
                        local got
                        got=$(sha256sum "$target" | awk '{print $1}')
                        if [ "$got" != "$arg1" ]; then
                            die "sha256 mismatch restoring $target (expected $arg1, got $got)"
                        fi
                    fi
                    rm -f "${target}.bak-pre-perftrim"
                    say "Restored original file: $target"
                else
                    warn "No backup found for $target"
                fi
                ;;
            sys_unit)
                systemctl unmask "$target" >/dev/null 2>&1 || true
                if [ "$arg1" = "enabled" ]; then
                    systemctl enable "$target" >/dev/null 2>&1 || true
                fi
                if [ "$arg2" = "active" ]; then
                    systemctl start "$target" 2>/dev/null || true
                fi
                say "Restored system unit: $target (enabled=$arg1 active=$arg2)"
                ;;
            sys_timer)
                if [ "$arg1" = "enabled" ]; then
                    systemctl enable "$target" >/dev/null 2>&1 || true
                fi
                if [ "$arg2" = "active" ]; then
                    systemctl start "$target" 2>/dev/null || true
                fi
                say "Restored system timer: $target (enabled=$arg1 active=$arg2)"
                ;;
        esac
    done < <(tac "$MANIFEST")

    # Clean empty perf-trim drop-in directories if we emptied them
    rmdir "$(dirname "$COREDUMP_CONF")" 2>/dev/null || true
    rmdir /etc/systemd/user/org.gnome.Shell@ubuntu.service.d 2>/dev/null || true
    rmdir /etc/systemd/user/xdg-desktop-portal*.service.d 2>/dev/null || true
    rmdir /etc/systemd/system/u2604-powersave-agent.service.d 2>/dev/null || true

    systemctl daemon-reload 2>/dev/null || true
    systemctl restart systemd-journald 2>/dev/null || true
    systemctl restart u2604-powersave-agent.service 2>/dev/null || true
    run_user_dbus "systemctl --user daemon-reload 2>/dev/null || true"
    run_user_dbus "systemctl --user restart wireplumber.service u2604-volume-sync.service 2>/dev/null || true"

    rm -f "$ACTIVE_LINK"
    if [ "$PURGE_BACKUP" = "1" ]; then
        rm -rf "$BACKUP_DIR"
        say "Purged backup directory: $BACKUP_DIR"
    else
        say "Backup preserved at: $BACKUP_DIR"
    fi

    if [ "$RESTART_DESKTOP" = "1" ]; then
        restart_desktop_clean
    else
        say "Rollback complete! Pass --restart-desktop (or restart desktop-session.service) to reload gnome-shell."
    fi
}

do_status() {
    echo "=== u2604-perf-trim status ==="
    if [ -L "$ACTIVE_LINK" ]; then
        echo "Snapshot   : $(readlink -f "$ACTIVE_LINK")"
    else
        echo "Snapshot   : (none / stock)"
    fi
    echo "Journald   : $([ -f /etc/systemd/journald.conf.d/99-perf-trim.conf ] && echo APPLIED || echo STOCK)"
    echo "Coredump   : $([ -f "$COREDUMP_CONF" ] && echo SUPPRESSED || echo STOCK)"
    echo "Shell env  : $([ -f /etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf ] && echo APPLIED || echo STOCK)"
    echo "WirePlumber: $([ -f /etc/wireplumber/wireplumber.conf.d/99-perf-trim.conf ] && echo APPLIED || echo STOCK)"
    echo "Powersave  : $([ -f /etc/systemd/system/u2604-powersave-agent.service.d/99-perf-trim.conf ] && echo APPLIED || echo STOCK)"
    if [ -f /etc/PackageKit/PackageKit.conf ]; then
        echo "PackageKit : $(grep -E '^ShutdownTimeout=' /etc/PackageKit/PackageKit.conf || echo STOCK)"
    fi
    if [ -f /usr/local/bin/u2604-volume-sync ]; then
        echo "VolSync    : $(grep -q 'U2604_VOLSYNC_POLL' /usr/local/bin/u2604-volume-sync && echo APPLIED || echo STOCK)"
    fi
    local masked_sys=0 u
    for u in "${SYSTEM_MASK_UNITS[@]}"; do
        [ "$(systemctl is-enabled "$u" 2>/dev/null | head -n 1 || true)" = "masked" ] && masked_sys=$((masked_sys + 1))
    done
    local masked_usr=0
    for u in "${USER_MASK_UNITS[@]}"; do
        [ -L "/etc/systemd/user/${u}" ] && [ "$(readlink "/etc/systemd/user/${u}")" = "/dev/null" ] && masked_usr=$((masked_usr + 1))
    done
    echo "Masked sys : $masked_sys / ${#SYSTEM_MASK_UNITS[@]}"
    echo "Masked usr : $masked_usr / ${#USER_MASK_UNITS[@]}"
    echo "Xwayland   : $(pgrep -x Xwayland >/dev/null 2>&1 && echo RUNNING || echo NOT_RUNNING)"
    echo "Running sys: $(systemctl list-units --type=service --state=running --no-legend 2>/dev/null | wc -l)"
    echo "Running usr: $(run_user_dbus 'systemctl --user list-units --type=service --state=running --no-legend | wc -l')"
}

case "$ACTION" in
    dry-run)  do_apply ;;
    apply)    do_apply ;;
    rollback) do_rollback ;;
    status)   do_status ;;
esac

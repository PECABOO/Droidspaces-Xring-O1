#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# u2604-upgrade-to-v129.sh — non-destructive in-place upgrader that upgrades
# an existing Ubuntu 26.04 XRING O1 ubuntu2604 container from v1.1.0, v1.2.0,
# v1.2.1, v1.2.2, v1.2.3, v1.2.4, v1.2.5, v1.2.6, v1.2.7, or v1.2.8 directly to
# v1.2.9 without touching /home/ubuntu user data, credentials,
# hostname/machine-id, or user-installed packages.
#
# Usage:
#   sudo bash u2604-upgrade-to-v129.sh [--dry-run | --apply | --rollback | --status]
#                                      [--root <dir>] [--skip-perf-trim] [--skip-ux-polish]
#
# Modes:
#   --dry-run   verify payload, detect version, print the exact plan; writes nothing
#   --apply     perform the atomic, backed-up in-place upgrade (idempotent)
#   --rollback  restore the exact pre-upgrade state from the backup (repeatable)
#   --status    read-only version / stamp / backup summary
#
# Safety:
#   * /opt/u2604-* stacks are swapped with same-filesystem rename(2) after
#     staging a sibling <dir>.new.<pid>; old directories move intact into
#     /var/backups/u2604-upgrade-pre-v129/opt/.
#   * T64 PanVK libs (lib/ from u2604-mesa-t64-exp.tar.zst) are installed into
#     /opt/u2604-panvk/lib via that atomic stack swap; libXxf86vm.so* /
#     libxcb-glx.so* symlinks are preserved and the old lib tree is copied to
#     /opt/u2604-panvk/backup/lib-pre-v129/.
#   * The live container stops systemd units only (no pkill -f / killall) and
#     refuses to touch stacks or libmutter while /proc/[0-9]*/maps still shows
#     a mapped /opt/u2604-* or libmutter-18.so object.
#   * T59/v1.2.9 libmutter-18.so.0.0.0 (9 patches) and mutter-18/libmutter-clutter-18.so.0.0.0
#     are replaced only when mutter dpkg version is 50.x and the existing
#     SONAME matches; old copies are kept under /opt/u2604-panvk/backup/
#     (never sibling .bak files in /usr/lib/aarch64-linux-gnu, so ldconfig
#     never repoints libmutter-18.so.0) and ldconfig runs after replacement.
#   * v1.2.9 highlights:
#       - Native Panfrost GL 4.6 becomes the default desktop/routing stack
#         (GPU_STACK=panfrost, GSK_RENDERER=gl, unified /opt/u2604-panvk
#         prefix with /opt/u2604-panfrost-exp fallback); panvk/Zink stays
#         available via `u2604-gpu-stack panvk` / `panvk-run`.
#       - Safe /etc/ubuntu2604-desktop.conf migration: only the active
#         GPU_STACK=panvk (or missing GPU_STACK) line is rewritten to
#         panfrost, DESKTOP_SESSION and every other line are preserved, the
#         prior file is backed up and --rollback restores it verbatim.
#         An explicit GPU_STACK=bridge (or any other custom value) is kept.
#       - Updated ubuntu2604-desktop-session, u2604-gpu-stack, panfrost-run,
#         panvk-run, u2604-gpu-diag, /usr/bin/Xwayland, wine-mali,
#         wine64-box, wine-u2604, steam-panvk, u2604-install-steam and
#         /usr/local/share/u2604/container.config.template.
#       - T86 Part 4 VA-API hardware encode: updated u2604_drv_video.so
#         (VAEntrypointEncSlice + HEVC surface dimensions + Android 17 CQP
#         quality mapping in host u2604-vencd) and libu2604_dri_render.so
#         installed to both /usr/lib/aarch64-linux-gnu/ and /usr/local/lib/.
#       - New OBS VA-API wrappers /usr/local/bin/u2604-obs and
#         /usr/local/bin/obs (renderD128 -> /dev/dri/card0 shim +
#         LIBVA_DRIVER_NAME=u2604).
#       - Atomic temp-file + rename replacement of u2604_drv_video.so,
#         libu2604_dri_render.so, /usr/bin/Xwayland and all new scripts (safe
#         for live mapped objects; same pattern as v1.2.8).
#       - A-repo Mesa patchset mirror adds
#         patches-kbase-20261218/0007-panfrost-defensive-tile-range-fault-hardening.patch
#         for future Mesa rebuilds (shipped Mesa 6-patch binaries unchanged).
#   * T74 Phase 2 VA-API (u2604_drv_video.so, libu2604_dri_render.so,
#     /etc/profile.d/u2604-vaapi.sh), updated u2604-electron-run, new
#     u2604-electron-autowrap + APT hook
#     /etc/apt/apt.conf.d/99-u2604-electron-autowrap + systemd.path units
#     (/etc/systemd/system/u2604-electron-autowrap.path and the user copy)
#     are installed from the payload with backup & rollback support.
#   * Obsolete /etc/systemd/system/home-ubuntu-sdcard.mount is removed (with
#     backup) only when /home/ubuntu/sdcard is already a symlink.
#   * /etc/systemd/system/desktop-session.service.d/30-self-heal.conf (0644 root:root)
#     is installed from the payload with backup & rollback support.
#   * Existing /etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf
#     (or the per-user copy under /home/ubuntu/.config/) is refreshed to the T60
#     allocator/cache settings with backup & rollback support.
#   * Existing user extensions other than the three u2604 UUIDs shipped in
#     payload/rootfs/usr/share/gnome-shell/extensions/ are never touched.
#   * Legacy v1.1.0 /opt/mali-stack and u2604-mali-bridge units are moved to
#     the backup root. Legacy systemd USER_NS drop-ins are removed only when
#     a safe PIDFD_GET_USER_NAMESPACE probe succeeds.
#   * Backups live under <root>/var/backups/u2604-upgrade-pre-v129/ and are
#     never clobbered by an idempotent second --apply.
set -euo pipefail

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
PROG=$(basename "$0")
PAYLOAD_SRC="${U2604_UPGRADE_PAYLOAD:-$HERE/payload}"
PAYLOAD_ROOT="$PAYLOAD_SRC/rootfs"
MANIFEST_SRC="$PAYLOAD_SRC/manifest.tsv"

MODE=""
ROOT_ARG="/"
SKIP_PERF_TRIM=0
SKIP_UX_POLISH=0
DRY_RUN=0
ROOT="/"
IS_LIVE=1
DETECTED="unknown"
FROM_VERSION="unknown"
BACKUP_ROOT=""
STATE_FILE=""
MANIFEST_FILE=""
STAMP=""
MUTTER_GUARD_REASON=""
MUTTER_VERSION_DETECTED=""
PERF_TRIM_OWN=0
PERF_TRIM_PRE_BACKUP=""
UX_POLISH_RAN=0
CHANGED_FILES=0

OPT_STACKS=(u2604-panvk u2604-panfrost-exp u2604-xwayland-kbase u2604-box64-exp)
MUTTER_DIR_REL="usr/lib/aarch64-linux-gnu"
MUTTER_REL="$MUTTER_DIR_REL/libmutter-18.so.0.0.0"
CLUTTER_REL="$MUTTER_DIR_REL/mutter-18/libmutter-clutter-18.so.0.0.0"
PANVK_BACKUP_REL="opt/u2604-panvk/backup"
SDCARD_MOUNT_REL="etc/systemd/system/home-ubuntu-sdcard.mount"
DESKTOP_CONF_REL="etc/ubuntu2604-desktop.conf"

usage() {
    cat <<'EOF'
u2604-upgrade-to-v129.sh — non-destructive in-place upgrader (v1.1.0 / v1.2.0 / v1.2.1 / v1.2.2 / v1.2.3 / v1.2.4 / v1.2.5 / v1.2.6 / v1.2.7 / v1.2.8 -> v1.2.9)

Usage:
  sudo bash u2604-upgrade-to-v129.sh [--dry-run | --apply | --rollback | --status]
                                     [--root <dir>] [--skip-perf-trim] [--skip-ux-polish]

Modes (choose one):
  --dry-run           Print the complete plan; writes nothing
  --apply             Apply the upgrade (idempotent, backed up, atomic stacks)
  --rollback          Restore the exact pre-upgrade state (safe to repeat)
  --status            Show detected version, release stamp and backup state

Options:
  --root <dir>        Target root filesystem (default: /; live container)
  --skip-perf-trim    Do not run u2604-perf-trim.sh --apply
  --skip-ux-polish    Do not run u2604-tablet-ux-polish.sh --apply
  -h, --help          Show this help
EOF
}

die()  { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
warn() { printf '%s: warning: %s\n' "$PROG" "$*" >&2; }
say()  { printf '%s: %s\n' "$PROG" "$*"; }
plan_line() { printf '  PLAN  %s\n' "$*"; }

while [ "$#" -gt 0 ]; do
    case "$1" in
        --dry-run)        MODE="dry-run"; DRY_RUN=1; shift ;;
        --apply)          MODE="apply"; shift ;;
        --rollback)       MODE="rollback"; shift ;;
        --status)         MODE="status"; shift ;;
        --root)
            [ "$#" -ge 2 ] || die "--root requires a directory"
            ROOT_ARG=$2
            shift 2
            ;;
        --root=*)
            ROOT_ARG=${1#--root=}
            shift
            ;;
        --skip-perf-trim) SKIP_PERF_TRIM=1; shift ;;
        --skip-ux-polish) SKIP_UX_POLISH=1; shift ;;
        -h|--help)        usage; exit 0 ;;
        *)                die "unknown argument: $1 (try --help)" ;;
    esac
done

[ -n "$MODE" ] || die "choose one of --dry-run, --apply, --rollback or --status (try --help)"
[ -n "$ROOT_ARG" ] || die "--root must not be empty"
[ -d "$ROOT_ARG" ] || die "root directory does not exist: $ROOT_ARG"

if [ "$ROOT_ARG" = "/" ]; then
    ROOT="/"
    IS_LIVE=1
else
    ROOT=$(CDPATH='' cd -- "$ROOT_ARG" && pwd -P)
    if [ "$ROOT" = "/" ]; then
        IS_LIVE=1
    else
        ROOT=${ROOT%/}
        IS_LIVE=0
    fi
fi

rp() {
    if [ "$IS_LIVE" = 1 ]; then
        printf '%s' "$1"
    else
        printf '%s%s' "$ROOT" "$1"
    fi
}

rel_of() {
    local abs=$1
    if [ "$IS_LIVE" = 1 ]; then
        printf '%s' "${abs#/}"
    else
        printf '%s' "${abs#"$ROOT"/}"
    fi
}

BACKUP_ROOT=$(rp "/var/backups/u2604-upgrade-pre-v129")
STATE_FILE="$BACKUP_ROOT/state"
MANIFEST_FILE="$BACKUP_ROOT/manifest.tsv"
STAMP=$(rp "/etc/u2604-release")

# ---------------------------------------------------------------------------
# Payload verification / version detection

payload_verify() {
    [ -d "$PAYLOAD_ROOT" ] || die "payload root missing: $PAYLOAD_ROOT"
    [ -r "$MANIFEST_SRC" ] || die "payload manifest missing: $MANIFEST_SRC"
    local typ val rel p got
    while IFS=$'\t' read -r typ val rel; do
        [ -n "$typ" ] || continue
        case "$rel" in
            ""|/*|*..*) die "unsafe path in payload manifest: '$rel'" ;;
        esac
        p="$PAYLOAD_ROOT/$rel"
        case "$typ" in
            f)
                [ -f "$p" ] || die "payload file missing: $rel"
                got=$(sha256sum -- "$p" | awk '{print $1}')
                [ "$got" = "$val" ] || die "payload checksum mismatch: $rel"
                ;;
            l)
                [ -L "$p" ] || die "payload symlink missing: $rel"
                got=$(readlink -- "$p")
                [ "$got" = "$val" ] || die "payload symlink target mismatch: $rel"
                ;;
            *) die "unknown payload manifest entry type '$typ' for $rel" ;;
        esac
    done < "$MANIFEST_SRC"
}

stamp_version() {
    [ -f "$STAMP" ] || return 0
    awk -F= '$1=="VERSION"{print $2; exit}' "$STAMP" 2>/dev/null | tr -d '\r' || true
}

detect_version() {
    local sv
    sv=$(stamp_version || true)
    case "$sv" in
        1.1.0) printf 'v1.1.0'; return 0 ;;
        1.2.0) printf 'v1.2.0'; return 0 ;;
        1.2.1) printf 'v1.2.1'; return 0 ;;
        1.2.2) printf 'v1.2.2'; return 0 ;;
        1.2.3) printf 'v1.2.3'; return 0 ;;
        1.2.4) printf 'v1.2.4'; return 0 ;;
        1.2.5) printf 'v1.2.5'; return 0 ;;
        1.2.6) printf 'v1.2.6'; return 0 ;;
        1.2.7) printf 'v1.2.7'; return 0 ;;
        1.2.8) printf 'v1.2.8'; return 0 ;;
        1.2.9) printf 'v1.2.9'; return 0 ;;
    esac
    if [ -x "$(rp /usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard)" ] && [ -f "$(rp /usr/local/bin/u2604-electron-run)" ] && [ -d "$(rp /opt/u2604-box64-exp)" ]; then
        printf 'v1.2.2'
        return 0
    fi
    if [ -f "$(rp /usr/local/bin/u2604-electron-run)" ] && [ -d "$(rp /opt/u2604-box64-exp)" ]; then
        printf 'v1.2.1'
        return 0
    fi
    if [ -d "$(rp /opt/u2604-panfrost-exp)" ] && [ -d "$(rp /opt/u2604-xwayland-kbase)" ] && [ -d "$(rp /opt/u2604-box64-exp)" ]; then
        printf 'v1.2.0'
        return 0
    fi
    if [ -d "$(rp /opt/u2604-panvk)" ] || [ -e "$(rp /etc/ubuntu2604-touchpad.conf)" ]; then
        printf 'v1.1.0'
        return 0
    fi
    printf 'unknown'
}

print_summary() {
    printf '=== u2604 in-place upgrader -> v1.2.9 ===\n'
    if [ "$IS_LIVE" = 1 ]; then
        printf 'Root           : / (live container)\n'
    else
        printf 'Root           : %s (offline target)\n' "$ROOT"
    fi
    printf 'Detected       : %s\n' "$DETECTED"
    printf 'Target         : v1.2.9\n'
    printf 'Payload        : %s\n' "$PAYLOAD_SRC"
    printf 'Backup root    : %s\n' "$BACKUP_ROOT"
}

# ---------------------------------------------------------------------------
# Backup helpers / manifest

state_get() {
    local key=$1
    [ -f "$STATE_FILE" ] || return 0
    awk -F= -v k="$key" '$1==k {sub(/^[^=]*=/, ""); print; exit}' "$STATE_FILE" 2>/dev/null || true
}

manifest_has_entry() {
    [ -f "$MANIFEST_FILE" ] || return 1
    awk -F'\t' -v k="$1" -v v="$2" '$1==k && $2==v {f=1} END {exit(f?0:1)}' "$MANIFEST_FILE"
}

record() {
    printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$4" >> "$MANIFEST_FILE"
}

ensure_backup_subdir() {
    local rel=$1
    mkdir -p -- "$BACKUP_ROOT/$rel"
    if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -eq 0 ]; then
        chown 0:0 "$BACKUP_ROOT/$rel" 2>/dev/null || true
    fi
}

ensure_dir_rel() {
    local rel=${1%/}
    [ -n "$rel" ] || return 0
    local abs
    abs=$(rp "/$rel")
    if [ -d "$abs" ]; then
        return 0
    fi
    if [ -e "$abs" ] || [ -L "$abs" ]; then
        die "parent path exists but is not a directory: /$rel"
    fi
    local parent=""
    case "$rel" in
        */*) parent=${rel%/*} ;;
    esac
    if [ -n "$parent" ]; then
        ensure_dir_rel "$parent"
    fi
    mkdir -- "$abs"
    if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -eq 0 ]; then
        chown 0:0 "$abs" 2>/dev/null || true
    fi
    record dir "$rel" 0 "-"
}

ensure_parent_for_rel() {
    local rel=$1 parent=""
    case "$rel" in
        */*) parent=${rel%/*} ;;
    esac
    if [ -n "$parent" ]; then
        ensure_dir_rel "$parent"
    fi
}

fix_target_owner() {
    local rel=$1 abs=$2
    [ "$IS_LIVE" = 1 ] || return 0
    [ "$(id -u)" -eq 0 ] || return 0
    case "$rel" in
        home/ubuntu/*)
            local hu hg
            hu=$(stat -c '%u' "$(rp /home/ubuntu)" 2>/dev/null || echo 1000)
            hg=$(stat -c '%g' "$(rp /home/ubuntu)" 2>/dev/null || echo 1000)
            chown -h "$hu:$hg" "$abs" 2>/dev/null || true
            ;;
        *)
            chown -h 0:0 "$abs" 2>/dev/null || true
            ;;
    esac
}

backup_existing_file() {
    local rel=$1
    if manifest_has_entry file "$rel"; then
        return 0
    fi
    local src
    src=$(rp "/$rel")
    if [ -e "$src" ] || [ -L "$src" ]; then
        if [ -d "$src" ] && [ ! -L "$src" ]; then
            die "refusing to back up a directory as a file: /$rel"
        fi
        local brel="pre/$rel"
        local bdir
        bdir=$(dirname -- "$brel")
        ensure_backup_subdir "$bdir"
        cp -a -- "$src" "$BACKUP_ROOT/$brel"
        record file "$rel" 1 "$brel"
    else
        record file "$rel" 0 "-"
    fi
}

payload_matches_target() {
    local rel=$1
    local src="$PAYLOAD_ROOT/$rel" dest
    dest=$(rp "/$rel")
    if [ -L "$src" ]; then
        [ -L "$dest" ] && [ "$(readlink -- "$src")" = "$(readlink -- "$dest")" ]
    else
        [ -f "$dest" ] && [ ! -L "$dest" ] && cmp -s -- "$src" "$dest"
    fi
}

install_payload_entry() {
    local rel=$1
    local src="$PAYLOAD_ROOT/$rel"
    local dest
    dest=$(rp "/$rel")
    if payload_matches_target "$rel"; then
        return 0
    fi
    if [ -d "$dest" ] && [ ! -L "$dest" ]; then
        die "refusing to replace directory with a payload file: /$rel"
    fi
    ensure_parent_for_rel "$rel"
    backup_existing_file "$rel"
    local tmp="${dest}.u2604-new.$$"
    rm -f -- "$tmp"
    cp -a -- "$src" "$tmp"
    fix_target_owner "$rel" "$tmp"
    mv -f -- "$tmp" "$dest"
    CHANGED_FILES=$((CHANGED_FILES + 1))
}

# Safe v1.2.9 migration of /etc/ubuntu2604-desktop.conf:
#   * absent config -> install the payload default (GPU_STACK=panfrost)
#   * existing GPU_STACK=panvk or no active GPU_STACK -> rewrite only the
#     GPU_STACK line to panfrost, preserving DESKTOP_SESSION and every other
#     line; the prior file is backed up once and restored verbatim by --rollback
#   * already GPU_STACK=panfrost -> no-op
#   * explicit non-default stack (bridge/custom) -> leave untouched
apply_desktop_conf_migration() {
    local rel=$DESKTOP_CONF_REL
    local dest src cur_stack cur_sess tmp mode
    dest=$(rp "/$rel")
    src="$PAYLOAD_ROOT/$rel"
    if [ ! -e "$dest" ] && [ ! -L "$dest" ]; then
        if [ "$DRY_RUN" = 1 ]; then
            plan_line "install /$rel (default GPU_STACK=panfrost, DESKTOP_SESSION=gnome)"
        else
            install_payload_entry "$rel"
        fi
        return 0
    fi
    if [ -L "$dest" ] || [ ! -f "$dest" ]; then
        warn "skipping /$rel migration: target is not a regular file"
        return 0
    fi
    cur_stack=$(awk -F= '
        /^[[:space:]]*GPU_STACK=/ {
            v=$2
            for (i=3; i<=NF; i++) v=v "=" $i
            gsub(/^[[:space:]]+|[[:space:]]+$/, "", v)
            print v
            exit
        }
    ' "$dest" 2>/dev/null || true)
    cur_sess=$(awk -F= '
        /^[[:space:]]*DESKTOP_SESSION=/ {
            v=$2
            gsub(/^[[:space:]]+|[[:space:]]+$/, "", v)
            print v
            exit
        }
    ' "$dest" 2>/dev/null || true)
    [ -n "$cur_sess" ] || cur_sess="(unset)"
    case "$cur_stack" in
        panfrost)
            return 0
            ;;
        panvk|"")
            ;;
        *)
            say "preserving explicit GPU_STACK=$cur_stack in /$rel (not migrating)"
            return 0
            ;;
    esac
    if [ "$DRY_RUN" = 1 ]; then
        plan_line "migrate /$rel GPU_STACK=${cur_stack:-<unset>} -> panfrost (preserve DESKTOP_SESSION=$cur_sess; backup kept)"
        return 0
    fi
    if [ ! -f "$src" ]; then
        die "payload desktop config missing: $rel"
    fi
    backup_existing_file "$rel"
    tmp="${dest}.u2604-new.$$"
    rm -f -- "$tmp"
    awk '
        /^[[:space:]]*GPU_STACK=/ {
            if (!done) {
                print "GPU_STACK=panfrost"
                done=1
            }
            next
        }
        { print }
        END {
            if (!done) print "GPU_STACK=panfrost"
        }
    ' "$dest" > "$tmp"
    mode=$(stat -c '%a' "$dest" 2>/dev/null || true)
    if [ -n "$mode" ]; then
        chmod "$mode" -- "$tmp"
    else
        chmod 0644 -- "$tmp"
    fi
    fix_target_owner "$rel" "$tmp"
    mv -f -- "$tmp" "$dest"
    CHANGED_FILES=$((CHANGED_FILES + 1))
    say "migrated /$rel GPU_STACK=${cur_stack:-<unset>} -> panfrost (DESKTOP_SESSION=$cur_sess preserved; backup kept)"
}

tree_digest() {
    local d=$1
    (
        cd -- "$d" || exit 1
        find . -mindepth 1 -printf '%y\t%m\t%p\t%l\n' | LC_ALL=C sort
        find . -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum
    ) | sha256sum | awk '{print $1}'
}

tree_digest_excluding_backup() {
    local d=$1
    (
        cd -- "$d" || exit 1
        find . -mindepth 1 \( -path './backup' -o -path './backup/*' \) -prune -o -printf '%y\t%m\t%p\t%l\n' | LC_ALL=C sort
        find . -mindepth 1 \( -path './backup' -o -path './backup/*' \) -prune -o -type f -print0 | LC_ALL=C sort -z | xargs -0 -r sha256sum
    ) | sha256sum | awk '{print $1}'
}

# ---------------------------------------------------------------------------
# T60 GNOME Shell perf-trim drop-in refresh (existing installs only)

PERF_TRIM_SHELL_DROPINS=(
    "etc/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf"
    "home/ubuntu/.config/systemd/user/org.gnome.Shell@ubuntu.service.d/99-perf-trim.conf"
)
PERF_TRIM_SHELL_KEEPALIVE_DEFAULT="3200"

perf_trim_shell_dropin_content() {
    local existing=$1 keepalive=""
    if [ -f "$existing" ]; then
        keepalive=$(awk '
            /^Environment=ANLAND_IDLE_KEEPALIVE_MS=/ {
                v=$0
                sub(/^Environment=ANLAND_IDLE_KEEPALIVE_MS=/, "", v)
                gsub(/[[:space:]]/, "", v)
                if (v ~ /^[0-9]+$/) { print v; exit }
            }
        ' "$existing" 2>/dev/null || true)
    fi
    [ -n "$keepalive" ] || keepalive="$PERF_TRIM_SHELL_KEEPALIVE_DEFAULT"
    printf '[Service]\nEnvironment=MALLOC_TRIM_THRESHOLD_=1048576\nEnvironment=MESA_SHADER_CACHE_MAX_SIZE=2G\nEnvironment=ANLAND_IDLE_KEEPALIVE_MS=%s\n' "$keepalive"
}

apply_perf_trim_shell_dropin() {
    local rel dest want tmp
    for rel in "${PERF_TRIM_SHELL_DROPINS[@]}"; do
        dest=$(rp "/$rel")
        [ -f "$dest" ] || continue
        want=$(perf_trim_shell_dropin_content "$dest")
        if [ "$(cat -- "$dest" 2>/dev/null)" = "$want" ]; then
            continue
        fi
        if [ "$DRY_RUN" = 1 ]; then
            plan_line "update /$rel to T60 GNOME Shell allocator/cache settings (backup kept)"
            continue
        fi
        ensure_parent_for_rel "$rel"
        backup_existing_file "$rel"
        tmp="${dest}.u2604-new.$$"
        rm -f -- "$tmp"
        printf '%s\n' "$want" > "$tmp"
        chmod 0644 -- "$tmp"
        fix_target_owner "$rel" "$tmp"
        mv -f -- "$tmp" "$dest"
        CHANGED_FILES=$((CHANGED_FILES + 1))
        say "updated /$rel to T60 GNOME Shell allocator/cache settings (backup kept)"
    done
}

# ---------------------------------------------------------------------------
# /opt atomic directory swaps

apply_opt_stacks() {
    local name src dest stage rel brel had_old _p _bn stage_backup
    for name in "${OPT_STACKS[@]}"; do
        src="$PAYLOAD_ROOT/opt/$name"
        dest=$(rp "/opt/$name")
        [ -d "$src" ] || die "payload stack missing: opt/$name"
        if [ "$name" = "u2604-panvk" ]; then
            if [ -d "$dest" ] && [ ! -L "$dest" ] && \
               [ "$(tree_digest "$src")" = "$(tree_digest_excluding_backup "$dest")" ]; then
                continue
            fi
        elif [ -d "$dest" ] && [ ! -L "$dest" ] && [ "$(tree_digest "$src")" = "$(tree_digest "$dest")" ]; then
            continue
        fi
        if [ "$DRY_RUN" = 1 ]; then
            if [ "$name" = "u2604-panvk" ]; then
                plan_line "atomic rename swap /opt/u2604-panvk (T64 lib/ + preserve libXxf86vm.so*/libxcb-glx.so* symlinks; backup /opt/u2604-panvk/backup/lib-pre-v129)"
            else
                plan_line "atomic rename swap /opt/$name (stage /opt/$name.new.<pid> -> backup -> target)"
            fi
            continue
        fi
        ensure_dir_rel "opt"
        stage="${dest}.new.$$"
        rm -rf -- "$stage"
        cp -a -- "$src" "$stage"
        if [ "$name" = "u2604-panvk" ]; then
            stage_backup="$stage/backup"
            mkdir -p -- "$stage_backup"
            if [ -d "$dest/backup" ]; then
                cp -a -- "$dest/backup/." "$stage_backup/"
            fi
            if [ -d "$dest/lib" ] && [ ! -e "$stage_backup/lib-pre-v129" ]; then
                mkdir -p -- "$stage_backup/lib-pre-v129"
                cp -a -- "$dest/lib/." "$stage_backup/lib-pre-v129/"
            fi
            if [ -d "$dest/lib" ]; then
                shopt -s nullglob
                for _p in "$dest/lib"/libXxf86vm.so* "$dest/lib"/libxcb-glx.so*; do
                    [ -L "$_p" ] || continue
                    _bn=${_p##*/}
                    mkdir -p -- "$stage/lib"
                    ln -sfn -- "$(readlink -- "$_p")" "$stage/lib/$_bn"
                done
                shopt -u nullglob
            fi
        fi
        if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -eq 0 ]; then
            chown -Rh 0:0 "$stage" 2>/dev/null || true
        fi
        rel="opt/$name"
        brel="opt/$name"
        # Recover from an earlier interrupted swap: the old directory was moved
        # into the backup but the staged one never landed and nothing was
        # recorded in manifest.tsv, so put the original back first.
        if [ ! -e "$dest" ] && [ ! -L "$dest" ] && [ -d "$BACKUP_ROOT/$brel" ] \
            && ! manifest_has_entry optdir "$rel"; then
            warn "recovering /opt/$name from an interrupted earlier swap"
            mv -- "$BACKUP_ROOT/$brel" "$dest" || { rm -rf -- "$stage"; die "cannot restore /opt/$name from $BACKUP_ROOT/$brel"; }
        fi
        had_old=0
        if [ -e "$dest" ] || [ -L "$dest" ]; then
            if manifest_has_entry optdir "$rel"; then
                rm -rf -- "$stage"
                die "backup already recorded for /$rel but target still exists; inspect $BACKUP_ROOT or run --rollback"
            fi
            ensure_backup_subdir "opt"
            rm -rf -- "${BACKUP_ROOT:?}/$brel"
            if ! mv -- "$dest" "$BACKUP_ROOT/$brel"; then
                # A cross-device move can fail half way: never leave /opt/$name
                # missing or partial.
                if [ ! -e "$dest" ] && [ -d "$BACKUP_ROOT/$brel" ]; then
                    mv -- "$BACKUP_ROOT/$brel" "$dest" || true
                fi
                rm -rf -- "$stage"
                die "cannot move /opt/$name into the backup (same filesystem and free space required)"
            fi
            had_old=1
        fi
        if ! mv -- "$stage" "$dest"; then
            warn "failed to move staged /opt/$name into place; restoring previous directory"
            if [ "$had_old" = 1 ] && [ -e "$BACKUP_ROOT/$brel" ]; then
                mv -- "$BACKUP_ROOT/$brel" "$dest" || true
            fi
            rm -rf -- "$stage"
            die "atomic swap failed for /opt/$name"
        fi
        # Only now is the swap complete: write the manifest record last so a
        # failed swap never leaves a corrupt/incomplete optdir entry behind.
        if [ "$had_old" = 1 ]; then
            record optdir "$rel" 1 "$brel"
        else
            record optdir "$rel" 0 "-"
        fi
        say "swapped /opt/$name (old directory preserved in backup)"
    done
}

# ---------------------------------------------------------------------------
# Guarded libmutter upgrade

mutter_version() {
    local out=""
    if [ "$IS_LIVE" = 1 ] && command -v dpkg-query >/dev/null 2>&1; then
        out=$(dpkg-query -W -f='${Version}\n' mutter 2>/dev/null | head -n 1 || true)
    fi
    if [ -z "$out" ]; then
        local st
        st=$(rp /var/lib/dpkg/status)
        if [ -f "$st" ]; then
            out=$(awk '
                /^Package: mutter$/ { p=1; next }
                p && /^Version:/ { sub(/^Version:[[:space:]]*/, ""); print; exit }
                p && /^$/ { exit }
            ' "$st" || true)
        fi
    fi
    printf '%s' "$out"
}

soname_of() {
    local f=$1 out=""
    if command -v readelf >/dev/null 2>&1; then
        out=$(readelf -d "$f" 2>/dev/null | sed -n 's/.*(SONAME).*\[\(.*\)\].*/\1/p' | head -n 1 || true)
    fi
    printf '%s' "$out"
}

mutter_guard_check_file() {
    local dest=$1 payload=$2 want_soname=$3
    local ver soname payload_soname
    MUTTER_GUARD_REASON=""
    ver=$(mutter_version)
    MUTTER_VERSION_DETECTED=$ver
    case "$ver" in
        50.*) ;;
        *) MUTTER_GUARD_REASON="mutter dpkg version '$ver' is not 50.x"; return 1 ;;
    esac
    soname=$(soname_of "$dest")
    if [ -z "$soname" ]; then
        if grep -a -q -F "$want_soname" "$dest" 2>/dev/null; then
            soname="$want_soname"
        fi
    fi
    [ "$soname" = "$want_soname" ] || { MUTTER_GUARD_REASON="SONAME '$soname' != $want_soname"; return 1; }
    payload_soname=$(soname_of "$payload")
    if [ -n "$payload_soname" ] && [ "$payload_soname" != "$want_soname" ]; then
        MUTTER_GUARD_REASON="payload SONAME '$payload_soname' != $want_soname"
        return 1
    fi
    return 0
}

mutter_pkg_version_ok() {
    local ver
    MUTTER_GUARD_REASON=""
    ver=$(mutter_version)
    MUTTER_VERSION_DETECTED=$ver
    case "$ver" in
        50.*) return 0 ;;
        *) MUTTER_GUARD_REASON="mutter dpkg version '$ver' is not 50.x"; return 1 ;;
    esac
}

ensure_panvk_backup_dir() {
    local dir
    dir=$(rp "/$PANVK_BACKUP_REL")
    mkdir -p -- "$dir"
    if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -eq 0 ]; then
        chown 0:0 "$dir" 2>/dev/null || true
    fi
}

apply_guarded_lib() {
    local rel=$1 want_soname=$2 backup_name=$3 label=$4
    local src="$PAYLOAD_ROOT/$rel" dest bak btmp tmp
    dest=$(rp "/$rel")
    [ -f "$src" ] || die "payload $label missing: $rel"
    if [ -f "$dest" ] && [ ! -L "$dest" ] && cmp -s -- "$src" "$dest"; then
        if [ "$DRY_RUN" = 1 ]; then
            plan_line "/$rel already matches v1.2.9"
        fi
        return 0
    fi
    if [ -e "$dest" ] || [ -L "$dest" ]; then
        if [ -L "$dest" ] || [ ! -f "$dest" ]; then
            warn "$label target is not a regular file; skipping guarded upgrade"
            return 0
        fi
        if ! mutter_guard_check_file "$dest" "$src" "$want_soname"; then
            warn "skipping guarded $label upgrade: $MUTTER_GUARD_REASON (target left untouched)"
            return 0
        fi
    else
        if ! mutter_pkg_version_ok; then
            warn "skipping guarded $label install: $MUTTER_GUARD_REASON (target left untouched)"
            return 0
        fi
    fi
    if [ "$DRY_RUN" = 1 ]; then
        plan_line "guarded replace /$rel ($label, SONAME $want_soname, mutter ${MUTTER_VERSION_DETECTED}; backup /opt/u2604-panvk/backup/$backup_name)"
        return 0
    fi
    ensure_dir_rel "$(dirname -- "$rel")"
    backup_existing_file "$rel"
    ensure_panvk_backup_dir
    bak="$(rp "/$PANVK_BACKUP_REL")/$backup_name"
    if { [ -e "$dest" ] || [ -L "$dest" ]; } && \
       [ ! -e "$bak" ] && [ ! -L "$bak" ]; then
        btmp="${bak}.tmp.$$"
        rm -f -- "$btmp"
        cp -a -- "$dest" "$btmp"
        if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -eq 0 ]; then
            chown -h 0:0 "$btmp" 2>/dev/null || true
        fi
        mv -f -- "$btmp" "$bak"
    fi
    tmp="${dest}.u2604-new.$$"
    rm -f -- "$tmp"
    cp -a -- "$src" "$tmp"
    fix_target_owner "$rel" "$tmp"
    mv -f -- "$tmp" "$dest"
    CHANGED_FILES=$((CHANGED_FILES + 1))
    say "upgraded $label (guarded; mutter ${MUTTER_VERSION_DETECTED}; backup /opt/u2604-panvk/backup/$backup_name)"
}

run_ldconfig() {
    if [ "$DRY_RUN" = 1 ]; then
        plan_line "run ldconfig to refresh the library cache (no .bak .so files left in /usr/lib/aarch64-linux-gnu)"
        return 0
    fi
    if [ "$IS_LIVE" = 1 ]; then
        if command -v ldconfig >/dev/null 2>&1; then
            if ldconfig; then
                say "ldconfig refreshed library cache"
            else
                warn "ldconfig returned non-zero"
            fi
        else
            warn "ldconfig not found; library cache not refreshed"
        fi
    else
        say "offline --root target: ldconfig is live-only (rerun ldconfig in the container at boot)"
    fi
}

apply_libmutter_and_clutter() {
    apply_guarded_lib "$MUTTER_REL" "libmutter-18.so.0" \
        "libmutter-18.so.0.0.0.pre-v129" "libmutter-18.so.0.0.0"
    apply_guarded_lib "$CLUTTER_REL" "libmutter-clutter-18.so.0" \
        "libmutter-clutter-18.so.0.0.0.pre-v129" "libmutter-clutter-18.so.0.0.0"
    run_ldconfig
}

apply_legacy_so_backup_cleanup() {
    local dir f rel dest
    for dir in "$(rp "/$MUTTER_DIR_REL")" "$(rp "/$MUTTER_DIR_REL/mutter-18")"; do
        [ -d "$dir" ] || continue
        while IFS= read -r f; do
            [ -n "$f" ] || continue
            rel=$(rel_of "$f")
            if [ "$DRY_RUN" = 1 ]; then
                plan_line "move legacy stray .bak file /$rel -> /opt/u2604-panvk/backup/legacy/$rel"
                continue
            fi
            backup_existing_file "$rel"
            ensure_panvk_backup_dir
            dest="$(rp "/$PANVK_BACKUP_REL")/legacy/$rel"
            mkdir -p -- "$(dirname -- "$dest")"
            rm -f -- "$dest"
            mv -- "$f" "$dest"
            CHANGED_FILES=$((CHANGED_FILES + 1))
            say "moved legacy stray .bak from /$rel under /opt/u2604-panvk/backup/legacy/"
        done < <(find "$dir" -maxdepth 1 \( -type f -o -type l \) \
            \( -name 'libmutter*.bak*' -o -name '*.so*.bak*' -o -name '*.bak' \) \
            -print 2>/dev/null)
    done
}

apply_sdcard_mount_cleanup() {
    local sdcard sysdir f rel
    sdcard=$(rp /home/ubuntu/sdcard)
    if [ ! -L "$sdcard" ]; then
        return 0
    fi
    if [ -e "$(rp "/$SDCARD_MOUNT_REL")" ] || [ -L "$(rp "/$SDCARD_MOUNT_REL")" ]; then
        if [ "$DRY_RUN" = 1 ]; then
            plan_line "remove obsolete /$SDCARD_MOUNT_REL (/home/ubuntu/sdcard is a symlink; backup kept)"
        else
            backup_existing_file "$SDCARD_MOUNT_REL"
            rm -f -- "$(rp "/$SDCARD_MOUNT_REL")"
            CHANGED_FILES=$((CHANGED_FILES + 1))
            say "removed obsolete /$SDCARD_MOUNT_REL (/home/ubuntu/sdcard is already a symlink)"
        fi
    fi
    sysdir=$(rp /etc/systemd/system)
    if [ -d "$sysdir" ]; then
        while IFS= read -r f; do
            [ -n "$f" ] || continue
            rel=$(rel_of "$f")
            [ "$rel" = "$SDCARD_MOUNT_REL" ] && continue
            if [ "$DRY_RUN" = 1 ]; then
                plan_line "remove obsolete /$rel (home-ubuntu-sdcard.mount reference)"
            else
                backup_existing_file "$rel"
                rm -f -- "$f"
                CHANGED_FILES=$((CHANGED_FILES + 1))
            fi
        done < <(find "$sysdir" -maxdepth 3 \( -type f -o -type l \) \
            -name 'home-ubuntu-sdcard.mount' \
            ! -path "$sysdir/home-ubuntu-sdcard.mount" -print 2>/dev/null)
    fi
}

# ---------------------------------------------------------------------------
# GNOME extensions

payload_extension_uuids() {
    local base="$PAYLOAD_ROOT/usr/share/gnome-shell/extensions" d
    [ -d "$base" ] || return 0
    for d in "$base"/*; do
        [ -d "$d" ] || continue
        printf '%s\n' "${d##*/}"
    done
}

apply_user_extension_cleanup() {
    local uuid urel uabs brel
    while IFS= read -r uuid; do
        [ -n "$uuid" ] || continue
        urel="home/ubuntu/.local/share/gnome-shell/extensions/$uuid"
        uabs=$(rp "/$urel")
        if [ -e "$uabs" ] || [ -L "$uabs" ]; then
            if manifest_has_entry user_ext "$urel"; then
                continue
            fi
            if [ "$DRY_RUN" = 1 ]; then
                plan_line "backup old user extension $uuid -> backup/user-extensions/${uuid}.bak-pre-v129"
                continue
            fi
            brel="user-extensions/${uuid}.bak-pre-v129"
            ensure_backup_subdir "user-extensions"
            rm -rf -- "${BACKUP_ROOT:?}/$brel"
            mv -- "$uabs" "$BACKUP_ROOT/$brel"
            record user_ext "$urel" 1 "$brel"
            say "backed up old user extension $uuid (system-wide copy now loads)"
        fi
    done < <(payload_extension_uuids)
}

compile_schemas_for_target() {
    local uuid tgt d
    while IFS= read -r uuid; do
        [ -n "$uuid" ] || continue
        tgt=$(rp "/usr/share/gnome-shell/extensions/$uuid")
        if [ "$DRY_RUN" = 1 ]; then
            if [ -d "$PAYLOAD_ROOT/usr/share/gnome-shell/extensions/$uuid/schemas" ] && \
               compgen -G "$PAYLOAD_ROOT/usr/share/gnome-shell/extensions/$uuid/schemas/*.gschema.xml" >/dev/null; then
                plan_line "glib-compile-schemas <root>/usr/share/gnome-shell/extensions/$uuid/schemas"
            fi
            continue
        fi
        [ -d "$tgt" ] || continue
        d=""
        if [ -d "$tgt/schemas" ] && compgen -G "$tgt/schemas/*.gschema.xml" >/dev/null; then
            d="$tgt/schemas"
        elif compgen -G "$tgt/*.gschema.xml" >/dev/null; then
            d="$tgt"
        else
            continue
        fi
        if command -v glib-compile-schemas >/dev/null 2>&1; then
            glib-compile-schemas --strict "$d" || die "glib-compile-schemas failed for $uuid"
        else
            warn "glib-compile-schemas not found; keeping prebuilt gschemas.compiled"
        fi
    done < <(payload_extension_uuids)
}

# ---------------------------------------------------------------------------
# Legacy v1.1.0 migration + safe USER_NS probe

userns_probe() {
    case "${U2604_UPGRADE_USERNS_PROBE:-auto}" in
        1|yes|ok|true) return 0 ;;
        0|no|fail|false) return 1 ;;
    esac
    [ "$IS_LIVE" = 1 ] || return 1
    command -v python3 >/dev/null 2>&1 || return 1
    python3 - <<'PY' >/dev/null 2>&1
import os, fcntl
fd = os.pidfd_open(1)
try:
    ns = fcntl.ioctl(fd, 0xff09, 0)
    try:
        t = fcntl.ioctl(ns, 0xb703, 0)
    finally:
        os.close(ns)
finally:
    os.close(fd)
if t != 0x10000000:
    raise SystemExit(1)
PY
}

move_to_legacy_backup() {
    local kind=$1 rel=$2
    local src brel
    src=$(rp "/$rel")
    brel="legacy/$rel"
    ensure_backup_subdir "legacy"
    mkdir -p -- "$(dirname -- "$BACKUP_ROOT/$brel")"
    if [ -e "$BACKUP_ROOT/$brel" ] || [ -L "$BACKUP_ROOT/$brel" ]; then
        die "legacy backup path already exists: $brel"
    fi
    mv -- "$src" "$BACKUP_ROOT/$brel"
    record "$kind" "$rel" 1 "$brel"
}

apply_legacy() {
    if [ -e "$(rp /opt/mali-stack)" ] || [ -L "$(rp /opt/mali-stack)" ]; then
        if [ "$DRY_RUN" = 1 ]; then
            plan_line "move legacy /opt/mali-stack into backup/legacy/opt/mali-stack"
        elif ! manifest_has_entry legacy_opt "opt/mali-stack"; then
            say "moving legacy /opt/mali-stack into backup"
            move_to_legacy_backup legacy_opt "opt/mali-stack"
        fi
    fi

    local r f rel
    for r in "$(rp /etc/systemd/system)" "$(rp /home/ubuntu/.config/systemd/user)"; do
        [ -d "$r" ] || continue
        while IFS= read -r f; do
            [ -n "$f" ] || continue
            rel=$(rel_of "$f")
            if [ "$DRY_RUN" = 1 ]; then
                plan_line "move legacy unit $rel into backup/legacy/"
            elif ! manifest_has_entry legacy_unit "$rel"; then
                move_to_legacy_backup legacy_unit "$rel"
            fi
        done < <(find "$r" -maxdepth 4 \( -name 'u2604-mali-bridge.service' -o -name '*u2604-mali-bridge*.service' \) -print 2>/dev/null)
    done

    if userns_probe; then
        local sysdir tmpf
        sysdir=$(rp /etc/systemd/system)
        if [ -d "$sysdir" ]; then
            while IFS= read -r f; do
                [ -n "$f" ] || continue
                rel=$(rel_of "$f")
                if [ "$DRY_RUN" = 1 ]; then
                    plan_line "remove legacy USER_NS drop-in $rel (PIDFD_GET_USER_NAMESPACE probe OK)"
                elif ! manifest_has_entry userns_dropin "$rel"; then
                    move_to_legacy_backup userns_dropin "$rel"
                fi
            done < <(find "$sysdir" -maxdepth 4 -type f -name '99-ds-no-exec-directory-idmap.conf' -print 2>/dev/null)
        fi
        tmpf=$(rp /etc/tmpfiles.d/droidspaces-exec-directories.conf)
        if [ -f "$tmpf" ]; then
            rel=$(rel_of "$tmpf")
            if [ "$DRY_RUN" = 1 ]; then
                plan_line "remove legacy tmpfiles $rel (PIDFD_GET_USER_NAMESPACE probe OK)"
            elif ! manifest_has_entry userns_dropin "$rel"; then
                move_to_legacy_backup userns_dropin "$rel"
            fi
        fi
    elif [ "$DRY_RUN" = 1 ]; then
        plan_line "keep legacy systemd USER_NS drop-ins (runtime probe unavailable/not run)"
    else
        say "kernel probe: PIDFD_GET_USER_NAMESPACE unavailable/not run; keeping legacy USER_NS drop-ins"
    fi
}

# ---------------------------------------------------------------------------
# Optional post-install polish/trim scripts

run_ux_polish() {
    local script
    script=$(rp "/usr/local/bin/u2604-tablet-ux-polish.sh")
    [ -f "$script" ] || { warn "u2604-tablet-ux-polish.sh missing; skipping UX polish"; return 0; }
    local bm bm_dir bm_existed=0 bm_dir_existed=0 bm_tmp=""
    bm=$(rp "/home/ubuntu/.config/gtk-3.0/bookmarks")
    bm_dir=$(dirname -- "$bm")
    if [ -d "$bm_dir" ]; then
        bm_dir_existed=1
    fi
    if [ -e "$bm" ] || [ -L "$bm" ]; then
        bm_existed=1
        bm_tmp=$(mktemp "${TMPDIR:-/tmp}/u2604-bm.XXXXXX")
        rm -f -- "$bm_tmp"
        cp -a -- "$bm" "$bm_tmp"
    fi
    say "applying tablet UX polish..."
    local rc=0
    bash "$script" --apply --root "$ROOT" || rc=$?
    if [ "$rc" -ne 0 ]; then
        if [ -n "$bm_tmp" ]; then rm -f -- "$bm_tmp"; fi
        die "u2604-tablet-ux-polish.sh --apply failed (rc=$rc)"
    fi
    # Ironclad rule: never leave user bookmark data modified.
    if [ "$bm_existed" = 1 ]; then
        if [ -n "$bm_tmp" ] && [ -e "$bm_tmp" ]; then
            if ! cmp -s -- "$bm_tmp" "$bm" 2>/dev/null; then
                local t="${bm}.u2604-guard.$$"
                rm -f -- "$t"
                cp -a -- "$bm_tmp" "$t"
                mv -f -- "$t" "$bm"
            fi
        fi
    elif [ -e "$bm" ] || [ -L "$bm" ]; then
        rm -f -- "$bm"
    fi
    if [ -n "$bm_tmp" ]; then rm -f -- "$bm_tmp"; fi
    if [ "$bm_existed" = 0 ] && [ "$bm_dir_existed" = 0 ] && [ -d "$bm_dir" ]; then
        rmdir -- "$bm_dir" 2>/dev/null || true
        rmdir -- "$(dirname -- "$bm_dir")" 2>/dev/null || true
    fi
    return 0
}

run_perf_trim_live() {
    local script link pre="" post=""
    script=$(rp "/usr/local/bin/u2604-perf-trim.sh")
    [ -f "$script" ] || { warn "u2604-perf-trim.sh missing; skipping perf trim"; return 0; }
    link=$(rp "/var/lib/u2604-perf-trim/active-backup")
    if [ -L "$link" ]; then
        pre=$(readlink -f -- "$link" 2>/dev/null || true)
    fi
    say "applying reversible performance trim (animations ON by default)..."
    local rc=0
    bash "$script" --apply || rc=$?
    if [ "$rc" -ne 0 ]; then
        die "u2604-perf-trim.sh --apply failed (rc=$rc); backup at $BACKUP_ROOT remains valid for --rollback"
    fi
    if [ -L "$link" ]; then
        post=$(readlink -f -- "$link" 2>/dev/null || true)
    fi
    if [ -n "$post" ] && [ "$post" != "$pre" ]; then
        PERF_TRIM_OWN=1
        PERF_TRIM_PRE_BACKUP="$pre"
    else
        PERF_TRIM_OWN=0
        PERF_TRIM_PRE_BACKUP="$pre"
    fi
}

# ---------------------------------------------------------------------------
# Live service / mapped library helpers

mapped_pids() {
    local f pid
    for f in /proc/[0-9]*/maps; do
        [ -r "$f" ] || continue
        if grep -E -q '/opt/u2604-[^/]+/|/usr/local/bin/u2604-|libmutter-18\.so' "$f" 2>/dev/null; then
            pid=${f#/proc/}
            pid=${pid%/maps}
            printf '%s\n' "$pid"
        fi
    done | LC_ALL=C sort -u
}

wait_no_live_maps() {
    local n=0 pids=""
    while [ "$n" -lt 50 ]; do
        pids=$(mapped_pids || true)
        if [ -z "$pids" ]; then
            return 0
        fi
        sleep 0.2
        n=$((n + 1))
    done
    warn "live mapped .so files still present in PIDs: $(printf '%s' "$pids" | tr '\n' ' ')"
    return 1
}

run_user_systemctl() {
    local action=$1
    shift
    [ "$IS_LIVE" = 1 ] || return 0
    command -v runuser >/dev/null 2>&1 || return 0
    id ubuntu >/dev/null 2>&1 || return 0
    local u
    for u in "$@"; do
        runuser -u ubuntu -- env HOME=/home/ubuntu USER=ubuntu LOGNAME=ubuntu \
            XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus \
            systemctl --user "$action" "$u" >/dev/null 2>&1 || true
    done
}

run_user_systemctl_daemon_reload() {
    [ "$IS_LIVE" = 1 ] || return 0
    command -v runuser >/dev/null 2>&1 || return 0
    id ubuntu >/dev/null 2>&1 || return 0
    runuser -u ubuntu -- env HOME=/home/ubuntu USER=ubuntu LOGNAME=ubuntu \
        XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus \
        systemctl --user daemon-reload >/dev/null 2>&1 || true
}

# Safety net: once the desktop has been stopped for a live upgrade/rollback, any
# unexpected exit (die, ENOSPC, failed glib-compile-schemas, perf-trim error...)
# must not leave the user on a black screen.
SERVICES_STOPPED=0
DESKTOP_RESTORED=0
restore_desktop_on_exit() {
    local rc=$?
    trap - EXIT
    if [ "$SERVICES_STOPPED" = 1 ] && [ "$DESKTOP_RESTORED" = 0 ]; then
        printf '%s\n' "[upgrade] unexpected exit (rc=$rc) after stopping the desktop; restarting desktop session" >&2
        systemctl start desktop-session.service >/dev/null 2>&1 || true
        systemctl start ubuntu2604-desktop-session.service >/dev/null 2>&1 || true
    fi
    exit "$rc"
}

stop_live_services() {
    [ "$IS_LIVE" = 1 ] || return 0
    if [ "$SERVICES_STOPPED" = 0 ]; then
        SERVICES_STOPPED=1
        trap restore_desktop_on_exit EXIT
    fi
    say "stopping desktop session and u2604 services via systemd (no process-name kills)..."
    systemctl stop desktop-session.service 2>/dev/null || true
    systemctl stop ubuntu2604-desktop-session.service 2>/dev/null || true
    run_user_systemctl stop org.gnome.Shell@ubuntu.service gnome-session.target
    systemctl stop u2604-touchpad-bridge.service 2>/dev/null || true
    systemctl stop u2604-powersave-agent.service 2>/dev/null || true
    systemctl stop u2604-mali-bridge.service 2>/dev/null || true
    systemctl stop u2604-electron-autowrap.path u2604-electron-autowrap.service 2>/dev/null || true
    run_user_systemctl stop u2604-kbd-bridge.service u2604-volume-sync.service u2604-ibus-x11.service u2604-mali-bridge.service u2604-electron-autowrap.path u2604-electron-autowrap.service
    if ! wait_no_live_maps; then
        warn "refusing to modify /opt or libmutter while libraries are mapped"
        systemctl start desktop-session.service 2>/dev/null || true
        die "live mapped .so check failed"
    fi
    say "verified: 0 live mapped /opt/u2604-* or libmutter-18.so objects"
}

live_refresh_after_change() {
    [ "$IS_LIVE" = 1 ] || return 0
    DESKTOP_RESTORED=1
    systemctl daemon-reload >/dev/null 2>&1 || true
    systemctl reset-failed >/dev/null 2>&1 || true
    local u
    for u in desktop-session.service xring-card0.service u2604-touchpad-bridge.service u2604-powersave-agent.service u2604-electron-autowrap.path; do
        [ -f "$(rp "/etc/systemd/system/$u")" ] || continue
        systemctl enable "$u" >/dev/null 2>&1 || true
    done
    run_user_systemctl_daemon_reload
    for u in u2604-kbd-bridge.service u2604-volume-sync.service u2604-electron-autowrap.path; do
        if [ -f "$(rp "/home/ubuntu/.config/systemd/user/$u")" ]; then
            run_user_systemctl enable "$u"
        fi
    done
    if command -v dconf >/dev/null 2>&1; then
        dconf update >/dev/null 2>&1 || warn "dconf update failed"
    fi
    if command -v fc-cache >/dev/null 2>&1; then
        fc-cache -f >/dev/null 2>&1 || warn "fc-cache -f failed"
    fi
    if [ -f "$(rp /etc/systemd/system/desktop-session.service)" ]; then
        systemctl restart desktop-session.service >/dev/null 2>&1 || warn "desktop-session.service restart failed"
    fi
    if [ -f "$(rp /etc/systemd/system/ubuntu2604-desktop-session.service)" ]; then
        systemctl restart ubuntu2604-desktop-session.service >/dev/null 2>&1 || warn "ubuntu2604-desktop-session.service restart failed"
    fi
    for u in u2604-touchpad-bridge.service u2604-powersave-agent.service u2604-electron-autowrap.path; do
        if [ -f "$(rp "/etc/systemd/system/$u")" ]; then
            systemctl start "$u" >/dev/null 2>&1 || true
        fi
    done
    run_user_systemctl start u2604-kbd-bridge.service u2604-volume-sync.service u2604-electron-autowrap.path
    say "desktop-session.service: $(systemctl is-active desktop-session.service 2>/dev/null || true)"
}

# ---------------------------------------------------------------------------
# Backup state / stamp

init_backup_or_resume() {
    local st=""
    if [ -f "$STATE_FILE" ]; then
        st=$(state_get STATE || true)
    fi
    if [ "$st" = "rolled_back" ]; then
        local archive
        archive="${BACKUP_ROOT}.rolledback.$(date -u +%Y%m%dT%H%M%SZ)"
        say "archiving previous rolled-back backup to $archive"
        mv -- "$BACKUP_ROOT" "$archive"
        st=""
    fi
    mkdir -p -- "$BACKUP_ROOT"
    chmod 700 "$BACKUP_ROOT" 2>/dev/null || true
    mkdir -p -- "$BACKUP_ROOT/pre" "$BACKUP_ROOT/opt" "$BACKUP_ROOT/user-extensions" "$BACKUP_ROOT/legacy" "$BACKUP_ROOT/post-upgrade"
    if [ ! -f "$MANIFEST_FILE" ]; then
        : > "$MANIFEST_FILE"
    fi
    if [ -n "$st" ] && [ "$st" != "in_progress" ]; then
        local oldfrom
        oldfrom=$(state_get FROM || true)
        if [ -n "$oldfrom" ]; then FROM_VERSION=$oldfrom; fi
    fi
    [ -n "$FROM_VERSION" ] || FROM_VERSION="$DETECTED"
    write_state "in_progress" 0 0 ""
}

write_state() {
    local st=$1 ux=${2:-0} perf=${3:-0} perfpre=${4:-}
    local tmp="${STATE_FILE}.tmp.$$"
    printf 'STATE=%s\nFROM=%s\nTO=v1.2.9\nTIMESTAMP=%s\nUX_POLISH_RAN=%s\nPERF_TRIM_OWN=%s\nPERF_TRIM_PRE_BACKUP=%s\n' \
        "$st" "$FROM_VERSION" "$(date -u +%Y-%m-%dT%H:%M:%SZ)" "$ux" "$perf" "$perfpre" > "$tmp"
    mv -f -- "$tmp" "$STATE_FILE"
    chmod 600 "$STATE_FILE" 2>/dev/null || true
}

write_stamp() {
    local tmp="${STAMP}.tmp.$$"
    mkdir -p -- "$(dirname -- "$STAMP")"
    {
        printf '# u2604 container release stamp (written by u2604-upgrade-to-v129.sh)\n'
        printf 'VERSION=1.2.9\n'
        printf 'UPGRADED_FROM=%s\n' "$FROM_VERSION"
        printf 'UPGRADED_AT=%s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    } > "$tmp"
    chmod 0644 -- "$tmp"
    fix_target_owner "etc/u2604-release" "$tmp"
    mv -f -- "$tmp" "$STAMP"
}

# ---------------------------------------------------------------------------
# Modes

dry_run_flow() {
    payload_verify
    DETECTED=$(detect_version)
    print_summary
    if [ -f "$STATE_FILE" ] && [ "$(state_get STATE || true)" = "applied" ] && [ "$(stamp_version || true)" = "1.2.9" ]; then
        say "already upgraded to v1.2.9; no changes planned"
        return 0
    fi
    [ "$DETECTED" != "unknown" ] || warn "unknown container version; --apply will refuse until it is recognized"
    local name src dest rel typ val changed=0 uptodate=0
    plan_line "PanVK main@cf5d55b6f4 + 6-patch Mesa libs (incl. upstreamed 0007/0008 + dimensity-9300-fullstack) -> /opt/u2604-panvk/lib (atomic swap; preserve libXxf86vm.so*/libxcb-glx.so* symlinks; backup under /opt/u2604-panvk/backup/)"
    plan_line "mutter-anland 9-patch guarded replace /$MUTTER_REL (#8 X11 HiDPI moveresize + #9 reconnect backoff) + /$CLUTTER_REL (backups under /opt/u2604-panvk/backup/; run ldconfig)"
    plan_line "v1.2.9: Native Panfrost GL 4.6 default desktop/routing + updated GPU wrappers (ubuntu2604-desktop-session, u2604-gpu-stack, panfrost-run, panvk-run, u2604-gpu-diag, /usr/bin/Xwayland, wine-mali, wine64-box, wine-u2604, steam-panvk, u2604-install-steam)"
    plan_line "v1.2.9: new OBS VA-API wrappers /usr/local/bin/u2604-obs + /usr/local/bin/obs; render shim also at /usr/lib/aarch64-linux-gnu/libu2604_dri_render.so"
    plan_line "v1.2.9: updated T86 Part 4 VA-API encode driver /usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so + container.config.template (T17 memory_limit)"
    plan_line "T74 Phase 2 VA-API driver -> /usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so + /usr/lib/aarch64-linux-gnu/libu2604_dri_render.so + /usr/local/lib/libu2604_dri_render.so + /etc/profile.d/u2604-vaapi.sh"
    plan_line "install updated /usr/local/bin/u2604-electron-run (X11 auto HiDPI scale) + /usr/local/bin/u2604-electron-autowrap + APT hook /etc/apt/apt.conf.d/99-u2604-electron-autowrap + systemd.path units (u2604-electron-autowrap.path)"
    plan_line "install updated /etc/systemd/system/u2604-touchpad-bridge.service (Nice=-10)"
    for name in "${OPT_STACKS[@]}"; do
        src="$PAYLOAD_ROOT/opt/$name"
        dest=$(rp "/opt/$name")
        if [ "$name" = "u2604-panvk" ]; then
            if [ -d "$dest" ] && [ ! -L "$dest" ] && [ -d "$src" ] && \
               [ "$(tree_digest "$src")" = "$(tree_digest_excluding_backup "$dest")" ]; then
                plan_line "keep /opt/$name (already matches v1.2.9)"
            else
                plan_line "atomic rename swap /opt/u2604-panvk (T64 lib/ + preserve libXxf86vm.so*/libxcb-glx.so* symlinks; backup /opt/u2604-panvk/backup/lib-pre-v129)"
            fi
        elif [ -d "$dest" ] && [ ! -L "$dest" ] && [ -d "$src" ] && [ "$(tree_digest "$src")" = "$(tree_digest "$dest")" ]; then
            plan_line "keep /opt/$name (already matches v1.2.9)"
        else
            plan_line "atomic rename swap /opt/$name"
        fi
    done
    while IFS=$'\t' read -r typ val rel; do
        [ -n "$typ" ] || continue
        case "$rel" in
            opt/u2604-panvk/*|opt/u2604-panfrost-exp/*|opt/u2604-xwayland-kbase/*|opt/u2604-box64-exp/*) continue ;;
            "$MUTTER_REL"|"$CLUTTER_REL") continue ;;
            "$DESKTOP_CONF_REL") continue ;;
        esac
        dest=$(rp "/$rel")
        if payload_matches_target "$rel"; then
            uptodate=$((uptodate + 1))
        else
            changed=$((changed + 1))
            if [ "$rel" != "etc/u2604-release" ]; then
                plan_line "install /$rel"
            fi
        fi
    done < "$MANIFEST_SRC"
    printf '  ... files: %d to update/install, %d already up-to-date\n' "$changed" "$uptodate"
    apply_desktop_conf_migration

    apply_legacy_so_backup_cleanup
    apply_libmutter_and_clutter
    apply_sdcard_mount_cleanup

    local uuid urel uabs
    while IFS= read -r uuid; do
        [ -n "$uuid" ] || continue
        urel="home/ubuntu/.local/share/gnome-shell/extensions/$uuid"
        uabs=$(rp "/$urel")
        if [ -e "$uabs" ] || [ -L "$uabs" ]; then
            plan_line "backup old user extension $uuid -> backup/user-extensions/${uuid}.bak-pre-v129 (system copy loads)"
        fi
    done < <(payload_extension_uuids)
    plan_line "install 3 system-wide u2604 GNOME extensions + glib-compile-schemas"
    plan_line "install /etc/systemd/system/desktop-session.service.d/30-self-heal.conf (0644 root:root, Restart=always self-heal)"
    plan_line "install /usr/local/lib/systemd/system-generators/u2604-ftun-netns-guard (0755, Layer 2 ftun.ko guard)"
    plan_line "write /etc/u2604-release (VERSION=1.2.9, UPGRADED_FROM=$DETECTED)"
    apply_perf_trim_shell_dropin
    apply_legacy
    if [ "$SKIP_UX_POLISH" = 0 ]; then
        if [ "$IS_LIVE" = 1 ]; then
            plan_line "run u2604-tablet-ux-polish.sh --apply"
        else
            plan_line "run u2604-tablet-ux-polish.sh --apply --root $ROOT"
        fi
    else
        plan_line "skip u2604-tablet-ux-polish.sh (--skip-ux-polish)"
    fi
    if [ "$SKIP_PERF_TRIM" = 0 ]; then
        if [ "$IS_LIVE" = 1 ]; then
            plan_line "run u2604-perf-trim.sh --apply (animations ON)"
        else
            plan_line "skip live-only u2604-perf-trim.sh --apply (offline root)"
        fi
    else
        plan_line "skip u2604-perf-trim.sh (--skip-perf-trim)"
    fi
    if [ "$IS_LIVE" = 1 ]; then
        plan_line "stop desktop-session + u2604 units, assert 0 live mapped /opt/u2604-* & libmutter .so"
        plan_line "systemctl daemon-reload, enable units, dconf update, fc-cache -f, restart desktop-session"
    fi
    return 0
}

apply_flow() {
    payload_verify
    DETECTED=$(detect_version)
    print_summary
    if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -ne 0 ]; then
        die "must run as root on the live container (or pass --root DIR for offline target)"
    fi
    if [ "$DETECTED" = "unknown" ]; then
        die "unknown container version; refusing --apply"
    fi
    if [ -f "$STATE_FILE" ] && [ "$(state_get STATE || true)" = "applied" ] && [ "$(stamp_version || true)" = "1.2.9" ]; then
        say "container is already upgraded to v1.2.9 (backup preserved at $BACKUP_ROOT); nothing to do"
        return 0
    fi
    FROM_VERSION="$DETECTED"
    if [ "$IS_LIVE" = 1 ]; then
        stop_live_services
    fi
    init_backup_or_resume
    backup_existing_file "etc/u2604-release"

    apply_legacy
    apply_opt_stacks
    apply_desktop_conf_migration

    local typ val rel
    while IFS=$'\t' read -r typ val rel; do
        [ -n "$typ" ] || continue
        case "$rel" in
            opt/u2604-panvk/*|opt/u2604-panfrost-exp/*|opt/u2604-xwayland-kbase/*|opt/u2604-box64-exp/*) continue ;;
            "$MUTTER_REL"|"$CLUTTER_REL") continue ;;
            "$DESKTOP_CONF_REL") continue ;;
        esac
        install_payload_entry "$rel"
    done < "$MANIFEST_SRC"
    apply_legacy_so_backup_cleanup
    apply_libmutter_and_clutter
    apply_sdcard_mount_cleanup
    apply_perf_trim_shell_dropin
    apply_user_extension_cleanup
    compile_schemas_for_target
    if [ "$IS_LIVE" = 1 ]; then
        backup_existing_file "etc/dconf/db/local"
    fi

    UX_POLISH_RAN=0
    PERF_TRIM_OWN=0
    PERF_TRIM_PRE_BACKUP=""
    if [ "$SKIP_UX_POLISH" = 0 ]; then
        write_state "in_progress" 1 0 ""
        run_ux_polish
        UX_POLISH_RAN=1
    else
        say "skipping tablet UX polish (--skip-ux-polish)"
    fi
    if [ "$SKIP_PERF_TRIM" = 0 ]; then
        if [ "$IS_LIVE" = 1 ]; then
            if [ -L "$(rp /var/lib/u2604-perf-trim/active-backup)" ]; then
                write_state "in_progress" "$UX_POLISH_RAN" 0 ""
            else
                write_state "in_progress" "$UX_POLISH_RAN" 1 ""
            fi
            run_perf_trim_live
        else
            say "offline --root target: skipping live-only u2604-perf-trim.sh --apply"
        fi
    else
        say "skipping performance trim (--skip-perf-trim)"
    fi

    write_stamp
    if [ "$IS_LIVE" = 1 ]; then
        live_refresh_after_change
    fi
    write_state "applied" "$UX_POLISH_RAN" "$PERF_TRIM_OWN" "$PERF_TRIM_PRE_BACKUP"
    say "upgrade complete: v1.2.9 (from $FROM_VERSION); backup at $BACKUP_ROOT"
    if [ "$CHANGED_FILES" -gt 0 ]; then
        say "installed/updated $CHANGED_FILES payload file(s)"
    fi
}

stash_current() {
    local rel=$1 dest post
    dest=$(rp "/$rel")
    if [ -e "$dest" ] || [ -L "$dest" ]; then
        post="$BACKUP_ROOT/post-upgrade/$rel"
        mkdir -p -- "$(dirname -- "$post")"
        rm -rf -- "$post"
        mv -- "$dest" "$post"
    fi
}

restore_entry() {
    local kind=$1 rel=$2 existed=$3 brel=$4
    local dest pre
    dest=$(rp "/$rel")
    pre="$BACKUP_ROOT/$brel"
    case "$kind" in
        file)
            if [ "$existed" = 1 ]; then
                if [ ! -e "$pre" ] && [ ! -L "$pre" ]; then
                    warn "backup missing: $brel"
                    return 1
                fi
                mkdir -p -- "$(dirname -- "$dest")"
                local tmp="${dest}.u2604-rb.$$"
                rm -f -- "$tmp"
                cp -a -- "$pre" "$tmp"
                mv -f -- "$tmp" "$dest"
            else
                stash_current "$rel"
            fi
            ;;
        optdir|user_ext|legacy_opt|legacy_unit|userns_dropin)
            stash_current "$rel"
            if [ "$existed" = 1 ]; then
                if [ ! -e "$pre" ] && [ ! -L "$pre" ]; then
                    warn "backup missing: $brel"
                    return 1
                fi
                mkdir -p -- "$(dirname -- "$dest")"
                mv -- "$pre" "$dest"
            fi
            ;;
        *)
            warn "unknown manifest entry kind: $kind"
            return 1
            ;;
    esac
    return 0
}

rollback_flow() {
    if [ "$IS_LIVE" = 1 ] && [ "$(id -u)" -ne 0 ]; then
        die "must run as root on the live container"
    fi
    [ -d "$BACKUP_ROOT" ] || die "no upgrade backup found at $BACKUP_ROOT"
    [ -f "$MANIFEST_FILE" ] || die "backup manifest missing: $MANIFEST_FILE"
    local st
    st=$(state_get STATE || true)
    if [ "$st" = "rolled_back" ]; then
        say "already rolled back (backup preserved at $BACKUP_ROOT)"
        return 0
    fi
    DETECTED=$(detect_version)
    print_summary
    say "rolling back to pre-upgrade state from $BACKUP_ROOT ..."
    if [ "$IS_LIVE" = 1 ]; then
        stop_live_services
    fi
    local ux perf perfpre
    ux=$(state_get UX_POLISH_RAN || true)
    [ -n "$ux" ] || ux=0
    perf=$(state_get PERF_TRIM_OWN || true)
    [ -n "$perf" ] || perf=0
    perfpre=$(state_get PERF_TRIM_PRE_BACKUP || true)
    if [ "$perf" = 1 ] && [ "$IS_LIVE" = 1 ] && [ -f "$(rp /usr/local/bin/u2604-perf-trim.sh)" ]; then
        say "rolling back u2604-perf-trim snapshot..."
        bash "$(rp /usr/local/bin/u2604-perf-trim.sh)" --rollback || warn "perf-trim rollback reported errors"
        if [ -z "$perfpre" ] && [ -d "$(rp /var/lib/u2604-perf-trim)" ]; then
            mkdir -p -- "$BACKUP_ROOT/post-upgrade/var/lib"
            rm -rf -- "$BACKUP_ROOT/post-upgrade/var/lib/u2604-perf-trim"
            mv -- "$(rp /var/lib/u2604-perf-trim)" "$BACKUP_ROOT/post-upgrade/var/lib/u2604-perf-trim" || true
        fi
    fi
    if [ "$ux" = 1 ] && [ -f "$(rp /usr/local/bin/u2604-tablet-ux-polish.sh)" ]; then
        say "rolling back tablet UX polish state..."
        bash "$(rp /usr/local/bin/u2604-tablet-ux-polish.sh)" --rollback --root "$ROOT" || warn "tablet UX rollback reported errors"
    fi

    local kind rel existed brel fails=0
    while IFS=$'\t' read -r kind rel existed brel; do
        [ -n "$kind" ] || continue
        case "$kind" in
            dir) continue ;;
        esac
        if ! restore_entry "$kind" "$rel" "$existed" "$brel"; then
            fails=$((fails + 1))
        fi
    done < <(tac "$MANIFEST_FILE")
    while IFS=$'\t' read -r kind rel existed brel; do
        [ "$kind" = "dir" ] || continue
        rmdir -- "$(rp "/$rel")" 2>/dev/null || true
    done < <(tac "$MANIFEST_FILE")

    run_ldconfig
    if [ "$IS_LIVE" = 1 ]; then
        live_refresh_after_change
    fi
    local from_save
    from_save=$(state_get FROM || true)
    [ -n "$from_save" ] || from_save="$DETECTED"
    FROM_VERSION=$from_save
    write_state "rolled_back" "$ux" "$perf" "$perfpre"
    if [ "$fails" -gt 0 ]; then
        die "rollback completed with $fails restore error(s); backup preserved at $BACKUP_ROOT"
    fi
    say "rollback complete: pre-upgrade state restored (backup preserved at $BACKUP_ROOT; repeat --rollback is safe)"
}

status_flow() {
    payload_verify
    DETECTED=$(detect_version)
    print_summary
    if [ -f "$STAMP" ]; then
        say "release stamp present: $STAMP ($(awk -F= '$1=="VERSION"||$1=="UPGRADED_FROM"||$1=="UPGRADED_AT"{printf "%s=%s ", $1, $2}' "$STAMP"))"
    else
        say "release stamp: not present"
    fi
    local st="none"
    if [ -f "$STATE_FILE" ]; then
        st=$(state_get STATE || true)
        [ -n "$st" ] || st="unknown"
    fi
    if [ -d "$BACKUP_ROOT" ]; then
        say "backup: present at $BACKUP_ROOT (state=$st, manifest=$(wc -l < "$MANIFEST_FILE" 2>/dev/null | tr -d ' ') entries)"
    else
        say "backup: not present"
    fi
    if [ "$DETECTED" = "v1.2.9" ]; then
        say "status: v1.2.9 installed"
    else
        say "status: $DETECTED detected; upgrade to v1.2.9 available"
    fi
    return 0
}

case "$MODE" in
    dry-run)  dry_run_flow ;;
    apply)    apply_flow ;;
    rollback) rollback_flow ;;
    status)   status_flow ;;
esac

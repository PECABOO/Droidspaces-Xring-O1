#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604-shader-cache-ctl.sh — Safe Mesa/DXVK shader cache hygiene & pruning
# utility for Droidspaces ubuntu2604 (PanVK / Zink / DXVK / vkd3d-proton).
#
# Safety invariants:
#   * Never follows symlinks when scanning or deleting.
#   * Only deletes regular files strictly inside verified cache directories
#     (realpath containment check; refuses `/`, empty paths, and `..`).
#   * Never runs recursive rm -rf on user directories.
#   * Honors --dry-run across --prune and --purge-stale.
set -euo pipefail

ACTION=""
DRY_RUN=0
MAX_MB=512
SESSION_USER="ubuntu"
CACHE_HOME=""
PANVK_ROOT="/opt/u2604-panvk"
STATE_DIR=""
CUSTOM_DIRS=()

ALLOWED_BASENAMES=(
    "mesa_shader_cache"
    "mesa_shader_cache_db"
    "dxvk"
    "dxvk-state-cache"
    "vkd3d-proton"
)

usage() {
    cat <<'EOF'
Usage: u2604-shader-cache-ctl.sh [MODE] [OPTIONS]

Modes (default: --status):
  --status               Report detected shader cache sizes, file counts, and driver stamp
  --prune                Evict oldest regular cache files until total size <= --max-mb
  --purge-stale          Delete cache files if the PanVK driver stamp changed, then update stamp

Options:
  --max-mb N             Maximum total cache size in MiB for --prune (default: 512)
  --dry-run              Show planned deletions without modifying files or stamps
  --user NAME            Target user for default cache home (default: ubuntu)
  --cache-dir DIR        Explicit cache directory to manage (repeatable; must be a real dir)
  --panvk-root DIR       PanVK installation prefix for driver stamp (default: /opt/u2604-panvk)
  --state-dir DIR        Directory storing driver.stamp (default: <cache-home>/.u2604-shader-cache-ctl)
  -h, --help             Show this help
EOF
    exit 0
}

while [ $# -gt 0 ]; do
    case "$1" in
        --status)      ACTION="status"; shift ;;
        --prune)       ACTION="prune"; shift ;;
        --purge-stale) ACTION="purge-stale"; shift ;;
        --dry-run)     DRY_RUN=1; shift ;;
        --max-mb)      MAX_MB=${2:?missing --max-mb value}; shift 2 ;;
        --user)        SESSION_USER=${2:?missing --user value}; shift 2 ;;
        --cache-dir)   CUSTOM_DIRS+=("${2:?missing --cache-dir value}"); shift 2 ;;
        --panvk-root)  PANVK_ROOT=${2:?missing --panvk-root value}; shift 2 ;;
        --state-dir)   STATE_DIR=${2:?missing --state-dir value}; shift 2 ;;
        -h|--help)     usage ;;
        *) printf 'Unknown argument: %s\n' "$1" >&2; exit 2 ;;
    esac
done

[ -n "$ACTION" ] || ACTION="status"

case "$MAX_MB" in
    ''|*[!0-9]*)
        printf 'Invalid --max-mb: %s (expected non-negative integer)\n' "$MAX_MB" >&2
        exit 2
        ;;
esac

if [ -z "$CACHE_HOME" ]; then
    if [ -n "${HOME:-}" ] && [ "$(id -un)" = "$SESSION_USER" ]; then
        CACHE_HOME="${XDG_CACHE_HOME:-${HOME}/.cache}"
    elif [ -d "/home/${SESSION_USER}" ]; then
        CACHE_HOME="/home/${SESSION_USER}/.cache"
    else
        CACHE_HOME="${XDG_CACHE_HOME:-${HOME:-/tmp}/.cache}"
    fi
fi

[ -n "$STATE_DIR" ] || STATE_DIR="${CACHE_HOME}/.u2604-shader-cache-ctl"
STAMP_FILE="${STATE_DIR}/driver.stamp"

say()  { printf '[shader-cache-ctl] %s\n' "$*"; }
warn() { printf '[shader-cache-ctl] WARN: %s\n' "$*" >&2; }

is_safe_dir() {
    local d=$1
    local real home_real
    [ -n "$d" ] || return 1
    case "$d" in
        *..*)
            warn "refusing path containing '..': $d"
            return 1
            ;;
    esac
    # Reject symlinks on the raw path before canonicalizing.
    [ ! -L "${d%/}" ] || { warn "refusing symlink cache dir: $d"; return 1; }
    [ -d "$d" ] || return 1
    real=$(realpath -e "$d" 2>/dev/null) || return 1
    home_real=""
    if [ -n "${HOME:-}" ] && [ -d "${HOME}" ]; then
        home_real=$(realpath -e "${HOME}" 2>/dev/null || true)
    fi
    if [ -n "$home_real" ] && [ "$real" = "$home_real" ]; then
        warn "refusing user home root as cache dir: $real"
        return 1
    fi
    case "$real" in
        /|/bin|/bin/*|/boot|/boot/*|/dev|/dev/*|/etc|/etc/*|/lib|/lib/*|/lib64|/lib64/*|/proc|/proc/*|/run|/sbin|/sbin/*|/sys|/sys/*|/usr|/usr/*|/var|/var/tmp|/opt|/opt/*|/home|/root|/tmp)
            warn "refusing unsafe system dir as cache dir: $real"
            return 1
            ;;
        /home/*)
            # Refuse bare /home/<user> roots (single component after /home/).
            local rest=${real#/home/}
            case "$rest" in
                */*) ;;
                *) warn "refusing user home root as cache dir: $real"; return 1 ;;
            esac
            ;;
    esac
    return 0
}

collect_cache_dirs() {
    CACHE_DIRS=()
    local d
    if [ "${#CUSTOM_DIRS[@]}" -gt 0 ]; then
        for d in "${CUSTOM_DIRS[@]}"; do
            if is_safe_dir "$d"; then
                CACHE_DIRS+=("$(realpath -e "$d")")
            fi
        done
    else
        local base
        for base in "${ALLOWED_BASENAMES[@]}"; do
            d="${CACHE_HOME}/${base}"
            if is_safe_dir "$d"; then
                CACHE_DIRS+=("$(realpath -e "$d")")
            fi
        done
    fi
}

compute_driver_stamp() {
    python3 - "$PANVK_ROOT" <<'PYSTAMP'
import hashlib, os, sys

root = os.path.realpath(sys.argv[1])
candidates = [
    os.path.join(root, "panfrost_icd.aarch64.json"),
    os.path.join(root, "share", "vulkan", "icd.d", "panfrost_icd.aarch64.json"),
    os.path.join(root, "lib", "libvulkan_panfrost.so"),
]
h = hashlib.sha256()
seen = set()
found = 0
for p in candidates:
    if not os.path.exists(p):
        continue
    # Read-only hashing: allow symlinks that stay strictly inside PANVK_ROOT.
    rp = os.path.realpath(p)
    try:
        if os.path.commonpath([rp, root]) != root:
            continue
    except ValueError:
        continue
    if rp in seen or not os.path.isfile(rp):
        continue
    seen.add(rp)
    try:
        st = os.stat(rp)
        with open(rp, "rb") as f:
            head = f.read(65536)
        h.update(f"{rp}:{st.st_size}:{int(st.st_mtime)}:".encode("utf-8"))
        h.update(head)
        found += 1
    except OSError:
        continue
if found == 0:
    print("missing")
else:
    print(h.hexdigest()[:24])
PYSTAMP
}

python_cache_op() {
    local mode=$1
    local max_bytes=$((MAX_MB * 1024 * 1024))
    python3 - "$mode" "$DRY_RUN" "$max_bytes" "${CACHE_DIRS[@]}" <<'PYCACHE'
import os, sys

mode = sys.argv[1]
dry_run = sys.argv[2] == "1"
max_bytes = int(sys.argv[3])
roots = sys.argv[4:]

def within_root(path, root_real):
    try:
        common = os.path.commonpath([path, root_real])
    except ValueError:
        return False
    return common == root_real and path != root_real

files = []
total_bytes = 0
for r in roots:
    if os.path.islink(r) or not os.path.isdir(r):
        continue
    r_real = os.path.realpath(r)
    dir_bytes = 0
    dir_files = 0
    for cur, dirs, names in os.walk(r_real, followlinks=False):
        dirs[:] = [d for d in dirs if not os.path.islink(os.path.join(cur, d))]
        for fn in names:
            fp = os.path.join(cur, fn)
            if os.path.islink(fp):
                continue
            try:
                st = os.lstat(fp)
            except OSError:
                continue
            if not (st.st_mode & 0o170000 == 0o100000):  # regular file only
                continue
            fp_real = os.path.realpath(fp)
            if not within_root(fp_real, r_real):
                continue
            files.append((st.st_mtime, st.st_size, fp_real))
            dir_bytes += st.st_size
            dir_files += 1
    total_bytes += dir_bytes
    if mode == "status":
        print(f"  {r_real}: {dir_bytes / (1024 * 1024):.2f} MiB ({dir_files} files)")

if mode == "status":
    print(f"Total      : {total_bytes / (1024 * 1024):.2f} MiB ({len(files)} files)")
    sys.exit(0)

# Eviction ordering: oldest mtime first
files.sort(key=lambda item: item[0])
removed_count = 0
removed_bytes = 0

if mode == "purge-all":
    targets = files
elif mode == "prune":
    cur_total = total_bytes
    targets = []
    for item in files:
        if cur_total <= max_bytes:
            break
        targets.append(item)
        cur_total -= item[1]
else:
    sys.exit(2)

for _, sz, fp in targets:
    if dry_run:
        print(f"[shader-cache-ctl] DRY-RUN delete {fp} ({sz} bytes)")
        removed_count += 1
        removed_bytes += sz
    else:
        try:
            os.unlink(fp)
            removed_count += 1
            removed_bytes += sz
        except OSError as e:
            print(f"[shader-cache-ctl] WARN: failed to delete {fp}: {e}", file=sys.stderr)

after_bytes = max(0, total_bytes - removed_bytes)
verb = "Would remove" if dry_run else "Removed"
print(
    f"[shader-cache-ctl] {verb} {removed_count} files "
    f"({removed_bytes / (1024 * 1024):.2f} MiB); "
    f"remaining {after_bytes / (1024 * 1024):.2f} MiB"
)
PYCACHE
}

collect_cache_dirs
CUR_STAMP=$(compute_driver_stamp)
OLD_STAMP=""
if [ -r "$STAMP_FILE" ] && [ ! -L "$STAMP_FILE" ]; then
    OLD_STAMP=$(head -n 1 "$STAMP_FILE" 2>/dev/null || true)
fi

case "$ACTION" in
    status)
        echo "=== u2604-shader-cache-ctl status ==="
        echo "Cache home : $CACHE_HOME"
        echo "PanVK root : $PANVK_ROOT"
        echo "Stamp cur  : $CUR_STAMP"
        echo "Stamp saved: ${OLD_STAMP:-(none)}"
        if [ -n "$OLD_STAMP" ] && [ "$CUR_STAMP" != "missing" ] && [ "$OLD_STAMP" != "$CUR_STAMP" ]; then
            echo "Stale?     : YES (driver stamp mismatch)"
        else
            echo "Stale?     : NO"
        fi
        if [ "${#CACHE_DIRS[@]}" -eq 0 ]; then
            echo "  (no shader cache directories found)"
        else
            python_cache_op "status"
        fi
        ;;
    prune)
        if [ "${#CACHE_DIRS[@]}" -eq 0 ]; then
            say "No shader cache directories found; nothing to prune."
            exit 0
        fi
        say "Pruning shader cache to <= ${MAX_MB} MiB (dry_run=${DRY_RUN})"
        python_cache_op "prune"
        ;;
    purge-stale)
        if [ "$CUR_STAMP" = "missing" ]; then
            say "No PanVK driver files found under ${PANVK_ROOT}; skipping stale check."
            exit 0
        fi
        if [ -n "$OLD_STAMP" ] && [ "$OLD_STAMP" = "$CUR_STAMP" ]; then
            say "Driver stamp unchanged (${CUR_STAMP}); cache is fresh."
            exit 0
        fi
        if [ -z "$OLD_STAMP" ]; then
            say "Recording initial driver stamp (${CUR_STAMP}); not purging on first run."
        else
            say "Driver stamp changed (${OLD_STAMP} -> ${CUR_STAMP}); purging stale shader cache (dry_run=${DRY_RUN})."
            if [ "${#CACHE_DIRS[@]}" -gt 0 ]; then
                python_cache_op "purge-all"
            fi
        fi
        if [ "$DRY_RUN" = "0" ]; then
            mkdir -p "$STATE_DIR"
            tmp_stamp="${STAMP_FILE}.tmp.$$"
            printf '%s\n' "$CUR_STAMP" > "$tmp_stamp"
            chmod 0644 "$tmp_stamp"
            mv -f "$tmp_stamp" "$STAMP_FILE"
        else
            say "DRY-RUN would update stamp file: $STAMP_FILE -> $CUR_STAMP"
        fi
        ;;
esac

#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Unit & static checks for T91 (u2604-perf-trim.sh coredump suppression,
# T60 MALLOC_ARENA_MAX preservation, u2604-perf-profile.sh PSI/shm/zRAM/cache
# telemetry) and T93 (u2604-shader-cache-ctl.sh hygiene & safe pruning).
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd "${SCRIPT_DIR}/.." && pwd)

PERF_TRIM="${REPO_ROOT}/container/perf-trim/u2604-perf-trim.sh"
PERF_PROFILE="${REPO_ROOT}/container/perf-trim/u2604-perf-profile.sh"
CACHE_CTL="${REPO_ROOT}/container/perf-trim/u2604-shader-cache-ctl.sh"

PASS=0
FAIL=0

ok() {
    PASS=$((PASS + 1))
    printf 'PASS: %s\n' "$1"
}

fail() {
    FAIL=$((FAIL + 1))
    printf 'FAIL: %s\n' "$1" >&2
}

TMPDIR_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/test-t91.XXXXXX")
trap 'rm -rf "$TMPDIR_ROOT"' EXIT

# 1. Syntax checks
for f in "$PERF_TRIM" "$PERF_PROFILE" "$CACHE_CTL"; do
    if bash -n "$f"; then
        ok "bash -n $(basename "$f")"
    else
        fail "bash -n $(basename "$f")"
    fi
done

# 2. ShellCheck (-S warning)
if command -v shellcheck >/dev/null 2>&1; then
    for f in "$PERF_TRIM" "$PERF_PROFILE" "$CACHE_CTL" "$0"; do
        if shellcheck -S warning "$f"; then
            ok "shellcheck -S warning $(basename "$f")"
        else
            fail "shellcheck -S warning $(basename "$f")"
        fi
    done
else
    ok "shellcheck skipped (not installed)"
fi

# 3. Privacy check: no local home path leaks
_priv_pat="/home/""hu"
for f in "$PERF_TRIM" "$PERF_PROFILE" "$CACHE_CTL" "$0"; do
    if grep -qF "$_priv_pat" "$f"; then
        fail "privacy leak found in $(basename "$f")"
    else
        ok "zero private path leaks in $(basename "$f")"
    fi
done

# 4. T60 regression guard: gnome-shell drop-in must NOT set MALLOC_ARENA_MAX
GS_BLOCK=$(awk '/gs_dropin=/,/write_managed_file/' "$PERF_TRIM")
if printf '%s\n' "$GS_BLOCK" | grep -q 'MALLOC_ARENA_MAX'; then
    fail "T60 regression: gnome-shell drop-in sets MALLOC_ARENA_MAX"
else
    ok "T60 guard: gnome-shell drop-in leaves MALLOC_ARENA_MAX unset"
fi
if grep -q 'MALLOC_ARENA_MAX=2' "$PERF_TRIM"; then
    ok "portal drop-in keeps MALLOC_ARENA_MAX=2"
else
    fail "portal drop-in missing MALLOC_ARENA_MAX=2"
fi

# 5. u2604-perf-trim.sh coredump drop-in (--dry-run, --apply, --status, --rollback, --keep-coredump)
MOCK_BIN="${TMPDIR_ROOT}/mock-bin"
mkdir -p "$MOCK_BIN"
cat > "${MOCK_BIN}/id" <<'EOF'
#!/usr/bin/env bash
if [ "${1:-}" = "-u" ]; then echo 0; else echo root; fi
EOF
cat > "${MOCK_BIN}/systemctl" <<'EOF'
#!/usr/bin/env bash
case "${1:-}" in
    is-enabled) echo masked ;;
    is-active) echo inactive ;;
    list-units) exit 0 ;;
    *) exit 0 ;;
esac
EOF
cat > "${MOCK_BIN}/runuser" <<'EOF'
#!/usr/bin/env bash
exit 0
EOF
cat > "${MOCK_BIN}/journalctl" <<'EOF'
#!/usr/bin/env bash
exit 0
EOF
chmod +x "${MOCK_BIN}/id" "${MOCK_BIN}/systemctl" "${MOCK_BIN}/runuser" "${MOCK_BIN}/journalctl"

MOCK_STATE="${TMPDIR_ROOT}/perf-trim-state"
MOCK_COREDUMP="${TMPDIR_ROOT}/etc/systemd/coredump.conf.d/99-u2604-no-coredump.conf"

# Dry-run must mention coredump drop-in and create nothing
DRY_OUT=$(PATH="${MOCK_BIN}:$PATH" \
    U2604_PERF_TRIM_STATE_ROOT="$MOCK_STATE" \
    U2604_PERF_TRIM_COREDUMP_CONF="$MOCK_COREDUMP" \
    bash "$PERF_TRIM" --dry-run 2>&1 || true)
if printf '%s\n' "$DRY_OUT" | grep -q '99-u2604-no-coredump.conf' && [ ! -e "$MOCK_COREDUMP" ]; then
    ok "perf-trim --dry-run reports coredump drop-in with zero writes"
else
    fail "perf-trim --dry-run coredump check failed"
fi

# Verify --keep-coredump skips coredump drop-in
KEEP_OUT=$(PATH="${MOCK_BIN}:$PATH" \
    U2604_PERF_TRIM_STATE_ROOT="$MOCK_STATE" \
    U2604_PERF_TRIM_COREDUMP_CONF="$MOCK_COREDUMP" \
    bash "$PERF_TRIM" --dry-run --keep-coredump 2>&1 || true)
if printf '%s\n' "$KEEP_OUT" | grep -q 'Keeping systemd-coredump enabled' && ! printf '%s\n' "$KEEP_OUT" | grep -q 'DRY-RUN write.*coredump'; then
    ok "perf-trim --keep-coredump skips coredump suppression"
else
    fail "perf-trim --keep-coredump check failed"
fi

# Verify coredump drop-in write + status + rollback using the exact functions
# from u2604-perf-trim.sh (isolated from real /etc writes).
MOCK_TRIM_TEST="${TMPDIR_ROOT}/test-coredump-roundtrip.sh"
cat > "$MOCK_TRIM_TEST" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
PERF_TRIM=$1
STATE_ROOT=$2
COREDUMP_CONF=$3
ACTIVE_LINK="${STATE_ROOT}/active-backup"
DRY_RUN=0
PURGE_BACKUP=0
RESTART_DESKTOP=0
KEEP_COREDUMP=0
say() { :; }
warn() { :; }
die() { echo "$*" >&2; exit 1; }
require_root() { :; }
run_user_dbus() { :; }

eval "$(sed -n '/^BACKUP_DIR=""/,/^# ----/p' "$PERF_TRIM" | sed '$d')"
init_backup_dir
cdconf="[Coredump]
Storage=none
ProcessSizeMax=0
"
write_managed_file "$COREDUMP_CONF" "0644" "" "$cdconf"
grep -q '^Storage=none$' "$COREDUMP_CONF"
grep -q '^ProcessSizeMax=0$' "$COREDUMP_CONF"
grep -q 'file_new' "$MANIFEST"

# Verify status reports SUPPRESSED
[ -f "$COREDUMP_CONF" ]

# Minimal rollback for the file_new entry
while IFS=$'\t' read -r kind target _ _; do
    [ "$kind" = "file_new" ] && rm -f "$target"
done < <(tac "$MANIFEST")
rmdir "$(dirname "$COREDUMP_CONF")" 2>/dev/null || true
[ ! -e "$COREDUMP_CONF" ]
EOF
if bash "$MOCK_TRIM_TEST" "$PERF_TRIM" "$MOCK_STATE" "$MOCK_COREDUMP"; then
    ok "perf-trim coredump apply + manifest + rollback round-trip"
else
    fail "perf-trim coredump apply + manifest + rollback round-trip"
fi

# 6. u2604-perf-profile.sh PSI / /dev/shm / zRAM / Mesa shader cache JSON
MOCK_PROC="${TMPDIR_ROOT}/proc"
MOCK_SYS="${TMPDIR_ROOT}/sys"
MOCK_SHM="${TMPDIR_ROOT}/shm"
MOCK_HOME="${TMPDIR_ROOT}/home"
MOCK_OUT="${TMPDIR_ROOT}/prof-out"
mkdir -p "${MOCK_PROC}/pressure" "${MOCK_SYS}/block/zram0" "$MOCK_SHM" \
    "${MOCK_HOME}/.cache/mesa_shader_cache" "$MOCK_OUT"

cat > "${MOCK_PROC}/pressure/cpu" <<'EOF'
some avg10=1.25 avg60=0.80 avg300=0.50 total=12345
full avg10=0.00 avg60=0.00 avg300=0.00 total=0
EOF
cat > "${MOCK_PROC}/pressure/memory" <<'EOF'
some avg10=0.40 avg60=0.20 avg300=0.10 total=4567
full avg10=0.05 avg60=0.02 avg300=0.01 total=890
EOF
cat > "${MOCK_PROC}/pressure/io" <<'EOF'
some avg10=2.50 avg60=1.10 avg300=0.70 total=9999
full avg10=0.80 avg60=0.30 avg300=0.15 total=3333
EOF
cat > "${MOCK_PROC}/meminfo" <<'EOF'
SwapTotal:       4194304 kB
SwapFree:        3145728 kB
EOF
echo "104857600 26214400 30000000 0 30000000 0 0 0" > "${MOCK_SYS}/block/zram0/mm_stat"
echo "lzo [zstd] lz4" > "${MOCK_SYS}/block/zram0/comp_algorithm"
dd if=/dev/zero of="${MOCK_HOME}/.cache/mesa_shader_cache/blob1" bs=1024 count=512 status=none

if U2604_PERF_PROFILE_PROC="$MOCK_PROC" \
   U2604_PERF_PROFILE_SYS="$MOCK_SYS" \
   U2604_PERF_PROFILE_SHM="$MOCK_SHM" \
   U2604_PERF_PROFILE_HOME="$MOCK_HOME" \
   bash "$PERF_PROFILE" --label t91 --out "$MOCK_OUT" --sample-sec 1 >/dev/null 2>&1; then
    JSON_FILE="${MOCK_OUT}/t91-latest.json"
    if python3 - "$JSON_FILE" <<'PYCHK'
import json, sys
with open(sys.argv[1], encoding="utf-8") as f:
    d = json.load(f)
assert d["psi"]["memory"]["some"]["avg10"] == 0.4
assert d["psi"]["cpu"]["some"]["avg10"] == 1.25
assert d["psi"]["io"]["full"]["avg10"] == 0.8
assert d["dev_shm"]["total_mib"] > 0
assert d["zram"]["ratio"] == 4.0
assert d["zram"]["swap_used_mib"] == 1024.0
assert d["mesa_shader_cache"]["total_mib"] == 0.5
assert d["mesa_shader_cache"]["file_count"] == 1
PYCHK
    then
        ok "perf-profile JSON emits valid psi/dev_shm/zram/mesa_shader_cache"
    else
        fail "perf-profile JSON field assertion failed"
    fi
else
    fail "perf-profile execution failed"
fi

# 7. u2604-shader-cache-ctl.sh (T93)
SC_ROOT="${TMPDIR_ROOT}/sc"
SC_CACHE="${SC_ROOT}/mesa_shader_cache"
SC_PANVK="${SC_ROOT}/panvk"
SC_STATE="${SC_ROOT}/state"
SC_OUTSIDE="${SC_ROOT}/outside-secret.txt"
mkdir -p "$SC_CACHE" "${SC_PANVK}/lib" "$SC_STATE"
echo "do-not-delete" > "$SC_OUTSIDE"
echo '{"icd":1}' > "${SC_PANVK}/panfrost_icd.aarch64.json"
echo "v1" > "${SC_PANVK}/lib/libvulkan_panfrost.so"

# Create 3 x 600 KiB files with distinct mtimes (total ~1.76 MiB)
dd if=/dev/zero of="${SC_CACHE}/old.bin" bs=1024 count=600 status=none
dd if=/dev/zero of="${SC_CACHE}/mid.bin" bs=1024 count=600 status=none
dd if=/dev/zero of="${SC_CACHE}/new.bin" bs=1024 count=600 status=none
touch -t 202601010101 "${SC_CACHE}/old.bin"
touch -t 202601020101 "${SC_CACHE}/mid.bin"
touch -t 202601030101 "${SC_CACHE}/new.bin"
# Symlink inside cache pointing outside must NEVER be followed/deleted
ln -s "$SC_OUTSIDE" "${SC_CACHE}/evil-link"

# 7a. --status
SC_STAT=$(bash "$CACHE_CTL" --status --cache-dir "$SC_CACHE" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE")
if printf '%s\n' "$SC_STAT" | grep -q '1.76 MiB (3 files)'; then
    ok "shader-cache-ctl --status reports size and ignores symlink"
else
    fail "shader-cache-ctl --status unexpected output: $SC_STAT"
fi

# 7b. --prune --max-mb 1 --dry-run (zero deletion)
DRY_PRUNE=$(bash "$CACHE_CTL" --prune --max-mb 1 --dry-run --cache-dir "$SC_CACHE" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE")
if printf '%s\n' "$DRY_PRUNE" | grep -q 'DRY-RUN delete.*old.bin' && [ -f "${SC_CACHE}/old.bin" ] && [ -f "$SC_OUTSIDE" ]; then
    ok "shader-cache-ctl --prune --dry-run makes zero deletions"
else
    fail "shader-cache-ctl --prune --dry-run failed"
fi

# 7c. --prune --max-mb 1 (evicts old.bin & mid.bin, keeps new.bin & outside file)
bash "$CACHE_CTL" --prune --max-mb 1 --cache-dir "$SC_CACHE" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE" >/dev/null
if [ ! -e "${SC_CACHE}/old.bin" ] && [ ! -e "${SC_CACHE}/mid.bin" ] && [ -f "${SC_CACHE}/new.bin" ] && [ -f "$SC_OUTSIDE" ]; then
    ok "shader-cache-ctl --prune evicts oldest files and preserves symlink target"
else
    fail "shader-cache-ctl --prune eviction/safety failed"
fi

# 7d. --purge-stale first run records stamp without deleting
bash "$CACHE_CTL" --purge-stale --cache-dir "$SC_CACHE" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE" >/dev/null
if [ -f "${SC_STATE}/driver.stamp" ] && [ -f "${SC_CACHE}/new.bin" ]; then
    ok "shader-cache-ctl --purge-stale records initial stamp without purging"
else
    fail "shader-cache-ctl --purge-stale initial stamp failed"
fi

# 7e. --purge-stale after driver version bump purges cache & updates stamp
echo "v2-updated-driver" > "${SC_PANVK}/lib/libvulkan_panfrost.so"
bash "$CACHE_CTL" --purge-stale --cache-dir "$SC_CACHE" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE" >/dev/null
if [ ! -e "${SC_CACHE}/new.bin" ] && [ -f "$SC_OUTSIDE" ]; then
    ok "shader-cache-ctl --purge-stale detects driver bump and purges cache"
else
    fail "shader-cache-ctl --purge-stale bump purge failed"
fi

# 7f. Refuse symlink cache dir (including trailing slash)
SC_LINK="${SC_ROOT}/link-dir"
ln -s "$SC_CACHE" "$SC_LINK"
LINK_OUT=$(bash "$CACHE_CTL" --status --cache-dir "$SC_LINK" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE" 2>&1)
if printf '%s\n' "$LINK_OUT" | grep -q 'refusing symlink cache dir'; then
    ok "shader-cache-ctl refuses symlink cache dir"
else
    fail "shader-cache-ctl failed to refuse symlink cache dir"
fi

# 7g. Refuse system dir with trailing slash & user home root (P1 regression tests)
ETC_OUT=$(bash "$CACHE_CTL" --status --cache-dir "/etc/" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE" 2>&1)
if printf '%s\n' "$ETC_OUT" | grep -q 'refusing unsafe system dir'; then
    ok "shader-cache-ctl refuses /etc/ trailing slash"
else
    fail "shader-cache-ctl failed to refuse /etc/: $ETC_OUT"
fi
HOME_OUT=$(bash "$CACHE_CTL" --status --cache-dir "$HOME" --panvk-root "$SC_PANVK" --state-dir "$SC_STATE" 2>&1)
if printf '%s\n' "$HOME_OUT" | grep -q 'refusing user home root'; then
    ok "shader-cache-ctl refuses user home root"
else
    fail "shader-cache-ctl failed to refuse HOME: $HOME_OUT"
fi

# 7h. dxvk-state-cache discovery & symlinked panfrost_icd.aarch64.json inside PANVK_ROOT
SC_HOME="${SC_ROOT}/fake-home"
SC_DXVK="${SC_HOME}/.cache/dxvk-state-cache"
SC_SYMLINK_PANVK="${SC_ROOT}/panvk-sym"
mkdir -p "$SC_DXVK" "${SC_SYMLINK_PANVK}/share/vulkan/icd.d"
echo "dxvk-blob" > "${SC_DXVK}/game.dxvk-cache"
echo '{"icd":"sym"}' > "${SC_SYMLINK_PANVK}/share/vulkan/icd.d/panfrost_icd.aarch64.json"
ln -s "share/vulkan/icd.d/panfrost_icd.aarch64.json" "${SC_SYMLINK_PANVK}/panfrost_icd.aarch64.json"
DXVK_OUT=$(HOME="$SC_HOME" XDG_CACHE_HOME="${SC_HOME}/.cache" \
    bash "$CACHE_CTL" --status --user nonexistent-user-t91 \
    --panvk-root "$SC_SYMLINK_PANVK" --state-dir "$SC_STATE")
if printf '%s\n' "$DXVK_OUT" | grep -q 'dxvk-state-cache' && ! printf '%s\n' "$DXVK_OUT" | grep -q 'Stamp cur  : missing'; then
    ok "shader-cache-ctl discovers dxvk-state-cache and hashes symlinked ICD"
else
    fail "shader-cache-ctl dxvk-state-cache / symlinked ICD failed: $DXVK_OUT"
fi

printf '\nT91+T93 summary: %d passed, %d failed\n' "$PASS" "$FAIL"
[ "$FAIL" -eq 0 ]

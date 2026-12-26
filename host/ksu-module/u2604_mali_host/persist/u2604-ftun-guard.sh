#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604-ftun-guard.sh — fail-closed early-boot guard for Xiaomi ftun.ko.
#
# Xiaomi's vendor module ftun.ko (tcp-ulp-ftun) registers a pernet_operations
# hook whose init/exit overwrite and free a single global __percpu pointer
# (ftun_statistics) with no per-netns isolation and no NULL reset. Destroying
# any dynamic net_namespace causes a UAF and repeated double-free in
# mm/percpu.c, eventually panicking the kernel.
#
# CRITICAL: NEVER unload ftun.ko once ANY dynamic net_namespace has been
# created since boot, because cleanup_module() -> unregister_pernet_subsys()
# calls ftun_proc_fini() -> free_percpu(ftun_statistics) for every live netns.
#
# Usage:
#   u2604-ftun-guard.sh --check  [--root DIR]
#   u2604-ftun-guard.sh --unload [--root DIR]
#
# Environment overrides (mainly for offline testing):
#   U2604_FTUN_RMMOD   rmmod command/path (default: rmmod)
#   U2604_FTUN_LOG     log file path (default: <root>/data/adb/u2604-mali-host/ftun-guard.log)

# shellcheck shell=sh

MODE=""
ROOT_PREFIX=""

usage() {
    printf 'Usage: %s (--check|--unload) [--root DIR]\n' "${0##*/}" >&2
    exit 2
}

while [ $# -gt 0 ]; do
    case "$1" in
        --check)
            [ -z "$MODE" ] || usage
            MODE=check
            shift
            ;;
        --unload)
            [ -z "$MODE" ] || usage
            MODE=unload
            shift
            ;;
        --root)
            [ $# -ge 2 ] || usage
            ROOT_PREFIX=${2%/}
            shift 2
            ;;
        -h|--help)
            usage
            ;;
        *)
            usage
            ;;
    esac
done

[ -n "$MODE" ] || usage

PROC_DIR="${ROOT_PREFIX}/proc"
PROC_MODULES="${PROC_DIR}/modules"
PROC_SLABINFO="${PROC_DIR}/slabinfo"
PROC_FTUN_STAT="${PROC_DIR}/net/ftun_stat"
SYS_FTUN="${ROOT_PREFIX}/sys/module/ftun"
SYS_FTUN_HOLDERS="${SYS_FTUN}/holders"
SYS_SLAB_NETNS="${ROOT_PREFIX}/sys/kernel/slab/net_namespace"
DS_PIDS_DIR="${ROOT_PREFIX}/data/local/Droidspaces/Pids"
DS_CONTAINERS_DIR="${ROOT_PREFIX}/data/local/Droidspaces/Containers"
DS_MOUNT_DIR="${ROOT_PREFIX}/mnt/Droidspaces"
LOG_FILE="${U2604_FTUN_LOG:-${ROOT_PREFIX}/data/adb/u2604-mali-host/ftun-guard.log}"
RMMOD_BIN="${U2604_FTUN_RMMOD:-rmmod}"

LOG_MAX=131072

write_log() {
    [ "$MODE" = "unload" ] || return 0
    _wl_dir=${LOG_FILE%/*}
    if [ "$_wl_dir" != "$LOG_FILE" ]; then
        mkdir -p "$_wl_dir" 2>/dev/null || return 0
    fi
    if [ -f "$LOG_FILE" ]; then
        _wl_sz=$(wc -c < "$LOG_FILE" 2>/dev/null)
        case "$_wl_sz" in
            ''|*[!0-9]*) ;;
            *) [ "$_wl_sz" -gt "$LOG_MAX" ] && : > "$LOG_FILE" 2>/dev/null ;;
        esac
    fi
    _wl_ts=$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null || printf 'unknown-time')
    printf '%s [%s] %s\n' "$_wl_ts" "$$" "$*" >> "$LOG_FILE" 2>/dev/null || true
}

REASONS=""
add_reason() {
    if [ -z "$REASONS" ]; then
        REASONS=$1
    else
        REASONS="${REASONS}; $1"
    fi
}

# --- Gate 1: module presence in /proc/modules -------------------------------
if [ ! -r "$PROC_MODULES" ]; then
    add_reason "proc_modules_unreadable"
    _msg="REFUSED: ${REASONS}"
    printf '%s\n' "$_msg"
    write_log "$_msg"
    exit 1
fi

_mod_line=$(awk '$1 == "ftun" { print; exit }' "$PROC_MODULES" 2>/dev/null)
if [ -z "$_mod_line" ]; then
    _msg="ALREADY_ABSENT: ftun not present in /proc/modules"
    printf '%s\n' "$_msg"
    write_log "$_msg"
    exit 0
fi

# --- Gate 2: refcnt == 0, Live (not permanent/unloading), holders empty ----
_mod_refcnt=$(printf '%s\n' "$_mod_line" | awk '{ print $3 }')
_mod_deps=$(printf '%s\n' "$_mod_line" | awk '{ print $4 }')
_mod_state=$(printf '%s\n' "$_mod_line" | awk '{ print $5 }')

case "$_mod_refcnt" in
    0) ;;
    *) add_reason "refcnt=${_mod_refcnt:-missing}" ;;
esac
if [ "$_mod_deps" != "-" ]; then
    add_reason "deps=${_mod_deps:-missing}"
fi
if [ "$_mod_state" != "Live" ]; then
    add_reason "state=${_mod_state:-missing}"
fi
case "$_mod_line" in
    *'[permanent]'*) add_reason "permanent_flag" ;;
esac

if [ ! -d "$SYS_FTUN_HOLDERS" ]; then
    add_reason "holders_dir_missing"
else
    _holder_found=0
    for _h in "$SYS_FTUN_HOLDERS"/* "$SYS_FTUN_HOLDERS"/.*; do
        [ -e "$_h" ] || [ -L "$_h" ] || continue
        _hb=${_h##*/}
        case "$_hb" in
            '.'|'..') continue ;;
        esac
        _holder_found=1
        add_reason "holder_present=${_hb}"
    done
    [ "$_holder_found" -eq 0 ] || :
fi

# --- Gate 3: unique /proc/[0-9]*/ns/net targets == 1 (init_net only) --------
# NOTE: KernelSU post-fs-data runs under BusyBox ash (ASH_STANDALONE=1), where
# `readlink` only accepts a single FILE argument and fails with exit 1 on
# multiple paths (causing a false `unique_netns=0` refusal). `ls -ld` accepts
# multiple paths in one invocation in BusyBox, toybox, mksh, and GNU coreutils.
_netns_targets=$(
    ls -ld "$PROC_DIR"/[0-9]*/ns/net 2>/dev/null \
        | awk 'index($0, " -> ") { sub(/.* -> /, ""); print }' \
        | sort -u
)
_netns_count=0
if [ -n "$_netns_targets" ]; then
    _netns_count=$(printf '%s\n' "$_netns_targets" | wc -l | awk '{ print $1 }')
fi
if [ "$_netns_count" != "1" ]; then
    add_reason "unique_netns=${_netns_count}"
fi

# --- Gate 4: /proc/slabinfo net_namespace active_objs == 0 && num_objs == 0 -
if [ -r "${SYS_SLAB_NETNS}/aliases" ]; then
    _slab_aliases=$(awk 'NR == 1 { print $1 }' "${SYS_SLAB_NETNS}/aliases" 2>/dev/null)
    case "$_slab_aliases" in
        0) ;;
        *) add_reason "net_namespace_slab_aliases=${_slab_aliases:-unknown}" ;;
    esac
fi

if [ ! -r "$PROC_SLABINFO" ]; then
    add_reason "slabinfo_unreadable"
else
    _slab_hdr=$(awk 'NR == 1 && $1 == "slabinfo" { print "ok" }' "$PROC_SLABINFO" 2>/dev/null)
    _slab_line=$(awk '$1 == "net_namespace" { print; exit }' "$PROC_SLABINFO" 2>/dev/null)
    if [ "$_slab_hdr" != "ok" ]; then
        add_reason "slabinfo_bad_header"
    elif [ -n "$_slab_line" ]; then
        _slab_active=$(printf '%s\n' "$_slab_line" | awk '{ print $2 }')
        _slab_num=$(printf '%s\n' "$_slab_line" | awk '{ print $3 }')
        case "$_slab_active" in
            0) ;;
            *) add_reason "slab_active=${_slab_active:-missing}" ;;
        esac
        case "$_slab_num" in
            0) ;;
            *) add_reason "slab_num=${_slab_num:-missing}" ;;
        esac
    else
        # net_namespace line absent from a valid slabinfo: only accept if the
        # slab cache directory is absent (unpopulated) or reports 0/0 objects.
        if [ -d "$SYS_SLAB_NETNS" ]; then
            _so=$(awk 'NR == 1 { print $1 }' "${SYS_SLAB_NETNS}/objects" 2>/dev/null)
            _st=$(awk 'NR == 1 { print $1 }' "${SYS_SLAB_NETNS}/total_objects" 2>/dev/null)
            if [ "$_so" != "0" ] || [ "$_st" != "0" ]; then
                add_reason "slab_line_absent_sysfs=${_so:-missing}/${_st:-missing}"
            fi
        fi
    fi
fi

# --- Gate 5: /proc/net/ftun_stat exists and all 7 fields strictly == 0 ------
if [ ! -r "$PROC_FTUN_STAT" ]; then
    add_reason "ftun_stat_unreadable"
else
    _stat_res=$(awk '
        NF == 0 { next }
        {
            count++
            if (NF != 2) {
                bad = bad ? bad ",malformed_line_" count : "malformed_line_" count
                next
            }
            if ($2 != "0") {
                bad = bad ? bad "," $1 "=" $2 : $1 "=" $2
            }
        }
        END {
            if (count != 7) {
                bad = bad ? bad ",field_count=" count : "field_count=" count
            }
            if (bad != "") {
                print bad
            } else {
                print "OK"
            }
        }
    ' "$PROC_FTUN_STAT" 2>/dev/null)
    if [ "$_stat_res" != "OK" ]; then
        add_reason "ftun_stat=${_stat_res:-parse_error}"
    fi
fi

# --- Gate 6: zero Droidspaces containers running ----------------------------
_check_pidfile() {
    _cp_file=$1
    [ -r "$_cp_file" ] || return 0
    _cp_pid=$(awk 'NR == 1 { print $1 }' "$_cp_file" 2>/dev/null)
    case "$_cp_pid" in
        ''|*[!0-9]*) return 0 ;;
    esac
    if [ -d "${PROC_DIR}/${_cp_pid}" ]; then
        _cp_name=${_cp_file##*/}
        add_reason "container_pid_active=${_cp_name}(${_cp_pid})"
    fi
}

if [ -d "$DS_PIDS_DIR" ]; then
    for _pf in "$DS_PIDS_DIR"/*.pid; do
        [ -f "$_pf" ] || continue
        _check_pidfile "$_pf"
    done
fi

if [ -d "$DS_CONTAINERS_DIR" ]; then
    for _pf in "$DS_CONTAINERS_DIR"/*/pid; do
        [ -f "$_pf" ] || continue
        _check_pidfile "$_pf"
    done
fi

if [ -d "$DS_MOUNT_DIR" ]; then
    for _md in "$DS_MOUNT_DIR"/*; do
        [ -d "$_md" ] || continue
        if [ -d "$_md/proc/1" ]; then
            add_reason "container_mount_active=${_md##*/}"
            continue
        fi
        # Flag any non-empty container mount directory (mounted rootfs).
        for _me in "$_md"/* "$_md"/.*; do
            [ -e "$_me" ] || [ -L "$_me" ] || continue
            _meb=${_me##*/}
            case "$_meb" in
                '.'|'..') continue ;;
            esac
            add_reason "container_mount_active=${_md##*/}"
            break
        done
    done
fi

# --- Verdict ----------------------------------------------------------------
if [ -n "$REASONS" ]; then
    _msg="REFUSED: ${REASONS}"
    printf '%s\n' "$_msg"
    write_log "$_msg"
    exit 1
fi

if [ "$MODE" = "check" ]; then
    printf 'SAFE_TO_UNLOAD: ftun refcnt=0 holders=empty unique_netns=1 slab=0/0 ftun_stat=all0 containers=0\n'
    exit 0
fi

# --- Execute rmmod ftun (only reachable when ALL 6 gates passed) ------------
if ! _rm_err=$("$RMMOD_BIN" ftun 2>&1); then
    _msg="RMMOD_FAILED: ${_rm_err:-unknown error}"
    printf '%s\n' "$_msg"
    write_log "$_msg"
    exit 1
fi

if awk '$1 == "ftun" { found = 1 } END { exit (found ? 0 : 1) }' "$PROC_MODULES" 2>/dev/null; then
    _msg="RMMOD_STILL_PRESENT: ftun remained in /proc/modules after rmmod"
    printf '%s\n' "$_msg"
    write_log "$_msg"
    exit 1
fi

_msg="UNLOADED: ftun removed cleanly (refcnt=0 holders=empty unique_netns=1 slab=0/0 ftun_stat=all0 containers=0)"
printf '%s\n' "$_msg"
write_log "$_msg"
exit 0

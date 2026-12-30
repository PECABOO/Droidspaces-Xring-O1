#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604-loop-tune.sh -- container-scoped loop queue & lazytime tuner.
#
# Empirical GKI 6.18.21-android17 findings for ext4-on-f2fs loop devices:
#   * Droidspaces already attaches rootfs.img with logical_block_size=4096
#     and LO_FLAGS_DIRECT_IO (dio=1), eliminating double f2fs page cache.
#   * Default Android `losetup` attaches with lbs=512, dio=0; on GKI 6.18.21
#     LOOP_SET_DIRECT_IO=1 returns EINVAL when lbs=512 and LOOP_SET_BLOCK_SIZE
#     returns EBUSY while mounted, so dio=1 must be configured at attach time.
#   * nr_requests is capped at 128 on loop (192/256 fail with EINVAL), so it
#     is left untouched.
#   * read_ahead_kb defaults to 128 and safely tunes online to 512.
#   * Container ext4 mounts omit lazytime (even though /data uses lazytime);
#     `mount -o remount,lazytime` applies cleanly and reverts via nolazytime.
#
# Opt out via `/data/adb/u2604-mali-host/no-loop-tune` or U2604_LOOP_TUNE=0.
# Strict mksh / BusyBox sh compatible.  Uses `cat` (not `read`) for sysfs and
# procfs files because Android mksh truncates st_size==0 reads to 1 byte.

# shellcheck shell=sh

LOOP_TUNE=${U2604_LOOP_TUNE:-1}
PERSIST=${U2604_LOOP_PERSIST:-/data/adb/u2604-mali-host}
SYS_DIR=${U2604_LOOP_SYS_DIR:-/sys/block}
MOUNTS_PATH=${U2604_LOOP_MOUNTS_PATH:-/proc/mounts}
BACKING_PREFIX=${U2604_LOOP_BACKING_PREFIX:-/data/local/Droidspaces/Containers/}
STATE_FILE=${U2604_LOOP_STATE_FILE:-$PERSIST/loop-tune.state}
TARGET_RA_KB=${U2604_LOOP_RA_KB:-512}
ENABLE_LAZYTIME=${U2604_LOOP_LAZYTIME:-1}
MOUNT_CMD=${U2604_LOOP_MOUNT_CMD:-mount}
SENTINEL=$PERSIST/no-loop-tune

read_sysfs() {
    _rs_val=""
    [ -r "$1" ] || return 1
    _rs_val=$(cat "$1" 2>/dev/null) || return 1
    [ -n "$_rs_val" ] || return 1
    return 0
}

read_int() {
    read_sysfs "$1" || return 1
    case "$_rs_val" in
        *[!0-9]*) _rs_val=""; return 1 ;;
    esac
    return 0
}

# Find mountpoint and options for /dev/block/<loopname> in $MOUNTS_PATH.
# Sets _mp (mountpoint) and _mopts (comma-separated mount options).
find_mount() {
    _fm_dev="/dev/block/$1"
    _mp=""
    _mopts=""
    [ -r "$MOUNTS_PATH" ] || return 1
    _fm_line=$(awk -v d="$_fm_dev" '$1 == d { print $2 "\t" $4; exit }' "$MOUNTS_PATH" 2>/dev/null)
    [ -n "$_fm_line" ] || return 1
    _mp=${_fm_line%%	*}
    _mopts=${_fm_line#*	}
    [ -n "$_mp" ] && [ -n "$_mopts" ]
}

has_opt() {
    # has_opt <comma-opts> <opt>
    case ",$1," in
        *",$2,"*) return 0 ;;
        *) return 1 ;;
    esac
}

# Print matching loop device names (one per line).
list_target_loops() {
    _ltl_name=${1:-}
    _ltl_match=$BACKING_PREFIX
    if [ -n "$_ltl_name" ]; then
        _ltl_match="${BACKING_PREFIX}${_ltl_name}/"
    fi
    for _ltl_d in "$SYS_DIR"/loop*; do
        [ -d "$_ltl_d" ] || continue
        _ltl_bf_path="$_ltl_d/loop/backing_file"
        [ -r "$_ltl_bf_path" ] || continue
        read_sysfs "$_ltl_bf_path" || continue
        case "$_rs_val" in
            "$_ltl_match"*)
                printf '%s\n' "${_ltl_d##*/}"
                ;;
        esac
    done
}

# Look up whether a loop device already has a saved entry in $STATE_FILE.
state_has_dev() {
    [ -f "$STATE_FILE" ] || return 1
    awk -v k="$1" '$1 == k { found = 1; exit } END { exit found ? 0 : 1 }' \
        "$STATE_FILE" 2>/dev/null
}

# Atomically save original settings for <loopname> once (no clobber).
save_state_once() {
    _ss_dev=$1
    _ss_ra=$2
    _ss_lt=$3
    _ss_mp=$4
    _ss_bf=${5:-}
    state_has_dev "$_ss_dev" && return 0
    _ss_dir=${STATE_FILE%/*}
    mkdir -p "$_ss_dir" 2>/dev/null || return 0
    _ss_tmp="${STATE_FILE}.tmp.$$"
    { printf '' > "$_ss_tmp"; } 2>/dev/null || return 0
    if [ -f "$STATE_FILE" ]; then
        cat "$STATE_FILE" >> "$_ss_tmp" 2>/dev/null || true
    fi
    printf '%s\tra_kb=%s\tlazytime=%s\tmnt=%s\tbacking=%s\n' \
        "$_ss_dev" "$_ss_ra" "$_ss_lt" "$_ss_mp" "${_ss_bf:-none}" >> "$_ss_tmp" 2>/dev/null || {
        rm -f "$_ss_tmp" 2>/dev/null
        return 0
    }
    chmod 0600 "$_ss_tmp" 2>/dev/null || true
    mv -f "$_ss_tmp" "$STATE_FILE" 2>/dev/null || rm -f "$_ss_tmp" 2>/dev/null
}

cmd_status() {
    _st_filter=${1:-}
    _st_found=0
    for _st_dev in $(list_target_loops "$_st_filter"); do
        _st_found=1
        _st_d="$SYS_DIR/$_st_dev"
        _st_bf=""; read_sysfs "$_st_d/loop/backing_file" && _st_bf=$_rs_val
        _st_dio="?"; read_sysfs "$_st_d/loop/dio" && _st_dio=$_rs_val
        _st_lbs="?"; read_sysfs "$_st_d/queue/logical_block_size" && _st_lbs=$_rs_val
        _st_pbs="?"; read_sysfs "$_st_d/queue/physical_block_size" && _st_pbs=$_rs_val
        _st_ra="?"; read_sysfs "$_st_d/queue/read_ahead_kb" && _st_ra=$_rs_val
        _st_nr="?"; read_sysfs "$_st_d/queue/nr_requests" && _st_nr=$_rs_val
        _st_sched="?"; read_sysfs "$_st_d/queue/scheduler" && _st_sched=$_rs_val
        _st_lt="unmounted"
        _st_mnt="-"
        if find_mount "$_st_dev"; then
            _st_mnt=$_mp
            if has_opt "$_mopts" "lazytime"; then
                _st_lt=1
            else
                _st_lt=0
            fi
        fi
        printf 'dev=%s backing=%s dio=%s lbs=%s pbs=%s read_ahead_kb=%s nr_requests=%s lazytime=%s mnt=%s sched="%s"\n' \
            "$_st_dev" "$_st_bf" "$_st_dio" "$_st_lbs" "$_st_pbs" \
            "$_st_ra" "$_st_nr" "$_st_lt" "$_st_mnt" "$_st_sched"
    done
    if [ "$_st_found" = "0" ]; then
        printf 'no matching Droidspaces loop devices\n'
    fi
    return 0
}

cmd_apply() {
    if [ "$LOOP_TUNE" = "0" ] || [ -e "$SENTINEL" ]; then
        return 0
    fi
    _ap_filter=${1:-}
    for _ap_dev in $(list_target_loops "$_ap_filter"); do
        _ap_d="$SYS_DIR/$_ap_dev"
        _ap_ra_path="$_ap_d/queue/read_ahead_kb"
        _ap_orig_ra=""
        if read_int "$_ap_ra_path"; then
            _ap_orig_ra=$_rs_val
        fi

        _ap_orig_lt="none"
        _ap_mp="-"
        _ap_need_lt=0
        if find_mount "$_ap_dev"; then
            _ap_mp=$_mp
            if has_opt "$_mopts" "lazytime"; then
                _ap_orig_lt=1
            else
                _ap_orig_lt=0
                _ap_need_lt=1
            fi
        fi

        _ap_bf=""
        read_sysfs "$_ap_d/loop/backing_file" && _ap_bf=$_rs_val
        save_state_once "$_ap_dev" "${_ap_orig_ra:-none}" "$_ap_orig_lt" "$_ap_mp" "$_ap_bf"

        # Online read_ahead_kb tune (non-fatal if unwritable or missing).
        if [ -n "$_ap_orig_ra" ] && [ -e "$_ap_ra_path" ]; then
            case "$TARGET_RA_KB" in
                ''|*[!0-9]*) ;;
                *)
                    { printf '%s\n' "$TARGET_RA_KB" > "$_ap_ra_path"; } 2>/dev/null || true
                    ;;
            esac
        fi

        # Online lazytime remount (reversible with nolazytime).
        if [ "$ENABLE_LAZYTIME" = "1" ] && [ "$_ap_need_lt" = "1" ] && [ "$_ap_mp" != "-" ]; then
            "$MOUNT_CMD" -o remount,lazytime "$_ap_mp" >/dev/null 2>&1 || true
        fi

        # Honest DIO check: cannot safely enable online when lbs=512 (EINVAL).
        if read_sysfs "$_ap_d/loop/dio" && [ "$_rs_val" = "0" ]; then
            _ap_lbs="?"
            read_sysfs "$_ap_d/queue/logical_block_size" && _ap_lbs=$_rs_val
            printf 'u2604-loop-tune: note %s has dio=0 (lbs=%s); LOOP_SET_DIRECT_IO requires lbs=4096 at attach time\n' \
                "$_ap_dev" "$_ap_lbs" >&2
        fi
    done
    return 0
}

cmd_revert() {
    [ -f "$STATE_FILE" ] || return 0
    _rv_filter=${1:-}
    _rv_tmp="${STATE_FILE}.tmp.$$"
    _rv_kept=0
    { printf '' > "$_rv_tmp"; } 2>/dev/null || return 0

    while IFS='	' read -r _rv_dev _rv_f1 _rv_f2 _rv_f3 _rv_f4; do
        [ -n "$_rv_dev" ] || continue
        _rv_saved_bf=""
        case "${_rv_f4:-}" in
            backing=*) _rv_saved_bf=${_rv_f4#backing=} ;;
        esac
        _rv_bf_path="$SYS_DIR/$_rv_dev/loop/backing_file"
        _rv_live_bf=""
        read_sysfs "$_rv_bf_path" && _rv_live_bf=$_rs_val

        _rv_do=1
        if [ -n "$_rv_filter" ]; then
            _rv_do=0
            if [ -n "$_rv_saved_bf" ] && [ "$_rv_saved_bf" != "none" ]; then
                case "$_rv_saved_bf" in
                    "${BACKING_PREFIX}${_rv_filter}/"*) _rv_do=1 ;;
                esac
            elif [ -n "$_rv_live_bf" ]; then
                case "$_rv_live_bf" in
                    "${BACKING_PREFIX}${_rv_filter}/"*) _rv_do=1 ;;
                esac
            fi
        fi
        if [ "$_rv_do" = "0" ]; then
            if [ -n "${_rv_f4:-}" ]; then
                printf '%s\t%s\t%s\t%s\t%s\n' "$_rv_dev" "$_rv_f1" "$_rv_f2" "$_rv_f3" "$_rv_f4" >> "$_rv_tmp" 2>/dev/null || true
            else
                printf '%s\t%s\t%s\t%s\n' "$_rv_dev" "$_rv_f1" "$_rv_f2" "$_rv_f3" >> "$_rv_tmp" 2>/dev/null || true
            fi
            _rv_kept=1
            continue
        fi

        _rv_ra=${_rv_f1#ra_kb=}
        _rv_lt=${_rv_f2#lazytime=}
        _rv_mp=${_rv_f3#mnt=}

        # Guard against reverting a loop device already reused by another backing file.
        _rv_reused=0
        if [ -n "$_rv_saved_bf" ] && [ "$_rv_saved_bf" != "none" ] && \
           [ -n "$_rv_live_bf" ] && [ "$_rv_live_bf" != "$_rv_saved_bf" ]; then
            _rv_reused=1
        fi

        if [ "$_rv_reused" = "0" ]; then
            _rv_ra_path="$SYS_DIR/$_rv_dev/queue/read_ahead_kb"
            if [ -n "$_rv_ra" ] && [ "$_rv_ra" != "none" ] && [ -e "$_rv_ra_path" ]; then
                case "$_rv_ra" in
                    *[!0-9]*) ;;
                    *) { printf '%s\n' "$_rv_ra" > "$_rv_ra_path"; } 2>/dev/null || true ;;
                esac
            fi

            if [ "$_rv_lt" = "0" ] && [ -n "$_rv_mp" ] && [ "$_rv_mp" != "-" ]; then
                if find_mount "$_rv_dev" && [ "$_mp" = "$_rv_mp" ] && has_opt "$_mopts" "lazytime"; then
                    "$MOUNT_CMD" -o remount,nolazytime "$_rv_mp" >/dev/null 2>&1 || true
                fi
            fi
        fi
    done < "$STATE_FILE"

    if [ "$_rv_kept" = "1" ]; then
        chmod 0600 "$_rv_tmp" 2>/dev/null || true
        mv -f "$_rv_tmp" "$STATE_FILE" 2>/dev/null || rm -f "$_rv_tmp" 2>/dev/null
    else
        rm -f "$_rv_tmp" "$STATE_FILE" 2>/dev/null
    fi
    return 0
}

case "${1:-}" in
    --status)
        cmd_status "${2:-}"
        ;;
    --apply)
        cmd_apply "${2:-}"
        ;;
    --revert)
        cmd_revert "${2:-}"
        ;;
    *)
        printf 'usage: %s --status|--apply|--revert [container_name]\n' "${0##*/}" >&2
        exit 2
        ;;
esac

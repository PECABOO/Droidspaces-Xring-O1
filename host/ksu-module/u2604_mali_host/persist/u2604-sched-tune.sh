#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604-sched-tune.sh -- XRING O1 foreground CPU scheduling tiers (HyperOS 4).
#
# One-shot, zero-resident-process helper driven by u2604-powersave-watch.sh:
#   * bright screen + com.anland.consumer foreground -> apply configured tier
#     (default: perf; balanced is the automatic warm step-down);
#   * hot thermal condition -> restore stock immediately and enter cooldown;
#   * background / screen-off / container stop -> --restore returns every
#     touched node to its exact saved original value.
#
# Safety:
#   * never touches thermal_message writes, gpufreq/ddr/l3 devfreq, or system
#     partitions; thermal sensors are read-only and resolved by zone type;
#   * originals are saved exactly once (0600 atomic tmp + mv) and never
#     overwritten while tuned; restore is crash-safe and idempotent;
#   * all sysfs/procfs reads use $(cat ...), avoiding the Android mksh `read`
#     truncation quirk on zero-size procfs/sysfs nodes.

# shellcheck shell=sh

umask 022

PERSIST=${U2604_SCHED_PERSIST:-${PERSIST:-/data/adb/u2604-mali-host}}
RUN_DIR=${U2604_SCHED_RUN_DIR:-${RUN_DIR:-$PERSIST/run}}
SYS_CPU_ROOT=${U2604_SCHED_SYS_CPU_ROOT:-${SYS_CPU_ROOT:-/sys/devices/system/cpu}}
WALT_ROOT=${U2604_SCHED_WALT_ROOT:-${WALT_ROOT:-/proc/sys/walt}}
CPUCTL_TOPAPP=${U2604_SCHED_CPUCTL_TOPAPP:-${CPUCTL_TOPAPP:-/dev/cpuctl/top-app/cpu.uclamp.min}}
THERMAL_ROOT=${U2604_SCHED_THERMAL_ROOT:-${THERMAL_ROOT:-/sys/class/thermal}}
BOARD_TEMP_PATH=${U2604_SCHED_BOARD_TEMP_PATH:-${BOARD_TEMP_PATH:-/sys/class/thermal/thermal_message/board_sensor_temp}}
BATT_TEMP_PATH=${U2604_SCHED_BATT_TEMP_PATH:-${BATT_TEMP_PATH:-/sys/class/power_supply/battery/temp}}
GPU_STATUS_PATH=${U2604_SCHED_GPU_STATUS_PATH:-${GPU_STATUS_PATH:-/data/local/tmp/mb-sock-ubuntu2604/gpufreq-boost.status}}

PROFILE_FILE=${U2604_SCHED_PROFILE_FILE:-$PERSIST/sched-profile}
NO_SENTINEL=${U2604_SCHED_NO_SENTINEL:-$PERSIST/no-sched-tune}
ORIG_STATE=$RUN_DIR/sched-orig.state
TIER_STATE=$RUN_DIR/sched-tier.state
APPLIED_STATE=$RUN_DIR/sched-applied.state

CORE_CTL_ENABLE=$SYS_CPU_ROOT/cpu8/core_ctl/enable
HISPEED_P2=$SYS_CPU_ROOT/cpufreq/policy2/xres/hispeed_freq
HISPEED_P4=$SYS_CPU_ROOT/cpufreq/policy4/xres/hispeed_freq
HISPEED_P8=$SYS_CPU_ROOT/cpufreq/policy8/xres/hispeed_freq
SCALING_MAX_P2=$SYS_CPU_ROOT/cpufreq/policy2/scaling_max_freq
SCALING_MAX_P4=$SYS_CPU_ROOT/cpufreq/policy4/scaling_max_freq
SCALING_MAX_P8=$SYS_CPU_ROOT/cpufreq/policy8/scaling_max_freq
WALT_UPMIGRATE=$WALT_ROOT/sched_upmigrate
WALT_DOWNMIGRATE=$WALT_ROOT/sched_downmigrate
WALT_SCHED_BOOST=$WALT_ROOT/sched_boost
WALT_ROTATE_BIG=$WALT_ROOT/sched_walt_rotate_big_tasks
WALT_MIN_UTIL_BOOST=$WALT_ROOT/sched_min_task_util_for_boost
WALT_MIN_UTIL_UCLAMP=$WALT_ROOT/sched_min_task_util_for_uclamp

mkdir -p "$PERSIST" "$RUN_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null || true

usage() {
    printf 'usage: %s [--apply [perf|balanced]] [--eval] [--restore] [--profile <perf|balanced|off>] [--status]\n' "${0##*/}"
}

# Normalize whitespace (tabs/newlines/multiple spaces) without forking.
norm_str() {
    # shellcheck disable=SC2086  # intentional word splitting for normalization
    set -- $1
    _ns_out=$*
}

key_path_set() {
    case "$1" in
        core_ctl_enable) _kp_path=$CORE_CTL_ENABLE ;;
        uclamp_min) _kp_path=$CPUCTL_TOPAPP ;;
        hispeed_p2) _kp_path=$HISPEED_P2 ;;
        hispeed_p4) _kp_path=$HISPEED_P4 ;;
        hispeed_p8) _kp_path=$HISPEED_P8 ;;
        sched_upmigrate) _kp_path=$WALT_UPMIGRATE ;;
        sched_downmigrate) _kp_path=$WALT_DOWNMIGRATE ;;
        sched_boost) _kp_path=$WALT_SCHED_BOOST ;;
        sched_walt_rotate_big_tasks) _kp_path=$WALT_ROTATE_BIG ;;
        sched_min_task_util_for_boost) _kp_path=$WALT_MIN_UTIL_BOOST ;;
        sched_min_task_util_for_uclamp) _kp_path=$WALT_MIN_UTIL_UCLAMP ;;
        *) _kp_path=""; return 1 ;;
    esac
    return 0
}

# read_node_into <path>: normalized node value in _rn_val.
read_node_into() {
    _rn_val=""
    [ -r "$1" ] || return 1
    _rn_val=$(cat "$1" 2>/dev/null) || { _rn_val=""; return 1; }
    norm_str "$_rn_val"
    _rn_val=$_ns_out
    [ -n "$_rn_val" ] || return 1
    return 0
}

# read_int_file <path>: validated integer value in _ri_val.
read_int_file() {
    _ri_val=""
    [ -r "$1" ] || return 1
    _ri_val=$(cat "$1" 2>/dev/null) || { _ri_val=""; return 1; }
    norm_str "$_ri_val"
    _ri_val=$_ns_out
    case "$_ri_val" in
        '') return 1 ;;
        -*) case "${_ri_val#-}" in ''|*[!0-9]*) _ri_val=""; return 1 ;; esac ;;
        *) case "$_ri_val" in *[!0-9]*) _ri_val=""; return 1 ;; esac ;;
    esac
    return 0
}

write_node() {
    [ -e "$1" ] || return 1
    if [ -n "${U2604_SCHED_WRITE_HOOK:-}" ]; then
        "$U2604_SCHED_WRITE_HOOK" "$1" "$2" && return 0
        return 1
    fi
    if { printf '%s\n' "$2" > "$1"; } 2>/dev/null; then
        return 0
    fi
    return 1
}

# The WALT kernel enforces sched_upmigrate >= sched_downmigrate on every
# sysctl write (-EINVAL otherwise).  Lowering: write down first (new down <=
# old up), then up.  Raising: the first down write is rejected, up succeeds,
# then down is retried.  Verify both nodes after writing.
write_walt_migrate_pair() {
    _wm_up=$1
    _wm_down=$2
    _wm_has_up=0
    _wm_has_down=0
    [ -e "$WALT_UPMIGRATE" ] && _wm_has_up=1
    [ -e "$WALT_DOWNMIGRATE" ] && _wm_has_down=1
    if [ "$_wm_has_up" = "0" ] && [ "$_wm_has_down" = "0" ]; then
        return 0
    fi
    if [ "$_wm_has_up" = "1" ] && [ "$_wm_has_down" = "1" ]; then
        _wm_try=0
        while [ "$_wm_try" -lt 3 ]; do
            _wm_try=$((_wm_try + 1))
            _wm_down_ok=0
            if write_node "$WALT_DOWNMIGRATE" "$_wm_down"; then
                _wm_down_ok=1
            fi
            write_node "$WALT_UPMIGRATE" "$_wm_up" || true
            if [ "$_wm_down_ok" != "1" ]; then
                write_node "$WALT_DOWNMIGRATE" "$_wm_down" || true
            fi
            if read_node_into "$WALT_UPMIGRATE" && [ "$_rn_val" = "$_wm_up" ] \
               && read_node_into "$WALT_DOWNMIGRATE" && [ "$_rn_val" = "$_wm_down" ]; then
                return 0
            fi
            # Unexpected external state: lower down then raise up and retry.
            write_node "$WALT_DOWNMIGRATE" "$_wm_down" || true
            write_node "$WALT_UPMIGRATE" "$_wm_up" || true
            if read_node_into "$WALT_UPMIGRATE" && [ "$_rn_val" = "$_wm_up" ] \
               && read_node_into "$WALT_DOWNMIGRATE" && [ "$_rn_val" = "$_wm_down" ]; then
                return 0
            fi
        done
        return 1
    fi
    if [ "$_wm_has_up" = "1" ]; then
        write_node "$WALT_UPMIGRATE" "$_wm_up" || true
        if read_node_into "$WALT_UPMIGRATE" && [ "$_rn_val" = "$_wm_up" ]; then
            return 0
        fi
        return 1
    fi
    write_node "$WALT_DOWNMIGRATE" "$_wm_down" || true
    if read_node_into "$WALT_DOWNMIGRATE" && [ "$_rn_val" = "$_wm_down" ]; then
        return 0
    fi
    return 1
}

orig_get() {
    _og_val=""
    [ -r "$ORIG_STATE" ] || return 1
    while IFS='=' read -r _og_k _og_v; do
        if [ "$_og_k" = "$1" ]; then
            _og_val=$_og_v
            return 0
        fi
    done < "$ORIG_STATE"
    return 1
}

# Save exact originals once, before the first mutation.  Existing state is
# never overwritten, so a crash/restart can never save tuned values as stock.
save_orig_once() {
    [ -e "$ORIG_STATE" ] && return 0
    _so_tmp=$ORIG_STATE.tmp.$$
    { printf '' > "$_so_tmp"; } 2>/dev/null || return 0
    _so_count=0
    for _so_key in core_ctl_enable uclamp_min hispeed_p2 hispeed_p4 hispeed_p8 \
                   sched_upmigrate sched_downmigrate sched_boost \
                   sched_walt_rotate_big_tasks \
                   sched_min_task_util_for_boost sched_min_task_util_for_uclamp; do
        key_path_set "$_so_key" || continue
        if read_node_into "$_kp_path"; then
            printf '%s=%s\n' "$_so_key" "$_rn_val" >> "$_so_tmp" 2>/dev/null || true
            _so_count=$((_so_count + 1))
        fi
    done
    if [ "$_so_count" -gt 0 ]; then
        chmod 0600 "$_so_tmp" 2>/dev/null || true
        if [ -e "$ORIG_STATE" ] || ! mv -f "$_so_tmp" "$ORIG_STATE" 2>/dev/null; then
            rm -f "$_so_tmp" 2>/dev/null
        fi
    else
        rm -f "$_so_tmp" 2>/dev/null
    fi
}

read_tier() {
    _cur_tier=off
    if [ -r "$TIER_STATE" ]; then
        _rt_raw=$(cat "$TIER_STATE" 2>/dev/null)
        norm_str "$_rt_raw"
        case "$_ns_out" in
            off|balanced|perf|cooldown) _cur_tier=$_ns_out ;;
        esac
    fi
}

write_tier() {
    _wt_tmp=$TIER_STATE.tmp.$$
    if { printf '%s\n' "$1" > "$_wt_tmp"; } 2>/dev/null; then
        chmod 0600 "$_wt_tmp" 2>/dev/null || true
        if mv -f "$_wt_tmp" "$TIER_STATE" 2>/dev/null; then
            return 0
        fi
    fi
    rm -f "$_wt_tmp" 2>/dev/null
    return 1
}

read_profile() {
    _profile_val=perf
    [ -r "$PROFILE_FILE" ] || return 0
    _rp_raw=$(cat "$PROFILE_FILE" 2>/dev/null)
    norm_str "$_rp_raw"
    case "$_ns_out" in
        perf|balanced|off) _profile_val=$_ns_out ;;
    esac
    return 0
}

# target_set <tier> <key>: desired value in _tg_val, clamped for hispeed.
target_set() {
    _tg_tier=$1
    _tg_key=$2
    _tg_val=""
    case "$_tg_key" in
        core_ctl_enable) _tg_val=0 ;;
        uclamp_min)
            case "$_tg_tier" in
                perf) _tg_val=50.00 ;;
                balanced) _tg_val=25.00 ;;
            esac
            ;;
        hispeed_p2) _tg_val=1536000 ;;
        hispeed_p4)
            case "$_tg_tier" in
                perf) _tg_val=2544000 ;;
                balanced)
                    _tg_val=1728000
                    if orig_get hispeed_p4; then
                        case "$_og_val" in
                            ''|*[!0-9]*) ;;
                            *) if [ "$_og_val" -ge 1728000 ]; then _tg_val=$_og_val; fi ;;
                        esac
                    fi
                    ;;
            esac
            ;;
        hispeed_p8)
            case "$_tg_tier" in
                perf) _tg_val=2793600 ;;
                balanced) _tg_val=2400000 ;;
            esac
            ;;
        sched_upmigrate)
            case "$_tg_tier" in
                perf) _tg_val="75 75 75" ;;
                balanced) _tg_val="85 85 85" ;;
            esac
            ;;
        sched_downmigrate)
            case "$_tg_tier" in
                perf) _tg_val="65 65 65" ;;
                balanced) _tg_val="75 75 75" ;;
            esac
            ;;
        sched_boost)
            case "$_tg_tier" in
                perf) _tg_val=1 ;;
                balanced) _tg_val=0 ;;
            esac
            ;;
        sched_walt_rotate_big_tasks) _tg_val=1 ;;
        sched_min_task_util_for_boost) _tg_val=35 ;;
        sched_min_task_util_for_uclamp) _tg_val=35 ;;
        *) return 1 ;;
    esac
    [ -n "$_tg_val" ] || return 1
    case "$_tg_key" in
        hispeed_p2) _tg_max=$SCALING_MAX_P2 ;;
        hispeed_p4) _tg_max=$SCALING_MAX_P4 ;;
        hispeed_p8) _tg_max=$SCALING_MAX_P8 ;;
        *) _tg_max="" ;;
    esac
    if [ -n "$_tg_max" ] && [ -r "$_tg_max" ]; then
        if read_int_file "$_tg_max"; then
            case "$_tg_val" in
                ''|*[!0-9]*) ;;
                *) if [ "$_tg_val" -gt "$_ri_val" ]; then _tg_val=$_ri_val; fi ;;
            esac
        fi
    fi
    return 0
}

# True only when the tier is unchanged and every applied value still matches.
tier_matches() {
    _tm_tier=$1
    [ -r "$TIER_STATE" ] || return 1
    _tm_raw=$(cat "$TIER_STATE" 2>/dev/null)
    norm_str "$_tm_raw"
    [ "$_ns_out" = "$_tm_tier" ] || return 1
    [ -r "$APPLIED_STATE" ] || return 1
    _tm_n=0
    while IFS='=' read -r _tm_k _tm_v; do
        [ -n "$_tm_k" ] || continue
        key_path_set "$_tm_k" || return 1
        [ -e "$_kp_path" ] || return 1
        read_node_into "$_kp_path" || return 1
        [ "$_rn_val" = "$_tm_v" ] || return 1
        _tm_n=$((_tm_n + 1))
    done < "$APPLIED_STATE"
    [ "$_tm_n" -gt 0 ] || return 1
    return 0
}

apply_tier() {
    _at_tier=$1
    if tier_matches "$_at_tier"; then
        return 0
    fi
    save_orig_once
    _at_tmp=$APPLIED_STATE.tmp.$$
    if ! { printf '' > "$_at_tmp"; } 2>/dev/null; then
        _at_tmp=""
    fi
    _at_count=0
    for _at_key in core_ctl_enable uclamp_min hispeed_p2 hispeed_p4 hispeed_p8 \
                   sched_boost \
                   sched_walt_rotate_big_tasks \
                   sched_min_task_util_for_boost sched_min_task_util_for_uclamp; do
        target_set "$_at_tier" "$_at_key" || continue
        key_path_set "$_at_key" || continue
        [ -e "$_kp_path" ] || continue
        _at_cur=""
        if read_node_into "$_kp_path"; then
            _at_cur=$_rn_val
        fi
        if [ "$_at_cur" != "$_tg_val" ]; then
            write_node "$_kp_path" "$_tg_val" || true
        fi
        if [ -n "$_at_tmp" ]; then
            printf '%s=%s\n' "$_at_key" "$_tg_val" >> "$_at_tmp" 2>/dev/null || true
        fi
        _at_count=$((_at_count + 1))
    done
    # WALT migrate pair needs ordering-safe writes for the kernel invariant.
    _at_up=""
    _at_down=""
    if target_set "$_at_tier" sched_upmigrate; then
        _at_up=$_tg_val
    fi
    if target_set "$_at_tier" sched_downmigrate; then
        _at_down=$_tg_val
    fi
    _at_pair_needed=0
    if [ -n "$_at_up" ] && [ -e "$WALT_UPMIGRATE" ]; then
        if ! read_node_into "$WALT_UPMIGRATE" || [ "$_rn_val" != "$_at_up" ]; then
            _at_pair_needed=1
        fi
    fi
    if [ -n "$_at_down" ] && [ -e "$WALT_DOWNMIGRATE" ]; then
        if ! read_node_into "$WALT_DOWNMIGRATE" || [ "$_rn_val" != "$_at_down" ]; then
            _at_pair_needed=1
        fi
    fi
    if [ "$_at_pair_needed" = "1" ]; then
        write_walt_migrate_pair "$_at_up" "$_at_down" || true
    fi
    if [ -n "$_at_up" ] && [ -e "$WALT_UPMIGRATE" ]; then
        if [ -n "$_at_tmp" ]; then
            printf '%s=%s\n' "sched_upmigrate" "$_at_up" >> "$_at_tmp" 2>/dev/null || true
        fi
        _at_count=$((_at_count + 1))
    fi
    if [ -n "$_at_down" ] && [ -e "$WALT_DOWNMIGRATE" ]; then
        if [ -n "$_at_tmp" ]; then
            printf '%s=%s\n' "sched_downmigrate" "$_at_down" >> "$_at_tmp" 2>/dev/null || true
        fi
        _at_count=$((_at_count + 1))
    fi
    if [ -n "$_at_tmp" ]; then
        if [ "$_at_count" -gt 0 ]; then
            chmod 0600 "$_at_tmp" 2>/dev/null || true
            if ! mv -f "$_at_tmp" "$APPLIED_STATE" 2>/dev/null; then
                rm -f "$_at_tmp" 2>/dev/null
            fi
        else
            rm -f "$_at_tmp" 2>/dev/null
            rm -f "$APPLIED_STATE" 2>/dev/null
        fi
    fi
    read_tier
    if [ "$_cur_tier" != "$_at_tier" ]; then
        write_tier "$_at_tier"
    fi
    return 0
}

# restore_values <keep_orig 0|1>
restore_values() {
    _rv_keep=$1
    _rv_up=""
    _rv_down=""
    if [ -r "$ORIG_STATE" ]; then
        if orig_get sched_upmigrate; then
            _rv_up=$_og_val
        fi
        if orig_get sched_downmigrate; then
            _rv_down=$_og_val
        fi
        while IFS='=' read -r _rv_k _rv_v; do
            [ -n "$_rv_k" ] || continue
            [ -n "$_rv_v" ] || continue
            case "$_rv_k" in
                sched_upmigrate|sched_downmigrate) continue ;;
            esac
            key_path_set "$_rv_k" || continue
            [ -e "$_kp_path" ] || continue
            write_node "$_kp_path" "$_rv_v" || true
        done < "$ORIG_STATE"
        if [ -n "$_rv_up" ] && [ -n "$_rv_down" ]; then
            write_walt_migrate_pair "$_rv_up" "$_rv_down" || true
        elif [ -n "$_rv_up" ]; then
            write_node "$WALT_UPMIGRATE" "$_rv_up" || true
        elif [ -n "$_rv_down" ]; then
            write_node "$WALT_DOWNMIGRATE" "$_rv_down" || true
        fi
    fi
    rm -f "$APPLIED_STATE" 2>/dev/null
    if [ "$_rv_keep" != "1" ]; then
        rm -f "$ORIG_STATE" 2>/dev/null
    fi
}

cmd_restore() {
    restore_values 0
    write_tier off
}

thermal_read() {
    THERMAL_SHELL=""
    THERMAL_SOC=""
    THERMAL_BOARD=""
    THERMAL_BATT=""
    THERMAL_GUARD=0
    for _tr_z in "$THERMAL_ROOT"/thermal_zone*; do
        [ -d "$_tr_z" ] || continue
        [ -r "$_tr_z/type" ] || continue
        _tr_type=$(cat "$_tr_z/type" 2>/dev/null)
        norm_str "$_tr_type"
        case "$_ns_out" in
            shell-thermal)
                if [ -z "$THERMAL_SHELL" ] && read_int_file "$_tr_z/temp"; then
                    THERMAL_SHELL=$_ri_val
                fi
                ;;
            soc-thermal)
                if [ -z "$THERMAL_SOC" ] && read_int_file "$_tr_z/temp"; then
                    THERMAL_SOC=$_ri_val
                fi
                ;;
        esac
    done
    if read_int_file "$BOARD_TEMP_PATH"; then
        THERMAL_BOARD=$_ri_val
    fi
    if read_int_file "$BATT_TEMP_PATH"; then
        THERMAL_BATT=$_ri_val
    fi
    if [ -r "$GPU_STATUS_PATH" ]; then
        _tr_gpu=$(cat "$GPU_STATUS_PATH" 2>/dev/null)
        case "$_tr_gpu" in
            *thermal_guard=1*|*THERMAL_COOLDOWN*) THERMAL_GUARD=1 ;;
        esac
    fi
    return 0
}

int_ge() {
    [ -n "$1" ] || return 1
    [ "$1" -ge "$2" ]
}

int_lt() {
    [ -z "$1" ] && return 0
    [ "$1" -lt "$2" ]
}

thermal_hot() {
    [ "$THERMAL_GUARD" = "1" ] && return 0
    int_ge "$THERMAL_SHELL" 49000 && return 0
    int_ge "$THERMAL_BOARD" 47000 && return 0
    int_ge "$THERMAL_SOC" 92000 && return 0
    int_ge "$THERMAL_BATT" 410 && return 0
    return 1
}

thermal_warm() {
    int_ge "$THERMAL_SHELL" 45000 && return 0
    int_ge "$THERMAL_BOARD" 43000 && return 0
    int_ge "$THERMAL_SOC" 86000 && return 0
    return 1
}

thermal_warm_cool() {
    int_lt "$THERMAL_SHELL" 42000 || return 1
    int_lt "$THERMAL_BOARD" 40000 || return 1
    int_lt "$THERMAL_SOC" 80000 || return 1
    return 0
}

thermal_cooldown_recover() {
    int_lt "$THERMAL_SHELL" 43000 || return 1
    int_lt "$THERMAL_BOARD" 41000 || return 1
    int_lt "$THERMAL_SOC" 86000 || return 1
    int_lt "$THERMAL_BATT" 400 || return 1
    [ "$THERMAL_GUARD" != "1" ] || return 1
    return 0
}

eval_sched() {
    _es_force=$1
    if [ -e "$NO_SENTINEL" ]; then
        cmd_restore
        return 0
    fi
    read_profile
    if [ "$_profile_val" = "off" ]; then
        cmd_restore
        return 0
    fi
    if [ -n "$_es_force" ]; then
        _es_prof=$_es_force
    else
        _es_prof=$_profile_val
    fi
    thermal_read
    read_tier
    if thermal_hot; then
        if [ "$_cur_tier" = "cooldown" ] && [ ! -e "$APPLIED_STATE" ]; then
            return 0
        fi
        restore_values 1
        if [ "$_cur_tier" != "cooldown" ]; then
            write_tier cooldown
        fi
        return 0
    fi
    if [ "$_cur_tier" = "cooldown" ]; then
        if ! thermal_cooldown_recover; then
            # Crash leftover: never keep tuned values while still cooling.
            if [ -e "$APPLIED_STATE" ]; then
                restore_values 1
            fi
            return 0
        fi
    fi
    if [ "$_es_prof" = "balanced" ]; then
        _es_desired=balanced
    elif thermal_warm; then
        _es_desired=balanced
    elif [ "$_cur_tier" = "balanced" ] && ! thermal_warm_cool; then
        _es_desired=balanced
    else
        _es_desired=perf
    fi
    apply_tier "$_es_desired"
    return 0
}

cmd_apply() {
    _ca_arg=$1
    if [ -n "$_ca_arg" ]; then
        case "$_ca_arg" in
            perf|balanced) ;;
            *)
                usage >&2
                return 2
                ;;
        esac
    fi
    if [ -e "$NO_SENTINEL" ]; then
        cmd_restore
        return 0
    fi
    read_profile
    if [ "$_profile_val" = "off" ]; then
        cmd_restore
        return 0
    fi
    eval_sched "$_ca_arg"
    return 0
}

cmd_profile() {
    _cp_val=$1
    case "$_cp_val" in
        perf|balanced|off) ;;
        *)
            usage >&2
            return 2
            ;;
    esac
    mkdir -p "$PERSIST" 2>/dev/null
    _cp_tmp=$PROFILE_FILE.tmp.$$
    if { printf '%s\n' "$_cp_val" > "$_cp_tmp"; } 2>/dev/null; then
        chmod 0644 "$_cp_tmp" 2>/dev/null || true
        if mv -f "$_cp_tmp" "$PROFILE_FILE" 2>/dev/null; then
            printf 'sched-profile=%s\n' "$_cp_val"
            return 0
        fi
    fi
    rm -f "$_cp_tmp" 2>/dev/null
    printf 'failed to write %s\n' "$PROFILE_FILE" >&2
    return 1
}

cmd_status() {
    read_profile
    read_tier
    thermal_read
    if [ -e "$NO_SENTINEL" ]; then
        _cs_sent=present
    else
        _cs_sent=absent
    fi
    printf 'profile=%s\n' "$_profile_val"
    printf 'tier=%s\n' "$_cur_tier"
    printf 'sentinel=%s\n' "$_cs_sent"
    printf 'shell=%s\n' "${THERMAL_SHELL:-unknown}"
    printf 'soc=%s\n' "${THERMAL_SOC:-unknown}"
    printf 'board=%s\n' "${THERMAL_BOARD:-unknown}"
    printf 'battery=%s\n' "${THERMAL_BATT:-unknown}"
    printf 'thermal_guard=%s\n' "$THERMAL_GUARD"
    for _cs_key in core_ctl_enable uclamp_min hispeed_p2 hispeed_p4 hispeed_p8 \
                   sched_upmigrate sched_downmigrate sched_boost \
                   sched_walt_rotate_big_tasks \
                   sched_min_task_util_for_boost sched_min_task_util_for_uclamp; do
        key_path_set "$_cs_key" || continue
        if read_node_into "$_kp_path"; then
            printf '%s=%s\n' "$_cs_key" "$_rn_val"
        else
            printf '%s=unknown\n' "$_cs_key"
        fi
    done
    return 0
}

case "${1:-}" in
    --apply)
        cmd_apply "${2:-}"
        exit $?
        ;;
    --eval)
        eval_sched ""
        exit 0
        ;;
    --restore)
        cmd_restore
        exit 0
        ;;
    --profile)
        if [ $# -lt 2 ]; then
            usage >&2
            exit 2
        fi
        cmd_profile "$2"
        exit $?
        ;;
    --status)
        cmd_status
        exit 0
        ;;
    -h|--help)
        usage
        exit 0
        ;;
    *)
        usage >&2
        exit 2
        ;;
esac

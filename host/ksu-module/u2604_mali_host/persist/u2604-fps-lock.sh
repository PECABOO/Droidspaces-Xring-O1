#!/system/bin/sh
# u2604-fps-lock.sh - reversible built-in panel refresh-rate lock for XRING O1
# HyperOS 4 (jinghu / violin / dijun).
#
# Usage:
#   u2604-fps-lock.sh lock [hz]   Lock internal panel to target Hz (default: 120)
#   u2604-fps-lock.sh unlock      Restore automatic LTPO/adaptive refresh rate
#   u2604-fps-lock.sh status      Read-only status and detected mode table
#
# Safety:
#   * Uses only the reversible HyperOS SurfaceFlinger transaction 1035 and
#     standard `cmd display` user-preferred-mode requests.
#   * Never restarts vendor.hwcomposer-3 or system_server; no system-restart
#     instruction and no pattern-kill command anywhere.
#   * Idempotent: lock on an already-locked target and unlock on an already
#     automatic display are no-ops.
#
# Implementation note (HyperOS 4.0.5 / jinghu):
#   Transaction 1035 takes an SF DisplayModeId and targets the internal
#   PhysicalDisplayId. Passing modeId -1 clears the debug override flag but
#   leaves RefreshRateSelector's displayManagerPolicy pinned to the locked
#   mode; unlock() therefore also triggers a transient, non-persisted
#   user-preferred-mode request (store=false) followed by clear, which makes
#   DisplayModeDirector resend the full display policy. Persistent display
#   settings are not modified.
#
# Inspired by the MIT-licensed liang1228/Midex (SurfaceFlinger 1035 mode
# switching) and zhentouzz/Xring-144Hz-Unlock (HyperOS 4 built-in refresh-rate
# facts). No third-party code is bundled.
#
# shellcheck shell=sh

set -u

PATH="/system/bin:/vendor/bin:/system/xbin:$PATH"
export PATH

PROG=${0##*/}
FPS_CACHE=${U2604_FPS_CACHE:-/data/adb/u2604-mali-host/fps-lock.cache}
BOOT_ID_PATH=${U2604_FPS_BOOT_ID_PATH:-/proc/sys/kernel/random/boot_id}

die() {
    printf '%s: %s\n' "$PROG" "$*" >&2
    exit 1
}

require_root() {
    [ "$(id -u)" = "0" ] || die "root is required"
}

valid_hz() {
    case "$1" in
        ''|*[!0-9.]*|*.*.*) return 1 ;;
        .*) return 1 ;;
    esac
    return 0
}

# Read the internal display's DisplayDeviceInfo line once.
internal_line() {
    dumpsys display 2>/dev/null | awk '
        /DisplayDeviceInfo\{/ && /type INTERNAL/ { print; exit }
    '
}

internal_phys_id() {
    _line=$1
    _id=$(printf '%s\n' "$_line" | sed -n 's/.*address StablePhysical{id=\([0-9][0-9]*\),.*/\1/p' | head -n 1)
    if [ -z "$_id" ]; then
        _id=$(printf '%s\n' "$_line" | sed -n 's/.*uniqueId="local:\([0-9][0-9]*\)".*/\1/p' | head -n 1)
    fi
    printf '%s' "$_id"
}

# Extract "sfModeId width height fps" for every mode in supportedModes.
parse_modes() {
    printf '%s\n' "$1" | awk '
        {
            s = $0
            p = index(s, "supportedModes [")
            if (p == 0) exit
            s = substr(s, p + 16)
            q = index(s, "], hdrCapabilities")
            if (q == 0) q = index(s, "], colorMode")
            if (q > 0) s = substr(s, 1, q - 1)
            n = split(s, a, "},")
            for (i = 1; i <= n; i++) {
                e = a[i]
                sf = ""; w = ""; h = ""; fps = ""
                if (match(e, /sfModeId=[0-9]+/))
                    sf = substr(e, RSTART + 9, RLENGTH - 9)
                if (match(e, /width=[0-9]+/))
                    w = substr(e, RSTART + 6, RLENGTH - 6)
                if (match(e, /height=[0-9]+/))
                    h = substr(e, RSTART + 7, RLENGTH - 7)
                if (match(e, /fps=[0-9.]+/))
                    fps = substr(e, RSTART + 4, RLENGTH - 4)
                if (sf != "" && w != "" && h != "" && fps != "")
                    print sf, w, h, fps
            }
        }
    '
}

# Pick native-resolution mode closest to target Hz (tolerance 1 Hz).
select_mode() {
    printf '%s\n' "$1" | awk -v target="$2" '
        BEGIN { best_area = -1; best_diff = 9999; best = "" }
        {
            sf = $1; w = $2; h = $3; fps = $4
            area = w * h
            diff = fps - target
            if (diff < 0) diff = -diff
            if (area > best_area || (area == best_area && diff < best_diff)) {
                best_area = area
                best_diff = diff
                best = sf " " w " " h " " fps
            }
        }
        END {
            if (best != "" && best_diff <= 1.0) print best
        }
    '
}

# Pick a non-identical mode closest in refresh rate to current fps to minimize
# panel mode-switch jump (e.g. 120 Hz -> 90 Hz instead of 120 Hz -> 60 Hz).
pick_other_mode() {
    printf '%s\n' "$1" | awk -v cur="$2" '
        BEGIN { best_diff = 999999; best = "" }
        {
            sf = $1; w = $2; h = $3; fps = $4
            diff = fps - cur
            if (diff < 0) diff = -diff
            if (diff > 0.5 && diff < best_diff) {
                best_diff = diff
                best = sf " " w " " h " " fps
            }
        }
        END {
            if (best != "") print best
        }
    '
}

# Single read-only SurfaceFlinger snapshot:
# fps <TAB> activeModeId <TAB> override(yes/no) <TAB> primaryFrameRates <TAB> policy
read_sf_state() {
    dumpsys SurfaceFlinger 2>/dev/null | awk '
        /^    renderRate=/ && rate == "" {
            s = $0; sub(/^    renderRate=/, "", s); sub(/ Hz.*/, "", s); rate = s
        }
        /^    activeModeId=/ && mid == "" {
            s = $0; sub(/^    activeModeId=/, "", s); mid = s
        }
        /mode override by MisfDebugEnhance/ && ov == "" {
            if (index($0, ": yes")) ov = "yes"
            else if (index($0, ": no")) ov = "no"
        }
        /displayManagerPolicy=/ && pol == "" {
            s = $0
            sub(/^.*displayManagerPolicy=/, "", s)
            sub(/ idleScreenConfig=.*$/, "", s)
            pol = s
        }
        /^    mPrimaryFrameRates=/ && pfr == "" {
            s = $0; sub(/^    mPrimaryFrameRates=/, "", s); pfr = s
        }
        END { printf "%s\t%s\t%s\t%s\t%s\n", rate, mid, ov, pfr, pol }
    '
}

field() {
    printf '%s\n' "$1" | awk -v n="$2" -F '\t' '{ print $n }'
}

fps_close() {
    printf '%s\n' "$1" "$2" | awk '
        NR == 1 { a = $1; next }
        NR == 2 {
            b = $1
            d = a - b
            if (d < 0) d = -d
            exit !(a != "" && b != "" && d <= 1.0)
        }
        END { if (NR < 2) exit 1 }
    '
}

# True when displayManagerPolicy is not pinned to a single refresh rate.
policy_is_full() {
    [ -n "$1" ] || return 1
    printf '%s\n' "$1" | awk '
        BEGIN { ok = 0 }
        {
            if (match($0, /physical=\[[0-9.]+ Hz, [^]]+\]/)) {
                s = substr($0, RSTART, RLENGTH)
                sub(/^physical=\[/, "", s)
                sub(/\]$/, "", s)
                n = split(s, a, ",")
                if (n == 2) {
                    x = a[1]; y = a[2]
                    gsub(/^ +| +$/, "", x); gsub(/^ +| +$/, "", y)
                    sub(/ Hz$/, "", x); sub(/ Hz$/, "", y)
                    if (x != "" && y != "" && x != y) ok = 1
                }
            }
        }
        END { exit(ok ? 0 : 1) }
    '
}

# Read current kernel boot_id (empty if unavailable).
current_boot_id() {
    [ -r "$BOOT_ID_PATH" ] || return 0
    cat "$BOOT_ID_PATH" 2>/dev/null | tr -d ' \t\r\n'
}

save_display_cache() {
    _sc_phys=$1
    _sc_modes=$2
    [ -n "$_sc_modes" ] || return 0
    _sc_dir=${FPS_CACHE%/*}
    [ -n "$_sc_dir" ] && [ -d "$_sc_dir" ] || return 0
    _sc_bid=$(current_boot_id)
    _sc_tmp="$FPS_CACHE.tmp.$$"
    if {
        printf 'boot_id=%s\n' "$_sc_bid"
        printf 'phys_id=%s\n' "$_sc_phys"
        printf '%s\n' "$_sc_modes" | awk 'NF == 4 { printf "mode=%s %s %s %s\n", $1, $2, $3, $4 }'
    } > "$_sc_tmp" 2>/dev/null; then
        chmod 0600 "$_sc_tmp" 2>/dev/null || true
        mv -f "$_sc_tmp" "$FPS_CACHE" 2>/dev/null || rm -f "$_sc_tmp" 2>/dev/null
    else
        rm -f "$_sc_tmp" 2>/dev/null
    fi
}

# Populate _phys and _modes from cache (when boot_id matches and not forced)
# or from `dumpsys display`, saving the cache atomically.
load_display_info() {
    _ld_force=${1:-0}
    _phys=""
    _modes=""
    if [ "$_ld_force" = "0" ] && [ -r "$FPS_CACHE" ] && [ ! -L "$FPS_CACHE" ]; then
        _ld_want_bid=$(current_boot_id)
        _ld_got_bid=""
        _ld_phys=""
        _ld_modes=""
        while IFS='=' read -r _ld_k _ld_v; do
            case "$_ld_k" in
                boot_id) _ld_got_bid=$_ld_v ;;
                phys_id) _ld_phys=$_ld_v ;;
                mode)
                    if [ -n "$_ld_modes" ]; then
                        _ld_modes="$_ld_modes
$_ld_v"
                    else
                        _ld_modes=$_ld_v
                    fi
                    ;;
            esac
        done < "$FPS_CACHE"
        if [ -n "$_ld_modes" ] && { [ -z "$_ld_want_bid" ] || [ "$_ld_got_bid" = "$_ld_want_bid" ]; }; then
            _phys=$_ld_phys
            _modes=$_ld_modes
            return 0
        fi
    fi

    _line=$(internal_line)
    [ -n "$_line" ] || return 1
    _phys=$(internal_phys_id "$_line")
    _modes=$(parse_modes "$_line")
    [ -n "$_modes" ] || return 1
    save_display_cache "$_phys" "$_modes"
    return 0
}

cmd_lock() {
    _req=${1:-120}
    _force_refresh=${2:-0}
    valid_hz "$_req" || die "invalid refresh rate: $_req"

    load_display_info "$_force_refresh" || die "internal display info/modes not found"

    _sel=$(select_mode "$_modes" "$_req")
    if [ -z "$_sel" ] && [ "$_force_refresh" = "0" ]; then
        load_display_info 1 || die "internal display info/modes not found"
        _sel=$(select_mode "$_modes" "$_req")
    fi
    [ -n "$_sel" ] || die "no native mode within 1 Hz of ${_req} Hz"
    # shellcheck disable=SC2086  # intentional splitting of parsed fields
    set -- $_sel
    _mid=$1; _w=$2; _h=$3; _fps=$4

    _st=$(read_sf_state)
    _cur_fps=$(field "$_st" 1)
    _cur_mid=$(field "$_st" 2)
    _ov=$(field "$_st" 3)
    if [ "$_ov" = "yes" ] && [ "$_cur_mid" = "$_mid" ] && fps_close "$_cur_fps" "$_fps"; then
        printf 'already locked: mode_id=%s fps=%s physical_id=%s\n' "$_mid" "$_fps" "${_phys:-auto}"
        return 0
    fi

    if [ -n "$_phys" ]; then
        _out=$(service call SurfaceFlinger 1035 i32 "$_mid" i64 "$_phys" 2>&1)
    else
        _out=$(service call SurfaceFlinger 1035 i32 "$_mid" 2>&1)
    fi
    case "$_out" in
        *Error*|*Exception*)
            # Cached physical/mode id may be stale; refresh once and retry.
            if load_display_info 1; then
                _sel=$(select_mode "$_modes" "$_req")
                if [ -n "$_sel" ]; then
                    # shellcheck disable=SC2086  # intentional splitting of parsed fields
                    set -- $_sel
                    _mid=$1; _w=$2; _h=$3; _fps=$4
                fi
            fi
            if [ -n "$_phys" ]; then
                _out=$(service call SurfaceFlinger 1035 i32 "$_mid" i64 "$_phys" 2>&1)
            else
                _out=$(service call SurfaceFlinger 1035 i32 "$_mid" 2>&1)
            fi
            ;;
    esac
    case "$_out" in
        *Error*|*Exception*)
            # Fallback for builds whose 1035 handler resolves only the pacesetter.
            _out=$(service call SurfaceFlinger 1035 i32 "$_mid" 2>&1)
            ;;
    esac
    case "$_out" in
        *Error*|*Exception*) die "1035 failed: $_out" ;;
    esac

    sleep 0.4
    _st=$(read_sf_state)
    _cur_fps=$(field "$_st" 1)
    _cur_mid=$(field "$_st" 2)
    _ov=$(field "$_st" 3)
    if [ "$_ov" = "yes" ] && [ "$_cur_mid" = "$_mid" ] && fps_close "$_cur_fps" "$_fps"; then
        printf 'locked: mode_id=%s %sx%s fps=%s active=%s physical_id=%s\n' \
            "$_mid" "$_w" "$_h" "$_fps" "$_cur_fps" "${_phys:-auto}"
        return 0
    fi
    die "lock verification failed (override=$_ov activeModeId=$_cur_mid activeFps=$_cur_fps)"
}

cmd_unlock() {
    load_display_info 0 || die "internal display info/modes not found"

    _st=$(read_sf_state)
    _ov=$(field "$_st" 3)
    _pol=$(field "$_st" 5)

    if [ "$_ov" = "no" ] && policy_is_full "$_pol"; then
        printf 'already unlocked: override=no policy=full\n'
        return 0
    fi

    # Clear the HyperOS debug override. On current HyperOS 4.0.5 this returns
    # EINVAL for modeId -1 but still clears the override flag first.
    service call SurfaceFlinger 1035 i32 -1 >/dev/null 2>&1 || true
    sleep 0.2
    _st=$(read_sf_state)
    _ov=$(field "$_st" 3)
    if [ "$_ov" = "yes" ] && [ -n "$_phys" ]; then
        service call SurfaceFlinger 1035 i32 -1 i64 "$_phys" >/dev/null 2>&1 || true
        sleep 0.2
        _st=$(read_sf_state)
        _ov=$(field "$_st" 3)
    fi

    _pol=$(field "$_st" 5)
    if ! policy_is_full "$_pol"; then
        # Force DisplayModeDirector to resend the full display policy using a
        # transient, non-persisted user-preferred mode, then clear it.
        _try=0
        while [ "$_try" -lt 3 ] && ! policy_is_full "$_pol"; do
            _try=$((_try + 1))
            _cur_fps=$(field "$_st" 1)
            _trig=$(pick_other_mode "$_modes" "$_cur_fps")
            [ -n "$_trig" ] || break
            # shellcheck disable=SC2086  # intentional splitting of parsed fields
            set -- $_trig
            _tw=$2; _th=$3; _tfps=$4
            cmd display set-user-preferred-display-mode "$_tw" "$_th" "$_tfps" 0 false >/dev/null 2>&1 || true
            sleep 0.2
            cmd display clear-user-preferred-display-mode 0 >/dev/null 2>&1 || true
            sleep 0.4
            _st=$(read_sf_state)
            _pol=$(field "$_st" 5)
        done
    fi

    _ov=$(field "$_st" 3)
    if [ "$_ov" = "no" ] && policy_is_full "$_pol"; then
        printf 'unlocked: override=no policy=full\n'
        return 0
    fi
    die "unlock verification failed (override=$_ov policy=$_pol)"
}

cmd_status() {
    _line=$(internal_line)
    if [ -n "$_line" ]; then
        _phys=$(internal_phys_id "$_line")
        _modes=$(parse_modes "$_line")
    else
        _phys=""
        _modes=""
    fi
    _st=$(read_sf_state)
    printf 'internal_physical_id=%s\n' "${_phys:-unknown}"
    printf 'modes (sfModeId width height fps):\n'
    if [ -n "$_modes" ]; then
        printf '%s\n' "$_modes" | awk '{ printf "  %s %sx%s @ %s Hz\n", $1, $2, $3, $4 }'
    else
        printf '  (none parsed)\n'
    fi
    printf 'active_fps=%s\n' "$(field "$_st" 1)"
    printf 'active_mode_id=%s\n' "$(field "$_st" 2)"
    printf 'debug_override=%s\n' "$(field "$_st" 3)"
    printf 'primary_frame_rates=%s\n' "$(field "$_st" 4)"
    _pol=$(field "$_st" 5)
    if policy_is_full "$_pol"; then
        printf 'policy=full\n'
    else
        printf 'policy=pinned\n'
    fi
    printf 'policy_raw=%s\n' "$_pol"
    printf 'user_preferred_mode=%s\n' "$(cmd display get-user-preferred-display-mode 0 2>/dev/null | head -n 1)"
}

require_root
case "${1:-status}" in
    lock)
        shift
        _arg_hz=120
        _arg_ref=0
        for _a in "$@"; do
            case "$_a" in
                --refresh-cache) _arg_ref=1 ;;
                *) _arg_hz=$_a ;;
            esac
        done
        cmd_lock "$_arg_hz" "$_arg_ref"
        ;;
    unlock) cmd_unlock ;;
    --refresh-cache)
        load_display_info 1 || die "internal display info/modes not found"
        printf 'refreshed: cache=%s physical_id=%s\n' "$FPS_CACHE" "${_phys:-unknown}"
        ;;
    status) cmd_status ;;
    *)
        printf 'Usage: %s {lock [hz] [--refresh-cache]|unlock|status|--refresh-cache}\n' "$PROG" >&2
        exit 2
        ;;
esac

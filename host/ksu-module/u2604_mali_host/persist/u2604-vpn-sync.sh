#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# u2604-vpn-sync.sh -- zero-idle, event-driven VPN -> Droidspaces NAT sync daemon.
#
# WHY
#   Droidspaces v7.6.0 installs IPv4 policy rules at pref 6090/6095/6100 and
#   IPv6 rules at 6090/6100 for the container NAT subnet.  Android's VpnService
#   (e.g. Clash Meta tun0, table 1035) installs its own rules at pref
#   12000..29999 with "lookup tun0".  Container traffic therefore hits the
#   Droidspaces wlan0 rule at 6100 before it ever reaches the VPN rule at 16000.
#
#   A single policy rule at pref 6098 (strictly between 6095 and 6100) makes the
#   container subnet resolve its route in the VPN table while leaving 172.28.0.1
#   host reachability and all iptables rules untouched:
#       ip -4 rule add pref 6098 from 172.28.0.0/16 lookup <vpn-table>
#       ip -6 rule add pref 6098 from fd64:7370::/48 lookup <vpn-table>
#   The IPv6 rule is only added when the VPN table carries IPv6 routes (a real
#   route or an "unreachable default dev lo" anti-leak route).
#
# IDLE COST
#   No polling.  The daemon blocks in the shell's `read` on a private FIFO fed
#   by `ip monitor link rule` (pure kernel netlink wait), filters events with a
#   POSIX `case` before forking anything, and only re-runs the idempotent sync
#   when a relevant link/rule event arrives.  The host gate starts this daemon
#   only while ubuntu2604 is running, so a stopped container costs 0 processes
#   and 0 wakeups.
#
# SUBCOMMANDS
#   --daemon   (default) run the event loop
#   --once     sync once and exit
#   --cleanup  remove all pref 6098 (and killswitch) rules (and stale fifo/pidfile)
#   --status   print detected VPN, current pref rules and daemon pid
#
# HARDENING (T79-VPN, adapted from Droidspaces-OSS 4f41636f94)
#   1. Add-before-delete: when switching upstream table/rule at $RULE_PREF,
#      insert the new rule first and only delete the exact stale rule(s)
#      afterwards (leaving old rules untouched if add fails).
#   2. Preemption detection: scan `ip rule show` for rules with pref < $RULE_PREF
#      that could shadow the container subnet (excluding normal system local,
#      6090 return-path and Droidspaces 6095 local_network rules) and log a
#      clear WARN without modifying Android's own policy rules.
#   3. Optional kill-switch (U2604_VPN_KILLSWITCH=1, default 0): when enabled
#      and VPN is down, install `unreachable` rules at $KILLSWITCH_PREF
#      (default 6099, strictly between 6098 and Droidspaces's 6100 wlan0 rule)
#      so container traffic cannot fall back to direct wlan0.  Automatically
#      cleared when VPN recovers, no-vpn-sync is set, or --cleanup/SIGTERM runs.
#
# Opt-out: /data/adb/u2604-mali-host/no-vpn-sync removes all managed rules
# and exits 0.  Exact-PID signalling only: no pkill, no killall.

# shellcheck shell=sh

PERSIST=${U2604_VPN_SYNC_PERSIST:-${PERSIST:-/data/adb/u2604-mali-host}}
RUN_DIR=${U2604_VPN_SYNC_RUN_DIR:-${RUN_DIR:-$PERSIST/run}}
IP_BIN=${U2604_VPN_SYNC_IP:-${IP_BIN:-/system/bin/ip}}
RT_TABLES_FILE=${U2604_VPN_SYNC_RT_TABLES:-${RT_TABLES_FILE:-/data/misc/net/rt_tables}}
RULE_PREF=${U2604_VPN_SYNC_PREF:-${RULE_PREF:-6098}}
KILLSWITCH=${U2604_VPN_KILLSWITCH:-0}
KILLSWITCH_PREF=${U2604_VPN_KILLSWITCH_PREF:-6099}
MON_BACKOFF=${U2604_VPN_SYNC_BACKOFF:-${MON_BACKOFF:-2}}

V4_SRC=172.28.0.0/16
V6_SRC=fd64:7370::/48

case "$RULE_PREF" in
    ''|*[!0-9]*) RULE_PREF=6098 ;;
esac
case "$KILLSWITCH" in
    1) ;;
    *) KILLSWITCH=0 ;;
esac
case "$KILLSWITCH_PREF" in
    ''|*[!0-9]*) KILLSWITCH_PREF=6099 ;;
esac
case "$MON_BACKOFF" in
    ''|*[!0-9.]*|*.*.*) MON_BACKOFF=2 ;;
    0|0.0|0.00) MON_BACKOFF=2 ;;
esac

FIFO=$RUN_DIR/vpn-sync.fifo
PIDFILE=$PERSIST/u2604-vpn-sync.pid
LOG=$RUN_DIR/vpn-sync.log
NO_SENTINEL=$PERSIST/no-vpn-sync
LOG_MAX=262144

MON_PID=""
FIFO_FD_OPEN=0
CLEANED=0
DETECT_TBL=""
DETECT_IFACE=""
DETECT_IPV6=0

umask 022
mkdir -p "$PERSIST" "$RUN_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null

vpn_log() {
    if [ -f "$LOG" ]; then
        _vl_sz=$(stat -c %s "$LOG" 2>/dev/null)
        case "$_vl_sz" in
            ''|*[!0-9]*) ;;
            *)
                if [ "$_vl_sz" -gt "$LOG_MAX" ]; then
                    : > "$LOG" 2>/dev/null
                fi
                ;;
        esac
    fi
    printf '%s [%s] %s\n' "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null)" "$$" "$*" \
        >> "$LOG" 2>/dev/null || true
}

# --- rt_tables resolution --------------------------------------------------

rt_name_to_id() {
    [ -n "$1" ] && [ -r "$RT_TABLES_FILE" ] || return 1
    awk -v n="$1" '$0 !~ /^[[:space:]]*#/ && NF >= 2 && $2 == n { print $1; exit }' \
        "$RT_TABLES_FILE" 2>/dev/null
}

rt_id_to_name() {
    [ -n "$1" ] && [ -r "$RT_TABLES_FILE" ] || return 1
    awk -v i="$1" '$0 !~ /^[[:space:]]*#/ && NF >= 2 && $1 == i { print $2; exit }' \
        "$RT_TABLES_FILE" 2>/dev/null
}

table_to_iface() {
    case "$1" in
        ''|*[!0-9]*) printf '%s' "$1" ;;
        *) rt_id_to_name "$1" ;;
    esac
}

iface_to_table() {
    _it_id=$(rt_name_to_id "$1")
    if [ -n "$_it_id" ]; then
        printf '%s' "$_it_id"
    else
        printf '%s' "$1"
    fi
}

# same_table <a> <b>: compare two table tokens, accepting a name/numeric pair
# that maps to the same table in $RT_TABLES_FILE.
same_table() {
    _st_a=$1
    _st_b=$2
    [ "$_st_a" = "$_st_b" ] && return 0
    _st_an=$(table_to_iface "$_st_a")
    _st_bn=$(table_to_iface "$_st_b")
    [ -n "$_st_an" ] && [ "$_st_an" = "$_st_bn" ] && return 0
    return 1
}

# is_vpn_iface <iface>: strict VPN tunnel interface allowlist.  Android's
# rt_tables also maps wlan0/rmnet*/ccmni*/eth*/dummy0/ds-br0/local_network and
# other system tables, and the VPN's fwmark rules for wlan0 (e.g. pref 15040
# and 16000 lookup wlan0) can appear BEFORE the tun0 rule in `ip -4 rule
# show`.  Accepting "mapped in rt_tables" would mis-detect wlan0 as the VPN
# while Clash Meta is ON and keep doing so after it turns OFF.  Only tunnel
# interfaces qualify; every non-VPN interface is rejected even if mapped.
is_vpn_iface() {
    case "$1" in
        tun[0-9]*|wg[0-9]*|tailscale*|utun[0-9]*|clash*|sing*|mihomo*) return 0 ;;
    esac
    return 1
}

# --- rule inspection / mutation --------------------------------------------

# Print "from_token lookup_token" for every rule at <pref> (default $RULE_PREF)
# in the given address family.  For action rules without lookup (e.g.
# unreachable), lookup_token is the action token ("unreachable").
rule_pref_tokens_at() {
    _rpta_fam=$1
    _rpta_pref=$2
    "$IP_BIN" "$_rpta_fam" rule show 2>/dev/null | awk -v p="${_rpta_pref}:" '
        $1 == p {
            src = ""; tok = ""
            for (i = 1; i <= NF; i++) {
                if ($i == "from" && src == "") src = $(i + 1)
                if ($i == "lookup" && tok == "") tok = $(i + 1)
                if ($i == "unreachable" && tok == "") tok = "unreachable"
            }
            print src, tok
        }'
}

rule_pref_tokens() {
    rule_pref_tokens_at "$1" "$RULE_PREF"
}

rule_pref_one_line_at() {
    rule_pref_tokens_at "$1" "$2" | awk '
        BEGIN { s = "" }
        { s = (s == "" ? $0 : s " ; " $0) }
        END { print s }'
}

rule_pref_one_line() {
    rule_pref_one_line_at "$1" "$RULE_PREF"
}

# matches_pref <src> <table> <family>: true when exactly one pref rule exists
# and it already routes <src> through <table>.
matches_pref() {
    _mp_src=$1
    _mp_tbl=$2
    _mp_fam=$3
    _mp=$(rule_pref_tokens "$_mp_fam")
    [ -n "$_mp" ] || return 1
    _mp_n=$(printf '%s\n' "$_mp" | awk 'END { print NR }')
    [ "$_mp_n" = "1" ] || return 1
    _mp_csrc=${_mp%% *}
    _mp_ctok=${_mp#* }
    [ "$_mp_csrc" = "$_mp_src" ] || return 1
    same_table "$_mp_ctok" "$_mp_tbl" || return 1
    return 0
}

# matches_killswitch <src> <family>: true when exactly one unreachable rule
# exists at $KILLSWITCH_PREF for <src>.
matches_killswitch() {
    _mk_src=$1
    _mk_fam=$2
    _mk=$(rule_pref_tokens_at "$_mk_fam" "$KILLSWITCH_PREF")
    [ -n "$_mk" ] || return 1
    _mk_n=$(printf '%s\n' "$_mk" | awk 'END { print NR }')
    [ "$_mk_n" = "1" ] || return 1
    _mk_csrc=${_mk%% *}
    _mk_ctok=${_mk#* }
    [ "$_mk_csrc" = "$_mk_src" ] && [ "$_mk_ctok" = "unreachable" ]
}

# Delete every rule at <pref> in the given family.  `ip rule del pref N`
# removes one rule per call and exits non-zero once none remain.
del_pref_at() {
    while "$IP_BIN" "$1" rule del pref "$2" 2>/dev/null; do
        :
    done
}

del_pref() {
    del_pref_at "$1" "$RULE_PREF"
}

# del_stale_pref_rules <fam> <keep_src> <keep_tbl>: remove all rules at
# $RULE_PREF that do not match (<keep_src>, <keep_tbl>), plus any duplicate
# matching rules beyond the first one.  Uses exact (from, lookup) deletion so
# the newly-inserted rule is never dropped.
del_stale_pref_rules() {
    _ds_fam=$1
    _ds_src=$2
    _ds_tbl=$3
    _ds_old=$(rule_pref_tokens "$_ds_fam")
    [ -n "$_ds_old" ] || return 0
    _ds_kept=0
    _ds_file=$RUN_DIR/.vpn-sync-old.$$
    printf '%s\n' "$_ds_old" > "$_ds_file" 2>/dev/null
    while IFS=' ' read -r _ds_csrc _ds_ctok; do
        [ -n "$_ds_csrc" ] || continue
        if [ "$_ds_kept" = "0" ] && [ "$_ds_csrc" = "$_ds_src" ] && \
           same_table "$_ds_ctok" "$_ds_tbl"; then
            _ds_kept=1
            continue
        fi
        if [ -n "$_ds_ctok" ] && [ "$_ds_ctok" != "unreachable" ]; then
            "$IP_BIN" "$_ds_fam" rule del pref "$RULE_PREF" \
                from "$_ds_csrc" lookup "$_ds_ctok" 2>/dev/null || \
                "$IP_BIN" "$_ds_fam" rule del pref "$RULE_PREF" 2>/dev/null || true
        else
            "$IP_BIN" "$_ds_fam" rule del pref "$RULE_PREF" \
                from "$_ds_csrc" 2>/dev/null || \
                "$IP_BIN" "$_ds_fam" rule del pref "$RULE_PREF" 2>/dev/null || true
        fi
    done < "$_ds_file"
    rm -f "$_ds_file" 2>/dev/null
    return 0
}

# check_preempting_rules: warn (without modifying Android's own rules) if any
# policy rule with pref < $RULE_PREF could shadow the container subnet.
check_preempting_rules_fam() {
    _cp_fam=$1
    _cp_src=$2
    _cp_out=$("$IP_BIN" "$_cp_fam" rule show 2>/dev/null | awk -v rp="$RULE_PREF" -v src="$_cp_src" '
        {
            pref = $1
            sub(/:$/, "", pref)
            if (pref !~ /^[0-9]+$/) next
            if (pref + 0 >= rp + 0) next
            rsrc = ""; rto = ""; rtbl = ""; rfw = ""
            for (i = 1; i <= NF; i++) {
                if ($i == "from" && rsrc == "") rsrc = $(i + 1)
                if ($i == "to" && rto == "") rto = $(i + 1)
                if ($i == "lookup" && rtbl == "") rtbl = $(i + 1)
                if ($i == "fwmark" && rfw == "") rfw = $(i + 1)
            }
            # Ignore standard Android / Droidspaces rules ahead of $RULE_PREF
            if (pref + 0 == 0 && (rtbl == "local" || rtbl == "255")) next
            if (pref + 0 == 6095 && rsrc == src && rtbl == "local_network") next
            if (rsrc == "all" && rto == src && rtbl == "main") next
            if (rsrc == src) {
                print pref, $0
                next
            }
            if (rsrc == "all" && rto == "" && rfw == "") {
                print pref, $0
                next
            }
        }')
    [ -n "$_cp_out" ] || return 0
    _cp_file=$RUN_DIR/.vpn-sync-preempt.$$
    printf '%s\n' "$_cp_out" > "$_cp_file" 2>/dev/null
    while IFS= read -r _cp_line; do
        [ -n "$_cp_line" ] || continue
        _cp_pref=${_cp_line%% *}
        _cp_rest=${_cp_line#* }
        vpn_log "WARN preempt $_cp_fam pref $_cp_pref (< $RULE_PREF) may shadow container rule: $_cp_rest"
    done < "$_cp_file"
    rm -f "$_cp_file" 2>/dev/null
    return 0
}

check_preempting_rules() {
    [ -n "$IP_BIN" ] || return 0
    check_preempting_rules_fam -4 "$V4_SRC"
    check_preempting_rules_fam -6 "$V6_SRC"
    return 0
}

apply_killswitch() {
    if matches_killswitch "$V4_SRC" -4; then
        :
    else
        if "$IP_BIN" -4 rule add pref "$KILLSWITCH_PREF" from "$V4_SRC" unreachable 2>/dev/null; then
            # Remove any duplicate/stale entries at KILLSWITCH_PREF
            _ak_n=$(rule_pref_tokens_at -4 "$KILLSWITCH_PREF" | awk 'END { print NR }')
            if [ "$_ak_n" != "1" ]; then
                del_pref_at -4 "$KILLSWITCH_PREF"
                "$IP_BIN" -4 rule add pref "$KILLSWITCH_PREF" from "$V4_SRC" unreachable 2>/dev/null || true
            fi
            vpn_log "v4 killswitch pref $KILLSWITCH_PREF: from $V4_SRC unreachable"
        else
            vpn_log "WARN v4 killswitch add failed at pref $KILLSWITCH_PREF"
        fi
    fi

    if matches_killswitch "$V6_SRC" -6; then
        :
    else
        if "$IP_BIN" -6 rule add pref "$KILLSWITCH_PREF" from "$V6_SRC" unreachable 2>/dev/null; then
            _ak_n=$(rule_pref_tokens_at -6 "$KILLSWITCH_PREF" | awk 'END { print NR }')
            if [ "$_ak_n" != "1" ]; then
                del_pref_at -6 "$KILLSWITCH_PREF"
                "$IP_BIN" -6 rule add pref "$KILLSWITCH_PREF" from "$V6_SRC" unreachable 2>/dev/null || true
            fi
            vpn_log "v6 killswitch pref $KILLSWITCH_PREF: from $V6_SRC unreachable"
        else
            vpn_log "WARN v6 killswitch add failed at pref $KILLSWITCH_PREF"
        fi
    fi
    return 0
}

clear_killswitch() {
    [ -n "$IP_BIN" ] || return 0
    _ck_had=0
    if [ -n "$(rule_pref_tokens_at -4 "$KILLSWITCH_PREF")" ]; then
        del_pref_at -4 "$KILLSWITCH_PREF"
        _ck_had=1
    fi
    if [ -n "$(rule_pref_tokens_at -6 "$KILLSWITCH_PREF")" ]; then
        del_pref_at -6 "$KILLSWITCH_PREF"
        _ck_had=1
    fi
    if [ "$_ck_had" = "1" ]; then
        vpn_log "killswitch pref $KILLSWITCH_PREF rules removed"
    fi
    return 0
}

cleanup_rules() {
    [ -n "$IP_BIN" ] || return 0
    _cr_had=0
    if [ -n "$(rule_pref_tokens -4)" ]; then
        del_pref -4
        _cr_had=1
    fi
    if [ -n "$(rule_pref_tokens -6)" ]; then
        del_pref -6
        _cr_had=1
    fi
    if [ "$_cr_had" = "1" ]; then
        vpn_log "pref $RULE_PREF rules removed (cleanup / vpn down)"
    fi
    clear_killswitch
    return 0
}

# --- VPN discovery ---------------------------------------------------------

# detect_vpn_table: find the active VpnService table and validate it.
#   * pref 12000..29999 rule whose lookup table resolves (via $RT_TABLES_FILE
#     when numeric) to a VPN tunnel interface (tun*/wg*/tailscale*/utun*/
#     clash*/sing*/mihomo*); wlan0/rmnet*/ccmni*/eth*/dummy0/ds-br0/
#     local_network etc. are rejected even when present in rt_tables;
#   * interface exists and is UP;
#   * interface has an IPv4 address;
#   * the routing table has at least one IPv4 route.
# Sets DETECT_IFACE, DETECT_TBL and DETECT_IPV6 (1 when the table has IPv6
# routes).  Never hardcodes tun0 or 1035.
detect_vpn_table() {
    DETECT_TBL=""
    DETECT_IFACE=""
    DETECT_IPV6=0
    [ -n "$IP_BIN" ] || return 1
    _dvt_rules=$("$IP_BIN" -4 rule show 2>/dev/null)
    [ -n "$_dvt_rules" ] || return 1
    _dvt_file=$RUN_DIR/.vpn-sync-cand.$$
    printf '%s\n' "$_dvt_rules" | awk '
        {
            pref = $1
            sub(/:$/, "", pref)
            if (pref !~ /^[0-9]+$/) next
            if (pref + 0 < 12000 || pref + 0 > 29999) next
            tok = ""
            for (i = 1; i <= NF; i++) {
                if ($i == "lookup") { tok = $(i + 1); break }
            }
            if (tok == "") next
            print pref, tok
        }' > "$_dvt_file" 2>/dev/null
    while IFS=' ' read -r _dvt_pref _dvt_tok; do
        [ -n "$_dvt_tok" ] || continue
        _dvt_iface=$(table_to_iface "$_dvt_tok")
        [ -n "$_dvt_iface" ] || continue
        is_vpn_iface "$_dvt_iface" || continue
        _dvt_tbl=$(iface_to_table "$_dvt_iface")
        _dvt_link=$("$IP_BIN" -o link show dev "$_dvt_iface" 2>/dev/null)
        [ -n "$_dvt_link" ] || continue
        # Require the UP flag in the <FLAGS> list; a down interface has no UP
        # flag at all (state DOWN is reported separately by iproute2).
        case "$_dvt_link" in
            *'<'*'>'*)
                _dvt_flags=${_dvt_link#*<}
                _dvt_flags=${_dvt_flags%%>*}
                case ",$_dvt_flags," in
                    *,UP,*) ;;
                    *) continue ;;
                esac
                ;;
            *UP*) ;;
            *) continue ;;
        esac
        _dvt_addr=$("$IP_BIN" -o -4 addr show dev "$_dvt_iface" 2>/dev/null)
        [ -n "$_dvt_addr" ] || continue
        _dvt_rt=$("$IP_BIN" -4 route show table "$_dvt_tbl" 2>/dev/null)
        [ -n "$_dvt_rt" ] || continue
        DETECT_IFACE=$_dvt_iface
        DETECT_TBL=$_dvt_tbl
        break
    done < "$_dvt_file"
    rm -f "$_dvt_file" 2>/dev/null
    if [ -n "$DETECT_TBL" ]; then
        _dvt_rt6=$("$IP_BIN" -6 route show table "$DETECT_TBL" 2>/dev/null)
        [ -n "$_dvt_rt6" ] && DETECT_IPV6=1
        return 0
    fi
    return 1
}

# --- idempotent sync -------------------------------------------------------

apply_rules() {
    _ar_tbl=$1

    if matches_pref "$V4_SRC" "$_ar_tbl" -4; then
        :
    else
        # Add-before-delete: insert the new rule first so there is never an
        # instant without a container rule between 6095 and 6100.
        if "$IP_BIN" -4 rule add pref "$RULE_PREF" from "$V4_SRC" \
             lookup "$_ar_tbl" 2>/dev/null; then
            del_stale_pref_rules -4 "$V4_SRC" "$_ar_tbl"
            vpn_log "v4 pref $RULE_PREF: from $V4_SRC lookup $_ar_tbl (iface $DETECT_IFACE)"
        else
            vpn_log "WARN v4 rule add failed: table $_ar_tbl (iface $DETECT_IFACE)"
        fi
    fi

    if [ "$DETECT_IPV6" = "1" ]; then
        if matches_pref "$V6_SRC" "$_ar_tbl" -6; then
            :
        else
            if "$IP_BIN" -6 rule add pref "$RULE_PREF" from "$V6_SRC" \
                 lookup "$_ar_tbl" 2>/dev/null; then
                del_stale_pref_rules -6 "$V6_SRC" "$_ar_tbl"
                vpn_log "v6 pref $RULE_PREF: from $V6_SRC lookup $_ar_tbl (iface $DETECT_IFACE)"
            else
                vpn_log "WARN v6 rule add failed: table $_ar_tbl (iface $DETECT_IFACE)"
            fi
        fi
    else
        if [ -n "$(rule_pref_tokens -6)" ]; then
            del_pref -6
            vpn_log "v6 pref $RULE_PREF removed: table $_ar_tbl has no IPv6 routes"
        fi
    fi
    # VPN is active: clear any killswitch unreachable rules after VPN rules
    # are in place so recovery never opens a direct-leak window.
    clear_killswitch
    return 0
}

sync_vpn() {
    if [ -e "$NO_SENTINEL" ]; then
        cleanup_rules
        return 0
    fi
    check_preempting_rules
    if detect_vpn_table; then
        apply_rules "$DETECT_TBL"
    else
        if [ "$KILLSWITCH" = "1" ]; then
            # Add-before-delete: install unreachable rule before removing 6098.
            apply_killswitch
            _sv_had=0
            if [ -n "$(rule_pref_tokens -4)" ]; then
                del_pref -4
                _sv_had=1
            fi
            if [ -n "$(rule_pref_tokens -6)" ]; then
                del_pref -6
                _sv_had=1
            fi
            if [ "$_sv_had" = "1" ]; then
                vpn_log "pref $RULE_PREF rules removed (vpn down, killswitch active at $KILLSWITCH_PREF)"
            fi
        else
            cleanup_rules
        fi
    fi
    return 0
}

# --- daemon lifecycle ------------------------------------------------------

stop_monitor() {
    if [ -n "$MON_PID" ]; then
        kill -TERM "$MON_PID" 2>/dev/null || true
        sleep 0.05
        if [ -d "/proc/$MON_PID" ]; then
            kill -KILL "$MON_PID" 2>/dev/null || true
        fi
        wait "$MON_PID" 2>/dev/null || true
        MON_PID=""
    fi
    if [ "$FIFO_FD_OPEN" = "1" ]; then
        exec 3<&- 2>/dev/null || true
        FIFO_FD_OPEN=0
    fi
}

cleanup() {
    trap '' INT TERM HUP
    if [ "$CLEANED" = "1" ]; then
        return 0
    fi
    CLEANED=1
    stop_monitor
    rm -f "$FIFO" 2>/dev/null || true
    [ "$(cat "$PIDFILE" 2>/dev/null)" = "$$" ] && rm -f "$PIDFILE" 2>/dev/null
    cleanup_rules
    return 0
}

run_daemon() {
    _rd_old=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$_rd_old" ] && [ "$_rd_old" != "$$" ] && \
       grep -q "u2604-vpn-sync.sh" "/proc/$_rd_old/cmdline" 2>/dev/null; then
        exit 0
    fi
    echo $$ > "$PIDFILE" 2>/dev/null

    trap cleanup EXIT
    trap 'cleanup; exit 0' INT TERM HUP

    if [ -e "$NO_SENTINEL" ]; then
        vpn_log "daemon exiting: $NO_SENTINEL present"
        exit 0
    fi

    vpn_log "daemon started (pid $$, pref $RULE_PREF, backoff ${MON_BACKOFF}s)"
    sync_vpn

    _first=1
    while :; do
        rm -f "$FIFO" 2>/dev/null || true
        if ! mkfifo "$FIFO" 2>/dev/null; then
            vpn_log "WARN mkfifo failed: $FIFO"
            sleep "$MON_BACKOFF"
            continue
        fi
        "$IP_BIN" monitor link rule > "$FIFO" 2>/dev/null &
        MON_PID=$!
        exec 3<"$FIFO"
        FIFO_FD_OPEN=1
        # Converge on the current state after every monitor (re)start so events
        # missed while the monitor was down are never lost.  The very first
        # iteration already synced just above, so skip the duplicate pass.
        if [ "$_first" = "1" ]; then
            _first=0
        else
            sync_vpn
        fi
        while IFS= read -r line <&3; do
            case "$line" in
                *tun[0-9]*|*wg[0-9]*|*tailscale*|*utun[0-9]*|*clash*|*sing*|*mihomo*|*ds-br0*|*Deleted*|*lookup*|*unreachable*|*6098*|*6099*|*6100*)
                    sync_vpn
                    if [ -e "$NO_SENTINEL" ]; then
                        exit 0
                    fi
                    ;;
            esac
        done
        # EOF: ip monitor exited.  Reap it, close the FIFO and back off before
        # restarting so a broken ip binary can never spin at 100% CPU.
        stop_monitor
        rm -f "$FIFO" 2>/dev/null || true
        vpn_log "ip monitor exited; restarting in ${MON_BACKOFF}s"
        sleep "$MON_BACKOFF"
    done
}

# --- subcommands -----------------------------------------------------------

run_once() {
    if [ -e "$NO_SENTINEL" ]; then
        cleanup_rules
        printf 'vpn-sync: disabled (no-vpn-sync sentinel)\n'
        return 0
    fi
    sync_vpn
    if [ -n "$DETECT_TBL" ]; then
        printf 'vpn-sync: iface=%s table=%s ipv6=%s\n' \
            "$DETECT_IFACE" "$DETECT_TBL" "$DETECT_IPV6"
    else
        printf 'vpn-sync: no active vpn (pref %s rules cleared)\n' "$RULE_PREF"
    fi
    return 0
}

run_cleanup() {
    cleanup_rules
    rm -f "$FIFO" 2>/dev/null || true
    _rc_pid=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$_rc_pid" ]; then
        _rc_keep=0
        case "$_rc_pid" in
            *[!0-9]*) ;;
            *)
                if [ -d "/proc/$_rc_pid" ] && \
                   grep -q "u2604-vpn-sync.sh" "/proc/$_rc_pid/cmdline" 2>/dev/null; then
                    _rc_keep=1
                fi
                ;;
        esac
        [ "$_rc_keep" = "1" ] || rm -f "$PIDFILE" 2>/dev/null || true
    fi
    printf 'vpn-sync: cleanup done (pref %s)\n' "$RULE_PREF"
    return 0
}

print_status() {
    if [ -e "$NO_SENTINEL" ]; then
        printf 'sentinel=1\n'
    else
        printf 'sentinel=0\n'
    fi
    _ps_pid=$(cat "$PIDFILE" 2>/dev/null)
    if [ -n "$_ps_pid" ] && [ -d "/proc/$_ps_pid" ] && \
       grep -q "u2604-vpn-sync.sh" "/proc/$_ps_pid/cmdline" 2>/dev/null; then
        printf 'daemon=%s\n' "$_ps_pid"
    else
        printf 'daemon=none\n'
    fi
    if [ ! -e "$NO_SENTINEL" ] && detect_vpn_table; then
        printf 'iface=%s\n' "$DETECT_IFACE"
        printf 'table=%s\n' "$DETECT_TBL"
        printf 'ipv6=%s\n' "$DETECT_IPV6"
    else
        printf 'iface=none\ntable=none\nipv6=0\n'
    fi
    _ps_v4=$(rule_pref_one_line -4)
    _ps_v6=$(rule_pref_one_line -6)
    _ps_ks4=$(rule_pref_one_line_at -4 "$KILLSWITCH_PREF")
    _ps_ks6=$(rule_pref_one_line_at -6 "$KILLSWITCH_PREF")
    printf 'v4_pref_rule=%s\n' "${_ps_v4:-none}"
    printf 'v6_pref_rule=%s\n' "${_ps_v6:-none}"
    printf 'killswitch=%s\n' "$KILLSWITCH"
    printf 'v4_killswitch_rule=%s\n' "${_ps_ks4:-none}"
    printf 'v6_killswitch_rule=%s\n' "${_ps_ks6:-none}"
    return 0
}

case "${1:---daemon}" in
    --daemon)
        run_daemon
        ;;
    --once)
        run_once
        ;;
    --cleanup)
        run_cleanup
        ;;
    --status)
        print_status
        ;;
    -h|--help)
        printf 'Usage: %s [--daemon|--once|--cleanup|--status]\n' "${0##*/}"
        exit 0
        ;;
    *)
        printf 'Usage: %s [--daemon|--once|--cleanup|--status]\n' "${0##*/}" >&2
        exit 2
        ;;
esac
exit 0

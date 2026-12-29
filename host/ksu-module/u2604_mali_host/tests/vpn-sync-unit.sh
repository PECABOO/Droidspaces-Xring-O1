#!/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Offline unit/integration test for u2604-vpn-sync.sh.
#
# A fake iproute2 keeps link/addr/rule/route state in files and implements
# `ip monitor link rule` as `tail -n 0 -f <events>`, so the real script's
# policy-rule logic and FIFO event loop are exercised end-to-end without root,
# device access or netlink:
#   * Clash Meta split-prefix + IPv6 anti-leak route -> pref 6098 v4+v6;
#   * numeric table token (lookup 1035) and non-tun interfaces (wg0);
#   * idempotency (second --once issues zero rule add/del);
#   * table switch tun0 -> tun1 replaces pref 6098 cleanly;
#   * VPN off removes all pref 6098 rules, leaving Droidspaces rules intact;
#   * IPv6 routes absent -> v4 rule kept, stale v6 rule removed;
#   * down interface / missing IPv4 addr / empty table are rejected;
#   * no-vpn-sync sentinel disables sync and removes rules;
#   * --cleanup removes pref 6098 rules;
#   * FIFO daemon: initial sync, event filter (irrelevant lines fork nothing),
#     Deleted/lookup events converge, monitor restart with backoff (no spin),
#     SIGTERM exits cleanly with zero orphan monitor and rules removed.

# shellcheck shell=sh

HERE=$(cd "$(dirname "$0")" && pwd)
VPN=$(cd "$HERE/.." && pwd)/persist/u2604-vpn-sync.sh

PASS=0
FAIL=0
FAILED=""
T=""
DPID=""

ok()   { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }
check() { if [ "$2" = "1" ]; then ok "$1"; else bad "$1"; fi; }

teardown() {
    if [ -n "$DPID" ]; then
        _kids=$(ps -o pid= --ppid "$DPID" 2>/dev/null)
        for _c in $_kids; do
            kill -KILL "$_c" 2>/dev/null
        done
        if [ -d "/proc/$DPID" ]; then
            kill -KILL "$DPID" 2>/dev/null
        fi
        wait "$DPID" 2>/dev/null
        DPID=""
    fi
    if [ -n "$T" ]; then
        rm -rf "$T"
    fi
    T=""
}

cleanup() {
    teardown
}
trap cleanup EXIT INT TERM

write_fake_ip() {
    cat > "$T/bin/ip" <<'EOF'
#!/bin/sh
STATE=${FAKE_IP_STATE:?}
printf '%s\n' "$*" >> "$STATE/ip.log"

fam=4
while [ $# -gt 0 ]; do
    case "$1" in
        -4) fam=4; shift ;;
        -6) fam=6; shift ;;
        -o|-oneline|-br|-brief) shift ;;
        -*) shift ;;
        *) break ;;
    esac
done
obj=${1:-}
[ $# -gt 0 ] && shift

case "$obj" in
    monitor)
        exec tail -n 0 -f "$STATE/events"
        ;;
    rule)
        act=${1:-show}
        [ $# -gt 0 ] && shift
        if [ "$fam" = 6 ]; then rf="$STATE/rules6"; else rf="$STATE/rules4"; fi
        case "$act" in
            show)
                cat "$rf"
                ;;
            add)
                if [ -e "$STATE/fail_add" ]; then
                    exit 2
                fi
                pref=""; src=""; tbl=""; act_tok=""
                while [ $# -gt 0 ]; do
                    case "$1" in
                        pref) pref=$2; shift 2 ;;
                        from) src=$2; shift 2 ;;
                        lookup|table) tbl=$2; shift 2 ;;
                        unreachable|prohibit|blackhole) act_tok=$1; shift ;;
                        *) shift ;;
                    esac
                done
                if [ -n "$act_tok" ]; then
                    [ -n "$pref" ] || exit 2
                    printf '%s: from %s %s\n' "$pref" "$src" "$act_tok" >> "$rf"
                else
                    [ -n "$pref" ] && [ -n "$tbl" ] || exit 2
                    printf '%s: from %s lookup %s\n' "$pref" "$src" "$tbl" >> "$rf"
                fi
                ;;
            del)
                pref=""; src=""; tbl=""
                while [ $# -gt 0 ]; do
                    case "$1" in
                        pref) pref=$2; shift 2 ;;
                        from) src=$2; shift 2 ;;
                        lookup|table) tbl=$2; shift 2 ;;
                        *) shift ;;
                    esac
                done
                if ! grep -q "^${pref}:" "$rf" 2>/dev/null; then
                    exit 2
                fi
                awk -v p="${pref}:" -v s="$src" -v t="$tbl" '
                    BEGIN { done = 0 }
                    !done && $1 == p {
                        ms = (s == "" || index($0, "from " s " ") > 0 || $0 ~ ("from " s "$"))
                        mt = (t == "" || index($0, "lookup " t " ") > 0 || $0 ~ ("lookup " t "$"))
                        if (ms && mt) { done = 1; next }
                    }
                    { print }
                    END { if (!done) exit 2 }
                ' "$rf" > "$rf.tmp"
                _rc=$?
                if [ "$_rc" != 0 ]; then
                    rm -f "$rf.tmp"
                    exit 2
                fi
                mv "$rf.tmp" "$rf"
                ;;
            *)
                exit 2
                ;;
        esac
        ;;
    route)
        act=${1:-show}
        [ $# -gt 0 ] && shift
        tbl=""
        while [ $# -gt 0 ]; do
            case "$1" in
                table) tbl=$2; shift 2 ;;
                *) shift ;;
            esac
        done
        [ -n "$tbl" ] || tbl=main
        if [ "$act" = show ]; then
            if [ "$fam" = 6 ]; then rtf="$STATE/rt6.$tbl"; else rtf="$STATE/rt4.$tbl"; fi
            if [ -f "$rtf" ]; then cat "$rtf"; fi
        fi
        ;;
    addr)
        dev=""
        while [ $# -gt 0 ]; do
            case "$1" in
                dev) dev=$2; shift 2 ;;
                *) shift ;;
            esac
        done
        if [ -f "$STATE/addr4.$dev" ]; then cat "$STATE/addr4.$dev"; fi
        ;;
    link)
        dev=""
        while [ $# -gt 0 ]; do
            case "$1" in
                dev) dev=$2; shift 2 ;;
                *) shift ;;
            esac
        done
        if [ -f "$STATE/link.$dev" ]; then cat "$STATE/link.$dev"; fi
        ;;
    *)
        exit 2
        ;;
esac
exit 0
EOF
    chmod 755 "$T/bin/ip"
}

setup() {
    T=$(mktemp -d "${TMPDIR:-/tmp}/u2604-vpn-sync.XXXXXX")
    mkdir -p "$T/persist" "$T/run" "$T/bin" "$T/state"
    export U2604_VPN_SYNC_PERSIST="$T/persist"
    export U2604_VPN_SYNC_RUN_DIR="$T/run"
    export U2604_VPN_SYNC_IP="$T/bin/ip"
    export U2604_VPN_SYNC_RT_TABLES="$T/rt_tables"
    export U2604_VPN_SYNC_BACKOFF=0.2
    export FAKE_IP_STATE="$T/state"
    unset RULE_PREF
    unset U2604_VPN_KILLSWITCH
    unset U2604_VPN_KILLSWITCH_PREF
    unset IP_BIN
    unset PERSIST
    unset RUN_DIR
    unset RT_TABLES_FILE
    : > "$T/state/ip.log"
    : > "$T/state/events"
    cat > "$T/rt_tables" <<'EOF'
255 local
254 main
253 default
1002 dummy0
1015 wlan0
1035 tun0
1036 tun1
1037 wg0
EOF
    cat > "$T/state/rules4" <<'EOF'
0: from all lookup local
6090: from all to 172.28.0.0/16 lookup main
6095: from 172.28.0.0/16 lookup local_network
6100: from 172.28.0.0/16 lookup wlan0
EOF
    cat > "$T/state/rules6" <<'EOF'
0: from all lookup local
6090: from all to fd64:7370::/48 lookup main
6100: from fd64:7370::/48 lookup wlan0
EOF
    write_fake_ip
}

rule4_of() { awk -v p="$1:" '$1 == p { print }' "$T/state/rules4"; }
rule6_of() { awk -v p="$1:" '$1 == p { print }' "$T/state/rules6"; }
count4() { awk -v p="$1:" '$1 == p { n++ } END { print n + 0 }' "$T/state/rules4"; }
count6() { awk -v p="$1:" '$1 == p { n++ } END { print n + 0 }' "$T/state/rules6"; }

set_link() {
    if [ "$2" = up ]; then
        printf '7: %s: <POINTOPOINT,MULTICAST,NOARP,UP,LOWER_UP> mtu 9000 qdisc mq state UNKNOWN mode DEFAULT group default qlen 500\n' "$1" > "$T/state/link.$1"
    else
        printf '7: %s: <POINTOPOINT,MULTICAST,NOARP> mtu 9000 qdisc mq state DOWN mode DEFAULT group default qlen 500\n' "$1" > "$T/state/link.$1"
    fi
}

set_addr4() {
    printf '7: %s    inet %s scope global %s\n' "$1" "$2" "$1" > "$T/state/addr4.$1"
}

# vpn_up <iface> <table-id> <v6: yes|no>
vpn_up() {
    set_link "$1" up
    set_addr4 "$1" 10.10.0.2/32
    {
        printf '1.0.0.0/8 dev %s\n' "$1"
        printf '10.0.0.0/8 dev %s\n' "$1"
        printf '192.168.0.0/16 dev %s\n' "$1"
    } > "$T/state/rt4.$2"
    if [ "$3" = yes ]; then
        {
            printf '2000::/3 dev %s\n' "$1"
            printf 'unreachable default dev lo metric 1024 pref medium\n'
        } > "$T/state/rt6.$2"
    else
        : > "$T/state/rt6.$2"
    fi
}

vpn_rules_on() {
    printf '16000: from all lookup %s\n' "$1" >> "$T/state/rules4"
    printf '16000: from all lookup %s\n' "$1" >> "$T/state/rules6"
}

vpn_rules_off() {
    awk '$1 != "16000:" && $1 != "24000:"' "$T/state/rules4" > "$T/state/rules4.tmp" && mv "$T/state/rules4.tmp" "$T/state/rules4"
    awk '$1 != "16000:" && $1 != "24000:"' "$T/state/rules6" > "$T/state/rules6.tmp" && mv "$T/state/rules6.tmp" "$T/state/rules6"
}

run_once() {
    OUT=$(sh "$VPN" --once 2>&1)
    RC=$?
}

wait_file() {
    _wf_i=0
    while [ "$_wf_i" -lt 500 ]; do
        [ -e "$1" ] && return 0
        sleep 0.01
        _wf_i=$((_wf_i + 1))
    done
    return 1
}

wait_rule4() {
    _w4_i=0
    while [ "$_w4_i" -lt 500 ]; do
        rule4_of 6098 | grep -Fq "$1" && return 0
        sleep 0.01
        _w4_i=$((_w4_i + 1))
    done
    return 1
}

wait_rule6() {
    _w6_i=0
    while [ "$_w6_i" -lt 500 ]; do
        rule6_of 6098 | grep -Fq "$1" && return 0
        sleep 0.01
        _w6_i=$((_w6_i + 1))
    done
    return 1
}

wait_no4() {
    _wn4_i=0
    while [ "$_wn4_i" -lt 500 ]; do
        [ "$(count4 6098)" = "0" ] && return 0
        sleep 0.01
        _wn4_i=$((_wn4_i + 1))
    done
    return 1
}

wait_no6() {
    _wn6_i=0
    while [ "$_wn6_i" -lt 500 ]; do
        [ "$(count6 6098)" = "0" ] && return 0
        sleep 0.01
        _wn6_i=$((_wn6_i + 1))
    done
    return 1
}

# monitor_pid: PID of the daemon's fake `ip monitor` child (the tail process
# whose cmdline references the events file).
monitor_pid() {
    _mp_i=0
    while [ "$_mp_i" -lt 500 ]; do
        _mp_kids=$(ps -o pid= --ppid "$DPID" 2>/dev/null)
        for _c in $_mp_kids; do
            if tr '\0' ' ' < "/proc/$_c/cmdline" 2>/dev/null | grep -Fq "$T/state/events"; then
                printf '%s' "$_c"
                return 0
            fi
        done
        sleep 0.01
        _mp_i=$((_mp_i + 1))
    done
    return 1
}

printf '== vpn-sync offline unit tests ==\n'

# --- 1. Clash Meta split-prefix + IPv6 anti-leak ---------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
check "--once exits 0" "$([ "$RC" = 0 ] && echo 1 || echo 0)"
check "clash: reports iface=tun0 table=1035 ipv6=1" \
      "$(printf '%s' "$OUT" | grep -Fq 'iface=tun0 table=1035 ipv6=1' && echo 1 || echo 0)"
check "clash: v4 pref 6098 from 172.28.0.0/16 lookup 1035" \
      "$(rule4_of 6098 | grep -Fq 'from 172.28.0.0/16 lookup 1035' && echo 1 || echo 0)"
check "clash: v6 pref 6098 from fd64:7370::/48 lookup 1035" \
      "$(rule6_of 6098 | grep -Fq 'from fd64:7370::/48 lookup 1035' && echo 1 || echo 0)"
check "clash: exactly one pref 6098 per family" \
      "$([ "$(count4 6098)" = 1 ] && [ "$(count6 6098)" = 1 ] && echo 1 || echo 0)"
check "clash: Droidspaces 6090/6095/6100 preserved" \
      "$([ "$(count4 6090)" = 1 ] && [ "$(count4 6095)" = 1 ] && [ "$(count4 6100)" = 1 ] && echo 1 || echo 0)"
OUT=$(sh "$VPN" --status 2>&1)
check "status: reports iface/table and installed pref rule" \
      "$(printf '%s\n' "$OUT" | grep -Fq 'iface=tun0' && printf '%s\n' "$OUT" | grep -Fq 'table=1035' && printf '%s\n' "$OUT" | grep -Fq 'v4_pref_rule=172.28.0.0/16 1035' && echo 1 || echo 0)"
teardown

# --- 2. numeric table token (lookup 1035) and non-tun interface (wg0) ------
setup
vpn_up tun0 1035 yes
printf '16000: from all lookup 1035\n' >> "$T/state/rules4"
printf '16000: from all lookup 1035\n' >> "$T/state/rules6"
run_once
check "numeric table 1035 resolved via rt_tables -> tun0" \
      "$(rule4_of 6098 | grep -Fq 'from 172.28.0.0/16 lookup 1035' && echo 1 || echo 0)"
check "numeric table 1035: v6 rule installed" \
      "$(rule6_of 6098 | grep -Fq 'from fd64:7370::/48 lookup 1035' && echo 1 || echo 0)"
teardown

setup
vpn_up wg0 1037 yes
vpn_rules_on wg0
run_once
check "wg0: pref 6098 routes through table 1037" \
      "$(rule4_of 6098 | grep -Fq 'from 172.28.0.0/16 lookup 1037' && echo 1 || echo 0)"
check "wg0: v6 pref 6098 routes through table 1037" \
      "$(rule6_of 6098 | grep -Fq 'from fd64:7370::/48 lookup 1037' && echo 1 || echo 0)"
teardown

# --- 2b. real Android rt_tables/rule ordering: wlan0 ahead of tun0 --------
# rt_tables maps wlan0 (1015) and dummy0 (1002); both are UP with IPv4 and
# routes, and wlan0 fwmark rules at 15040/16000 appear BEFORE tun0's 16000
# rule.  Only tun0 may be selected as the VPN.
setup
vpn_up wlan0 1015 no
vpn_up dummy0 1002 no
vpn_up tun0 1035 yes
cat > "$T/state/rules4" <<'EOF'
0: from all lookup local
6090: from all to 172.28.0.0/16 lookup main
6095: from 172.28.0.0/16 lookup local_network
6100: from 172.28.0.0/16 lookup wlan0
15040: from all fwmark 0x10066/0x1ffff iif lo uidrange 0-0 lookup wlan0
16000: from all fwmark 0x10066/0x1ffff iif lo lookup wlan0
16000: from all lookup tun0
EOF
cat > "$T/state/rules6" <<'EOF'
0: from all lookup local
6090: from all to fd64:7370::/48 lookup main
6100: from fd64:7370::/48 lookup wlan0
16000: from all lookup tun0
EOF
run_once
check "real-rt: picks tun0/1035, not wlan0/1015" \
      "$(printf '%s' "$OUT" | grep -Fq 'iface=tun0 table=1035' && echo 1 || echo 0)"
check "real-rt: v4 pref 6098 -> lookup 1035" \
      "$(rule4_of 6098 | grep -Fq 'from 172.28.0.0/16 lookup 1035' && echo 1 || echo 0)"
check "real-rt: v6 pref 6098 -> lookup 1035" \
      "$(rule6_of 6098 | grep -Fq 'from fd64:7370::/48 lookup 1035' && echo 1 || echo 0)"
check "real-rt: no pref 6098 rule references wlan0/1015" \
      "$(! rule4_of 6098 | grep -Eq 'lookup (wlan0|1015)' && ! rule6_of 6098 | grep -Eq 'lookup (wlan0|1015)' && echo 1 || echo 0)"
teardown

# --- 2c. Clash Meta OFF: only wlan0/dummy0 rules remain -> no VPN --------
# Both interfaces are UP with IPv4 and routes and mapped in rt_tables, yet
# they must never be treated as a VPN; stale pref 6098 rules must be cleared.
setup
vpn_up wlan0 1015 no
vpn_up dummy0 1002 no
cat > "$T/state/rules4" <<'EOF'
0: from all lookup local
6090: from all to 172.28.0.0/16 lookup main
6095: from 172.28.0.0/16 lookup local_network
6100: from 172.28.0.0/16 lookup wlan0
15040: from all fwmark 0x10066/0x1ffff iif lo uidrange 0-0 lookup wlan0
16000: from all fwmark 0x10066/0x1ffff iif lo lookup wlan0
16000: from all lookup 1015
16000: from all lookup dummy0
16000: from all lookup 1002
6098: from 172.28.0.0/16 lookup 1035
EOF
cat > "$T/state/rules6" <<'EOF'
0: from all lookup local
6090: from all to fd64:7370::/48 lookup main
6100: from fd64:7370::/48 lookup wlan0
6098: from fd64:7370::/48 lookup 1035
EOF
run_once
check "clash-off: reports no active vpn (wlan0/dummy0 rejected)" \
      "$(printf '%s' "$OUT" | grep -Fq 'no active vpn' && echo 1 || echo 0)"
check "clash-off: v4 pref 6098 cleared" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
check "clash-off: v6 pref 6098 cleared" \
      "$([ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
teardown

# --- 3. idempotency --------------------------------------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
_n1=$(wc -l < "$T/state/ip.log" | tr -d ' ')
run_once
tail -n "+$((_n1 + 1))" "$T/state/ip.log" > "$T/after.log"
check "idempotent: second --once issues zero rule add/del" \
      "$(! grep -Eq 'rule (add|del)' "$T/after.log" && echo 1 || echo 0)"
check "idempotent: single pref 6098 per family" \
      "$([ "$(count4 6098)" = 1 ] && [ "$(count6 6098)" = 1 ] && echo 1 || echo 0)"
teardown

# --- 4. table switch tun0 -> tun1 ------------------------------------------
setup
vpn_up tun0 1035 yes
vpn_up tun1 1036 yes
vpn_rules_on tun0
run_once
check "switch: initial pref 6098 -> 1035" \
      "$(rule4_of 6098 | grep -Fq 'lookup 1035' && echo 1 || echo 0)"
vpn_rules_off
vpn_rules_on tun1
run_once
check "switch: v4 pref 6098 now -> 1036" \
      "$(rule4_of 6098 | grep -Fq 'from 172.28.0.0/16 lookup 1036' && echo 1 || echo 0)"
check "switch: v6 pref 6098 now -> 1036" \
      "$(rule6_of 6098 | grep -Fq 'from fd64:7370::/48 lookup 1036' && echo 1 || echo 0)"
check "switch: still one pref 6098 per family" \
      "$([ "$(count4 6098)" = 1 ] && [ "$(count6 6098)" = 1 ] && echo 1 || echo 0)"
teardown

# --- 5. VPN off cleanup ----------------------------------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
vpn_rules_off
run_once
check "vpn-off: v4 pref 6098 removed" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
check "vpn-off: v6 pref 6098 removed" \
      "$([ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
check "vpn-off: reports no active vpn" \
      "$(printf '%s' "$OUT" | grep -Fq 'no active vpn' && echo 1 || echo 0)"
check "vpn-off: Droidspaces rules untouched" \
      "$([ "$(count4 6090)" = 1 ] && [ "$(count4 6095)" = 1 ] && [ "$(count4 6100)" = 1 ] && echo 1 || echo 0)"
teardown

# --- 6. IPv6 routes absent -------------------------------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
: > "$T/state/rt6.1035"
run_once
check "v6-absent: v4 pref 6098 kept" \
      "$(rule4_of 6098 | grep -Fq 'lookup 1035' && echo 1 || echo 0)"
check "v6-absent: stale v6 pref 6098 removed" \
      "$([ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
teardown

# --- 7. validation rejects down / no-addr / empty-table --------------------
setup
vpn_rules_on tun0
vpn_up tun0 1035 yes
set_link tun0 down
run_once
check "validation: DOWN interface rejected" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
set_link tun0 up
rm -f "$T/state/addr4.tun0"
run_once
check "validation: interface without IPv4 addr rejected" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
set_addr4 tun0 10.10.0.2/32
: > "$T/state/rt4.1035"
run_once
check "validation: empty IPv4 table rejected" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
teardown

# --- 8. --cleanup ----------------------------------------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
OUT=$(sh "$VPN" --cleanup 2>&1)
check "--cleanup removes v4 pref 6098" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
check "--cleanup removes v6 pref 6098" \
      "$([ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
check "--cleanup reports done" \
      "$(printf '%s' "$OUT" | grep -Fq 'cleanup done' && echo 1 || echo 0)"
teardown

# --- 9. no-vpn-sync sentinel ------------------------------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
: > "$T/persist/no-vpn-sync"
run_once
check "sentinel: --once reports disabled" \
      "$(printf '%s' "$OUT" | grep -Fq 'disabled' && echo 1 || echo 0)"
check "sentinel: v4 pref 6098 removed" \
      "$([ "$(count4 6098)" = 0 ] && echo 1 || echo 0)"
check "sentinel: v6 pref 6098 removed" \
      "$([ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
sh "$VPN" --daemon >/dev/null 2>&1
_rc=$?
check "sentinel: daemon exits 0" "$([ "$_rc" = 0 ] && echo 1 || echo 0)"
check "sentinel: daemon leaves no pidfile" \
      "$([ ! -e "$T/persist/u2604-vpn-sync.pid" ] && echo 1 || echo 0)"
teardown

# --- 10. FIFO daemon event loop + clean SIGTERM ----------------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
sh "$VPN" --daemon >"$T/daemon.log" 2>&1 &
DPID=$!
wait_file "$T/persist/u2604-vpn-sync.pid" || bad "daemon pidfile never appeared"
check "daemon: pidfile holds daemon pid" \
      "$([ "$(cat "$T/persist/u2604-vpn-sync.pid" 2>/dev/null)" = "$DPID" ] && echo 1 || echo 0)"
wait_rule4 'lookup 1035' || bad "daemon initial v4 sync timed out"
wait_rule6 'lookup 1035' || bad "daemon initial v6 sync timed out"
check "daemon: initial sync installs v4 pref 6098 -> 1035" \
      "$(rule4_of 6098 | grep -Fq 'from 172.28.0.0/16 lookup 1035' && echo 1 || echo 0)"
check "daemon: initial sync installs v6 pref 6098 -> 1035" \
      "$(rule6_of 6098 | grep -Fq 'from fd64:7370::/48 lookup 1035' && echo 1 || echo 0)"
MPID=$(monitor_pid)
check "daemon: netlink monitor child running" \
      "$([ -n "$MPID" ] && [ -d "/proc/$MPID" ] && echo 1 || echo 0)"

wait_ip_quiet() {
    _wi_last=-1
    _wi_same=0
    _wi_i=0
    while [ "$_wi_i" -lt 300 ]; do
        _wi_cur=$(wc -l < "$T/state/ip.log" 2>/dev/null | tr -d ' ')
        if [ "$_wi_cur" = "$_wi_last" ]; then
            _wi_same=$((_wi_same + 1))
            [ "$_wi_same" -ge 4 ] && return 0
        else
            _wi_same=0
            _wi_last=$_wi_cur
        fi
        sleep 0.02
        _wi_i=$((_wi_i + 1))
    done
    return 0
}

wait_ip_quiet
_n0=$(wc -l < "$T/state/ip.log" | tr -d ' ')
printf 'something unrelated happened\n' >> "$T/state/events"
sleep 0.5
_n1=$(wc -l < "$T/state/ip.log" | tr -d ' ')
check "daemon: irrelevant event forks zero ip calls" \
      "$([ "$_n1" = "$_n0" ] && echo 1 || echo 0)"

vpn_rules_off
printf 'Deleted 16000: from all lookup tun0\n' >> "$T/state/events"
wait_no4 || bad "daemon did not clear v4 pref 6098 after Deleted event"
wait_no6 || bad "daemon did not clear v6 pref 6098 after Deleted event"
check "daemon: Deleted event clears pref 6098 rules" \
      "$([ "$(count4 6098)" = 0 ] && [ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"

vpn_rules_on tun0
printf '16000: from all lookup tun0\n' >> "$T/state/events"
wait_rule4 'lookup 1035' || bad "daemon did not restore v4 pref 6098 after lookup event"
wait_rule6 'lookup 1035' || bad "daemon did not restore v6 pref 6098 after lookup event"
check "daemon: lookup event restores pref 6098 rules" \
      "$(rule4_of 6098 | grep -Fq 'lookup 1035' && rule6_of 6098 | grep -Fq 'lookup 1035' && echo 1 || echo 0)"

_m0=$(grep -c 'monitor link rule' "$T/state/ip.log")
kill -TERM "$MPID" 2>/dev/null
_i=0
while [ "$_i" -lt 400 ]; do
    _m1=$(grep -c 'monitor link rule' "$T/state/ip.log")
    [ "$_m1" -gt "$_m0" ] && break
    sleep 0.01
    _i=$((_i + 1))
done
_m1=$(grep -c 'monitor link rule' "$T/state/ip.log")
check "daemon: monitor exit restarts ip monitor" \
      "$([ "$_m1" -gt "$_m0" ] && echo 1 || echo 0)"
sleep 0.6
_m2=$(grep -c 'monitor link rule' "$T/state/ip.log")
check "daemon: restart backoff prevents spin (restarts=$_m2)" \
      "$([ "$_m2" -le $((_m0 + 1)) ] && echo 1 || echo 0)"
MPID2=$(monitor_pid)

kill -TERM "$DPID" 2>/dev/null
_i=0
while [ "$_i" -lt 600 ] && [ -d "/proc/$DPID" ]; do
    sleep 0.01
    _i=$((_i + 1))
done
check "daemon: SIGTERM exits cleanly" \
      "$([ ! -d "/proc/$DPID" ] && echo 1 || echo 0)"
wait "$DPID" 2>/dev/null
DPID=""
check "daemon: pidfile removed on exit" \
      "$([ ! -e "$T/persist/u2604-vpn-sync.pid" ] && echo 1 || echo 0)"
check "daemon: fifo removed on exit" \
      "$([ ! -e "$T/run/vpn-sync.fifo" ] && echo 1 || echo 0)"
check "daemon: pref 6098 rules cleaned on exit" \
      "$([ "$(count4 6098)" = 0 ] && [ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
check "daemon: monitor child gone (zero orphan)" \
      "$([ -n "$MPID2" ] && [ ! -d "/proc/$MPID2" ] && echo 1 || echo 0)"
_orph=$(ps -eo pid=,args= 2>/dev/null | grep -F "$T/state/events" | grep -v grep | wc -l | tr -d ' ')
check "daemon: no process still tailing the event stream (got $_orph)" \
      "$([ "$_orph" = 0 ] && echo 1 || echo 0)"
teardown

# --- 11. T79-VPN: add-before-delete order on switch & add-fail safety ------
setup
vpn_up tun0 1035 yes
vpn_up tun1 1036 yes
vpn_rules_on tun0
run_once
: > "$T/state/ip.log"
vpn_rules_off
vpn_rules_on tun1
run_once
_add_ln=$(grep -n '^-4 rule add pref 6098 from 172.28.0.0/16 lookup 1036' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
_del_ln=$(grep -n '^-4 rule del pref 6098 from 172.28.0.0/16 lookup 1035' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
check "add-before-delete: v4 add 1036 occurs before del 1035" \
      "$([ -n "$_add_ln" ] && [ -n "$_del_ln" ] && [ "$_add_ln" -lt "$_del_ln" ] && echo 1 || echo 0)"
_add6_ln=$(grep -n '^-6 rule add pref 6098 from fd64:7370::/48 lookup 1036' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
_del6_ln=$(grep -n '^-6 rule del pref 6098 from fd64:7370::/48 lookup 1035' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
check "add-before-delete: v6 add 1036 occurs before del 1035" \
      "$([ -n "$_add6_ln" ] && [ -n "$_del6_ln" ] && [ "$_add6_ln" -lt "$_del6_ln" ] && echo 1 || echo 0)"
check "add-before-delete: exactly one v4/v6 rule remains for 1036" \
      "$([ "$(count4 6098)" = 1 ] && [ "$(count6 6098)" = 1 ] && rule4_of 6098 | grep -Fq 'lookup 1036' && echo 1 || echo 0)"
# Simulate ip rule add failure during switch tun1 -> tun0: old rule MUST survive
: > "$T/state/fail_add"
vpn_rules_off
vpn_rules_on tun0
run_once
rm -f "$T/state/fail_add"
check "add-before-delete: old v4 rule kept when rule add fails" \
      "$([ "$(count4 6098)" = 1 ] && rule4_of 6098 | grep -Fq 'lookup 1036' && echo 1 || echo 0)"
check "add-before-delete: add failure logged as WARN" \
      "$(grep -Fq 'WARN v4 rule add failed' "$T/run/vpn-sync.log" && echo 1 || echo 0)"
teardown

# --- 12. T79-VPN: preemption detection (pref < 6098) -----------------------
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
# Normal baseline rules (0 local, 6090 to main, 6095 local_network) must NOT warn
run_once
check "preempt: no false positive on normal 0/6090/6095 rules" \
      "$(! grep -Fq 'WARN preempt' "$T/run/vpn-sync.log" && echo 1 || echo 0)"
# Inject a same-source v4 rule at 6097 and an unpref'd catch-all v6 rule at 5210
printf '6097: from 172.28.0.0/16 lookup wlan0\n' >> "$T/state/rules4"
printf '5210: from all lookup wg0\n' >> "$T/state/rules6"
run_once
check "preempt: warns on v4 pref 6097 same-source shadow rule" \
      "$(grep -Fq 'WARN preempt -4 pref 6097' "$T/run/vpn-sync.log" && echo 1 || echo 0)"
check "preempt: warns on v6 pref 5210 catch-all shadow rule" \
      "$(grep -Fq 'WARN preempt -6 pref 5210' "$T/run/vpn-sync.log" && echo 1 || echo 0)"
check "preempt: does NOT delete or modify foreign rules" \
      "$([ "$(count4 6097)" = 1 ] && [ "$(count6 5210)" = 1 ] && echo 1 || echo 0)"
teardown

# --- 13. T79-VPN: optional kill-switch (default off, on, recovery, cleanup) -
# Default off: VPN down installs zero unreachable rules
setup
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
vpn_rules_off
run_once
check "killswitch=0 (default): no unreachable rule when VPN down" \
      "$([ "$(count4 6099)" = 0 ] && [ "$(count6 6099)" = 0 ] && echo 1 || echo 0)"
teardown

# Enabled: VPN up -> no killswitch; VPN down -> add 6099 unreachable BEFORE del 6098
setup
export U2604_VPN_KILLSWITCH=1
vpn_up tun0 1035 yes
vpn_rules_on tun0
run_once
check "killswitch=1: no unreachable rule while VPN is up" \
      "$([ "$(count4 6099)" = 0 ] && [ "$(count6 6099)" = 0 ] && rule4_of 6098 | grep -Fq 'lookup 1035' && echo 1 || echo 0)"
: > "$T/state/ip.log"
vpn_rules_off
run_once
_ks_add=$(grep -n '^-4 rule add pref 6099 from 172.28.0.0/16 unreachable' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
_ks_del=$(grep -n '^-4 rule del pref 6098' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
check "killswitch=1: v4+v6 unreachable installed at pref 6099 when VPN down" \
      "$(rule4_of 6099 | grep -Fq 'from 172.28.0.0/16 unreachable' && rule6_of 6099 | grep -Fq 'from fd64:7370::/48 unreachable' && echo 1 || echo 0)"
check "killswitch=1: add 6099 unreachable occurs BEFORE del 6098" \
      "$([ -n "$_ks_add" ] && [ -n "$_ks_del" ] && [ "$_ks_add" -lt "$_ks_del" ] && echo 1 || echo 0)"
check "killswitch=1: pref 6098 removed when VPN down" \
      "$([ "$(count4 6098)" = 0 ] && [ "$(count6 6098)" = 0 ] && echo 1 || echo 0)"
# Idempotent while VPN stays down
_n1=$(wc -l < "$T/state/ip.log" | tr -d ' ')
run_once
tail -n "+$((_n1 + 1))" "$T/state/ip.log" > "$T/ks-idem.log"
check "killswitch=1: repeated --once while VPN down issues zero add/del" \
      "$(! grep -Eq 'rule (add|del)' "$T/ks-idem.log" && echo 1 || echo 0)"
# VPN recovery: add 6098 BEFORE clearing 6099
: > "$T/state/ip.log"
vpn_rules_on tun0
run_once
_rec_add=$(grep -n '^-4 rule add pref 6098 from 172.28.0.0/16 lookup 1035' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
_rec_del=$(grep -n '^-4 rule del pref 6099' "$T/state/ip.log" | head -n 1 | cut -d: -f1)
check "killswitch=1: recovery installs 6098 and removes 6099" \
      "$(rule4_of 6098 | grep -Fq 'lookup 1035' && [ "$(count4 6099)" = 0 ] && [ "$(count6 6099)" = 0 ] && echo 1 || echo 0)"
check "killswitch=1: recovery adds 6098 BEFORE deleting 6099" \
      "$([ -n "$_rec_add" ] && [ -n "$_rec_del" ] && [ "$_rec_add" -lt "$_rec_del" ] && echo 1 || echo 0)"
# Status reports killswitch=1
OUT=$(sh "$VPN" --status 2>&1)
check "killswitch=1: --status reports killswitch=1" \
      "$(printf '%s\n' "$OUT" | grep -Fq 'killswitch=1' && echo 1 || echo 0)"
# Container stop (--cleanup) removes 6099 cleanly
vpn_rules_off
run_once
OUT=$(sh "$VPN" --cleanup 2>&1)
check "killswitch=1: --cleanup removes all 6098 and 6099 rules" \
      "$([ "$(count4 6098)" = 0 ] && [ "$(count6 6098)" = 0 ] && [ "$(count4 6099)" = 0 ] && [ "$(count6 6099)" = 0 ] && echo 1 || echo 0)"
teardown

printf 'vpn-sync-unit: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

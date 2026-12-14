#!/bin/sh
# T22 container agent -- PC simulation with a fake powerprofilesctl.
#
# The agent is pointed at a scratch shared dir and a fake powerprofilesctl that
# records every call, so the tests prove: profile transitions, one-shot capture,
# disable bypass, TERM fault safety, stale-heartbeat recovery, graceful
# degradation without powerprofilesctl, and that user processes are never
# touched.

# shellcheck shell=sh
# shellcheck source=lib.sh
. "$(dirname "$0")/lib.sh"

AGENT=$PS_STAGE/u2604-powersave-agent.sh
CTL=$PS_STAGE/u2604-powersave-ctl
T=""

setup_env() {
    T=$(mktemp -d "${TMPDIR:-/tmp}/t22-agent.XXXXXX")
    mkdir -p "$T/sock" "$T/run" "$T/bin"
    export U2604_PS_SHARED=$T/sock
    export U2604_PS_RUN_DIR=$T/run
    export U2604_PS_HOOK_DIR=$T/hooks
    export U2604_PS_LOG=$T/sock/agent.log
    export U2604_PS_POWERPROFILESCTL=$T/bin/powerprofilesctl
    export U2604_PS_TICK=1
    export U2604_PS_HOST_STALE=5
    export U2604_PS_DEFAULT_PROFILE=balanced
    cat > "$T/bin/powerprofilesctl" <<'EOF'
#!/bin/sh
# fake power-profiles-daemon client: records every call
PPFILE=${PP_STATE:?}
PPLOG=${PP_LOG:?}
case "${1:-}" in
    get) cat "$PPFILE" 2>/dev/null ;;
    set) printf '%s\n' "$2" > "$PPFILE"; printf 'set %s\n' "$2" >> "$PPLOG" ;;
    *) exit 2 ;;
esac
EOF
    chmod +x "$T/bin/powerprofilesctl"
    printf 'balanced\n' > "$T/profile"
    : > "$T/pp.log"
    export PP_STATE=$T/profile
    export PP_LOG=$T/pp.log
    STATE=$T/sock/powersave.state
    AGENT_STATE=$T/run/agent.state
}

teardown_env() {
    if [ -n "${APID:-}" ] && [ -d "/proc/$APID" ]; then
        kill -KILL "$APID" 2>/dev/null
        # The heartbeat child may have been orphaned by a SIGKILL scenario.
        for _c in $(pgrep -P "$APID" 2>/dev/null); do
            kill -KILL "$_c" 2>/dev/null
        done
        wait "$APID" 2>/dev/null
    fi
    rm -rf "$T"
    APID=""
}

start_agent() {
    sh "$AGENT" &
    APID=$!
}

stop_agent() {
    [ -n "${APID:-}" ] || return 0
    kill -TERM "$APID" 2>/dev/null
    wait "$APID" 2>/dev/null
    APID=""
}

# pub_state <state> <reason> [hb-offset]
pub_state() {
    _hb=$(($(date +%s) + ${3:-0}))
    {
        printf 'version=1\n'
        printf 'state=%s\n' "$1"
        printf 'reason=%s\n' "$2"
        printf 'hb=%s\n' "$_hb"
        printf 'pid=0\n'
    } > "$STATE.tmp" && mv -f "$STATE.tmp" "$STATE"
}

poke() {
    ( exec 9<>"$U2604_PS_SHARED/powersave.poke" 2>/dev/null && printf 'poke\n' >&9 ) 2>/dev/null
    return 0
}

wait_agent_state() {
    _wa_i=0
    while [ "$_wa_i" -lt 300 ]; do
        [ "$(state_value state "$AGENT_STATE")" = "$1" ] && return 0
        sleep 0.02
        _wa_i=$((_wa_i + 1))
    done
    return 1
}

cur_agent_state() { state_value state "$AGENT_STATE"; }

# ---------------------------------------------------------------------------
printf '== A1: fresh start with no published state -> active, profile untouched ==\n'
setup_env
start_agent
if wait_until 300 sh -c "test -f '$AGENT_STATE'"; then ok "agent published its state"; else not_ok "agent state file never appeared"; fi
assert_eq "agent starts active" "active" "$(cur_agent_state)"
assert_file_not_has "no profile change on a quiet host" "$T/pp.log" "set"
stop_agent
teardown_env

printf '== A2: saver -> power-saver applied once, previous profile captured ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off
poke
if wait_agent_state saver; then ok "agent followed host into saver"; else not_ok "agent did not enter saver"; fi
assert_eq "system profile is power-saver" "power-saver" "$(cat "$T/profile")"
assert_eq "pre-saver profile captured" "balanced" "$(cat "$T/run/profile.saved")"
assert_exists "idle marker published for other components" "$T/run/idle"
pub_state saver screen_off
poke
sleep 0.3
assert_eq "power-saver is set exactly once (idempotent)" "1" "$(grep -c 'set power-saver' "$T/pp.log")"
stop_agent
teardown_env

printf '== A3: active -> captured profile restored, marker cleared ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
pub_state active foreground
poke
if wait_agent_state active; then ok "agent returned to active"; else not_ok "agent did not return to active"; fi
assert_eq "system profile restored to balanced" "balanced" "$(cat "$T/profile")"
assert_not_exists "captured profile cleared after restore" "$T/run/profile.saved"
assert_not_exists "idle marker cleared after restore" "$T/run/idle"
stop_agent
teardown_env

printf '== A4: manual disable bypass pulls the agent out of saver ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
: > "$T/sock/powersave.disabled"
poke
if wait_agent_state active; then ok "bypass flag forces active"; else not_ok "bypass flag did not restore active"; fi
assert_eq "profile restored while bypassed" "balanced" "$(cat "$T/profile")"
rm -f "$T/sock/powersave.disabled"
poke
wait_agent_state saver
assert_eq "removing the flag re-enables saver" "power-saver" "$(cat "$T/profile")"
stop_agent
teardown_env

printf '== A5: TERM inside saver restores the profile before exiting ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
kill -TERM "$APID" 2>/dev/null
wait "$APID" 2>/dev/null
_rc=$?
APID=""
assert_eq "agent exits cleanly on TERM" "0" "$_rc"
assert_eq "profile restored on TERM" "balanced" "$(cat "$T/profile")"
assert_not_exists "captured profile cleared on TERM" "$T/run/profile.saved"
assert_file_has "agent logs the fault-safe handback" "$T/sock/agent.log" "profile handed back"
teardown_env

printf '== A6: stale host heartbeat restores active by itself ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off -100
poke
sleep 1
assert_eq "stale heartbeat never enters saver" "active" "$(cur_agent_state)"
assert_eq "profile untouched by stale host" "balanced" "$(cat "$T/profile")"
stop_agent
teardown_env

printf '== A7: missing powerprofilesctl degrades gracefully ==\n'
setup_env
export U2604_PS_POWERPROFILESCTL=/nonexistent/u2604-no-such-ppctl
start_agent
wait_agent_state active
pub_state saver screen_off
poke
if wait_agent_state saver; then ok "state machine still works without powerprofilesctl"; else not_ok "agent stalled without powerprofilesctl"; fi
pub_state active foreground
poke
wait_agent_state active
stop_agent
assert_file_has "degradation is logged, not silent" "$T/sock/agent.log" "without powerprofilesctl"
teardown_env

printf '== A8: a user compile/download process survives saver/active cycles untouched ==\n'
setup_env
sh -c 'sleep 300' &
USERPID=$!
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
pub_state active foreground
poke
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
kill -TERM "$APID" 2>/dev/null
wait "$APID" 2>/dev/null
APID=""
assert_eq "user process still alive after 3 transitions" "0" "$(kill -0 "$USERPID" 2>/dev/null; echo $?)"
kill -TERM "$USERPID" 2>/dev/null
wait "$USERPID" 2>/dev/null
teardown_env

printf '== A9: crash inside saver is recovered by the next start ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
kill -KILL "$APID" 2>/dev/null
for _c in $(pgrep -P "$APID" 2>/dev/null); do kill -KILL "$_c" 2>/dev/null; done
wait "$APID" 2>/dev/null
APID=""
# A crashed agent leaves the system in power-saver with the capture file present.
assert_eq "precondition: system left in power-saver" "power-saver" "$(cat "$T/profile")"
assert_exists "precondition: capture file survived the crash" "$T/run/profile.saved"
start_agent
wait_agent_state active
pub_state active foreground
poke
wait_agent_state active
assert_eq "restarted agent restores the captured profile" "balanced" "$(cat "$T/profile")"
stop_agent
teardown_env

printf '== A10: capture never latches power-saver as the restore target ==\n'
setup_env
printf 'power-saver\n' > "$T/profile"
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
assert_eq "restore target fell back to balanced, not power-saver" "balanced" "$(cat "$T/run/profile.saved")"
pub_state active foreground
poke
wait_agent_state active
assert_eq "desktop is not stuck in power-saver" "balanced" "$(cat "$T/profile")"
stop_agent
teardown_env

printf '== A11: singleton guard ==\n'
setup_env
start_agent
wait_until 300 sh -c "test -f '$AGENT_STATE'"
_old=$(cat "$T/run/agent.pid")
timeout 10 sh "$AGENT"; _rc=$?
assert_eq "duplicate agent exits 0" "0" "$_rc"
assert_eq "pidfile still owned by the first agent" "$_old" "$(cat "$T/run/agent.pid")"
stop_agent
teardown_env

printf '== A12: powersave-ctl on/off/status drives the shared switch ==\n'
setup_env
start_agent
wait_agent_state active
pub_state saver screen_off
poke
wait_agent_state saver
U2604_PS_SHARED=$T/sock U2604_PS_RUN_DIR=$T/run sh "$CTL" off >/dev/null
if wait_agent_state active; then ok "ctl off restores active"; else not_ok "ctl off did not restore active"; fi
assert_eq "ctl off created the bypass flag" "yes" "$(state_value disabled "$AGENT_STATE")"
U2604_PS_SHARED=$T/sock U2604_PS_RUN_DIR=$T/run sh "$CTL" status > "$T/status.out"
assert_file_has "ctl status reports the host state" "$T/status.out" "host_state=saver"
assert_file_has "ctl status reports the bypass" "$T/status.out" "bypass=yes"
U2604_PS_SHARED=$T/sock U2604_PS_RUN_DIR=$T/run sh "$CTL" on >/dev/null
poke
pub_state saver screen_off
if wait_agent_state saver; then ok "ctl on re-enables saver"; else not_ok "ctl on did not re-enable saver"; fi
stop_agent
teardown_env

finish_suite "agent"

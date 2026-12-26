#!/bin/sh
# PC-side integration test of u2604-host-gate.sh with fake daemons:
#   * container down -> only the gate runs (initial cleanup of leftovers);
#   * exact-pid + cmdline guard never kills an unrelated process;
#   * container up -> all daemons started in order;
#   * container down -> 2-check debounce, then all daemons stopped;
#   * container restart -> daemons started again;
#   * any other Droidspaces container (test.pid) keeps vpn-sync running while
#     desktop daemons stay tied to ubuntu2604;
#   * ALL containers stopped -> 2-check debounce stops vpn-sync + --cleanup;
#   * random-suffix test.pid.AbCdEf never counts as a running container;
#   * container stop/gate TERM calls u2604-sched-tune.sh --restore;
#   * gate TERM -> cleans up and exits;
#   * --start-all / --stop-all helpers used by service.sh/customize.sh.

# shellcheck shell=sh
# shellcheck disable=SC2329  # cleanup/helpers are invoked via trap or test paths

HERE=$(cd "$(dirname "$0")" && pwd)
GATE=$(cd "$HERE/.." && pwd)/persist/u2604-host-gate.sh

PASS=0
FAIL=0
FAILED=""
T=""
GPID=""
CPID=""
TPID=""
SPID=""
DECOY=""

ok()   { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad()  { FAIL=$((FAIL + 1)); FAILED="$FAILED | $1"; printf '  FAIL %s\n' "$1"; }
check() { if [ "$2" = "1" ]; then ok "$1"; else bad "$1"; fi; }

cleanup() {
    for _p in "$GPID" "$CPID" "$TPID" "$SPID" "$DECOY"; do
        [ -n "$_p" ] && [ -d "/proc/$_p" ] && kill -KILL "$_p" 2>/dev/null
    done
    [ -n "$T" ] && rm -rf "$T"
}
trap cleanup EXIT INT TERM

wait_for_file() {
    _wf_i=0
    while [ "$_wf_i" -lt 400 ]; do
        [ -e "$1" ] && return 0
        sleep 0.01
        _wf_i=$((_wf_i + 1))
    done
    return 1
}

wait_for_gone() {
    _wg_i=0
    while [ "$_wg_i" -lt 600 ]; do
        [ -e "$1" ] || return 0
        sleep 0.01
        _wg_i=$((_wg_i + 1))
    done
    return 1
}

make_fake_daemon() {
    _md_name=$1
    _md_pidf=$2
    cat > "$P/$_md_name" <<EOF
#!/bin/sh
trap 'exit 0' TERM INT
echo \$\$ > "$P/$_md_pidf"
while :; do sleep 0.1; done
EOF
    chmod 755 "$P/$_md_name"
}

# Fake u2604-vpn-sync.sh: records its pid and, on --cleanup, touches a marker
# so the gate's start/stop/opt-out wiring can be verified without iproute2.
make_fake_vpn_sync() {
    cat > "$P/u2604-vpn-sync.sh" <<EOF
#!/bin/sh
if [ "\${1:-}" = "--cleanup" ]; then
    : > "$P/vpn-cleanup.marker"
    exit 0
fi
trap 'exit 0' TERM INT
echo \$\$ > "$P/u2604-vpn-sync.pid"
while :; do sleep 0.1; done
EOF
    chmod 755 "$P/u2604-vpn-sync.sh"
}

# Fake u2604-sched-tune.sh: records --restore invocations so the gate's
# container-stop restoration hook can be verified without touching sysfs.
make_fake_sched_tune() {
    cat > "$P/u2604-sched-tune.sh" <<EOF
#!/bin/sh
printf '%s\n' "\$*" >> "$P/sched-restore.log"
exit 0
EOF
    chmod 755 "$P/u2604-sched-tune.sh"
}

daemon_pids() {
    for _dp_f in anland-sock-watch.pid brightness-sup.pid touchpad-sup.pid \
                 kbd-sup.pid u2604-powersave-watch.pid gpufreq-boost-wd.pid; do
        cat "$P/$_dp_f" 2>/dev/null
        printf '\n'
    done
}

all_daemons_up() {
    for _du_f in anland-sock-watch.pid brightness-sup.pid touchpad-sup.pid \
                 kbd-sup.pid u2604-powersave-watch.pid gpufreq-boost-wd.pid; do
        _du_p=$(cat "$P/$_du_f" 2>/dev/null)
        case "$_du_p" in ''|*[!0-9]*) return 1 ;; esac
        [ -d "/proc/$_du_p" ] || return 1
    done
    return 0
}

all_daemons_down() {
    for _dd_f in anland-sock-watch.pid brightness-sup.pid touchpad-sup.pid \
                 kbd-sup.pid u2604-powersave-watch.pid gpufreq-boost-wd.pid; do
        _dd_p=$(cat "$P/$_dd_f" 2>/dev/null)
        if [ -n "$_dd_p" ] && [ -d "/proc/$_dd_p" ]; then
            return 1
        fi
    done
    return 0
}

vpn_up() {
    _vp=$(cat "$P/u2604-vpn-sync.pid" 2>/dev/null)
    case "$_vp" in ''|*[!0-9]*) return 1 ;; esac
    [ -d "/proc/$_vp" ]
}

vpn_down() {
    ! vpn_up
}

T=$(mktemp -d "${TMPDIR:-/tmp}/u2604-gate.XXXXXX")
P=$T/persist
S=$T/sock
mkdir -p "$P" "$S"
export U2604_GATE_PERSIST="$P"
export U2604_GATE_SOCK_DIR="$S"
export U2604_GATE_DS_PIDFILE="$T/ubuntu2604.pid"
export U2604_GATE_DS_MOUNT="$T/no-mount"
export U2604_GATE_DS_MNT_DIR="$T/no-mnt"
export U2604_GATE_POLL=0.5

make_fake_daemon anland-sock-watch.sh anland-sock-watch.pid
make_fake_daemon brightness-supervisor.sh brightness-sup.pid
make_fake_daemon touchpad-grab-supervisor.sh touchpad-sup.pid
make_fake_daemon kbd-grab-supervisor.sh kbd-sup.pid
make_fake_daemon u2604-powersave-watch.sh u2604-powersave-watch.pid
make_fake_daemon gpufreq-boost-watchdog.sh gpufreq-boost-wd.pid
make_fake_vpn_sync
make_fake_sched_tune
: > "$P/u2604-kbd-grabd"
: > "$P/u2604-touchpad-grabd"
chmod 755 "$P/u2604-kbd-grabd" "$P/u2604-touchpad-grabd"

printf '== host gate verification ==\n'

# Start gate with container absent.
sh "$GATE" >/dev/null 2>&1 &
GPID=$!
wait_for_file "$P/u2604-host-gate.pid" || bad "gate pidfile never appeared"
sleep 0.3
check "container-down: only gate is running" \
      "$(all_daemons_down && echo 1 || echo 0)"
check "gate pidfile holds gate pid" \
      "$([ "$(cat "$P/u2604-host-gate.pid" 2>/dev/null)" = "$GPID" ] && echo 1 || echo 0)"

# Exact-pid + cmdline guard: unrelated process in kbd.pid must survive stop-all.
sleep 30 >/dev/null 2>&1 &
DECOY=$!
echo "$DECOY" > "$P/kbd.pid"
sh "$GATE" --stop-all 2>/dev/null
check "stop-all does not kill unrelated PID from stale pidfile" \
      "$([ -d "/proc/$DECOY" ] && echo 1 || echo 0)"
kill -TERM "$DECOY" 2>/dev/null
wait "$DECOY" 2>/dev/null
DECOY=""
rm -f "$P/kbd.pid"

# Container appears -> all fake daemons start.
sleep 60 >/dev/null 2>&1 &
CPID=$!
echo "$CPID" > "$T/ubuntu2604.pid"
_i=0
while [ "$_i" -lt 300 ] && ! all_daemons_up; do sleep 0.02; _i=$((_i + 1)); done
check "container-up: gate starts all 6 daemons" \
      "$(all_daemons_up && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 300 ] && ! vpn_up; do sleep 0.02; _i=$((_i + 1)); done
check "container-up: gate starts u2604-vpn-sync.sh" \
      "$(vpn_up && echo 1 || echo 0)"

# Container disappears -> debounce keeps daemons for at least one check.
rm -f "$P/vpn-cleanup.marker"
rm -f "$P/sched-restore.log"
kill -TERM "$CPID" 2>/dev/null
wait "$CPID" 2>/dev/null
CPID=""
rm -f "$T/ubuntu2604.pid"
sleep 0.1
check "container-down debounce: daemons still alive before 2nd check" \
      "$(all_daemons_up && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 400 ] && ! all_daemons_down; do sleep 0.02; _i=$((_i + 1)); done
check "container-down confirmed: all daemons stopped" \
      "$(all_daemons_down && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 600 ] && { vpn_up || [ ! -e "$P/vpn-cleanup.marker" ]; }; do
    sleep 0.02
    _i=$((_i + 1))
done
check "container-down confirmed: vpn-sync stopped" \
      "$(vpn_down && echo 1 || echo 0)"
check "container-down confirmed: vpn-sync --cleanup invoked" \
      "$([ -e "$P/vpn-cleanup.marker" ] && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 200 ] && ! grep -Fxq -- "--restore" "$P/sched-restore.log" 2>/dev/null; do
    sleep 0.01
    _i=$((_i + 1))
done
check "container-down confirmed: u2604-sched-tune.sh --restore invoked" \
      "$(grep -Fxq -- "--restore" "$P/sched-restore.log" 2>/dev/null && echo 1 || echo 0)"

# Container restarts -> daemons come back.
sleep 60 >/dev/null 2>&1 &
CPID=$!
echo "$CPID" > "$T/ubuntu2604.pid"
_i=0
while [ "$_i" -lt 300 ] && ! all_daemons_up; do sleep 0.02; _i=$((_i + 1)); done
check "container-restart: gate starts all daemons again" \
      "$(all_daemons_up && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 300 ] && ! vpn_up; do sleep 0.02; _i=$((_i + 1)); done
check "container-restart: gate starts vpn-sync again" \
      "$(vpn_up && echo 1 || echo 0)"

# --- multi-container: vpn-sync follows ANY running Droidspaces container ----
# (c) Both ubuntu2604 and test are alive; ubuntu2604 stops while test stays
#     -> desktop daemons stop, vpn-sync MUST stay alive for test.
sleep 60 >/dev/null 2>&1 &
TPID=$!
echo "$TPID" > "$T/test.pid"
sleep 0.6
check "both containers: vpn-sync stays up while both run" \
      "$(vpn_up && echo 1 || echo 0)"
rm -f "$P/vpn-cleanup.marker"
kill -TERM "$CPID" 2>/dev/null
wait "$CPID" 2>/dev/null
CPID=""
rm -f "$T/ubuntu2604.pid"
_i=0
while [ "$_i" -lt 400 ] && ! all_daemons_down; do sleep 0.02; _i=$((_i + 1)); done
check "ubuntu2604 stops while test runs: desktop daemons stopped" \
      "$(all_daemons_down && echo 1 || echo 0)"
check "ubuntu2604 stops while test runs: vpn-sync stays alive" \
      "$(vpn_up && echo 1 || echo 0)"

# (b) test stops too -> 2-tick debounce -> vpn-sync stops + --cleanup runs.
kill -TERM "$TPID" 2>/dev/null
wait "$TPID" 2>/dev/null
TPID=""
rm -f "$T/test.pid"
_i=0
while [ "$_i" -lt 600 ] && { vpn_up || [ ! -e "$P/vpn-cleanup.marker" ]; }; do
    sleep 0.02
    _i=$((_i + 1))
done
check "all containers stopped: vpn-sync stopped" \
      "$(vpn_down && echo 1 || echo 0)"
check "all containers stopped: vpn-sync --cleanup invoked" \
      "$([ -e "$P/vpn-cleanup.marker" ] && echo 1 || echo 0)"

# (a) Only a non-ubuntu2604 container (test) is running -> vpn-sync ONLY;
# desktop daemons must stay stopped.
sleep 60 >/dev/null 2>&1 &
TPID=$!
echo "$TPID" > "$T/test.pid"
_i=0
while [ "$_i" -lt 400 ] && ! vpn_up; do sleep 0.02; _i=$((_i + 1)); done
check "test-only container: gate starts vpn-sync" \
      "$(vpn_up && echo 1 || echo 0)"
check "test-only container: desktop daemons stay stopped" \
      "$(all_daemons_down && echo 1 || echo 0)"
kill -TERM "$TPID" 2>/dev/null
wait "$TPID" 2>/dev/null
TPID=""
rm -f "$T/test.pid"
_i=0
while [ "$_i" -lt 600 ] && vpn_up; do sleep 0.02; _i=$((_i + 1)); done
check "test-only container stops: vpn-sync stopped" \
      "$(vpn_down && echo 1 || echo 0)"

# (d) Random-suffix stale pidfile (test.pid.AbCdEf) with an alive PID must NOT
# trigger any_container_up().
sleep 60 >/dev/null 2>&1 &
SPID=$!
echo "$SPID" > "$T/test.pid.AbCdEf"
sleep 1.6
check "stale test.pid.AbCdEf: vpn-sync stays stopped" \
      "$(vpn_down && echo 1 || echo 0)"
check "stale test.pid.AbCdEf: desktop daemons stay stopped" \
      "$(all_daemons_down && echo 1 || echo 0)"
kill -TERM "$SPID" 2>/dev/null
wait "$SPID" 2>/dev/null
SPID=""
rm -f "$T/test.pid.AbCdEf"

# Gate TERM -> cleanup stops daemons and removes its pidfile.
rm -f "$P/sched-restore.log"
kill -TERM "$GPID" 2>/dev/null
_i=0
while [ "$_i" -lt 500 ] && [ -d "/proc/$GPID" ]; do sleep 0.02; _i=$((_i + 1)); done
check "gate TERM: gate exited" \
      "$([ ! -d "/proc/$GPID" ] && echo 1 || echo 0)"
check "gate TERM: daemons stopped" \
      "$(all_daemons_down && echo 1 || echo 0)"
check "gate TERM: gate pidfile removed" \
      "$([ ! -e "$P/u2604-host-gate.pid" ] && echo 1 || echo 0)"
check "gate TERM: vpn-sync stopped" \
      "$(vpn_down && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 200 ] && ! grep -Fxq -- "--restore" "$P/sched-restore.log" 2>/dev/null; do
    sleep 0.01
    _i=$((_i + 1))
done
check "gate TERM: u2604-sched-tune.sh --restore invoked" \
      "$(grep -Fxq -- "--restore" "$P/sched-restore.log" 2>/dev/null && echo 1 || echo 0)"
GPID=""

# Legacy helpers.
: > "$P/gpufreq-boost.stopping"
sh "$GATE" --start-all 2>/dev/null
_i=0
while [ "$_i" -lt 300 ] && ! all_daemons_up; do sleep 0.02; _i=$((_i + 1)); done
check "--start-all starts all daemons" \
      "$(all_daemons_up && echo 1 || echo 0)"
_i=0
while [ "$_i" -lt 300 ] && ! vpn_up; do sleep 0.02; _i=$((_i + 1)); done
check "--start-all starts u2604-vpn-sync.sh" \
      "$(vpn_up && echo 1 || echo 0)"
check "--start-all clears stale gpufreq-boost.stopping sentinel" \
      "$([ ! -e "$P/gpufreq-boost.stopping" ] && echo 1 || echo 0)"
: > "$P/gpufreq-boost.stopping"
rm -f "$P/sched-restore.log"
sh "$GATE" --stop-all 2>/dev/null
check "--stop-all stops all daemons" \
      "$(all_daemons_down && echo 1 || echo 0)"
check "--stop-all stops u2604-vpn-sync.sh" \
      "$(vpn_down && echo 1 || echo 0)"
check "--stop-all removes gpufreq-boost.stopping sentinel" \
      "$([ ! -e "$P/gpufreq-boost.stopping" ] && echo 1 || echo 0)"
check "--stop-all invokes u2604-sched-tune.sh --restore" \
      "$(grep -Fxq -- "--restore" "$P/sched-restore.log" 2>/dev/null && echo 1 || echo 0)"

# no-vpn-sync sentinel: --start-all must skip the VPN sync daemon.
: > "$P/no-vpn-sync"
sh "$GATE" --start-all 2>/dev/null
sleep 0.3
check "--start-all honors no-vpn-sync sentinel" \
      "$(vpn_down && echo 1 || echo 0)"
sh "$GATE" --stop-all 2>/dev/null
rm -f "$P/no-vpn-sync"

printf 'gate: pass=%d fail=%d\n' "$PASS" "$FAIL"
if [ "$FAIL" -gt 0 ]; then
    printf 'failed:%s\n' "$FAILED"
    exit 1
fi
exit 0

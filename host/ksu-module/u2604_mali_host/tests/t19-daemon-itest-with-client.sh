#!/bin/bash
# t19-daemon-itest.sh — daemon-level integration test for the T19 freeform /
# small-window focus logic. PC-side only: no adb, no device, no root.
#
# What it proves, against the *real* u2604-kbd-grabd and u2604-touchpad-grabd
# binaries (not a re-implementation):
#
#   * the status line exposes focus/window_mode/oom/probe and agrees with
#     anland_fg;
#   * the keyboard daemon (require_fullscreen=0) keeps the T19 behaviour:
#     oom_score_adj 101/102 in a Freeform window with the focus on Anland grabs;
#   * the touchpad daemon (require_fullscreen=1) is fullscreen-only: the same
#     oom releases *without forking a probe*, and at oom=0 only a
#     `* Task{... mode=fullscreen}` answer may grab;
#   * a failed / timed-out / unparseable probe releases (fail-safe);
#   * a hung dumpsys never blocks the daemon's control socket and never grabs;
#   * oom 900 (background) releases without probing at all;
#   * U2604_FOCUS_ENABLE=0 releases in the small-window band;
#   * the anland process disappearing releases;
#   * oom=0 scenarios (when this host lets us keep the fake app at 0).
#
# The fake "com.anland.consumer" is an ordinary `sleep` whose argv[0] is set
# with `exec -a`; the daemon's /proc scan matches on cmdline, so nothing is
# faked inside the daemon. Its oom_score_adj is raised with a plain write,
# which is the only direction an unprivileged process may write — hence the
# oom==0 fast path is covered by the unit tests rather than here.
#
# Every process is stopped by the exact PID from its pidfile.
# No pattern matching.
set -uo pipefail

BIN_DIR=${BIN_DIR:?set BIN_DIR to the directory holding the x86 daemon binaries}
KBD_BIN=${KBD_BIN:-$BIN_DIR/u2604-kbd-grabd}
TP_BIN=${TP_BIN:-$BIN_DIR/u2604-touchpad-grabd}
WORK=${WORK:-/tmp/t19-daemon-itest}
# PC-side unprivileged harness: allow the daemons' test-only peer-credential
# opt-in so uid 1000 clients can connect to temp sockets under $WORK.
export U2604_ALLOW_NONROOT_TEST=1

FAIL=0
PASS=0
DAEMON_PID=""
ANLAND_PID=""
CLIENT_PID=""

say() { echo; echo "########## $* ##########"; }
ok()  { PASS=$((PASS + 1)); echo "  ok   $*"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $*"; }

# shellcheck disable=SC2329  # invoked through trap
cleanup() {
    if [ -n "$CLIENT_PID" ] && [ -d "/proc/$CLIENT_PID" ]; then
        kill -TERM "$CLIENT_PID" 2>/dev/null
        wait "$CLIENT_PID" 2>/dev/null
    fi
    if [ -n "$DAEMON_PID" ] && [ -d "/proc/$DAEMON_PID" ]; then
        kill -TERM "$DAEMON_PID" 2>/dev/null
        for _ in $(seq 1 30); do
            [ -d "/proc/$DAEMON_PID" ] || break
            sleep 0.05
        done
        [ -d "/proc/$DAEMON_PID" ] && kill -KILL "$DAEMON_PID" 2>/dev/null
    fi
    if [ -n "$ANLAND_PID" ] && [ -d "/proc/$ANLAND_PID" ]; then
        kill -TERM "$ANLAND_PID" 2>/dev/null
        wait "$ANLAND_PID" 2>/dev/null
    fi
    rm -rf "$WORK"
}
trap cleanup EXIT INT TERM

[ -x "$KBD_BIN" ] || { echo "FATAL: no keyboard daemon at $KBD_BIN"; exit 1; }
[ -x "$TP_BIN" ]  || { echo "FATAL: no touchpad daemon at $TP_BIN"; exit 1; }

rm -rf "$WORK"
mkdir -p "$WORK/sock" "$WORK/log"

# ---------------------------------------------------------------- helpers

ctl() {  # ctl <socket> <command>
    python3 - "$1" "$2" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
try:
    s.connect(sys.argv[1])
except OSError as e:
    print("CONNECT-FAILED %s" % e)
    sys.exit(0)
s.sendall((sys.argv[2] + "\n").encode())
buf = b""
try:
    while b"\n" not in buf:
        chunk = s.recv(4096)
        if not chunk:
            break
        buf += chunk
except socket.timeout:
    pass
sys.stdout.write(buf.decode(errors="replace"))
PY
}

field() {  # field <status-line> <name>  -> value
    echo "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | head -1
}

start_anland() {
    # argv[0] is what the daemon's /proc scan matches.
    ( exec -a com.anland.consumer sleep 600 ) &
    ANLAND_PID=$!
    for _ in $(seq 1 100); do
        [ -r "/proc/$ANLAND_PID/cmdline" ] && break
        sleep 0.02
    done
    if ! tr '\0' '\n' < "/proc/$ANLAND_PID/cmdline" 2>/dev/null | head -1 |
         grep -qx 'com.anland.consumer'; then
        echo "FATAL: could not create a fake com.anland.consumer process"
        exit 1
    fi
}

set_oom() {  # set_oom <pid> <value>
    if ! echo "$2" > "/proc/$1/oom_score_adj" 2>/dev/null; then
        echo "FATAL: cannot set oom_score_adj=$2 on pid $1"
        exit 1
    fi
}

stop_daemon() {
    if [ -n "$CLIENT_PID" ] && [ -d "/proc/$CLIENT_PID" ]; then
        kill -TERM "$CLIENT_PID" 2>/dev/null
        wait "$CLIENT_PID" 2>/dev/null
    fi
    CLIENT_PID=""
    # Prefer the pidfile: that is the interface the deploy script uses.
    local pf pid
    for pf in "$WORK"/*.pid; do
        [ -f "$pf" ] || continue
        pid=$(cat "$pf" 2>/dev/null)
        if [ -n "$pid" ] && [ "$pid" = "$DAEMON_PID" ]; then
            : # exact match, keep using it
        fi
    done
    if [ -n "$DAEMON_PID" ] && [ -d "/proc/$DAEMON_PID" ]; then
        kill -TERM "$DAEMON_PID" 2>/dev/null
        for _ in $(seq 1 40); do
            [ -d "/proc/$DAEMON_PID" ] || break
            sleep 0.05
        done
        [ -d "/proc/$DAEMON_PID" ] && kill -KILL "$DAEMON_PID" 2>/dev/null
    fi
    DAEMON_PID=""
}

# start_daemon <kbd|tp> <tag> [ENV=VAL ...]
start_daemon() {
    local kind=$1 tag=$2
    shift 2
    local bin sock ctl_sock pidfile log
    if [ "$kind" = kbd ]; then bin=$KBD_BIN; sock=$WORK/sock/kbd.sock; ctl_sock=$WORK/sock/kbd-ctl.sock
    else bin=$TP_BIN; sock=$WORK/sock/tp.sock; ctl_sock=$WORK/sock/tp-ctl.sock; fi
    pidfile=$WORK/$kind-$tag.pid
    log=$WORK/log/$kind-$tag.log
    rm -f "$sock" "$ctl_sock"

    # shellcheck disable=SC2046  # intended word splitting of --no-uinput
    env "$@" "$bin" --socket "$sock" --ctl "$ctl_sock" --log "$log" \
        --pidfile "$pidfile" --enabled 1 $( [ "$kind" = kbd ] && echo --no-uinput ) \
        </dev/null >"$WORK/log/$kind-$tag.out" 2>&1 &
    DAEMON_PID=$!

    for _ in $(seq 1 100); do
        [ -S "$ctl_sock" ] && break
        sleep 0.02
    done
    [ -S "$ctl_sock" ] || { bad "$kind/$tag: control socket never appeared"; return 1; }
    if [ "$(cat "$pidfile" 2>/dev/null)" = "$DAEMON_PID" ]; then
        ok "$kind/$tag: pidfile holds the running pid ($DAEMON_PID)"
    else
        bad "$kind/$tag: pidfile '$(cat "$pidfile" 2>/dev/null)' != pid $DAEMON_PID"
    fi
    # This revision deliberately short-circuits all environment polling while
    # no container bridge is attached.  The real container bridge always
    # connects, so the integration test must connect one too.
    python3 - "$sock" <<'PY' >/dev/null 2>&1 &
import socket, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
s.connect(sys.argv[1])
time.sleep(120)
PY
    CLIENT_PID=$!
    sleep 0.1
    return 0
}

status_of() { ctl "$1" status; }

# check_fg <kind> <tag> <want_fg> <want_mode>
check_focus() {
    local kind=$1 tag=$2 want_fg=$3 want_mode=$4 sock line fg mode oom
    if [ "$kind" = kbd ]; then sock=$WORK/sock/kbd-ctl.sock
    else sock=$WORK/sock/tp-ctl.sock; fi

    line=$(status_of "$sock")
    fg=$(field "$line" anland_fg)
    mode=$(field "$line" focus)
    oom=$(field "$line" oom)
    if [ "$fg" = "$want_fg" ] && [ "$mode" = "$want_mode" ]; then
        ok "$kind/$tag: anland_fg=$fg focus=$mode oom=$oom"
    else
        bad "$kind/$tag: anland_fg=$fg focus=$mode oom=$oom, want fg=$want_fg mode=$want_mode"
        echo "       status: $line"
        echo "       log: $(tail -4 "$WORK/log/$kind-$tag.log" 2>/dev/null | tr '\n' '|')"
    fi
    # the status line must always carry the T15 fields too
    for f in enabled grabbed client_connected anland_fg screen_on anland_pid; do
        [ -n "$(field "$line" "$f")" ] || bad "$kind/$tag: status lost the '$f' field"
    done
    # ... and the touchpad must expose the fullscreen-only verdict
    if [ "$kind" = tp ]; then
        for f in window_mode require_fullscreen; do
            [ -n "$(field "$line" "$f")" ] || bad "$kind/$tag: status lost the '$f' field"
        done
    fi
}

# Per-kind expectation: the keyboard daemon keeps grabbing in a small window,
# the touchpad daemon is fullscreen-only.
#   want <kind> <kbd-value> <tp-value>
want() { if [ "$1" = kbd ]; then echo "$2"; else echo "$3"; fi; }

# One full scenario for one daemon flavour.
#   scenario <kind> <tag> <oom> <want_fg> <want_mode> [ENV=VAL ...]
scenario() {
    local kind=$1 tag=$2 oom=$3 want_fg=$4 want_mode=$5
    shift 5
    set_oom "$ANLAND_PID" "$oom"
    if ! start_daemon "$kind" "$tag" "$@"; then return; fi
    sleep 0.45      # a few 100 ms ticks
    check_focus "$kind" "$tag" "$want_fg" "$want_mode"
    stop_daemon
}

# ---------------------------------------------------------------- setup

say "STEP 0 — environment"
echo "  kbd daemon : $KBD_BIN"
echo "  tp daemon  : $TP_BIN"
file -b "$KBD_BIN" | cut -c1-70 | sed 's/^/  kbd: /'
file -b "$TP_BIN"  | cut -c1-70 | sed 's/^/  tp : /'
start_anland
echo "  fake anland pid = $ANLAND_PID ($(tr '\0' ' ' < "/proc/$ANLAND_PID/cmdline"))"

# Does this host let us keep the fake app at oom_score_adj 0? Only then can the
# oom=0 (fullscreen) scenarios run; the unit tests cover them unconditionally.
OOM0=false
if [ "$(cat "/proc/$ANLAND_PID/oom_score_adj" 2>/dev/null)" = "0" ]; then
    OOM0=true
fi
echo "  oom_score_adj of the fake app = $(cat "/proc/$ANLAND_PID/oom_score_adj" 2>/dev/null) (oom=0 scenarios: $OOM0)"

# A dumpsys impersonator: prints the given focus line, or hangs, or fails.
mkdir -p "$WORK/fake"
mk_dumpsys() {  # mk_dumpsys <name> <body>
    printf '%s\n' "$2" > "$WORK/fake/$1"
    chmod 0755 "$WORK/fake/$1"
    echo "$WORK/fake/$1"
}
FOCUSED=$(mk_dumpsys dumpsys-focused '#!/bin/sh
echo "WINDOW MANAGER DISPLAY CONTENTS"
echo "  mCurrentFocus=Window{1 u0 com.anland.consumer/com.anland.consumer.MainActivity}"
echo "  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.MainActivity t7}"')
OTHER=$(mk_dumpsys dumpsys-other '#!/bin/sh
echo "  mCurrentFocus=Window{9 u0 com.android.systemui/com.android.systemui.statusbar.PhoneStatusBar}"')
HANG=$(mk_dumpsys dumpsys-hang '#!/bin/sh
exec sleep 30')
GARBAGE=$(mk_dumpsys dumpsys-garbage '#!/bin/sh
echo "Permission Denial: can not dump window from pid=4242"')

for kind in kbd tp; do
    say "STEP 1 — $kind: small-window band (oom 101/102) with a forced answer"
    # kbd: focus wins (T19).  tp: fullscreen-only, so the perceptible band
    # releases without even starting a probe.
    scenario "$kind" oom101-anland 101 "$(want $kind 1 0)" freeform \
             U2604_FOCUS_FORCE=anland
    scenario "$kind" oom102-anland 102 "$(want $kind 1 0)" freeform \
             U2604_FOCUS_FORCE=anland
    scenario "$kind" oom101-other  101 0 freeform U2604_FOCUS_FORCE=other
    scenario "$kind" oom101-fail   101 0 freeform U2604_FOCUS_FORCE=fail
    scenario "$kind" oom101-timeout 101 0 freeform U2604_FOCUS_FORCE=timeout

    say "STEP 2 — $kind: real probe against a dumpsys impersonator"
    scenario "$kind" real-focused 101 "$(want $kind 1 0)" freeform \
             U2604_FOCUS_CMD="$FOCUSED"
    scenario "$kind" real-other   101 0 freeform U2604_FOCUS_CMD="$OTHER"
    scenario "$kind" real-garbage 101 0 freeform U2604_FOCUS_CMD="$GARBAGE"

    say "STEP 3 — $kind: probe cannot run at all (fail-safe)"
    scenario "$kind" real-missing 101 0 freeform \
             U2604_FOCUS_CMD="$WORK/fake/does-not-exist"

    say "STEP 4 — $kind: background / disabled / no process"
    scenario "$kind" background 900 0 background
    scenario "$kind" cached     1000 0 background
    scenario "$kind" disabled   101 0 freeform U2604_FOCUS_ENABLE=0
done

say "STEP 5 — a hung dumpsys must not block the control socket"
for kind in kbd tp; do
    # kbd probes in the 101 band; tp only ever probes at oom=0 (fullscreen-only),
    # so give it the oom it actually probes with when this host allows it.
    if [ "$kind" = tp ] && $OOM0; then set_oom "$ANLAND_PID" 0
    else set_oom "$ANLAND_PID" 101; fi
    if start_daemon "$kind" hang U2604_FOCUS_CMD="$HANG"; then
        sleep 0.45
        t0=$(date +%s%N)
        line=$(status_of "$([ "$kind" = kbd ] && echo "$WORK/sock/kbd-ctl.sock" || echo "$WORK/sock/tp-ctl.sock")")
        t1=$(date +%s%N)
        ms=$(( (t1 - t0) / 1000000 ))
        if [ "$(field "$line" anland_fg)" = "0" ]; then
            ok "$kind/hang: anland_fg=0 (released, as required)"
        else
            bad "$kind/hang: anland_fg=$(field "$line" anland_fg), want 0"
        fi
        if [ "$ms" -lt 1000 ]; then
            ok "$kind/hang: control socket answered in ${ms} ms (loop not blocked)"
        else
            bad "$kind/hang: control socket took ${ms} ms — the daemon blocked on dumpsys"
        fi
        # Probe children must never accumulate. One in flight is normal (the
        # current dumpsys is killed at its 200 ms deadline); a leak would show
        # one new child per probe, i.e. several per second.
        maxkids=0
        for _ in $(seq 1 12); do
            n=$(ps --ppid "$DAEMON_PID" -o pid= 2>/dev/null | wc -l)
            [ "$n" -gt "$maxkids" ] && maxkids=$n
            sleep 0.08
        done
        if [ "$maxkids" -le 1 ]; then
            ok "$kind/hang: probe children never accumulate (max concurrent=$maxkids)"
        else
            bad "$kind/hang: $maxkids concurrent probe children — leak"
        fi
        stop_daemon
        sleep 0.2
        n=$(ps --ppid "$DAEMON_PID" -o pid= 2>/dev/null | wc -l)
        if [ "$n" -eq 0 ]; then
            ok "$kind/hang: no probe child survives the daemon"
        else
            bad "$kind/hang: $n child(ren) survived the daemon"
        fi
    fi
done

say "STEP 6 — the anland process going away releases"
for kind in kbd tp; do
    set_oom "$ANLAND_PID" 101
    if start_daemon "$kind" vanish U2604_FOCUS_FORCE=anland; then
        sleep 0.45
        check_focus "$kind" vanish-before "$(want $kind 1 0)" freeform
        kill -TERM "$ANLAND_PID" 2>/dev/null
        wait "$ANLAND_PID" 2>/dev/null
        ANLAND_PID=""
        sleep 0.45
        line=$(status_of "$([ "$kind" = kbd ] && echo "$WORK/sock/kbd-ctl.sock" || echo "$WORK/sock/tp-ctl.sock")")
        if [ "$(field "$line" anland_fg)" = "0" ]; then
            ok "$kind/vanish: anland_fg=0 after the process exited"
        else
            bad "$kind/vanish: anland_fg=$(field "$line" anland_fg), want 0"
        fi
        stop_daemon
    fi
    start_anland
done

say "STEP 7 — ctl on/off still works with the new focus fields"
for kind in kbd tp; do
    set_oom "$ANLAND_PID" 101
    if start_daemon "$kind" ctl U2604_FOCUS_FORCE=anland; then
        sock=$([ "$kind" = kbd ] && echo "$WORK/sock/kbd-ctl.sock" || echo "$WORK/sock/tp-ctl.sock")
        sleep 0.45
        r=$(ctl "$sock" off)
        case "$r" in OK*) ok "$kind/ctl: 'off' accepted";; *) bad "$kind/ctl: 'off' -> $r";; esac
        r=$(ctl "$sock" status)
        if [ "$(field "$r" enabled)" = "0" ]; then
            ok "$kind/ctl: enabled=0 after off"
        else
            bad "$kind/ctl: enabled=$(field "$r" enabled)"
        fi
        r=$(ctl "$sock" on)
        case "$r" in OK*) ok "$kind/ctl: 'on' accepted";; *) bad "$kind/ctl: 'on' -> $r";; esac
        r=$(ctl "$sock" bogus)
        case "$r" in ERR*) ok "$kind/ctl: unknown command rejected";; *) bad "$kind/ctl: bogus -> $r";; esac
        stop_daemon
    fi
done

say "STEP 8 — --probe-focus one-shot diagnostic (what Wave 2 runs on the tablet)"
for kind in kbd tp; do
    bin=$([ "$kind" = kbd ] && echo "$KBD_BIN" || echo "$TP_BIN")
    for case in "focused:$FOCUSED:0" "other:$OTHER:1" "garbage:$GARBAGE:2" "missing:$WORK/fake/nope:2"; do
        name=${case%%:*}; rest=${case#*:}; cmd=${rest%:*}; want=${rest##*:}
        out=$(U2604_FOCUS_CMD="$cmd" "$bin" --probe-focus 2>/dev/null)
        rc=$?
        if [ "$rc" = "$want" ]; then
            ok "$kind/probe-focus $name: exit $rc"
        else
            bad "$kind/probe-focus $name: exit $rc, want $want"
        fi
        case "$out" in
        *"package: com.anland.consumer"*) : ;;
        *) bad "$kind/probe-focus $name: output lost the package line" ;;
        esac
        case "$out" in
        *"verdict:"*) : ;;
        *) bad "$kind/probe-focus $name: output lost the verdict line" ;;
        esac
        case "$out" in
        *"window_mode:"*) : ;;
        *) bad "$kind/probe-focus $name: output lost the window_mode line" ;;
        esac
        case "$out" in
        *"decision:"*) : ;;
        *) bad "$kind/probe-focus $name: output lost the decision line" ;;
        esac
        if [ "$kind" = tp ]; then
            case "$out" in
            *"require_fullscreen: 1"*) : ;;
            *) bad "$kind/probe-focus $name: require_fullscreen is not 1" ;;
            esac
        else
            case "$out" in
            *"require_fullscreen: 0"*) : ;;
            *) bad "$kind/probe-focus $name: require_fullscreen is not 0 (kbd must not change)" ;;
            esac
        fi
    done
    # it must not touch a pidfile
    rm -f "$WORK/probe.pid"
    U2604_FOCUS_CMD="$FOCUSED" "$bin" --probe-focus --pidfile "$WORK/probe.pid" >/dev/null 2>&1
    if [ -f "$WORK/probe.pid" ]; then
        bad "$kind/probe-focus wrote a pidfile"
    else
        ok "$kind/probe-focus wrote no pidfile"
    fi
done

say "STEP 9 — the shipped default command line is dumpsys, not window (Wave 2B P0)"
# Wave 2B found every probe on HyperOS dying with
#     command: /system/bin/window displays      <- /system/bin/window absent
# because the default was the bare "window displays". With no U2604_FOCUS_CMD in
# the environment (exactly how the daemon starts at boot) the resolved command
# must be the dumpsys binary with "window" / "displays" as its arguments.
for kind in kbd tp; do
    bin=$([ "$kind" = kbd ] && echo "$KBD_BIN" || echo "$TP_BIN")
    out=$(env -u U2604_FOCUS_CMD "$bin" --probe-focus 2>/dev/null)
    cmdline=$(printf '%s\n' "$out" | sed -n 's/^command: //p')
    case "$cmdline" in
    */dumpsys\ window\ displays)
        ok "$kind/default: command is '$cmdline'" ;;
    *)
        bad "$kind/default: command is '$cmdline', want '*/dumpsys window displays'" ;;
    esac
    # A binary *named* window must be impossible, not merely unlikely.
    exe=${cmdline%% *}
    case "${exe##*/}" in
    window) bad "$kind/default: argv[0] is a binary named window ('$exe')" ;;
    *) : ;;
    esac
    # The probe must still be honest about failing on a PC with no dumpsys:
    # it may not claim "focused", and it must exit 2 (unknown -> release).
    ( env -u U2604_FOCUS_CMD "$bin" --probe-focus >/dev/null 2>&1 )
    rc=$?
    if [ "$rc" = 0 ]; then
        bad "$kind/default: claimed focus on a host with no dumpsys (rc=0)"
    else
        ok "$kind/default: never claims focus without a real dumpsys (rc=$rc)"
    fi
done

say "STEP 10 — touchpad at oom=0: fullscreen-only (T19-FS)"
# A dumpsys impersonator that carries the `* Task{` block the touchpad needs.
FULL=$(mk_dumpsys dumpsys-full '#!/bin/sh
echo "WINDOW MANAGER DISPLAY CONTENTS"
echo "  mCurrentFocus=Window{1 u0 com.anland.consumer/com.anland.consumer.MainActivity}"
echo "  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.MainActivity t7}"
echo "      * Task{aa #7 type=standard I=com.anland.consumer/.MainActivity U=0 visible=true visibleRequested=true mode=fullscreen translucent=false sz=1}"')
FREEFORM=$(mk_dumpsys dumpsys-freeform '#!/bin/sh
echo "WINDOW MANAGER DISPLAY CONTENTS"
echo "  mCurrentFocus=Window{1 u0 com.anland.consumer/com.anland.consumer.MainActivity}"
echo "  mFocusedApp=ActivityRecord{2 u0 com.anland.consumer/.MainActivity t7}"
echo "      * Task{aa #7 type=standard I=com.anland.consumer/.MainActivity U=0 visible=true visibleRequested=true mode=freeform translucent=false sz=1}"')

if $OOM0; then
    set_oom "$ANLAND_PID" 0
    if start_daemon tp oom0-fullscreen U2604_FOCUS_CMD="$FULL"; then
        sleep 0.5
        line=$(status_of "$WORK/sock/tp-ctl.sock")
        if [ "$(field "$line" anland_fg)" = "1" ]; then
            ok "tp/oom0-fullscreen: anland_fg=1"
        else
            bad "tp/oom0-fullscreen: anland_fg=$(field "$line" anland_fg), want 1 ($line)"
        fi
        if [ "$(field "$line" window_mode)" = "fullscreen" ]; then
            ok "tp/oom0-fullscreen: window_mode=fullscreen"
        else
            bad "tp/oom0-fullscreen: window_mode=$(field "$line" window_mode)"
        fi
        if [ "$(field "$line" focus)" = "fullscreen" ]; then
            ok "tp/oom0-fullscreen: focus=fullscreen"
        else
            bad "tp/oom0-fullscreen: focus=$(field "$line" focus)"
        fi
        if [ "$(field "$line" require_fullscreen)" = "1" ]; then
            ok "tp/oom0-fullscreen: require_fullscreen=1"
        else
            bad "tp/oom0-fullscreen: require_fullscreen=$(field "$line" require_fullscreen)"
        fi
        stop_daemon
    fi
    scenario tp oom0-freeform 0 0 freeform U2604_FOCUS_CMD="$FREEFORM"
    scenario tp oom0-no-task  0 0 freeform U2604_FOCUS_CMD="$FOCUSED"
    scenario tp oom0-garbage  0 0 freeform U2604_FOCUS_CMD="$GARBAGE"
    # The keyboard daemon must be untouched: the oom=0 fast path grabs and
    # never forks dumpsys, so even a hanging probe cannot change the answer.
    set_oom "$ANLAND_PID" 0
    scenario kbd oom0-fastpath 0 1 fullscreen U2604_FOCUS_CMD="$HANG"
else
    echo "  skipped: this host keeps the fake app at oom_score_adj $(cat "/proc/$ANLAND_PID/oom_score_adj" 2>/dev/null),"
    echo "            and only the unit tests can force a lower value (see PART B/D2)."
fi

say "RESULT"
echo "  passed: $PASS   failed: $FAIL"
if [ "$FAIL" -eq 0 ]; then
    echo "DAEMON ITEST: PASS"
else
    echo "DAEMON ITEST: FAIL"
fi
exit $(( FAIL > 0 ? 1 : 0 ))

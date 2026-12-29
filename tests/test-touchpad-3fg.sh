#!/bin/bash
# Offline regression suite for the 3-finger touchpad optimization (Wave B-PC).
# Pure PC-side synthetic simulation + source/binaries checks: no adb, no device.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
HOST="$ROOT/host/ksu-module/u2604_mali_host/persist"
CONT="$ROOT/container/input-bridges"
EXT="$ROOT/container/gnome-extensions/snappy-swipe@u2604"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/u2604-tp-test.XXXXXX") || exit 1
PASS=0
FAIL=0
DAEMON_PID=""
ANLAND_PID=""
CLIENT_PID=""

ok()  { PASS=$((PASS + 1)); echo "  ok   $*"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $*"; }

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

rm -rf "$WORK"
mkdir -p "$WORK"
cd "$ROOT" || exit 1

echo "===== 1. source / header consistency & policy checks ====="
for f in u2604_tp_proto.h u2604_tp_raw.h u2604_tp_3fg.h u2604_tp_mt.h u2604_tp_xlate.h; do
    if cmp -s "$HOST/$f" "$CONT/$f"; then
        ok "header copies in sync (host/container): $f"
    else
        bad "header copies out of sync: $f"
    fi
done

if grep -q 'u2604_focus_default_fullscreen(&g_focus, 1)' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'require_fullscreen' "$HOST/u2604-touchpad-grabd.c"; then
    ok "T19-FS: touchpad grabd still defaults require_fullscreen=1"
else
    bad "T19-FS: require_fullscreen default missing"
fi
if grep -q 'if (!g_tp_busy)' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'tp_touch_active_ioctl' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'EVIOCGKEY' "$HOST/u2604-touchpad-grabd.c"; then
    ok "grabd: EVIOCGKEY touch gate defers focus/proc work mid-gesture"
else
    bad "grabd: EVIOCGKEY touch gate missing"
fi
if grep -q 'compute_poll_timeout' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'n_ctl > 0 ? NO_CLIENT_CTL_TICK_MS : -1' "$HOST/u2604-touchpad-grabd.c"; then
    ok "T34: zero-idle poll(-1) path preserved"
else
    bad "T34: zero-idle poll(-1) path missing"
fi
if grep -q 'EVIOCGMTSLOTS' "$CONT/u2604-touchpad-bridge.c" "$CONT/u2604_tp_mt.h" &&
   grep -q 'u2604_tp_3fg_feed' "$CONT/u2604-touchpad-bridge.c"; then
    ok "bridge: raw MT sampler + 3-finger recognizer wired in"
else
    bad "bridge: raw MT path missing"
fi
if grep -q 'open(g_dev_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC)' "$CONT/u2604-touchpad-bridge.c" &&
   ! grep -q 'g_mt_fd = dup' "$CONT/u2604-touchpad-bridge.c" &&
   grep -q 'u2604_tp_xlate.h' "$CONT/u2604-touchpad-bridge.c"; then
    ok "bridge: raw sampler uses a private evdev fd (never dup of libinput fd) + xlate helpers"
else
    bad "bridge: raw sampler private-fd architecture missing"
fi
if grep -q 'tp_touch_active_ioctl(g_key_fd)' "$HOST/u2604-touchpad-grabd.c" &&
   ! grep -q 'tp_touch_active_ioctl(g_ev_fd)' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'int fd, probe, busy, decision, drained;' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'tp_grab_state_ioctl(probe)' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'g_key_fd = probe;' "$HOST/u2604-touchpad-grabd.c"; then
    ok "grabd: EVIOCGKEY touch gate + grab neutral probe run on private fd (never shared grabbed fd)"
else
    bad "grabd: EVIOCGKEY / grab neutral probe not on a private fd"
fi
if grep -q 'u2604_tp_busy_wait_decision(busy, now - g_grab_wait_ms' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'GRAB_IDLE_TIMEOUT_MS 300' "$HOST/u2604-touchpad-grabd.c" &&
   grep -q 'tp_drain_evdev_fd(fd)' "$HOST/u2604-touchpad-grabd.c"; then
    ok "grabd: bounded neutral-state gate + pre-handoff evdev drain present"
else
    bad "grabd: neutral-state gate / pre-handoff drain missing"
fi
if python3 - "$HOST/u2604-touchpad-grabd.c" <<'PY'
import sys
s = open(sys.argv[1]).read()
i = s.index('static void try_grab(void)')
body = s[i:s.index('\n}\n', i)]
# the neutral-state probe and its wait decision must run before EVIOCGRAB
pos_gate = body.index('tp_grab_state_ioctl(probe)')
pos_dec = body.index('u2604_tp_busy_wait_decision')
pos_grab = body.index('EVIOCGRAB, 1')
pos_drain = body.index('tp_drain_evdev_fd(fd)')
pos_send = body.index('send_msg_with_fd(g_client_fd, &m, fd)')
sys.exit(0 if pos_gate < pos_dec < pos_grab < pos_drain < pos_send else 1)
PY
then
    ok "grabd: try_grab order = neutral probe -> bounded wait -> EVIOCGRAB -> drain -> SCM_RIGHTS"
else
    bad "grabd: try_grab order wrong (gate/drain must wrap EVIOCGRAB/handoff)"
fi
if grep -q 'restore_abs_resolution(g_ev_fd, g_saved_res)' "$CONT/u2604-touchpad-bridge.c" &&
   python3 - "$CONT/u2604-touchpad-bridge.c" <<'PY'
import sys
s = open(sys.argv[1]).read()
i = s.index('static void teardown_libinput(')
body = s[i:s.index('\n}\n', i)]
sys.exit(0 if (body.index('restore_abs_resolution(g_ev_fd') <
               body.index('libinput_path_remove_device(g_li_dev)')) else 1)
PY
then
    ok "bridge: absinfo restore runs BEFORE libinput_path_remove_device (no 54/60 leak across stop->start)"
else
    bad "bridge: absinfo restore still ordered after fd close (kernel resolution leaks)"
fi
if grep -q 'attach_gate_wait_neutral_and_drain(ATTACH_IDLE_TIMEOUT_MS)' "$CONT/u2604-touchpad-bridge.c" &&
   grep -q 'drain_evdev_fd(g_ev_fd)' "$CONT/u2604-touchpad-bridge.c" &&
   grep -q '#define ATTACH_IDLE_TIMEOUT_MS 300' "$CONT/u2604-touchpad-bridge.c" &&
   ! grep -q 'u2604_tp_mt_busy_ioctl(g_ev_fd' "$CONT/u2604-touchpad-bridge.c" &&
   ! grep -q 'EVIOCGKEY.*g_ev_fd' "$CONT/u2604-touchpad-bridge.c" &&
   python3 - "$CONT/u2604-touchpad-bridge.c" <<'PY'
import sys
s = open(sys.argv[1]).read()
i = s.index('static void handle_grab(')
body = s[i:s.index('\n}\n', i)]
sys.exit(0 if (body.index('attach_gate_wait_neutral_and_drain') <
               body.index('libinput_path_create_context') <
               body.index('libinput_path_add_device')) else 1)
PY
then
    ok "bridge: bounded neutral-state attach gate + drain before libinput add_device (private fd only)"
else
    bad "bridge: attach neutral gate / drain missing or uses shared fd"
fi
if grep -q 'clean_stale_sockets' "$HOST/u2604-host-gate.sh" &&
   sh -n "$HOST/u2604-host-gate.sh" 2>/dev/null &&
   python3 - "$HOST/u2604-host-gate.sh" <<'PY'
import sys
s = open(sys.argv[1]).read()
def fn_body(name):
    i = s.index(f'{name}() {{')
    return s[i:s.index('\n}\n', i)]
stop_body = fn_body('stop_all')
start_body = fn_body('start_all')
stop_desktop = fn_body('stop_desktop_daemons')
start_desktop = fn_body('start_desktop_daemons')
stop_ok = ('clean_stale_sockets' in stop_body or
           ('stop_desktop_daemons' in stop_body and
            'clean_stale_sockets' in stop_desktop))
start_ok = ('clean_stale_sockets' in start_body or
            ('start_desktop_daemons' in start_body and
             'clean_stale_sockets' in start_desktop))
sys.exit(0 if stop_ok and start_ok else 1)
PY
then
    ok "gate: stale daemon sockets cleaned on stop and before start (deterministic stop->start)"
else
    bad "gate: stale socket cleanup missing or syntax error"
fi
if grep -q 'GLib\.timeout_add_seconds(GLib\.PRIORITY_DEFAULT, 30,' \
        "$EXT/extension.js" &&
   ! grep -q 'GLib\.timeout_add_seconds(GLib\.PRIORITY_DEFAULT, 1,' \
        "$EXT/extension.js"; then
    ok "T35: extension ships 30s state timer directly"
else
    bad "T35: extension state timer is not 30s"
fi
if grep -q '<default>300</default>' "$EXT/org.gnome.shell.extensions.snappy-swipe-u2604.gschema.xml" &&
   grep -q 'settle-ms' "$EXT/extension.js"; then
    ok "animation: schema settle-ms default is 300ms (x86 GNOME desktop pace)"
else
    bad "animation: settle-ms default is not 300ms"
fi
if grep -q 'touchpad_speed' "$EXT/extension.js" &&
   grep -q 'velocity_multiplier' "$EXT/extension.js" &&
   grep -q 'cancel_threshold' "$EXT/extension.js" &&
   grep -q 'flick_threshold' "$EXT/extension.js"; then
    ok "extension: touchpadSpeed/velocity/cancel/flick controls present"
else
    bad "extension: tuning controls missing"
fi

echo
echo "===== 2. extension JS syntax + schema ====="
if command -v node >/dev/null 2>&1; then
    if node --check "$EXT/extension.js"; then
        ok "extension.js parses (node --check)"
    else
        bad "extension.js syntax error"
    fi
else
    bad "node not available for JS syntax check"
fi
if command -v glib-compile-schemas >/dev/null 2>&1; then
    if glib-compile-schemas --strict --dry-run "$EXT" 2>"$WORK/schema.err"; then
        ok "GSettings schema compiles (--strict --dry-run)"
    else
        bad "GSettings schema invalid: $(cat "$WORK/schema.err")"
    fi
else
    echo "  skip glib-compile-schemas not installed"
fi

echo
echo "===== 3. extension pure-math tests (Node, extracted from extension.js) ====="
if command -v node >/dev/null 2>&1; then
    if node - "$ROOT" <<'NODE'
const fs = require('fs');
const vm = require('vm');
const path = require('path');
const root = process.argv[2];
const src = fs.readFileSync(path.join(root, 'container/gnome-extensions/snappy-swipe@u2604/extension.js'), 'utf8');
const a = src.indexOf('// >>> TP-PURE-MATH-BEGIN');
const b = src.indexOf('// <<< TP-PURE-MATH-END');
if (a < 0 || b < 0) {
    console.error('pure math markers missing');
    process.exit(1);
}
const body = src.slice(a, b);
const test = fs.readFileSync(path.join(root, 'tests/tp_ext_math_body.js'), 'utf8');
new vm.Script(body + '\n' + test, {filename: 'ext-math-test.js'}).runInThisContext();
NODE
    then
        ok "extension pure-math simulation (1:1 slow drag / 120ms flick / reversal / lift-off)"
    else
        bad "extension pure-math simulation failed"
    fi
fi

echo
echo "===== 4. C synthetic gesture simulation (raw parser + MT sampler + 3fg engine) ====="
if gcc -O2 -Wall -Wextra -Werror -I"$HOST" -I"$CONT" -o "$WORK/tp_3fg_sim" \
       "$ROOT/tests/tp_3fg_sim.c" -lm 2>"$WORK/sim.build.log"; then
    ok "tests/tp_3fg_sim.c builds -O2 -Wall -Wextra -Werror (0 warnings)"
    if "$WORK/tp_3fg_sim" >"$WORK/sim.out" 2>&1; then
        tail -n 1 "$WORK/sim.out"
        ok "synthetic gesture simulation passed (staggered landing / fast flick / slow 1:1 / reversal / lift-off)"
    else
        cat "$WORK/sim.out"
        bad "synthetic gesture simulation failed"
    fi
else
    cat "$WORK/sim.build.log"
    bad "tests/tp_3fg_sim.c failed to build"
fi

echo
echo "===== 4b. synthetic evdev protocol tests (1fg/2fg/3fg/transitions) ====="
if gcc -O2 -Wall -Wextra -Werror -I"$HOST" -I"$CONT" -o "$WORK/tp_events_test" \
       "$ROOT/tests/tp_events_test.c" -lm 2>"$WORK/events.build.log"; then
    ok "tests/tp_events_test.c builds -O2 -Wall -Wextra -Werror (0 warnings)"
    if "$WORK/tp_events_test" >"$WORK/events.out" 2>&1; then
        tail -n 1 "$WORK/events.out"
        ok "1fg motion/click/tap/tap-drag, 2fg scroll/right-click, 3fg swipe/flick, transitions pass"
    else
        cat "$WORK/events.out"
        bad "synthetic evdev protocol test failed"
    fi
else
    cat "$WORK/events.build.log"
    bad "tests/tp_events_test.c failed to build"
fi

echo
echo "===== 5. T19-FS & T34 daemon unit regression (patched grabd source) ====="
if gcc -O2 -Wall -Wextra -Werror -I"$HOST" -I"$CONT" -o "$WORK/daemon_reg" \
       "$ROOT/tests/daemon_regression.c" 2>"$WORK/daemon.build.log"; then
    ok "daemon_regression.c builds -O2 -Wall -Wextra -Werror (0 warnings)"
    if "$WORK/daemon_reg" >"$WORK/daemon.out" 2>&1; then
        tail -n 1 "$WORK/daemon.out"
        ok "T34 20-check idle unit + T19-FS default/small-window fail-safe passed"
    else
        cat "$WORK/daemon.out"
        bad "daemon regression unit failed"
    fi
else
    cat "$WORK/daemon.build.log"
    bad "daemon_regression.c failed to build"
fi

echo
echo "===== 5b. stop->start phantom-finger unit tests (neutral gate + drain) ====="
if gcc -O2 -Wall -Wextra -Werror -I"$HOST" -I"$CONT" -o "$WORK/tp_stopstart_test" \
       "$ROOT/tests/tp_stopstart_test.c" 2>"$WORK/stopstart.build.log"; then
    ok "tests/tp_stopstart_test.c builds -O2 -Wall -Wextra -Werror (0 warnings)"
    if "$WORK/tp_stopstart_test" >"$WORK/stopstart.out" 2>&1; then
        tail -n 1 "$WORK/stopstart.out"
        ok "neutral-state predicates, bounded wait, pre-handoff drain, stop->start sequences pass"
    else
        cat "$WORK/stopstart.out"
        bad "stop->start phantom-finger unit test failed"
    fi
else
    cat "$WORK/stopstart.build.log"
    bad "tests/tp_stopstart_test.c failed to build"
fi

echo
echo "===== 6. Runtime daemon T19-FS small-window release + no-client idle ====="
if gcc -O2 -Wall -Wextra -Werror -I"$HOST" -I"$CONT" -o "$WORK/grabd" \
       "$HOST/u2604-touchpad-grabd.c" 2>"$WORK/grabd.build.log"; then
    ok "patched host/u2604-touchpad-grabd.c builds x86_64 (0 warnings)"
    echo 100 > "$WORK/backlight"
    ( exec -a com.anland.consumer sleep 60 ) &
    ANLAND_PID=$!
    for _ in $(seq 1 100); do
        [ -r "/proc/$ANLAND_PID/cmdline" ] && break
        sleep 0.02
    done
    if echo 101 > "/proc/$ANLAND_PID/oom_score_adj" 2>/dev/null; then
        U2604_BACKLIGHT_PATH="$WORK/backlight" \
        U2604_ALLOW_NONROOT_TEST=1 \
            "$WORK/grabd" --socket "$WORK/tp.sock" --ctl "$WORK/tp-ctl.sock" \
            --log "$WORK/grabd.log" --pidfile "$WORK/grabd.pid" \
            >/dev/null 2>&1 &
        DAEMON_PID=$!
        for _ in $(seq 1 100); do
            [ -S "$WORK/tp-ctl.sock" ] && break
            sleep 0.02
        done
        if [ -S "$WORK/tp-ctl.sock" ]; then
            st=$(python3 - "$WORK/tp-ctl.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
s.connect(sys.argv[1]); s.sendall(b'status\n')
print(s.recv(4096).decode(errors='replace').strip())
PY
)
            if echo "$st" | grep -q 'client_connected=0' &&
               echo "$st" | grep -q 'require_fullscreen=1' &&
               echo "$st" | grep -q 'probes=0'; then
                ok "no-client status: require_fullscreen=1, zero probes (T19-FS + T34 idle)"
            else
                bad "no-client status unexpected: $st"
            fi
            if grep -q 'focus: require_fullscreen=1' "$WORK/grabd.log"; then
                ok "daemon startup log confirms T19-FS require_fullscreen=1"
            else
                bad "daemon startup log missing require_fullscreen=1"
            fi
            # Fake bridge client connects (SEQPACKET) -> daemon scans anland,
            # sees oom=101 small window, must stay ungrabbed and fork no probe.
            python3 - "$WORK/tp.sock" <<'PY' &
import socket, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
s.connect(sys.argv[1])
time.sleep(4)
s.close()
PY
            CLIENT_PID=$!
            sleep 0.6
            st2=$(python3 - "$WORK/tp-ctl.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
s.connect(sys.argv[1]); s.sendall(b'status\n')
print(s.recv(4096).decode(errors='replace').strip())
PY
)
            if echo "$st2" | grep -q 'client_connected=1' &&
               echo "$st2" | grep -q 'anland_fg=0' &&
               echo "$st2" | grep -q 'focus=freeform' &&
               echo "$st2" | grep -q 'oom=101' &&
               echo "$st2" | grep -q 'probes=0' &&
               echo "$st2" | grep -q 'grabbed=0' &&
               echo "$st2" | grep -q 'require_fullscreen=1'; then
                ok "small-window oom=101 releases with no dumpsys probe (T19-FS)"
            else
                bad "small-window runtime status unexpected: $st2"
            fi
        else
            bad "daemon control socket did not appear"
        fi
    else
        echo "  skip cannot write oom_score_adj=101 on this host (T19-FS runtime covered by unit test)"
    fi
else
    cat "$WORK/grabd.build.log"
    bad "patched grabd x86 build failed"
fi

echo
echo "===== 7. optional aarch64 static cross-build (no binaries stored in repo) ====="
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
    if aarch64-linux-gnu-gcc -static -O2 -Wall -Wextra -Werror \
           -I"$HOST" -I"$CONT" -o "$WORK/u2604-touchpad-grabd-a64" \
           "$HOST/u2604-touchpad-grabd.c" 2>"$WORK/a64.build.log"; then
        ok "aarch64 static touchpad-grabd builds -O2 -Wall -Wextra -Werror (0 warnings)"
    else
        cat "$WORK/a64.build.log"
        bad "aarch64 static touchpad-grabd build failed"
    fi
else
    echo "  skip aarch64-linux-gnu-gcc not installed"
fi

echo
echo "===== 8. host gate integration test (gate-verify.sh) ====="
GATE_TEST="$ROOT/host/ksu-module/u2604_mali_host/tests/gate-verify.sh"
if [ -x "$GATE_TEST" ] && sh "$GATE_TEST" >"$WORK/gate.out" 2>&1; then
    tail -n 3 "$WORK/gate.out" | head -1
    ok "tests/gate-verify.sh passed (exact-pid debounce/start/stop + stale socket cleanup)"
else
    tail -n 20 "$WORK/gate.out" 2>/dev/null
    bad "tests/gate-verify.sh failed"
fi

echo
echo "===== test-touchpad-3fg summary: pass=$PASS fail=$FAIL ====="
[ "$FAIL" -eq 0 ]

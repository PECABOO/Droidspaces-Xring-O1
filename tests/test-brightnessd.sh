#!/bin/sh
# Dedicated ASan/UBSan regression test for u2604-brightnessd:
#   * vol_query() truncated "[0." stack OOB fix;
#   * run_capture() out=NULL/full-buffer drain (no SIGPIPE kill);
#   * DELTA/VOLDELTA input clamp (no signed overflow UB);
#   * SO_PEERCRED uid policy (0/1000 allowed, 10000 rejected, test override);
#   * real daemon end-to-end socket PING + stalled-read timeout.
set -u

ROOT=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd) || exit 1
SRC="$ROOT/host/ksu-module/u2604_mali_host/persist/u2604-brightnessd.c"
UNIT="$ROOT/tests/brightnessd-unit.c"
CC=${CC:-gcc}
WORK=$(mktemp -d "${TMPDIR:-/tmp}/u2604-brightnessd-test.XXXXXX") || exit 1
PASS=0
FAIL=0
DPID=""

cleanup() {
    if [ -n "$DPID" ] && [ -d "/proc/$DPID" ]; then
        kill -TERM "$DPID" 2>/dev/null
        wait "$DPID" 2>/dev/null
    fi
    rm -rf "$WORK"
}
trap cleanup EXIT INT TERM

ok()  { PASS=$((PASS + 1)); printf '  ok   %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf '  FAIL %s\n' "$1"; }

echo "== u2604-brightnessd ASan/security test =="

if "$CC" -O2 -Wall -Wextra -Werror -fsanitize=address,undefined \
       -fno-omit-frame-pointer -g -I"$(dirname "$SRC")" \
       -o "$WORK/brightnessd-unit" "$UNIT" -lm 2>"$WORK/unit.build.log"; then
    ok "unit harness builds -O2 -Wall -Wextra -Werror with ASan+UBSan"
else
    cat "$WORK/unit.build.log"
    bad "unit harness build failed"
fi
if [ -x "$WORK/brightnessd-unit" ]; then
    if ASAN_OPTIONS=detect_leaks=1 "$WORK/brightnessd-unit" >"$WORK/unit.out" 2>&1; then
        tail -n 1 "$WORK/unit.out"
        ok "ASan/UBSan unit checks pass"
    else
        cat "$WORK/unit.out"
        bad "ASan/UBSan unit checks failed"
    fi
fi

if "$CC" -O2 -Wall -Wextra -Werror -o "$WORK/brightnessd" "$SRC" -lm \
       2>"$WORK/bin.build.log"; then
    ok "daemon builds -O2 -Wall -Wextra -Werror"
else
    cat "$WORK/bin.build.log"
    bad "daemon build failed"
fi

if [ -x "$WORK/brightnessd" ]; then
    "$WORK/brightnessd" --socket "$WORK/brightness.sock" \
        --log "$WORK/brightnessd.log" --pidfile "$WORK/brightness.pid" \
        </dev/null >/dev/null 2>&1 &
    DPID=$!
    _i=0
    while [ "$_i" -lt 200 ]; do
        [ -S "$WORK/brightness.sock" ] && break
        sleep 0.01
        _i=$((_i + 1))
    done
    if [ -S "$WORK/brightness.sock" ]; then
        _rep=$(python3 - "$WORK/brightness.sock" <<'PY'
import socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
s.connect(sys.argv[1])
s.sendall(b"PING\n")
sys.stdout.write(s.recv(128).decode(errors="replace"))
s.close()
PY
)
        [ "$_rep" = "OK PONG" ] && ok "real daemon accepts uid 1000 peer and answers PING" \
            || bad "unexpected PING reply: '$_rep'"
        _rep=$(python3 - "$WORK/brightness.sock" <<'PY'
import socket, sys, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(3.0)
s.connect(sys.argv[1])
s.sendall(b"P")
time.sleep(0.1)
t0 = time.monotonic()
try:
    data = s.recv(128)
except socket.timeout:
    data = b"TIMEOUT"
elapsed = time.monotonic() - t0
sys.stdout.write("%s %.2f" % (data.decode(errors="replace").strip(), elapsed))
s.close()
PY
)
        case "$_rep" in
            "ERR unknown command"*) ok "stalled partial line released by 1s poll timeout" ;;
            *) bad "stalled peer reply/timeout unexpected: '$_rep'" ;;
        esac
    else
        bad "daemon socket never appeared"
    fi
    kill -TERM "$DPID" 2>/dev/null
    wait "$DPID" 2>/dev/null
    DPID=""
fi

printf "brightnessd: pass=%d fail=%d\n" "$PASS" "$FAIL"
[ "$FAIL" -eq 0 ]

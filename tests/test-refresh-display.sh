#!/bin/bash
# Offline test for refresh-display.sh (stubs am/pidof/cmd; fake /proc + DS tree).
# shellcheck disable=SC2016,SC2015
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SCRIPT=$HERE/../host/ksu-module/u2604_mali_host/persist/refresh-display.sh
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/bin" "$T/ds/Pids" "$T/tmp" "$T/proc/net" "$T/proc/100/fd"
A=$T/broker.sock
echo "$A" > "$T/ds/Pids/c1.asock"
python3 -c "import socket;s=socket.socket(socket.AF_UNIX);s.bind('$A')" || exit 1
printf '#!/bin/sh\necho "am $*" >> "$LOG"\n' > "$T/bin/am"
printf '#!/bin/sh\nexit 0\n' > "$T/bin/cmd"
printf '#!/bin/sh\n[ -n "${FAKE_PID:-}" ] && { echo "$FAKE_PID"; exit 0; }; exit 1\n' > "$T/bin/pidof"
chmod +x "$T/bin"/*
fail=0
ok() { echo "ok   - $1"; }
bad() { echo "FAIL - $1"; fail=1; }
run() { LOG=$T/log PATH=$T/bin:$PATH DS=$T/ds TMPDIR_ALIAS=$T/tmp PROC=$T/proc WAIT_SECS=1 sh "$SCRIPT" "$@" >"$T/out" 2>&1; }
unixtab() { { echo "Num RefCount Protocol Flags Type St Inode Path"; printf '%s\n' "$@"; } > "$T/proc/net/unix"; }
setfd() { rm -f "$T/proc/100/fd"/*; [ -n "$1" ] && ln -s "socket:[$1]" "$T/proc/100/fd/3"; return 0; }
B="0: 00000002 00000000 00010000 0001 03 111 $A"
P3="0: 00000002 00000000 00010000 0001 03 333 $A"
C="0: 00000003 00000000 00000000 0001 03 222"

ln -s /old "$T/tmp/c1-display.sock"; : > "$T/log"; unixtab "$B"; setfd ""
FAKE_PID="" run c1
if [ "$(readlink "$T/tmp/c1-display.sock")" = "$A" ] && ! ls "$T"/tmp/*.tmp.* >/dev/null 2>&1; then ok atomic-symlink; else bad atomic-symlink; fi
if grep -q 'mv -f "\$_tmp"' "$SCRIPT" && ! grep -q '^ln -sfn "\$ASOCK" "\$ALIAS"' "$SCRIPT"; then ok no-inplace-ln; else bad no-inplace-ln; fi
rm "$T/tmp/c1-display.sock"; : > "$T/tmp/c1-display.sock"; FAKE_PID="" run c1; rc=$?
[ $rc -ne 0 ] && ok refuse-regular-file || bad refuse-regular-file
rm "$T/tmp/c1-display.sock"
: > "$T/log"; unixtab "$B" "$C" "$P3"; setfd 222; FAKE_PID=100 run c1; rc=$?
[ $rc -eq 0 ] && [ ! -s "$T/log" ] && ok attached-no-relaunch || bad attached-no-relaunch
: > "$T/log"; unixtab "$B"; setfd 222; FAKE_PID=100 run c1
grep -q 'force-stop' "$T/log" && grep -q 'am start' "$T/log" && ok wedged-autoforce || bad wedged-autoforce
: > "$T/log"; unixtab "$B" "$P3"; setfd 999; FAKE_PID=100 run c1
grep -q 'force-stop' "$T/log" && ok third-party-peer-not-fooled || bad third-party-peer-not-fooled
: > "$T/log"; unixtab "$B"; setfd ""; FAKE_PID="" run c1
if ! grep -q force-stop "$T/log" && grep -q 'am start' "$T/log"; then ok dead-consumer-plain-start; else bad dead-consumer-plain-start; fi
: > "$T/log"; FAKE_PID="" run --force-stop c1
grep -q force-stop "$T/log" && ok force-flag || bad force-flag
: > "$T/log"; unixtab "$B" "$C" "$P3"; setfd 222; FAKE_PID=100 run c1 --force-stop
grep -q force-stop "$T/log" && ok force-when-attached || bad force-when-attached
FAKE_PID="" run --bogus; [ $? -eq 2 ] && ok bad-flag-rejected || bad bad-flag-rejected
exit $fail

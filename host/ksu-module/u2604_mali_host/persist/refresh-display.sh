#!/system/bin/sh
# Refresh the Anland display socket alias for a Droidspaces container and make
# sure an Anland consumer is attached to the per-container broker.
#
# Droidspaces creates a fresh random broker socket on every container start:
#   /data/local/Droidspaces/Net/anland-<hash>.sock   (recorded in Pids/<ctr>.asock)
# The stable alias /data/local/tmp/<ctr>-display.sock must be repointed after
# every stop/start, and the Android-side consumer (com.anland.consumer) must be
# re-attached or mutter-anland blocks in startup waiting for SCREEN_INFO
# (systemd then kills gnome-shell after its 90 s Type=notify timeout).
#
# Usage: refresh-display.sh [container]   (default ubuntu2604)
set -u
CTR=${1:-ubuntu2604}
DS=/data/local/Droidspaces
ALIAS=/data/local/tmp/$CTR-display.sock

ASOCK=$(cat "$DS/Pids/$CTR.asock" 2>/dev/null)
if [ -z "${ASOCK:-}" ] || [ ! -S "$ASOCK" ]; then
    echo "FAIL: no live asock for $CTR (${ASOCK:-unset})" >&2
    exit 1
fi

ln -sfn "$ASOCK" "$ALIAS"
echo "alias: $ALIAS -> $(readlink "$ALIAS")"

# Keep the presenter out of Doze so it is not frozen 3 s after screen-off.
cmd deviceidle whitelist +com.anland.consumer >/dev/null 2>&1

# Is the *current* consumer already attached to the *current* broker socket?
#
# BUG FIXED (2026-12-06): the previous implementation asked only "is ANY peer
# connected to $ASOCK". The container's own mutter-anland ("producer") always
# holds such a connection, so it answered yes even when com.anland.consumer was
# dead -- the script printed "already attached" and exited without relaunching
# it. That left the desktop with no Android presenter, so u2604-touchpad-grabd
# (which requires anland_fg==1, i.e. a live consumer with oom_score_adj==0)
# never grabbed the touchpad and HyperOS kept intercepting 3-finger gestures.
#
# The broker (droidspaces) accepts exactly one connection per client, and every
# accepted connection shows up as one ESTABLISHED (st=03) /proc/net/unix entry
# carrying the broker path. mutter-anland alone accounts for exactly one, so the
# consumer is attached iff a consumer process exists AND the broker has at least
# two established peers.
#
# (Matching the consumer's own fd inode does NOT work: the client end of an
# AF_UNIX connection is unnamed in /proc/net/unix, so it never carries $ASOCK.)
attached() {
    _cpids=$(pidof com.anland.consumer 2>/dev/null)
    [ -n "$_cpids" ] || return 1

    _n=$(awk -v p="$ASOCK" '$8==p && $6=="03" {n++} END{print n+0}' /proc/net/unix)
    [ "$_n" -ge 2 ] || return 1

    return 0
}

if attached; then
    echo "consumer: already attached (pid $(pidof com.anland.consumer 2>/dev/null), peers=2+)"
    exit 0
fi

# The consumer may still be alive but bound to a previous (now dead) socket, so
# a plain `pidof` check is not enough: restart the activity on the new socket.
am start -n com.anland.consumer/com.anland.consumer.SecondaryActivity \
    --es socket_path "$ASOCK" --es window_name "$CTR" \
    -f 0x18000000 >/dev/null 2>&1
echo "consumer: activity (re)launched"

# Wait for the consumer to complete its handshake (HELLO + SCREEN_INFO).
i=0
while [ $i -lt 20 ]; do
    if attached; then
        echo "broker: consumer attached (ESTABLISHED) after ${i}s"
        exit 0
    fi
    i=$((i + 1))
    sleep 1
done
echo "broker: WARNING no established peer after 20s" >&2
exit 1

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
# Usage: refresh-display.sh [--force-stop] [container]   (default ubuntu2604)
#   --force-stop  always `am force-stop com.anland.consumer` before relaunching.
#                 This is also done automatically when a consumer process is
#                 alive but not attached (wedged on a stale/dead socket).
# Test overrides (env): DS, TMPDIR_ALIAS, PROC, WAIT_SECS.
set -u
FORCE=0
CTR=
for _a in "$@"; do
    case "$_a" in
        --force-stop) FORCE=1 ;;
        -*) echo "usage: refresh-display.sh [--force-stop] [container]" >&2; exit 2 ;;
        *) [ -n "$CTR" ] || CTR=$_a ;;
    esac
done
CTR=${CTR:-ubuntu2604}
DS=${DS:-/data/local/Droidspaces}
ALIAS=${TMPDIR_ALIAS:-/data/local/tmp}/$CTR-display.sock
PROC=${PROC:-/proc}
WAIT_SECS=${WAIT_SECS:-20}

ASOCK=$(cat "$DS/Pids/$CTR.asock" 2>/dev/null)
if [ -z "${ASOCK:-}" ] || [ ! -S "$ASOCK" ]; then
    echo "FAIL: no live asock for $CTR (${ASOCK:-unset})" >&2
    exit 1
fi

# Atomic swap (temp symlink + rename(2)) so a connecting consumer never sees a
# missing alias; same technique as anland-sock-watch.sh.
if [ -e "$ALIAS" ] && [ ! -L "$ALIAS" ]; then
    echo "FAIL: $ALIAS exists but is not a symlink" >&2
    exit 1
fi
_tmp="$ALIAS.tmp.$$"
if ! ln -sfn "$ASOCK" "$_tmp"; then
    echo "FAIL: cannot create $_tmp" >&2
    exit 1
fi
if ! mv -f "$_tmp" "$ALIAS"; then
    rm -f "$_tmp"
    echo "FAIL: cannot replace $ALIAS" >&2
    exit 1
fi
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

    # Broker must hold >=2 ESTABLISHED peers (mutter-anland + one more).
    # In a shared netns both appear in $PROC/net/unix. When the container runs
    # in an isolated netns (Droidspaces default), mutter-anland's accepted
    # socket appears in $PROC/<ctr_pid>/net/unix while the consumer's appears
    # in $PROC/net/unix (1 entry each).
    _n=$(awk -v p="$ASOCK" '$8==p && $6=="03" {n++} END{print n+0}' "$PROC/net/unix")
    if [ "$_n" -lt 2 ]; then
        _ctrid=$(cat "$DS/Pids/$CTR.pid" 2>/dev/null)
        if [ -n "${_ctrid:-}" ] && [ -r "$PROC/$_ctrid/net/unix" ]; then
            _hns=$(readlink "$PROC/self/ns/net" 2>/dev/null || true)
            _cns=$(readlink "$PROC/$_ctrid/ns/net" 2>/dev/null || true)
            if [ -n "$_hns" ] && [ -n "$_cns" ] && [ "$_hns" != "$_cns" ]; then
                [ "$_n" -ge 1 ] || return 1
                _nc=$(awk -v p="$ASOCK" '$8==p && $6=="03" {n++} END{print n+0}' "$PROC/$_ctrid/net/unix")
                _n=$((_n + _nc))
            fi
        fi
    fi
    [ "$_n" -ge 2 ] || return 1

    # The extra peer must really be the consumer: one of its socket fds has to
    # be an ESTABLISHED unnamed AF_UNIX endpoint (client end of a connection).
    # A dead/stale consumer socket or a third-party connection fails this.
    for _p in $_cpids; do
        for _fd in "$PROC/$_p"/fd/*; do
            _l=$(readlink "$_fd" 2>/dev/null) || continue
            case "$_l" in
                socket:\[*\])
                    _ino=${_l#socket:[}
                    _ino=${_ino%]}
                    if awk -v i="$_ino" '$7==i && $6=="03" && NF<8 {f=1} END{exit !f}' "$PROC/net/unix"; then
                        return 0
                    fi
                    ;;
            esac
        done
    done
    return 1
}

if [ "$FORCE" = 0 ] && attached; then
    echo "consumer: already attached (pid $(pidof com.anland.consumer 2>/dev/null), peers=2+)"
    exit 0
fi

# The consumer may still be alive but bound to a previous (now dead) socket;
# `am start` alone just resumes the wedged activity. Force-stop it first (on
# request, or automatically when a consumer process exists but is not attached)
# so Android really rebinds to the fresh socket.
if [ "$FORCE" = 1 ] || [ -n "$(pidof com.anland.consumer 2>/dev/null)" ]; then
    am force-stop com.anland.consumer >/dev/null 2>&1
    echo "consumer: force-stopped"
    sleep 1
fi
am start -n com.anland.consumer/com.anland.consumer.SecondaryActivity \
    --es socket_path "$ASOCK" --es window_name "$CTR" \
    -f 0x18000000 >/dev/null 2>&1
echo "consumer: activity (re)launched"

# Wait for the consumer to complete its handshake (HELLO + SCREEN_INFO).
i=0
while [ $i -lt "$WAIT_SECS" ]; do
    if attached; then
        echo "broker: consumer attached (ESTABLISHED) after ${i}s"
        exit 0
    fi
    i=$((i + 1))
    sleep 1
done
echo "broker: WARNING no established peer after ${WAIT_SECS}s" >&2
exit 1

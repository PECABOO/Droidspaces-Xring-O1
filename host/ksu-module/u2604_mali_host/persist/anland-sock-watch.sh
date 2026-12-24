#!/system/bin/sh
# u2604 Anland display-socket alias watcher.
#
# com.anland.consumer (the Android side of the Anland display pipe) always
# connects to the fixed path /data/local/tmp/display_daemon.sock, and the
# ubuntu2604 container reaches the same broker through the stable alias
# /data/local/tmp/ubuntu2604-display.sock. The broker itself does NOT use a
# stable path: every boot / container start Droidspaces mints a new
#   /data/local/Droidspaces/Net/anland-<hash>.sock
# and records it in /data/local/Droidspaces/Pids/ubuntu2604.asock. After a cold
# boot the two aliases therefore still point at the previous socket, which no
# longer exists; the consumer cannot connect, mutter-anland never receives
# SCREEN_INFO and gnome-shell burns a ~95 s Type=notify timeout per round.
#
# This watcher re-points both aliases within ~2 s of the new broker socket
# appearing, and repairs them again after any container restart.
#
# Design rules (all deliberate):
#   * The authoritative source is /proc/net/unix: a socket file left behind by a
#     crashed daemon is NOT listed in LISTEN (state 01) state, so a stale file on
#     disk can never win over the live one.
#   * If nothing is listening (container still starting) the aliases are left
#     alone; a working alias is never replaced by a guess, and never by an empty
#     or broken target.
#   * Aliases are swapped with ln + mv (rename(2)), so a consumer connecting at
#     that instant sees either the old or the new target, never a missing path.
#   * Never signals any process at all: aliases are swapped atomically.
#
# Mirrors the pidfile + /proc/<pid>/cmdline convention of the other
# brightness-supervisor.sh and touchpad-grab-supervisor.sh.

PERSIST=${U2604_AW_PERSIST:-/data/adb/u2604-mali-host}
SOCK_DIR=${U2604_AW_SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
RUN_DIR=${U2604_AW_RUN_DIR:-$PERSIST/run}
LOG="$RUN_DIR/anland-sock-watch.log"
LOG_MAX=262144

CTR=ubuntu2604
DS_DIR=/data/local/Droidspaces
NET_DIR=$DS_DIR/Net
ASOCK_FILE=$DS_DIR/Pids/$CTR.asock
DS_PID_FILE=$DS_DIR/Pids/$CTR.pid
LINK_DAEMON=/data/local/tmp/display_daemon.sock
LINK_CTR=/data/local/tmp/$CTR-display.sock
LINK_CTX=u:object_r:shell_data_file:s0

POLL=2

mkdir -p "$PERSIST" "$RUN_DIR" "$SOCK_DIR" 2>/dev/null
chmod 0700 "$RUN_DIR" 2>/dev/null
chmod 1777 "$SOCK_DIR" 2>/dev/null

# Zero-fork sleep for the idle loop, same technique as the host gate: toybox
# `sleep` exec reads the 254 KB dynamic-linker config on every fork, which
# turns this watcher's 2 s poll into ~130 KB/s of rchar.  mksh's builtin
# `read -t` on an idle FIFO has zero forks; shells without it fall back.
AW_TICK=$RUN_DIR/anland-watch.tick
AW_READ_T=0
[ -p "$AW_TICK" ] || {
    rm -f "$AW_TICK" 2>/dev/null
    mkfifo "$AW_TICK" 2>/dev/null
}
if [ -p "$AW_TICK" ] && exec 7<>"$AW_TICK" 2>/dev/null; then
    # shellcheck disable=SC3045  # mksh extension, feature-detected below
    read -t 0 _aw_probe <&7 2>/dev/null
    [ "$?" -ne 2 ] && AW_READ_T=1
fi

watch_sleep() {
    if [ "$AW_READ_T" = "1" ]; then
        # shellcheck disable=SC3045  # mksh builtin timeout; zero forks
        read -t "$1" _aw_tick <&7 2>/dev/null || true
    else
        sleep "$1"
    fi
}

# --- single instance -------------------------------------------------------
# service.sh already guards on the pidfile, but the watcher can also be started
# by hand; refuse to run twice so two copies never fight over the aliases.
# The name is taken from $0 so a renamed copy is guarded too.
SELF_NAME=$(basename "$0" 2>/dev/null)
[ -n "$SELF_NAME" ] || SELF_NAME=anland-sock-watch.sh
_old=$(cat "$PERSIST/anland-sock-watch.pid" 2>/dev/null)
if [ -n "$_old" ] && [ "$_old" != "$$" ] && grep -q "$SELF_NAME" "/proc/$_old/cmdline" 2>/dev/null; then
    exit 0
fi
echo $$ > "$PERSIST/anland-sock-watch.pid"

STOP=0
trap 'STOP=1; [ "$(cat "$PERSIST/anland-sock-watch.pid" 2>/dev/null)" = "$$" ] && rm -f "$PERSIST/anland-sock-watch.pid"; exit 0' TERM INT
trap '' HUP QUIT PIPE

log() {
    printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*" >> "$LOG"
}

rotate_log() {
    [ -f "$LOG" ] || return 0
    _sz=$(stat -c %s "$LOG" 2>/dev/null)
    case "$_sz" in ''|*[!0-9]*) return 0 ;; esac
    [ "$_sz" -gt "$LOG_MAX" ] || return 0
    mv -f "$LOG" "$LOG.1" 2>/dev/null
}

# --- socket helpers --------------------------------------------------------

# is_listen <path>: true when the kernel lists that exact path in LISTEN state.
# /proc/net/unix columns: addr ref proto flags type st inode path
is_listen() {
    [ -n "$1" ] || return 1
    [ -r /proc/net/unix ] || return 1
    awk -v p="$1" '$NF == p && $(NF - 2) == "01" { f = 1 } END { exit f ? 0 : 1 }' /proc/net/unix
}

# listen_newest: newest (highest inode) anland-*.sock currently in LISTEN state.
# One awk pass, no per-file stat: this runs every POLL seconds.
listen_newest() {
    [ -r /proc/net/unix ] || return 0
    awk -v d="$NET_DIR/" '
        index($NF, d) == 1 && $NF ~ /anland-.*\.sock$/ && $(NF - 2) == "01" {
            if ($(NF - 1) + 0 >= m) { m = $(NF - 1) + 0; p = $NF }
        }
        END { if (p != "") print p }
    ' /proc/net/unix
}

# has_peer <path>: true when some process is already CONNECTED to that socket
# (state 03). Informational only: it tells the log whether the Android consumer
# is attached, which is the difference between "display works" and the
# gnome-shell timeout loop.
has_peer() {
    [ -n "$1" ] || return 1
    [ -r /proc/net/unix ] || return 1
    awk -v p="$1" '$NF == p && $(NF - 2) == "03" { f = 1 } END { exit f ? 0 : 1 }' /proc/net/unix
}

mtime_of() {
    _m=$(stat -c %Y "$1" 2>/dev/null)
    case "$_m" in ''|*[!0-9]*) _m=0 ;; esac
    printf '%s' "$_m"
}

# newest_sock_file: newest anland-*.sock on disk. Last resort only, used when
# nothing is listening and the aliases are already broken. Only a freshly
# created file qualifies (FRESH_SECS): a leftover from a previous boot is old,
# and pointing a broken alias at a dead socket helps nobody.
FRESH_SECS=120
newest_sock_file() {
    _best=""
    _best_m=0
    _now=$(date +%s)
    for _s in "$NET_DIR"/anland-*.sock; do
        [ -S "$_s" ] || continue
        _m=$(mtime_of "$_s")
        [ "$_m" -gt 0 ] || continue
        [ $((_now - _m)) -le "$FRESH_SECS" ] || continue
        if [ -z "$_best" ] || [ "$_m" -ge "$_best_m" ]; then
            _best=$_s
            _best_m=$_m
        fi
    done
    printf '%s' "$_best"
}

# target_of <link>: current symlink target, empty when missing / not a link.
target_of() {
    [ -L "$1" ] || return 0
    readlink "$1" 2>/dev/null
}

# container_alive: pure shell builtins, zero forks.  The exact $CTR.pid file
# (never the stale random-suffix *.pid.XXXXXX leftovers) is authoritative;
# the mountpoint is a fallback for runtimes that expose it.
container_alive() {
    _ca_pid=""
    [ -r "$DS_PID_FILE" ] && read -r _ca_pid < "$DS_PID_FILE" 2>/dev/null
    if [ -n "$_ca_pid" ] && [ -d "/proc/$_ca_pid" ]; then
        return 0
    fi
    [ -d "/mnt/Droidspaces/$CTR/proc/1" ]
}

# set_link <link> <target>: atomic swap, keeps the /data/local/tmp SELinux label.
set_link() {
    _l=$1
    _t=$2
    if [ -e "$_l" ] && [ ! -L "$_l" ]; then
        log "WARN $_l exists but is not a symlink; refusing to touch it"
        return 1
    fi
    _tmp="$_l.tmp.$$"
    if ! ln -sfn "$_t" "$_tmp"; then
        log "WARN cannot create $_tmp"
        return 1
    fi
    chcon -h "$LINK_CTX" "$_tmp" 2>/dev/null
    if ! mv -f "$_tmp" "$_l"; then
        rm -f "$_tmp"
        log "WARN cannot replace $_l"
        return 1
    fi
    chcon -h "$LINK_CTX" "$_l" 2>/dev/null
    return 0
}

# --- main loop -------------------------------------------------------------
#
# Two-speed design, because this runs forever on a battery-powered tablet:
#   * Fast path (every POLL s): pure shell builtins only - `read` of the tiny
#     asock file and two `-ef` tests. No fork, no exec, ~0 CPU.
#   * Full pass (at least every FULL_EVERY ticks, and always when the fast path
#     fails): the /proc/net/unix LISTEN verification. This is what makes a
#     leftover socket file unable to win, so it is not skipped for long.
FULL_EVERY=5

log "watcher started (pid $$, poll ${POLL}s, links: $LINK_DAEMON $LINK_CTR)"

_ticks=0
_skip=0
while [ "$STOP" = "0" ]; do
    if ! container_alive; then
        # Container stopped: skip every awk /proc/net/unix, readlink and stat.
        # Nothing to heal until the gate restarts us with a live container.
        watch_sleep 5
        continue
    fi
    _ticks=$((_ticks + 1))

    # --- fast path: builtins only -----------------------------------------
    _rec=""
    [ -r "$ASOCK_FILE" ] && read -r _rec < "$ASOCK_FILE" 2>/dev/null
    # SC3013 disabled: runs under Android /system/bin/sh (mksh), which supports
    # `-ef`; a stat(2) inode comparison rewrite would risk device-side drift.
    # shellcheck disable=SC3013
    if [ "$_skip" -lt "$FULL_EVERY" ] && [ -n "$_rec" ] \
       && [ "$LINK_DAEMON" -ef "$_rec" ] && [ "$LINK_CTR" -ef "$_rec" ]; then
        _skip=$((_skip + 1))
    else
        _skip=0

        # Steady-state shortcut: the recorded broker is listening and both
        # aliases already point at it.  Verify with builtins only and skip the
        # two readlink forks entirely.
        if [ -n "$_rec" ] && is_listen "$_rec" \
           && [ "$LINK_DAEMON" -ef "$_rec" ] && [ "$LINK_CTR" -ef "$_rec" ]; then
            :
        else
            _cur1=$(target_of "$LINK_DAEMON")
            _cur2=$(target_of "$LINK_CTR")

            # 1) The path Droidspaces recorded for this container is
            #    authoritative, provided it is actually listening right now.
            ACTIVE=""
            if is_listen "$_rec"; then
                ACTIVE=$_rec
            else
                # 2) Otherwise: newest socket that is really LISTENing.
                ACTIVE=$(listen_newest)
            fi

            # 3) Pick the target.
            #    Priority is deliberate: the socket Droidspaces recorded for
            #    THIS container is the only one the running container's
            #    mutter/anland is using. Any other listening anland-*.sock
            #    belongs to a previous container instance and must not win, or
            #    the consumer would attach to a dead display pipe and
            #    gnome-shell would time out again.
            TARGET=""
            if [ -n "$ACTIVE" ]; then
                TARGET=$ACTIVE
            elif is_listen "$_cur1"; then
                TARGET=$_cur1
            elif is_listen "$_cur2"; then
                TARGET=$_cur2
            elif { [ -z "$_cur1" ] || [ ! -S "$_cur1" ]; } && \
                 { [ -z "$_cur2" ] || [ ! -S "$_cur2" ]; }; then
                # Nothing listening and both aliases already broken: seed from
                # a freshly created socket file so a daemon that binds a moment
                # later is reachable. Old leftovers are rejected (FRESH_SECS).
                TARGET=$(newest_sock_file)
                [ -n "$TARGET" ] && \
                    log "no LISTEN socket yet; seeding alias from newest socket file $TARGET"
            fi

            # 4) Heal both aliases.
            if [ -n "$TARGET" ] && [ -S "$TARGET" ]; then
                _fixed=""
                for _l in "$LINK_DAEMON" "$LINK_CTR"; do
                    _cur=$(target_of "$_l")
                    [ "$_cur" = "$TARGET" ] && [ -S "$_l" ] && continue
                    _from=${_cur:-MISSING}
                    if set_link "$_l" "$TARGET"; then
                        _fixed="$_fixed $_l"
                        log "repaired $_l: $_from -> $TARGET"
                    fi
                done
                if [ -n "$_fixed" ]; then
                    # Anland creates the broker socket 0666; re-assert it in
                    # case a stricter umask was in effect, so
                    # com.anland.consumer can always connect.
                    chmod 0666 "$TARGET" 2>/dev/null
                    rotate_log
                fi
            fi
        fi
    fi

    # Cheap heartbeat every ~10 min so the log proves the watcher is alive and
    # shows whether the Android consumer is attached.
    if [ "$_ticks" -ge 300 ]; then
        _ticks=0
        _hb=$(readlink "$LINK_DAEMON" 2>/dev/null)
        _peer=no
        has_peer "$_hb" && _peer=yes
        log "alive (daemon=${_hb:-none}, consumer_attached=$_peer)"
        rotate_log
    fi

    watch_sleep "$POLL"
done

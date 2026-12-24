#!/bin/sh
# enable-ext.sh - install snappy-swipe@u2604 and (re)enable it for the session.
# Run inside the container as root.
set -e
SRC=${1:-/root/snappy-swipe}
sh "$SRC/install.sh" "$SRC"

UUID='snappy-swipe@u2604'
# Run a command as the desktop user without composing a shell string
# (no `su -c "... $*"` quoting/injection issues).
as_user() {
    runuser -u ubuntu -- env XDG_RUNTIME_DIR=/run/user/1000 \
        DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus "$@"
}

CUR=$(as_user gsettings get org.gnome.shell enabled-extensions)
case "$CUR" in
*"$UUID"*) ;;
*)
    # `@as []` (empty typed array) must become `['uuid']`, not `@as [, 'uuid']`.
    case "$CUR" in
    "@as []"|"[]") NEW="['$UUID']" ;;
    *) NEW=$(printf '%s' "$CUR" | sed "s/]\$/, '$UUID']/") ;;
    esac
    as_user gsettings set org.gnome.shell enabled-extensions "$NEW"
    ;;
esac
echo "enabled-extensions: $(as_user gsettings get org.gnome.shell enabled-extensions)"

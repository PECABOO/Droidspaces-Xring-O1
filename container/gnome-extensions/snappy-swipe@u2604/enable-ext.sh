#!/bin/sh
# enable-ext.sh - install snappy-swipe@u2604 and (re)enable it for the session.
# Run inside the container as root.
set -e
SRC=${1:-/root/snappy-swipe}
sh "$SRC/install.sh" "$SRC"
run() {
    su ubuntu -c "XDG_RUNTIME_DIR=/run/user/1000 \
        DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus $*"
}
CUR=$(run "gsettings get org.gnome.shell enabled-extensions")
case "$CUR" in
*"snappy-swipe@u2604"*) ;;
*)
    NEW=$(printf '%s' "$CUR" | sed "s/]$/, 'snappy-swipe@u2604']/")
    run "gsettings set org.gnome.shell enabled-extensions \"$NEW\""
    ;;
esac
echo "enabled-extensions: $(run 'gsettings get org.gnome.shell enabled-extensions')"

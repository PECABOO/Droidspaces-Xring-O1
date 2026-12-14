#!/bin/sh
# Install / refresh snappy-swipe@u2604 for the ubuntu user.
# Run inside the ubuntu2604 container as root.
set -e

SRC=${1:-/root/snappy-swipe}
DEST=/home/ubuntu/.local/share/gnome-shell/extensions/snappy-swipe@u2604
SCHEMA_DIR=$DEST/schemas

mkdir -p "$DEST" "$SCHEMA_DIR"
install -m 0644 "$SRC/metadata.json" "$DEST/metadata.json"
install -m 0644 "$SRC/extension.js"  "$DEST/extension.js"
install -m 0644 "$SRC/org.gnome.shell.extensions.snappy-swipe-u2604.gschema.xml" \
    "$SCHEMA_DIR/"

glib-compile-schemas "$SCHEMA_DIR"
chown -R ubuntu:ubuntu "$DEST"
echo "installed into $DEST"
ls -la "$DEST" "$SCHEMA_DIR"

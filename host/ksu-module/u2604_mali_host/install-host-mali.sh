#!/system/bin/sh
# install-host-mali.sh — install the MaliBridge host side on the device:
#   * third-party bridge binary -> /data/adb/u2604-mali-host/u2604-mali-bridge
#                                 (persistent, survives reboot)
#   * supervisor.sh             -> /data/adb/u2604-mali-host/
#   * KSU boot module           -> /data/adb/modules/u2604_mali_host/  (userspace only)
#
# Runs ON DEVICE as root.
#
# NOTE (v1.1.0): the bridge binary is installed under the name
#   `u2604-mali-bridge`, which is what persist/supervisor.sh launches. The
#   upstream tarball ships it as `vkbridge-server`; this script renames it on
#   install so that unrelated tooling matching on the *vkbridge-server* name can
#   no longer find it. The binary itself is third-party (licence undeclared) and
#   is therefore NOT bundled with the one-click module zip.
#
# WHY /data/adb AND NOT /data/local/tmp
#   /data/local/tmp is wiped by some HyperOS "storage cleanup" paths and is not
#   guaranteed to survive a reboot on this firmware. /data/adb is where every
#   KernelSU/Magisk module keeps its state and is never touched.
#
# WHY A KSU MODULE AT ALL
#   Something has to start the supervisor at boot before the container's first
#   Vulkan client connects. A KernelSU module's service.sh is the only hook that
#   runs late enough (after /data is mounted, after /dev/mali0 appears) without
#   patching init. This module is USERSPACE ONLY: no sepolicy.rule, no kernel
#   module, no boot image edits.
#
# Usage:
#   install-host-mali.sh --stage /data/local/tmp/ds-mali-stage [--no-start]
#
# --stage must contain:
#   vkbridge-server       (from xring-o3-mali-host-2026.11.08-2.tar.zst, mali-host/bin/)
set -eu

PROG=$(basename "$0")

PERSIST=${PERSIST:-/data/adb/u2604-mali-host}
MOD=${MOD:-/data/adb/modules/u2604_mali_host}
SOCK_DIR=${SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
STAGE=""
DO_START=1
HERE=${0%/*}

usage() {
    sed -n '2,26p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

die() { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
say() { printf '== %s\n' "$*"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --stage)    STAGE=${2:?}; shift 2 ;;
        --no-start) DO_START=0; shift ;;
        -h|--help)  usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

[ -n "$STAGE" ] || die "--stage is required"

say "preflight"
[ "$(id -u)" = "0" ] || die "must run as root"
[ -f "$STAGE/vkbridge-server" ] || die "missing $STAGE/vkbridge-server"
[ -f "$HERE/persist/supervisor.sh" ] || die "missing $HERE/persist/supervisor.sh (run from the module dir)"
[ -f "$HERE/module.prop" ] || die "missing $HERE/module.prop"
[ -f "$HERE/service.sh" ] || die "missing $HERE/service.sh"

# ------------------------------------------------- 1. persistent host payload
say "installing persistent host payload into $PERSIST"
mkdir -p "$PERSIST" "$SOCK_DIR"
chmod 0777 "$SOCK_DIR"

cp -f "$STAGE/vkbridge-server" "$PERSIST/u2604-mali-bridge"
chmod 755 "$PERSIST/u2604-mali-bridge"

cp -f "$HERE/persist/supervisor.sh" "$PERSIST/supervisor.sh"
chmod 755 "$PERSIST/supervisor.sh"

# ------------------------------------------------------- 2. KernelSU module
say "installing KSU module into $MOD"
mkdir -p "$MOD"
cp -f "$HERE/module.prop" "$MOD/module.prop"
cp -f "$HERE/service.sh"  "$MOD/service.sh"
chmod 644 "$MOD/module.prop"
chmod 755 "$MOD/service.sh"

# ------------------------------------------------------- 3. stop any old one
say "stopping any previous supervisor/server"
for pf in "$PERSIST/sup.pid" "$PERSIST/server.pid"; do
    if [ -f "$pf" ]; then
        OLD=$(cat "$pf" 2>/dev/null || true)
        if [ -n "$OLD" ] && [ -d "/proc/$OLD" ]; then
            kill -TERM "$OLD" 2>/dev/null || true
            printf '   TERM -> %s (pid %s)\n' "$pf" "$OLD"
        fi
        rm -f "$pf"
    fi
done
rm -f "$SOCK_DIR/mali.sock"
sleep 1

# ------------------------------------------------------------- 4. start now
if [ "$DO_START" = "1" ]; then
    say "starting supervisor"
    setsid "$PERSIST/supervisor.sh" </dev/null >/dev/null 2>&1 &

    i=0
    while [ "$i" -lt 40 ]; do
        [ -S "$SOCK_DIR/mali.sock" ] && break
        i=$((i + 1))
        sleep 0.25
    done

    if [ -S "$SOCK_DIR/mali.sock" ]; then
        chmod 0666 "$SOCK_DIR/mali.sock"
        say "bridge socket is up"
        ls -la "$SOCK_DIR/mali.sock"
    else
        say "WARN: socket did not appear; last server output:"
        tail -n 20 "$SOCK_DIR/stdout.log" 2>/dev/null || true
        tail -n 20 "$SOCK_DIR/server.log" 2>/dev/null || true
    fi
else
    say "skipping start (--no-start); the KSU module will start it on next boot"
fi

# --------------------------------------------------------------- 5. summary
say "installed files"
ls -la "$PERSIST" "$MOD" 2>&1 || true

say "running processes"
ps -A 2>/dev/null | grep '[u]2604-mali-bridge' || say "   (none yet)"

say "HOST_MALI_INSTALL_OK"
cat <<'EOF'

Reboot once to confirm the KSU module brings the supervisor up on its own:

    adb reboot
    adb shell su -c 'ls -la /data/local/tmp/mb-sock-ubuntu2604/mali.sock'
    adb shell su -c 'ps -A | grep u2604-mali-bridge'

EOF

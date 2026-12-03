#!/system/bin/sh
# service.sh — KernelSU late_start service stage.
#
# Started by KernelSU once /data is mounted and the framework is up, which is
# exactly when /dev/mali0 exists. The supervisor must outlive this script, so it
# is launched via setsid with all fds detached.
#
# Why a supervisor at all: vkbridge-server calls PR_SET_PDEATHSIG, so it dies the
# instant its parent exits. Under `adb shell` that parent is the adbd session,
# and adbd's cgroup gets reaped on disconnect. A long-lived supervisor that
# re-execs the server (and lives in the root cgroup) survives that.

MODDIR=${0%/*}
PERSIST=/data/adb/u2604-mali-host

[ -x "$PERSIST/supervisor.sh" ] || exit 0

# Wait for the Mali device node; the vendor driver probes asynchronously and can
# take several seconds on a cold boot.
i=0
while [ "$i" -lt 30 ]; do
    [ -c /dev/mali0 ] && break
    i=$((i + 1))
    sleep 1
done

[ -c /dev/mali0 ] || exit 0

# Detach completely: new session, no controlling tty, no inherited fds.
setsid "$PERSIST/supervisor.sh" </dev/null >/dev/null 2>&1 &

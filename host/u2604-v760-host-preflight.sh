#!/bin/sh
# u2604-v760-host-preflight.sh — read-only host checks before/after the
# Droidspaces app updates itself to v7.6.0 on a Droidspaces-Xring-O1 v1.2.0
# device (Xiaomi Pad 7 Ultra / XRING O1, KernelSU + v1.2.6-antibrick LKM).
#
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
#
# It never writes, never signals any process and never touches adb or the
# tablet. Every check prints PASS / WARN / INFO and the script exits non-zero
# only when a check that would block a v7.6.0 start fails.

set -u

PROG=$(basename "$0")

DS=${U2604_DS:-/data/local/Droidspaces/bin/droidspaces}
BB=${U2604_BB:-/data/local/Droidspaces/bin/busybox}
IMG=${U2604_IMG:-/data/local/Droidspaces/Containers/ubuntu2604/rootfs.img}
CFG=${U2604_CFG:-/data/local/Droidspaces/Containers/ubuntu2604/container.config}
MOD=${U2604_DSMOD:-/data/adb/modules/droidspaces}
LMKMOD=${U2604_LMKMOD:-/data/adb/modules/xring_o1_droidspaces_userns}

rc=0

say()   { printf '%s: %s\n' "$PROG" "$*"; }
pass()  { printf '  PASS  %s\n' "$*"; }
warnc() { printf '  WARN  %s\n' "$*"; }
info()  { printf '  INFO  %s\n' "$*"; }

fail() {
    printf '  FAIL  %s\n' "$*" >&2
    rc=1
}

# show_reports_running NAME SHOW_TEXT
# Detects whether container NAME is listed as running by `droidspaces show`.
# Both the v7.4.0 and v7.6.0 CLI print a box-drawn table (name + PID) with no
# "RUNNING" word on each row, and v7.6.0 also supports `--json show`
# ({"total":..,"running":[{"name":"..","pid":..}]}) plus the info line
# "Container: NAME (RUNNING)". A plain grep for running/started/up therefore
# produced a false negative on every running table row.
show_reports_running() {
    _srr_name=$1
    _srr_text=$2
    _srr_clean=$(printf '%s\n' "$_srr_text" | tr -d '\r')

    # JSON output (`show --json`): only a `"name":"NAME"` entry decides;
    # an empty "running":[] array or a name mentioned elsewhere must not.
    if printf '%s\n' "$_srr_clean" | grep -q '"running"[[:space:]]*:'; then
        if printf '%s\n' "$_srr_clean" \
            | grep -Eq '"name"[[:space:]]*:[[:space:]]*"'"$_srr_name"'"([^A-Za-z0-9._-]|$)'; then
            return 0
        fi
        return 1
    fi

    # Human table (v7.4.0 and v7.6.0): │ NAME │ PID │ (or ASCII pipes).
    if printf '%s\n' "$_srr_clean" \
        | grep -Eq "(^|[^A-Za-z0-9._-])${_srr_name}[[:space:]]*[│|][[:space:]]*[0-9]+"; then
        return 0
    fi

    # info-style line: Container: NAME (RUNNING).
    if printf '%s\n' "$_srr_clean" \
        | grep -Eq "(^|[^A-Za-z0-9._-])${_srr_name}([^A-Za-z0-9._-]|$).*\(RUNNING\)([^A-Za-z]|$)"; then
        return 0
    fi
    return 1
}

# ---------------------------------------------------------------------------
say "backend / busybox / boot module"

if [ -x "$DS" ]; then
    ver=$("$DS" version 2>/dev/null | head -n 1)
    case "$ver" in
        7.6*|v7.6*) pass "backend is v7.6.0: $ver" ;;
        7.4*|v7.4*) info  "backend is v7.4.0 ($ver); the v7.6.0 app will auto-install its own backend on first start" ;;
        *)          info  "backend version: ${ver:-unknown}" ;;
    esac
else
    fail "droidspaces binary missing at $DS"
fi

if [ -x "$BB" ]; then
    if "$BB" --list 2>/dev/null | grep -qx idshift; then
        pass "BusyBox has idshift (needed by the v7.6.0 app importer/converter)"
    else
        info "BusyBox has no idshift (v7.4.0 app path); the v7.6.0 app ships its own"
    fi
else
    fail "busybox missing at $BB"
fi

if [ -f "$MOD/module.prop" ]; then
    pass "Droidspaces boot module present at $MOD"
else
    warnc "Droidspaces boot module missing at $MOD (the app installs it)"
fi

if [ -d "$LMKMOD" ]; then
    info "LKM module dir present: $LMKMOD (activation state: $(ls "$LMKMOD/disable" 2>/dev/null >/dev/null && echo disabled || echo enabled))"
else
    info "LKM module dir not found at $LMKMOD (ok when using the noksu-ds boot.img route)"
fi

for m in droidspaces_ns ds_devtmpfs ds_ip6table_nat ds_xt_addrtype ds_macvlan droid_lkm; do
    if grep -q "^$m " /proc/modules 2>/dev/null; then
        info "kernel module resident: $m"
    fi
done

# ---------------------------------------------------------------------------
say "kernel capability probes (droidspaces --json check)"

if [ -x "$DS" ]; then
    json=$("$DS" --json check 2>/dev/null || true)
    if [ -n "$json" ]; then
        for key in pid_ns mnt_ns uts_ns ipc_ns seccomp devtmpfs cgroup2 \
                   net_ns bridge veth ipv6_nat user_ns mount_api idmapped_binds; do
            val=$(printf '%s\n' "$json" | sed -n "s/.*\"$key\"[: ]*\([01]\).*/\1/p" | head -n 1)
            case "$val" in
                1) pass "$key = 1" ;;
                0)
                    case "$key" in
                        idmapped_binds) info "$key = 0 (optional: only :owner binds in unprivileged mode are disabled)" ;;
                        ipv6_nat)       warnc "$key = 0 (NAT containers will be IPv4 only)" ;;
                        user_ns)        warnc "$key = 0 (Allow Sandboxing and unprivileged mode unavailable)" ;;
                        *)              warnc "$key = 0" ;;
                    esac
                    ;;
                *)
                    warnc "$key not reported (older backend or probe failed)"
                    ;;
            esac
        done
    else
        warnc "could not read droidspaces --json check output"
    fi
fi

# ---------------------------------------------------------------------------
say "container.config sanity"

if [ -f "$CFG" ]; then
    unpriv=$(sed -n 's/^unprivileged=//p' "$CFG" | head -n 1)
    case "$unpriv" in
        "") warnc "no explicit unprivileged= line (run u2604-v760-compat-migrate.sh --apply)" ;;
        0)  pass "unprivileged=0 (privileged, as the v1.2.0 stack expects)" ;;
        1)  fail "unprivileged=1: v1.2.0 rootfs/GPU/USB stack does not support user-namespace mode" ;;
        *)  warnc "unprivileged=$unpriv is not a boolean" ;;
    esac
    if grep -qE '^uuid=<GENERATED_BY_DROIDSPACES_ON_FIRST_START>' "$CFG"; then
        warnc "uuid placeholder still present; run u2604-v760-compat-migrate.sh --apply"
    fi
    if grep -qE '^static_nat_ip=<YOUR_STATIC_NAT_IP>' "$CFG"; then
        warnc "static_nat_ip placeholder still present; run u2604-v760-compat-migrate.sh --apply"
    fi
    if grep -qE '^bind_mounts=.*:([^:]+)(:|$)' "$CFG"; then
        info "bind_mounts present (v7.6.0 refuses unknown options; see the migration script)"
    fi
else
    warnc "container.config not found at $CFG"
fi

# ---------------------------------------------------------------------------
say "rootfs image / mount state"

if [ -f "$IMG" ]; then
    if command -v losetup >/dev/null 2>&1 && losetup -j "$IMG" 2>/dev/null | grep -q .; then
        fail "$IMG is loop-attached; v7.6.0 refuses to start a mounted image (stop the container first)"
    elif grep -Fq "$IMG" /proc/mounts 2>/dev/null; then
        fail "$IMG is mounted; v7.6.0 refuses to start a mounted image"
    else
        pass "$IMG is not loop-attached or mounted"
    fi
else
    info "rootfs image not found at $IMG (path from container.config wins)"
fi

if [ -x "$DS" ]; then
    show=$("$DS" show 2>/dev/null || true)
    if show_reports_running ubuntu2604 "$show"; then
        info "droidspaces reports ubuntu2604 as running"
    else
        pass "droidspaces reports ubuntu2604 as not running"
    fi
fi

# ---------------------------------------------------------------------------
say "anland / host daemons"

if command -v pm >/dev/null 2>&1 && pm path com.anland.consumer >/dev/null 2>&1; then
    pass "com.anland.consumer installed (5.19 compat APK expected)"
else
    warnc "com.anland.consumer not visible to pm (install the 5.19 compat APK)"
fi

SOCK_DIR=${U2604_SOCK_DIR:-/data/local/tmp/mb-sock-ubuntu2604}
if [ -d "$SOCK_DIR" ]; then
    pass "shared socket dir present: $SOCK_DIR"
else
    warnc "shared socket dir missing: $SOCK_DIR (the u2604_mali_host module creates it)"
fi
if [ -r "$SOCK_DIR/../../../adb/u2604-mali-host/anland-sock-watch.pid" ] 2>/dev/null; then
    info "anland-sock-watch pidfile present"
fi

exit "$rc"

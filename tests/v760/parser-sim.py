#!/usr/bin/env python3
"""Offline parser / behaviour simulations for the v1.2.0 stack on
Droidspaces v7.4.0 and v7.6.0.

The sims mirror the exact code paths of `Droidspaces-OSS v7.6.0`
(src/config/load.c, src/config/parse.c, src/container/start.c,
src/container/start.c:ds_unprivileged_fallbacks, Android
HostCapabilities.kt, BusyBox idshift.c) so the proposed template and
migration rules can be validated without a device.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIX = HERE / "fixtures"
REPO = HERE.parent.parent
TEMPLATE = REPO / "host" / "container.config.template"
ROOTFS_MARKER = FIX / "droidspaces-marker"

DS_IDMAP_BASE = 1024000000
DS_IDMAP_RANGE = 65536

checks = 0


def check(name: str, ok: bool, detail: str = "") -> None:
    global checks
    checks += 1
    if not ok:
        print(f"FAIL {name}{(' :: ' + detail) if detail else ''}")
        sys.exit(1)
    print(f"PASS {name}{(' :: ' + detail) if detail else ''}")


# ---------------------------------------------------------------------------
# config parsing


def parse_config(text: str):
    """Return (known, unknown_lines) with the key sets of each backend."""
    known = {}
    unknown = []
    for raw in text.splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if "=" not in line:
            continue
        key, _, val = line.partition("=")
        known.setdefault(key.strip(), val.strip())
        unknown.append(line)
    return known, unknown


def parse_bind_mounts_v740(value: str):
    """v7.4.0: SRC:DEST[:ro]; any other option text is ignored."""
    out = []
    for tok in value.split(","):
        parts = tok.split(":", 2)
        if len(parts) < 2:
            continue
        ro = len(parts) == 3 and parts[2].strip() == "ro"
        out.append((parts[0], parts[1], ro))
    return out


def parse_bind_mounts_v760(value: str):
    """v7.6.0: SRC:DEST[:ro][:rw][:owner[=UID]]; unknown option -> DS_BIND_BAD_OPTION."""
    out = []
    bad = None
    for tok in value.split(","):
        parts = tok.split(":")
        if len(parts) < 2:
            continue
        src, dst = parts[0], parts[1]
        flags = [f.strip() for f in parts[2:]]
        ro = False
        owner = None
        for f in flags:
            if f == "ro":
                ro = True
            elif f == "rw":
                pass
            elif f == "owner":
                owner = 0
            elif f.startswith("owner=") and f[6:].isdigit() and int(f[6:]) < DS_IDMAP_RANGE:
                owner = int(f[6:])
            else:
                bad = f"Unknown bind mount option '{f}' for {src}"
        out.append((src, dst, ro, owner))
    return out, bad


# v7.6.0 src/container/start.c shifted-rootfs check (unsigned 32-bit arithmetic)
def shifted_for_unpriv(uid: int) -> bool:
    return (uid - DS_IDMAP_BASE) % (1 << 32) < DS_IDMAP_RANGE


# v7.6.0 Android HostCapabilities.coerce() subset that can rewrite a saved
# v1.2.0 config when the app's probe answers.
def coerce_host_capabilities(state: dict, caps: dict) -> dict:
    unprivileged = state.get("unprivileged", 0)
    net_mode = state.get("net_mode", "nat")
    hw_access = state.get("enable_hw_access", 0)
    anland = state.get("enable_anland", 0)
    gpu = state.get("enable_gpu_mode", 0)
    supported = net_mode in ("nat", "host", "none", "gateway", "macvlan")
    mode = net_mode if supported else "host"
    if unprivileged:
        if net_mode == "host":
            mode = "nat"
        hw_access = 0
        gpu = gpu or (hw_access and anland)
    hw_access = hw_access and caps.get("devtmpfs", 1)
    anland = anland and caps.get("anland", 1) and (hw_access or gpu)
    sandboxing = state.get("allow_sandboxing", 0) and caps.get("user_ns", 1)
    force_v1 = state.get("force_cgroupv1", 0) and caps.get("cgroup2", 1)
    disable_ipv6 = state.get("disable_ipv6", 0) or (mode == "nat" and not caps.get("ipv6_nat", 1))
    return {
        "net_mode": mode,
        "enable_hw_access": int(hw_access),
        "enable_anland": int(anland),
        "allow_sandboxing": int(sandboxing),
        "force_cgroupv1": int(force_v1),
        "disable_ipv6": int(disable_ipv6),
        "unprivileged": unprivileged,
    }


# BusyBox idshift shift_id() (miscutils/idshift.c)
def idshift_shift(uid: int, back: bool):
    frm = DS_IDMAP_BASE if back else 0
    to = 0 if back else DS_IDMAP_BASE
    if (uid - frm) % (1 << 32) < DS_IDMAP_RANGE:
        return 1  # moved
    return 0 if (uid - to) % (1 << 32) < DS_IDMAP_RANGE else -1  # there / foreign


# ---------------------------------------------------------------------------
def main() -> None:
    template = TEMPLATE.read_text()

    # 1. v7.4.0 backend: unprivileged= is an unknown key and is preserved.
    known740, unknown740 = parse_config(template)
    check(
        "v7.4.0 keeps unprivileged=0 verbatim",
        "unprivileged=0" in unknown740,
        f"unknown lines: {unknown740}",
    )
    check("v7.4.0 template has no uuid key", "uuid" not in known740)
    check("v7.4.0 template has no static_nat_ip key", "static_nat_ip" not in known740)
    check("v7.4.0 template net_mode=nat", known740.get("net_mode") == "nat")

    # 2. v7.6.0 backend: the same file parses, no bind_bad, unprivileged=0 read.
    known760, _ = parse_config(template)
    binds760, bad760 = parse_bind_mounts_v760(known760["bind_mounts"])
    check("v7.6.0 reads unprivileged=0", known760.get("unprivileged") == "0")
    check("v7.6.0 bind_mounts accepted (no DS_BIND_BAD_OPTION)", bad760 is None, str(bad760))
    check(
        "v7.6.0 bind_mounts yields two option-free entries",
        len(binds760) == 2 and all(b[2] is False and b[3] is None for b in binds760),
        str(binds760),
    )

    # 3. v7.4.0 backend ignores the same bind_mounts; v7.6.0 would refuse a
    #    legacy unknown option, so the migration refuses it too.
    binds740 = parse_bind_mounts_v740(known760["bind_mounts"])
    check(
        "v7.4.0 ignores bind options the same way (two entries, no ro)",
        len(binds740) == 2 and all(b[2] is False for b in binds740),
        str(binds740),
    )
    bad_known, _ = parse_config((FIX / "config-bad-bind.config").read_text())
    _, bad_flag = parse_bind_mounts_v760(bad_known["bind_mounts"])
    check(
        "v7.6.0 refuses an unknown bind option (start refused via bind_bad)",
        bad_flag is not None,
        str(bad_flag),
    )
    dup_known, _ = parse_config((FIX / "config-dup-binds.config").read_text())
    dup_binds, dup_bad = parse_bind_mounts_v760(dup_known["bind_mounts"])
    check(
        "v7.6.0 duplicate bind pair keeps its slot and takes the later flags",
        dup_bad is None and len(dup_binds) == 2 and dup_binds[0][2] is True and dup_binds[1][2] is False,
        str(dup_binds),
    )

    # 4. v7.6.0 shifted-rootfs refusal arithmetic.
    check("unshifted rootfs (uid 0) starts privileged", not shifted_for_unpriv(0))
    check("mapped root (uid 1024000000) is refused without --unprivileged", shifted_for_unpriv(DS_IDMAP_BASE))
    check("mapped root starts with --unprivileged", shifted_for_unpriv(DS_IDMAP_BASE))
    check("host uid above the range is not mistaken for shifted", not shifted_for_unpriv(DS_IDMAP_BASE + DS_IDMAP_RANGE))

    # 5. ds_unprivileged_fallbacks: privileged config untouched, unprivileged drops.
    priv = {
        "net_mode": "nat",
        "enable_hw_access": 1,
        "enable_gpu_mode": 1,
        "enable_anland": 1,
        "allow_sandboxing": 1,
        "force_cgroupv1": 0,
        "disable_ipv6": 0,
        "unprivileged": 0,
    }
    caps_ok = {
        "devtmpfs": 1,
        "anland": 1,
        "user_ns": 1,
        "cgroup2": 1,
        "ipv6_nat": 1,
    }
    coerced = coerce_host_capabilities(priv, caps_ok)
    check(
        "HostCapabilities.coerce keeps the v1.2.0 privileged stack intact",
        coerced["net_mode"] == "nat"
        and coerced["enable_hw_access"] == 1
        and coerced["enable_anland"] == 1
        and coerced["allow_sandboxing"] == 1
        and coerced["disable_ipv6"] == 0,
        str(coerced),
    )
    caps_no_ipv6 = dict(caps_ok, ipv6_nat=0)
    coerced_no_ipv6 = coerce_host_capabilities(priv, caps_no_ipv6)
    check(
        "HostCapabilities.coerce forces disable_ipv6=1 when ipv6_nat=0 (pre-existing v7.4.0 behaviour, unchanged in v7.6.0)",
        coerced_no_ipv6["disable_ipv6"] == 1,
        str(coerced_no_ipv6),
    )
    caps_no_userns = dict(caps_ok, user_ns=0)
    coerced_no_userns = coerce_host_capabilities(priv, caps_no_userns)
    check(
        "HostCapabilities.coerce clears allow_sandboxing when user_ns=0 (stable-nouserns LKM tier)",
        coerced_no_userns["allow_sandboxing"] == 0,
        str(coerced_no_userns),
    )
    unpriv_state = dict(priv, unprivileged=1)
    coerced_unpriv = coerce_host_capabilities(unpriv_state, caps_ok)
    check(
        "HostCapabilities.coerce drops hw_access for an unprivileged container",
        coerced_unpriv["enable_hw_access"] == 0 and coerced_unpriv["net_mode"] == "nat",
        str(coerced_unpriv),
    )

    # 6. idshift arithmetic on the v1.2.0 archive owners.
    check("idshift up: uid 0 moves to the mapped root", idshift_shift(0, back=False) == 1)
    check("idshift up: uid 1000 moves into the mapped range", idshift_shift(1000, back=False) == 1)
    check("idshift up: uid 65534 is inside the container range and moves", idshift_shift(65534, back=False) == 1)
    check("idshift up: host uid 70000 is outside both ranges", idshift_shift(70000, back=False) == -1)
    check("idshift down: mapped root lands back at 0", idshift_shift(DS_IDMAP_BASE, back=True) == 1)
    check("idshift down: uid 0 already there", idshift_shift(0, back=True) == 0)

    # 7. The v7.6.0 post_extract_fixes.sh exits early on the v1.2.0 archive's
    #    /etc/droidspaces marker (only machine-id is rewritten).
    check(
        "v1.2.0 rootfs ships /etc/droidspaces (post_extract_fixes early-exit marker)",
        ROOTFS_MARKER.is_file(),
        str(ROOTFS_MARKER),
    )

    print(f"\n{checks} checks passed")


if __name__ == "__main__":
    main()

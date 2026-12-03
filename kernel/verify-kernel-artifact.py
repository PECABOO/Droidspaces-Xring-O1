#!/usr/bin/env python3
"""Offline CRC + BTF + config verification gate for an XRING O1 GKI 6.18 build.

Purpose
-------
Before flashing a self-built GKI kernel onto a device that ships prebuilt
vendor modules (vendor_dlkm / system_dlkm), you must prove two things:

  1. every symbol CRC that the stock modules import is byte-identical to the
     stock `vmlinux.symvers` (otherwise `disagrees about version of symbol`
     and the module refuses to load), and
  2. the BTF layouts of the kABI-sensitive structs (`task_struct`, `module`)
     and the VA_BITS config still match the stock device, and the build was
     made with `KBUILD_GENDWARFKSYMS_STABLE=1` (without it the Droidspaces
     `__kabi_ignored_*` members are *not* skipped and thousands of CRCs drift).

All inputs are plain files, so the gate is fully offline and deterministic.

Three classes of symbol, and why only one of them is a hard gate
----------------------------------------------------------------
`required_crcs.txt` holds every symbol that *any* stock module imports, with the
CRC the device's kernel exported. Each symbol resolves one of three ways:

  * **vmlinux exact** — the built `vmlinux.symvers` exports it with the same CRC.
    This is the only thing that actually proves kABI parity.
  * **inter-ko** — exported by another stock module, never by vmlinux. Resolved
    from the stock module tree; expected and healthy.
  * **unresolved** — not in `vmlinux.symvers` and not exported by any `.ko` we
    have on disk. On a partial stock tree this is *usually a tooling artifact*:
    the symbol is exported by a module that was never extracted. It is reported
    loudly but is NOT fatal by default, because a partial tree would otherwise
    make a perfectly good kernel look broken. Use `--strict-missing` when you
    know your stock tree is complete (the tool tells you if it is not).

Only **CRC mismatches** are unconditionally fatal: a mismatch means the symbol
exists on both sides with different versions, which is exactly the condition that
makes a vendor module refuse to load.

Usage
-----
    verify-kernel-artifact.py OUT_DIR [--variant noksu-ds|noksu-ctrl]
                                  [--stock-dir DIR] [--required-crcs FILE]
                                  [--strict-missing] [--json-out FILE]

OUT_DIR must contain:  vmlinux.symvers  vmlinux.btf  config.built  build.log
--stock-dir must contain `required_crcs.txt` and, optionally, the unpacked
stock module tree under `ds-stock/{vendor,vendor_dlkm,system_dlkm}` used to
resolve symbols exported by a *stock module* rather than by vmlinux.

Exit code 0 = gate passed, 1 = gate failed, 2 = usage error.
"""

import argparse
import json
import os
import re
import subprocess
import sys

# ---------------------------------------------------------------------------
# Expected device invariants (Xiaomi Pad 7 Ultra / jinghu / XRING O1, GKI 6.18)
# ---------------------------------------------------------------------------
EXPECT_TASK_STRUCT_SIZE = 4736
EXPECT_TASK_STRUCT_SE_BYTE = 192
EXPECT_MODULE_SIZE = 1664
EXPECT_VA_BITS = 39

# Droidspaces `noksu-ds` variant requires all of these to be =y.
DS_REQUIRED_CONFIGS = [
    "SYSVIPC",
    "POSIX_MQUEUE",
    "IPC_NS",
    "PID_NS",
    "USER_NS",
    "TMPFS_XATTR",
    "TMPFS_POSIX_ACL",
    "NETFILTER_XT_MATCH_ADDRTYPE",
    "MACVLAN",
    "IP6_NF_NAT",
    "IP6_NF_TARGET_MASQUERADE",
]

# The `noksu-ctrl` control variant must NOT gain namespace support: it exists
# purely to prove that the build pipeline itself is CRC-neutral.
CTRL_FORBIDDEN_CONFIGS = ["PID_NS", "IPC_NS"]


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
def load_ko_exported_symbols(stock_dir):
    """Collect symbols exported by stock .ko modules.

    Inter-module dependencies (module A imports a symbol exported by module B)
    never appear in `vmlinux.symvers`, so they must be resolved from the stock
    module tree or they would be reported as false "MISSING".

    All three possible subtrees are scanned. `vendor` and `vendor_dlkm` hold the
    same files on jinghu, but scanning both is harmless and covers devices where
    they differ.
    """
    ko_syms = set()
    base = os.path.join(stock_dir, "ds-stock")
    for sub in ("vendor", "vendor_dlkm", "system_dlkm"):
        root = os.path.join(base, sub)
        if not os.path.isdir(root):
            continue
        for dirpath, _dirnames, filenames in os.walk(root):
            for fn in filenames:
                if not fn.endswith(".ko"):
                    continue
                path = os.path.join(dirpath, fn)
                try:
                    out = subprocess.check_output(
                        ["nm", "--defined-only", path],
                        text=True,
                        stderr=subprocess.DEVNULL,
                    )
                except (OSError, subprocess.CalledProcessError):
                    continue
                for line in out.splitlines():
                    parts = line.split()
                    if len(parts) >= 3 and parts[2].startswith("__ksymtab_"):
                        ko_syms.add(parts[2][len("__ksymtab_"):])
    return ko_syms


def stock_tree_coverage(stock_dir):
    """Report how complete the local stock module tree is.

    Compares the `.ko` files on disk against `/proc/modules` captured from the
    device (if present). A large gap means unresolved symbols are a tooling
    artifact, not a kernel problem — the tool says so instead of failing.
    """
    base = os.path.join(stock_dir, "ds-stock")
    on_disk = set()
    for sub in ("vendor", "vendor_dlkm", "system_dlkm"):
        root = os.path.join(base, sub)
        if not os.path.isdir(root):
            continue
        for _dirpath, _dirnames, filenames in os.walk(root):
            for fn in filenames:
                if fn.endswith(".ko"):
                    on_disk.add(fn[:-3])

    proc_modules = os.path.join(stock_dir, "proc_modules.txt")
    loaded = set()
    if os.path.exists(proc_modules):
        with open(proc_modules, "r", encoding="utf-8", errors="replace") as fh:
            for line in fh:
                parts = line.split()
                if parts:
                    loaded.add(parts[0])

    absent = sorted(loaded - on_disk) if loaded else []
    return {
        "modules_on_disk": len(on_disk),
        "modules_loaded": len(loaded),
        "loaded_without_ko": len(absent),
        "complete": bool(loaded) and not absent,
        "absent_sample": absent[:10],
    }


def parse_symvers(path):
    """Parse a `vmlinux.symvers` / `Module.symvers` file into {symbol: crc}."""
    syms = {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            parts = line.strip().split()
            if len(parts) >= 2:
                try:
                    crc = int(parts[0], 16)
                except ValueError:
                    continue
                syms[parts[1]] = crc
    return syms


def parse_required_crcs(path):
    """Parse `required_crcs.txt` (lines of `<symbol> <hex-crc>`)."""
    req = {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            parts = line.strip().split()
            if len(parts) == 2:
                try:
                    req[parts[0]] = int(parts[1], 16)
                except ValueError:
                    continue
    return req


def check_btf(btf_path):
    """Extract the kABI-sensitive struct facts from a raw BTF blob."""
    res = {
        "task_struct_size": None,
        "task_struct_se_byte": None,
        "module_size": None,
    }
    try:
        out = subprocess.check_output(
            ["bpftool", "btf", "dump", "file", btf_path],
            text=True,
            stderr=subprocess.DEVNULL,
        )
    except (OSError, subprocess.CalledProcessError) as exc:
        print(f"  [warn] bpftool failed on {btf_path}: {exc}")
        return res

    m_task = re.search(r"STRUCT 'task_struct' size=(\d+)", out)
    if m_task:
        res["task_struct_size"] = int(m_task.group(1))
    m_se = re.search(
        r"STRUCT 'task_struct'.*?'se' type_id=\d+ bits_offset=(\d+)", out, re.S
    )
    if m_se:
        res["task_struct_se_byte"] = int(m_se.group(1)) // 8
    m_mod = re.search(r"STRUCT 'module' size=(\d+)", out)
    if m_mod:
        res["module_size"] = int(m_mod.group(1))
    return res


def config_has(cfg_text, key):
    return f"CONFIG_{key}=y\n" in cfg_text


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
def main(argv=None):
    ap = argparse.ArgumentParser(
        description="Offline CRC + BTF + config verification gate for a GKI build.",
        formatter_class=argparse.ArgumentDefaultsHelpFormatter,
    )
    ap.add_argument("out_dir", help="build output dir (vmlinux.symvers, vmlinux.btf, config.built, build.log)")
    ap.add_argument("--variant", default="noksu-ds", choices=["noksu-ds", "noksu-ctrl"],
                    help="build variant to gate")
    ap.add_argument("--stock-dir", default=os.environ.get("STOCK_DIR", "stock"),
                    help="dir holding required_crcs.txt and ds-stock/{vendor_dlkm,system_dlkm}")
    ap.add_argument("--required-crcs", default=None,
                    help="explicit path to required_crcs.txt (overrides --stock-dir)")
    ap.add_argument("--json-out", default=None,
                    help="optional path to write the machine-readable result as JSON")
    ap.add_argument("--strict-missing", action="store_true",
                    help="treat unresolved symbols as fatal (use only with a complete stock tree)")
    args = ap.parse_args(argv)

    out_dir = args.out_dir
    stock_dir = args.stock_dir
    req_path = args.required_crcs or os.path.join(stock_dir, "required_crcs.txt")

    symvers_path = os.path.join(out_dir, "vmlinux.symvers")
    btf_path = os.path.join(out_dir, "vmlinux.btf")
    cfg_path = os.path.join(out_dir, "config.built")
    log_path = os.path.join(out_dir, "build.log")

    for p in (symvers_path, btf_path, cfg_path, req_path):
        if not os.path.exists(p):
            print(f"ERROR: required input not found: {p}", file=sys.stderr)
            return 2

    vmlinux_syms = parse_symvers(symvers_path)
    ko_syms = load_ko_exported_symbols(stock_dir)
    req = parse_required_crcs(req_path)
    coverage = stock_tree_coverage(stock_dir)

    # -- 1. CRC parity ------------------------------------------------------
    matched = 0
    in_ko = 0
    mismatched = []
    missing = []
    for sym, want_crc in sorted(req.items()):
        if sym in vmlinux_syms:
            if vmlinux_syms[sym] == want_crc:
                matched += 1
            else:
                mismatched.append((sym, want_crc, vmlinux_syms[sym]))
        elif sym in ko_syms:
            in_ko += 1
        else:
            missing.append((sym, want_crc))

    print(f"=== CRC Check ({args.variant}) ===")
    print(f"Required total : {len(req)}")
    print(f"vmlinux exact  : {matched}")
    print(f"inter-ko syms  : {in_ko}")
    print(f"MISMATCHED     : {len(mismatched)}   <- the only fatal class")
    print(f"unresolved     : {len(missing)}")
    for sym, want, got in mismatched[:20]:
        print(f"  MISMATCH {sym}: stock=0x{want:08x} built=0x{got:08x}")
    for sym, want in missing[:20]:
        print(f"  unresolved {sym}: stock=0x{want:08x}")

    # Explain unresolved symbols instead of silently failing on them.
    print("\n=== Stock Module Tree Coverage ===")
    print(f"  .ko on disk        = {coverage['modules_on_disk']}")
    print(f"  modules loaded     = {coverage['modules_loaded']}")
    print(f"  loaded w/o .ko     = {coverage['loaded_without_ko']}")
    print(f"  tree complete      = {coverage['complete']}")
    if coverage["absent_sample"]:
        print(f"  absent sample      = {', '.join(coverage['absent_sample'])}")

    if missing and not coverage["complete"]:
        print("  NOTE: the local stock module tree is INCOMPLETE, so unresolved symbols")
        print("        are most likely exported by modules that were never extracted.")
        print("        Re-extract the full vendor_dlkm/system_dlkm to confirm; until then")
        print("        they are reported but not fatal (MISMATCHED is the real gate).")

    # -- 2. BTF layout ------------------------------------------------------
    print("\n=== BTF Layout Check ===")
    btf = check_btf(btf_path)
    for key, val in btf.items():
        print(f"  {key} = {val}")
    btf_ok = (
        btf["task_struct_size"] == EXPECT_TASK_STRUCT_SIZE
        and btf["task_struct_se_byte"] == EXPECT_TASK_STRUCT_SE_BYTE
        and btf["module_size"] == EXPECT_MODULE_SIZE
    )
    print(f"  BTF_OK = {btf_ok}")

    # -- 3. Config & build-log assertions -----------------------------------
    print("\n=== Config & Log Check ===")
    with open(cfg_path, "r", encoding="utf-8", errors="replace") as fh:
        cfg_txt = fh.read()

    va_ok = (
        f"CONFIG_ARM64_VA_BITS={EXPECT_VA_BITS}\n" in cfg_txt
        and f"CONFIG_ARM64_VA_BITS_{EXPECT_VA_BITS}=y\n" in cfg_txt
    )
    ksu_off = "CONFIG_KSU=y\n" not in cfg_txt
    modv_ok = "CONFIG_MODVERSIONS=y\n" in cfg_txt
    if args.variant == "noksu-ds":
        variant_cfg_ok = all(config_has(cfg_txt, k) for k in DS_REQUIRED_CONFIGS)
    else:
        variant_cfg_ok = not any(config_has(cfg_txt, k) for k in CTRL_FORBIDDEN_CONFIGS)

    stable_log = False
    if os.path.exists(log_path):
        with open(log_path, "r", encoding="utf-8", errors="replace") as fh:
            stable_log = "KBUILD_GENDWARFKSYMS_STABLE=1" in fh.read()

    print(f"  VA{EXPECT_VA_BITS}={va_ok} KSU_OFF={ksu_off} MODVERSIONS={modv_ok} "
          f"VARIANT_CFG={variant_cfg_ok} STABLE_LOG={stable_log}")

    # Unresolved symbols are fatal only when the stock tree is provably complete
    # or when the operator explicitly asks for strictness.
    missing_fatal = args.strict_missing or coverage["complete"]

    passed = (
        len(mismatched) == 0
        and (not missing_fatal or len(missing) == 0)
        and btf_ok
        and va_ok
        and ksu_off
        and modv_ok
        and variant_cfg_ok
        and stable_log
    )

    result = {
        "variant": args.variant,
        "passed": passed,
        "required_total": len(req),
        "vmlinux_exact": matched,
        "inter_ko_symbols": in_ko,
        "mismatched": len(mismatched),
        "unresolved": len(missing),
        "missing_is_fatal": missing_fatal,
        "mismatched_symbols": [s for s, _w, _g in mismatched],
        "unresolved_symbols": [s for s, _w in missing],
        "stock_tree": coverage,
        "btf": btf,
        "btf_ok": btf_ok,
        "va_bits_ok": va_ok,
        "ksu_off": ksu_off,
        "modversions": modv_ok,
        "variant_config_ok": variant_cfg_ok,
        "gendwarfksyms_stable": stable_log,
    }

    if args.json_out:
        with open(args.json_out, "w", encoding="utf-8") as fh:
            json.dump(result, fh, indent=2)
            fh.write("\n")
        print(f"\nJSON report written to {args.json_out}")

    print(f"\n=== FINAL GATE: {'PASS' if passed else 'FAIL'} ===")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())

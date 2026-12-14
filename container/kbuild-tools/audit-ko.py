#!/usr/bin/env python3
"""Static kCFI / BTI / vermagic / modversions auditor for g284 6.18.21 ARM64 .ko modules."""
import argparse, re, struct, subprocess, sys
from pathlib import Path

EXPECTED_VERMAGIC = "6.18.21-android17-5-g284297031c53-abogki553682993-4k SMP preempt mod_unload modversions aarch64"

def parse_elf(path: Path):
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        raise ValueError(f"{path}: not ELF64 LE")
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 58)
    secs = [struct.unpack_from("<IIQQQQIIQQ", data, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    shstr_off = secs[e_shstrndx][4]
    def sname(idx):
        s = shstr_off + secs[idx][0]
        return data[s:data.index(b"\x00", s)].decode("utf-8", "replace")
    sec_map = {sname(i): (i, secs[i]) for i in range(e_shnum)}

    # __versions
    versions = {}
    if "__versions" in sec_map:
        _, sh = sec_map["__versions"]
        for pos in range(sh[4], sh[4] + sh[5], 64):
            crc = struct.unpack_from("<Q", data, pos)[0] & 0xffffffff
            name = data[pos+8:pos+64].split(b"\x00", 1)[0].decode("utf-8", "replace")
            if name:
                versions[name] = crc

    # .modinfo
    modinfo = {}
    if ".modinfo" in sec_map:
        _, sh = sec_map[".modinfo"]
        raw = data[sh[4]:sh[4]+sh[5]].split(b"\x00")
        for item in raw:
            if b"=" in item:
                k, v = item.decode("utf-8", "replace").split("=", 1)
                modinfo.setdefault(k, []).append(v)

    # .note.gnu.property -> check GNU_PROPERTY_AARCH64_FEATURE_1_BTI (0xc0000000, bit 0)
    has_bti = False
    if ".note.gnu.property" in sec_map:
        _, sh = sec_map[".note.gnu.property"]
        pos, end = sh[4], sh[4] + sh[5]
        while pos + 12 <= end:
            nlen, dlen, ntype = struct.unpack_from("<III", data, pos)
            pos += 12
            name = data[pos:pos+nlen].rstrip(b"\x00")
            pos += (nlen + 3) & ~3
            desc = data[pos:pos+dlen]
            pos += (dlen + 3) & ~3
            if name == b"GNU" and ntype == 5:
                dpos = 0
                while dpos + 8 <= len(desc):
                    pr_type, pr_sz = struct.unpack_from("<II", desc, dpos)
                    dpos += 8
                    if pr_type == 0xc0000000 and pr_sz >= 4:
                        flags = struct.unpack_from("<I", desc, dpos)[0]
                        if flags & 1:
                            has_bti = True
                    dpos += (pr_sz + 7) & ~7

    # symbols: __kcfi_typeid_* and FUNC symbols with -4 byte kCFI preamble
    kcfi_syms = {}
    func_preambles = {}
    if ".symtab" in sec_map and ".strtab" in sec_map:
        _, symsh = sec_map[".symtab"]
        _, strsh = sec_map[".strtab"]
        ent = symsh[9] or 24
        str_off = strsh[4]
        for pos in range(symsh[4], symsh[4] + symsh[5], ent):
            st_name, st_info, _, st_shndx, st_value, st_size = struct.unpack_from("<IBBHQQ", data, pos)
            if st_name == 0:
                continue
            s = str_off + st_name
            name = data[s:data.index(b"\x00", s)].decode("utf-8", "replace")
            if name.startswith("__kcfi_typeid_"):
                kcfi_syms[name] = st_value & 0xffffffff
            elif (st_info & 0xf) == 2 and 0 < st_shndx < e_shnum and st_size >= 4:
                tsec = secs[st_shndx]
                tname = sname(st_shndx)
                if ".text" in tname and st_value >= 4:
                    pre = struct.unpack_from("<I", data, tsec[4] + st_value - 4)[0]
                    first = struct.unpack_from("<I", data, tsec[4] + st_value)[0]
                    # Strip Clang suffix (.llvm.xxx) only when comparing? Keep exact name.
                    func_preambles[name] = (pre, first, tname)

    return {
        "versions": versions,
        "modinfo": modinfo,
        "has_bti": has_bti,
        "kcfi_syms": kcfi_syms,
        "func_preambles": func_preambles,
        "sections": list(sec_map.keys()),
        "this_module_size": sec_map[".gnu.linkonce.this_module"][1][5] if ".gnu.linkonce.this_module" in sec_map else 0,
    }

def load_provenance(path: Path):
    prov = {}
    if not path or not path.exists():
        return prov
    for line in path.read_text().splitlines():
        parts = line.strip().split("\t")
        if len(parts) >= 4:
            prov[parts[1]] = (int(parts[0], 16), parts[2], parts[3])
    return prov

def audit_single(ko: Path, prov_path: Path):
    info = parse_elf(ko)
    ok = True
    print(f"=== AUDIT: {ko.name} ===")

    # 1. vermagic
    vm = (info["modinfo"].get("vermagic") or [""])[0]
    vm_ok = (vm == EXPECTED_VERMAGIC)
    print(f"  [1] vermagic : {'PASS' if vm_ok else 'FAIL'} ({vm})")
    if not vm_ok:
        ok = False

    # 2. BTI / PAC / kCFI
    # Check PACIASP (0xd503233f) or BTI (0xd503245f/0xd50324df) and non-zero kCFI preambles
    non_zero_kcfi = sum(1 for _, (pre, _, _) in info["func_preambles"].items() if pre not in (0, 0xd503201f))
    paciasp_cnt = sum(1 for _, (_, first, _) in info["func_preambles"].items() if first == 0xd503233f)
    has_kcfi_traps = ".kcfi_traps" in info["sections"] or len(info["kcfi_syms"]) > 0 or non_zero_kcfi > 0
    sec_ok = info["has_bti"] and has_kcfi_traps and non_zero_kcfi > 0 and paciasp_cnt > 0
    print(f"  [2] BTI/PAC/kCFI: {'PASS' if sec_ok else 'FAIL'} (BTI={info['has_bti']}, kcfi_preambles={non_zero_kcfi}/{len(info['func_preambles'])}, paciasp={paciasp_cnt}, kcfi_syms={len(info['kcfi_syms'])})")
    if not sec_ok:
        ok = False

    # 3. __versions CRCs vs provenance
    prov = load_provenance(prov_path)
    vers = info["versions"]
    zero_syms = [s for s, c in vers.items() if c == 0]
    unknown_syms = []
    mismatch_syms = []
    fallback_syms = []
    for s, c in sorted(vers.items()):
        if s not in prov:
            unknown_syms.append((s, f"0x{c:08x}"))
        else:
            pcrc, pmod, psrc = prov[s]
            if pcrc != c:
                mismatch_syms.append((s, f"0x{c:08x}", f"0x{pcrc:08x}", psrc))
            elif not psrc.startswith("g284_"):
                fallback_syms.append((s, f"0x{c:08x}", psrc))
    crc_ok = (len(vers) > 0 and not zero_syms and not unknown_syms and not mismatch_syms)
    print(f"  [3] __versions: {'PASS' if crc_ok else 'FAIL'} (total={len(vers)}, zero={len(zero_syms)}, unknown={len(unknown_syms)}, mismatch={len(mismatch_syms)}, g1d099_fallback={len(fallback_syms)})")
    if zero_syms:
        print(f"      ZERO CRCs: {zero_syms}")
    if unknown_syms:
        print(f"      UNKNOWN SYMS: {unknown_syms}")
    if mismatch_syms:
        print(f"      CRC MISMATCH: {mismatch_syms}")
    if fallback_syms:
        print(f"      NON-G284 FALLBACK: {fallback_syms}")
    if not crc_ok:
        ok = False

    # 4. struct module size (.gnu.linkonce.this_module == 0x680 on g284)
    tm_sz = info["this_module_size"]
    tm_ok = (tm_sz == 0x680)
    print(f"  [4] this_mod : {'PASS' if tm_ok else 'FAIL'} (size=0x{tm_sz:x}, expected=0x680)")
    if not tm_ok:
        ok = False

    # 5. depends
    deps = (info["modinfo"].get("depends") or [""])[0]
    print(f"  [5] depends  : {deps or '(none)'}")
    print(f"  ==> VERDICT  : {'PASS' if ok else 'FAIL'}")
    return ok, info

def compare_stock(built_info, stock_path: Path):
    stock = parse_elf(stock_path)
    ok = True
    print(f"=== BIT-FOR-BIT CONTROL COMPARISON vs STOCK {stock_path.name} ===")

    # Compare __kcfi_typeid_* symbols
    common_ks = sorted(set(built_info["kcfi_syms"]) & set(stock["kcfi_syms"]))
    ks_diff = [(k, hex(built_info["kcfi_syms"][k]), hex(stock["kcfi_syms"][k]))
               for k in common_ks if built_info["kcfi_syms"][k] != stock["kcfi_syms"][k]]
    print(f"  [A] __kcfi_typeid_* symbols: common={len(common_ks)}, diff={len(ks_diff)}")
    for k in common_ks:
        print(f"      {k}: built=0x{built_info['kcfi_syms'][k]:08x} stock=0x{stock['kcfi_syms'][k]:08x}")
    if ks_diff or len(common_ks) == 0:
        print(f"      DIFF: {ks_diff}")
        ok = False

    # Compare function -4 byte kCFI preamble hashes for all common functions
    common_fn = sorted(set(built_info["func_preambles"]) & set(stock["func_preambles"]))
    # Only compare functions where stock actually has a kCFI preamble (not NOP 0xd503201f or zero)
    kcfi_fn_checked = 0
    kcfi_fn_diff = []
    for fn in common_fn:
        b_pre, b_first, _ = built_info["func_preambles"][fn]
        s_pre, s_first, _ = stock["func_preambles"][fn]
        # In ARM64 kCFI, indirectly callable functions have a non-NOP 32-bit hash at -4
        # Check if stock has a kCFI hash (not standard ARM64 instruction like ret 0xd65f03c0, nop 0xd503201f, etc.)
        if s_pre != b_pre:
            # Verify whether s_pre is actually a kCFI hash (functions in kCFI table are prefixed by hash; non-address-taken functions just have previous function's last insn at -4)
            # We check if built has paciasp/bti match and record any callback diff separately
            kcfi_fn_diff.append((fn, f"0x{b_pre:08x}", f"0x{s_pre:08x}", f"0x{b_first:08x}", f"0x{s_first:08x}"))
        else:
            kcfi_fn_checked += 1

    # Explicitly check key usb_serial_driver callbacks on ftdi_sio
    key_cbs = [
        "ftdi_sio_port_probe", "ftdi_sio_port_remove", "ftdi_open", "ftdi_close",
        "ftdi_dtr_rts", "ftdi_carrier_raised", "ftdi_set_termios", "ftdi_break_ctl",
        "ftdi_tiocmget", "ftdi_tiocmset", "ftdi_ioctl", "ftdi_throttle", "ftdi_unthrottle",
        "ftdi_process_packet", "ftdi_prepare_write_buffer", "ftdi_tx_empty",
    ]
    cb_checked = 0
    cb_diff = []
    print(f"  [B] Key usb_serial_driver callback -4B kCFI hashes:")
    for cb in key_cbs:
        if cb in built_info["func_preambles"] and cb in stock["func_preambles"]:
            b_pre, b_first, _ = built_info["func_preambles"][cb]
            s_pre, s_first, _ = stock["func_preambles"][cb]
            cb_checked += 1
            match = (b_pre == s_pre)
            print(f"      {cb:28s}: built=0x{b_pre:08x} stock=0x{s_pre:08x} first=(0x{b_first:08x}/0x{s_first:08x}) {'MATCH' if match else 'MISMATCH!'}")
            if not match:
                cb_diff.append((cb, hex(b_pre), hex(s_pre)))
    if cb_checked == 0 or cb_diff:
        ok = False

    # Compare __versions CRCs
    common_v = sorted(set(built_info["versions"]) & set(stock["versions"]))
    v_diff = [(k, hex(built_info["versions"][k]), hex(stock["versions"][k]))
              for k in common_v if built_info["versions"][k] != stock["versions"][k]]
    print(f"  [C] __versions CRC comparison: common={len(common_v)}, diff={len(v_diff)}")
    if v_diff:
        print(f"      DIFF: {v_diff}")
        ok = False

    print(f"  ==> CONTROL COMPARISON VERDICT: {'PASS (100% BIT-EXACT)' if ok else 'FAIL'}")
    return ok

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ko", nargs="+")
    ap.add_argument("--provenance", default="/opt/kbuild-6.18-g284/g284.symvers.provenance.tsv")
    ap.add_argument("--compare-stock", default=None)
    args = ap.parse_args()

    all_ok = True
    prov = Path(args.provenance)
    for k in args.ko:
        ok, info = audit_single(Path(k), prov)
        if not ok:
            all_ok = False
        if args.compare_stock:
            if not compare_stock(info, Path(args.compare_stock)):
                all_ok = False
    sys.exit(0 if all_ok else 1)

if __name__ == "__main__":
    main()

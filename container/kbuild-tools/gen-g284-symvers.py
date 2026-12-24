#!/usr/bin/env python3
import glob, struct, sys
from pathlib import Path

def parse_ko(path):
    data = Path(path).read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2 or data[5] != 1:
        return {}, {}
    e_shoff = struct.unpack_from("<Q", data, 40)[0]
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 58)
    secs = [struct.unpack_from("<IIQQQQIIQQ", data, e_shoff + i * e_shentsize) for i in range(e_shnum)]
    shstr_off = secs[e_shstrndx][4]
    def sec_name(idx):
        s = shstr_off + secs[idx][0]
        return data[s:data.index(b"\x00", s)].decode("utf-8", "replace")
    sec_by_name = {sec_name(i): (i, secs[i]) for i in range(e_shnum)}

    imports = {}
    if "__versions" in sec_by_name:
        _, sh = sec_by_name["__versions"]
        for pos in range(sh[4], sh[4] + sh[5], 64):
            crc = struct.unpack_from("<Q", data, pos)[0] & 0xffffffff
            raw = data[pos+8:pos+64].split(b"\x00", 1)[0].decode("utf-8", "replace")
            if raw:
                imports[raw] = crc

    exports = {}
    if ".symtab" in sec_by_name and ".strtab" in sec_by_name:
        _, symsh = sec_by_name[".symtab"]
        _, strsh = sec_by_name[".strtab"]
        ent = symsh[9] or 24
        str_off = strsh[4]
        for pos in range(symsh[4], symsh[4] + symsh[5], ent):
            st_name, _, _, st_shndx, st_value, _ = struct.unpack_from("<IBBHQQ", data, pos)
            if st_name == 0:
                continue
            s = str_off + st_name
            name = data[s:data.index(b"\x00", s)].decode("utf-8", "replace")
            if not name.startswith("__crc_"):
                continue
            sym = name[6:]
            if st_shndx == 0xfff1:
                crc, etype = st_value & 0xffffffff, "EXPORT_SYMBOL_GPL"
            elif 0 < st_shndx < e_shnum:
                tsec = secs[st_shndx]
                tname = sec_name(st_shndx)
                crc = struct.unpack_from("<I", data, tsec[4] + st_value)[0]
                etype = "EXPORT_SYMBOL_GPL" if "gpl" in tname else "EXPORT_SYMBOL"
            else:
                continue
            exports[sym] = (crc, etype)
    return imports, exports

def main():
    stage = Path(sys.argv[1])
    ko_root = Path(sys.argv[2])
    req_path = Path(sys.argv[3]) if len(sys.argv) > 3 else None
    g1d_path = Path(sys.argv[4]) if len(sys.argv) > 4 else None

    ko_paths = sorted(glob.glob(str(ko_root / "**/*.ko"), recursive=True))
    print(f"Scanning {len(ko_paths)} stock g284 .ko files...")

    mod_overrides = {
        "usbserial": "drivers/usb/serial/usbserial",
        "ftdi_sio": "drivers/usb/serial/ftdi_sio",
        "cdc-acm": "drivers/usb/class/cdc-acm",
        "usbnet": "drivers/net/usb/usbnet",
    }
    symvers = {}
    conflicts = []

    for p in ko_paths:
        mod = mod_overrides.get(Path(p).stem, Path(p).stem)
        _, exps = parse_ko(p)
        for sym, (crc, etype) in exps.items():
            if sym in symvers and symvers[sym][0] != crc:
                conflicts.append((sym, symvers[sym], (crc, mod, "ko_export")))
            symvers[sym] = (crc, mod, etype, "g284_ko_export")
    print(f"After stock .ko exports: {len(symvers)}")

    for p in ko_paths:
        imps, _ = parse_ko(p)
        for sym, crc in imps.items():
            if sym in symvers:
                if symvers[sym][0] != crc:
                    conflicts.append((sym, symvers[sym], (crc, "vmlinux", f"ko_import:{Path(p).name}")))
            else:
                symvers[sym] = (crc, "vmlinux", "EXPORT_SYMBOL_GPL", "g284_ko_import")
    print(f"After stock .ko imports: {len(symvers)} (conflicts={len(conflicts)})")

    req_added = 0
    if req_path and req_path.exists():
        for line in req_path.read_text().splitlines():
            parts = line.strip().split()
            if len(parts) >= 2 and parts[0].startswith("0x"):
                crc, sym = int(parts[0], 16), parts[1]
            elif len(parts) >= 2 and parts[1].startswith("0x"):
                sym, crc = parts[0], int(parts[1], 16)
            else:
                continue
            if sym in symvers:
                if symvers[sym][0] != crc:
                    conflicts.append((sym, symvers[sym], (crc, "vmlinux", "required_crcs")))
            else:
                symvers[sym] = (crc, "vmlinux", "EXPORT_SYMBOL_GPL", "g284_required_crcs")
                req_added += 1
    print(f"After required_crcs (+{req_added}): {len(symvers)} (conflicts={len(conflicts)})")

    g1d_added = 0
    g1d_diff = 0
    if g1d_path and g1d_path.exists():
        for line in g1d_path.read_text().splitlines():
            parts = line.strip().split("\t")
            if len(parts) < 4:
                continue
            crc = int(parts[0], 16)
            sym, mod, etype = parts[1], parts[2], parts[3]
            if len(parts) >= 5 and parts[4]:
                etype = etype + "\t" + parts[4]
            if sym in symvers:
                if symvers[sym][0] != crc:
                    g1d_diff += 1
            else:
                symvers[sym] = (crc, mod, etype, "g1d099_fallback")
                g1d_added += 1
    print(f"After g1d099 fallback (+{g1d_added}, g1d099-vs-g284 diffs skipped={g1d_diff}): {len(symvers)} total")
    if conflicts:
        print("CONFLICTS:", conflicts[:10])
        print(f"ERROR: {len(conflicts)} CRC conflict(s) detected; outputs written for inspection but exit status is non-zero", file=sys.stderr)

    out_sym = stage / "g284.Module.symvers"
    out_prov = stage / "g284.symvers.provenance.tsv"
    with out_sym.open("w") as f, out_prov.open("w") as fp:
        for sym in sorted(symvers):
            crc, mod, etype, src = symvers[sym]
            f.write(f"0x{crc:08x}\t{sym}\t{mod}\t{etype}\t\n" if "\t" not in etype else f"0x{crc:08x}\t{sym}\t{mod}\t{etype}\n")
            fp.write(f"0x{crc:08x}\t{sym}\t{mod}\t{src}\n")

    usb_syms = [s for s, v in symvers.items() if v[1] == "drivers/usb/serial/usbserial"]
    print(f"usbserial exported symbols: {len(usb_syms)}")
    for s in sorted(usb_syms)[:8]:
        print(f"  0x{symvers[s][0]:08x}  {s}")

    return 1 if conflicts else 0

if __name__ == "__main__":
    sys.exit(main())

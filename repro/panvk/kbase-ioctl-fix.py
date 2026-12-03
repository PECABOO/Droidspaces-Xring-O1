#!/usr/bin/env python3
"""Fix the one-off kbase ioctl number bug in JimVulkan/mali-panvk's shipped .so.

The fork hand-writes its own kbase backend (src/panfrost/lib/kmod/kbase_kmod.c) and gives
`union kbase_ioctl_cs_queue_group_create` an extra `uint64_t padding[9]`, so sizeof = 112 and
`_IOWR(0x80,58,...)` becomes 0xC070803A. The kernel kbase (r49p1-04eac0 on jinghu / Xiaomi Pad 7
Ultra) only whitelists 0xC028803A (size 40), 0xC078803A (1.6 legacy, size 120) and 0xC040803B
(nr 59), so the very first CSF ioctl is rejected with ENOTTY(25) and vkCreateDevice fails with
VK_ERROR_INITIALIZATION_FAILED. logcat shows it under the `MESA` tag:

    E MESA : kbase: CS_QUEUE_GROUP_CREATE failed (err=25)

The fix rewrites the immediate of the `movk w1,#0xc070,lsl#16` that builds the ioctl request:

    movk w1,#0xc070,lsl#16   ->  72 b8 0e 01     (0xC070803A)
    movk w1,#0xc028,lsl#16   ->  72 b8 05 01     (0xC028803A)

Both are AArch64 words; on disk they are little-endian, so the byte patterns are 01 0e b8 72 and
01 05 b8 72. The check compares words and prints them big-endian for readability.

File offset 0x10360f4 (vaddr 0x103a0f4) of libvulkan_panfrost.so in
mali-panvk-27.0.0-devel-r10.zip. Verify with: python3 kbase-ioctl-fix.py <so> --check
"""
import sys

OFF = 0x10360F4
OLD = (0x72B80E01).to_bytes(4, "little")  # movk w1,#0xc070,lsl#16  (file bytes: 01 0e b8 72)
NEW = (0x72B80501).to_bytes(4, "little")  # movk w1,#0xc028,lsl#16  (file bytes: 01 05 b8 72)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    path = sys.argv[1]
    check = "--check" in sys.argv[2:]
    with open(path, "rb") as fh:
        blob = bytearray(fh.read())
    cur = bytes(blob[OFF:OFF + 4])
    if cur == NEW:
        print(f"{path}: already patched ({NEW.hex()})")
        return 0
    if cur != OLD:
        print(f"{path}: unexpected bytes {cur.hex()} at 0x{OFF:x} (not {OLD.hex()})")
        return 1
    if check:
        print(f"{path}: needs the patch ({OLD.hex()} -> {NEW.hex()} at 0x{OFF:x})")
        return 0
    blob[OFF:OFF + 4] = NEW
    with open(path, "wb") as fh:
        fh.write(blob)
    print(f"{path}: patched {OLD.hex()} -> {NEW.hex()} at 0x{OFF:x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

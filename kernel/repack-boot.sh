#!/usr/bin/env bash
# repack-boot.sh — replace the kernel inside a stock `boot.img` with a freshly
# built GKI `Image`, without touching the ramdisk (which lives in init_boot on
# this platform) and without letting magiskboot's kernel/kernel_dtb split
# corrupt the payload.
#
# WHY THIS SCRIPT EXISTS
# ----------------------
# On GKI 6.18 the boot image's kernel payload is a single uncompressed arm64
# `Image` (kernel text plus appended FDTs, 43731456 B on jinghu). `magiskboot
# unpack` does not keep it whole: it heuristically splits the payload into
#
#     kernel      = 22482816 B
#     kernel_dtb  = 21248640 B
#
# and `KERNEL_SZ` = their sum. Both halves are required; the split point is an
# artifact of magiskboot's DTB scan, not a real boundary.
#
# That split creates two distinct ways to brick the boot image:
#
#   * `rm kernel_dtb` and repack the ORIGINAL `kernel`
#       -> KERNEL_SZ collapses to 22482816, the Image is TRUNCATED  -> bootloop
#
#   * write the new Image into `kernel` but LEAVE `kernel_dtb` in place
#       -> KERNEL_SZ becomes 43731456 + 21248640, payload DUPLICATED -> corrupt
#
# The only correct combination is BOTH: remove `kernel_dtb` AND install the
# complete Image as `kernel`. magiskboot then re-splits the new Image itself and
# `KERNEL_SZ` comes out right again.
#
# Because the split is lossless, the invariant that must hold after repacking is
#
#     sha256(cat kernel kernel_dtb) == sha256(Image)
#
# and that is exactly what this script verifies before it will emit an image.
#
# Usage
# -----
#   ./repack-boot.sh --stock boot_b.img --kernel out/Image --out new-boot.img
#
#   ./repack-boot.sh --stock boot_b.img --kernel out/Image --out new-boot.img \
#                    --magiskboot /path/to/magiskboot --keep-workdir
#
# Exit codes: 0 ok, 1 failure, 2 usage error.
set -euo pipefail

PROG=$(basename "$0")

die()  { printf '%s: error: %s\n' "$PROG" "$*" >&2; exit 1; }
usage() {
    sed -n '2,30p' "$0" | sed 's/^# \{0,1\}//'
    exit 2
}

STOCK_IMG=""
KERNEL_IMG=""
OUT_IMG=""
MAGISKBOOT="${MAGISKBOOT:-magiskboot}"
WORKDIR=""
KEEP_WORKDIR=0
EXPECTED_SHA256=""

while [ $# -gt 0 ]; do
    case "$1" in
        --stock)          STOCK_IMG=${2:?}; shift 2 ;;
        --kernel)         KERNEL_IMG=${2:?}; shift 2 ;;
        --out)            OUT_IMG=${2:?}; shift 2 ;;
        --magiskboot)     MAGISKBOOT=${2:?}; shift 2 ;;
        --workdir)        WORKDIR=${2:?}; shift 2 ;;
        --expect-sha256)  EXPECTED_SHA256=${2:?}; shift 2 ;;
        --keep-workdir)   KEEP_WORKDIR=1; shift ;;
        -h|--help)        usage ;;
        *) die "unknown argument: $1 (try --help)" ;;
    esac
done

[ -n "$STOCK_IMG" ]  || die "--stock is required"
[ -n "$KERNEL_IMG" ] || die "--kernel is required"
[ -n "$OUT_IMG" ]    || die "--out is required"

[ -f "$STOCK_IMG" ]  || die "stock boot image not found: $STOCK_IMG"
[ -f "$KERNEL_IMG" ] || die "kernel Image not found: $KERNEL_IMG"
command -v "$MAGISKBOOT" >/dev/null 2>&1 || [ -x "$MAGISKBOOT" ] \
    || die "magiskboot not executable: $MAGISKBOOT"

if [ -z "$WORKDIR" ]; then
    WORKDIR=$(mktemp -d "${TMPDIR:-/tmp}/repack-boot.XXXXXX")
    CLEAN_WORKDIR=1
else
    mkdir -p "$WORKDIR"
    CLEAN_WORKDIR=0
fi

cleanup() {
    if [ "$KEEP_WORKDIR" = "1" ]; then
        printf '== workdir kept: %s\n' "$WORKDIR"
        return
    fi
    if [ "${CLEAN_WORKDIR:-0}" = "1" ]; then
        rm -rf "$WORKDIR"
    fi
}
trap cleanup EXIT

say() { printf '== %s\n' "$*"; }
sha() { sha256sum "$1" | awk '{print $1}'; }

say "magiskboot: $("$MAGISKBOOT" --help 2>&1 | head -1 || true)"

# ---------------------------------------------------------------- 1. unpack
say "copying stock image into workdir"
cp -f "$STOCK_IMG" "$WORKDIR/boot.img"

say "unpacking"
( cd "$WORKDIR" && "$MAGISKBOOT" unpack boot.img ) || die "magiskboot unpack failed"

[ -f "$WORKDIR/kernel" ] || die "unpack produced no 'kernel' file — is this a boot image?"

# ------------------------------------------------- 2. drop the bogus kernel_dtb
# magiskboot split KERNEL_SZ into kernel + kernel_dtb using a DTB scan. For an
# uncompressed arm64 Image that split is lossless but arbitrary, and keeping
# BOTH halves while also replacing `kernel` would duplicate the payload. Remove
# kernel_dtb; the complete Image is installed as `kernel` in the next step and
# magiskboot re-derives the split itself.
if [ -f "$WORKDIR/kernel_dtb" ]; then
    say "removing kernel_dtb ($(stat -c %s "$WORKDIR/kernel_dtb") bytes) — the new Image carries its own FDTs"
    rm -f "$WORKDIR/kernel_dtb"
else
    say "no kernel_dtb present (nothing to strip)"
fi

say "original kernel size: $(stat -c %s "$WORKDIR/kernel") bytes"
say "new kernel size     : $(stat -c %s "$KERNEL_IMG") bytes"

# ---------------------------------------------------------------- 3. replace
say "installing new kernel"
cp -f "$KERNEL_IMG" "$WORKDIR/kernel"

NEW_SHA=$(sha "$WORKDIR/kernel")
say "staged kernel sha256: $NEW_SHA"

if [ -n "$EXPECTED_SHA256" ]; then
    if [ "$NEW_SHA" != "$EXPECTED_SHA256" ]; then
        die "kernel sha256 mismatch: expected $EXPECTED_SHA256, got $NEW_SHA"
    fi
    say "kernel sha256 matches --expect-sha256"
fi

# ----------------------------------------------------------------- 4. repack
say "repacking"
( cd "$WORKDIR" && "$MAGISKBOOT" repack boot.img ) || die "magiskboot repack failed"
[ -f "$WORKDIR/new-boot.img" ] || die "repack produced no new-boot.img"

say "verifying repacked payload round-trips"
VERIFY_DIR="$WORKDIR/verify"
rm -rf "$VERIFY_DIR"
mkdir -p "$VERIFY_DIR"
cp -f "$WORKDIR/new-boot.img" "$VERIFY_DIR/boot.img"
( cd "$VERIFY_DIR" && "$MAGISKBOOT" unpack boot.img >/dev/null 2>&1 ) \
    || die "could not re-unpack the repacked image"

[ -f "$VERIFY_DIR/kernel" ] || die "re-unpack produced no 'kernel' file"

# magiskboot re-splits the payload, so compare the CONCATENATION of its two
# halves against the Image we installed. Comparing only `kernel` would be wrong
# (it is a heuristic fragment), and comparing only sizes would miss corruption.
if [ -f "$VERIFY_DIR/kernel_dtb" ]; then
    BACK_SHA=$(cat "$VERIFY_DIR/kernel" "$VERIFY_DIR/kernel_dtb" | sha256sum | awk '{print $1}')
    BACK_DESC="kernel($(stat -c %s "$VERIFY_DIR/kernel")) + kernel_dtb($(stat -c %s "$VERIFY_DIR/kernel_dtb"))"
else
    BACK_SHA=$(sha "$VERIFY_DIR/kernel")
    BACK_DESC="kernel($(stat -c %s "$VERIFY_DIR/kernel"))"
fi

if [ "$BACK_SHA" != "$NEW_SHA" ]; then
    die "round-trip payload mismatch:
       staged   $NEW_SHA
       repacked $BACK_SHA  [$BACK_DESC]
       The repacked image does not contain the Image you supplied."
fi
say "round-trip OK: repacked payload sha256 == staged Image sha256"
say "  payload = $BACK_DESC"

# ------------------------------------------------------------------ 5. output
mkdir -p "$(dirname "$OUT_IMG")"
cp -f "$WORKDIR/new-boot.img" "$OUT_IMG"
chmod 644 "$OUT_IMG"

say "wrote $OUT_IMG"
printf '   size   : %s bytes\n' "$(stat -c %s "$OUT_IMG")"
printf '   sha256 : %s\n' "$(sha "$OUT_IMG")"
printf '   kernel : %s\n' "$NEW_SHA"

cat <<'EOF'

Next steps (device must already have a verified boot_b backup!):

  adb reboot bootloader
  fastboot flash boot_b new-boot.img
  fastboot reboot

Rollback:
  fastboot flash boot_b boot_b.stock.img

EOF

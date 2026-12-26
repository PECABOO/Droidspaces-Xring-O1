#!/system/bin/sh
# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# Manual loader for audited g284 USB-to-serial LKM modules (ch341/cp210x/pl2303).
# Intentionally NOT hooked into service.sh; run manually via Termux su or ADB.
set -eu

EXPECTED_REL="6.18.21-android17-5-g284297031c53-abogki553682993-4k"
KO_DIR="/data/adb/u2604-mali-host/ko"
STOCK_DIR="/system_dlkm/flatten/lib/modules"
CMD="${1:-load}"

REL="$(uname -r)"
if [ "$REL" != "$EXPECTED_REL" ]; then
    echo "REFUSED: kernel release '$REL' != '$EXPECTED_REL'" >&2
    exit 1
fi

is_loaded() {
    grep -q "^$1 " /proc/modules
}

do_load() {
    for s in usbserial ftdi_sio; do
        if ! is_loaded "$s" && [ -f "$STOCK_DIR/$s.ko" ]; then
            insmod "$STOCK_DIR/$s.ko"
        fi
    done
    for m in ch341 cp210x pl2303; do
        if ! is_loaded "$m"; then
            insmod "$KO_DIR/$m.ko"
        fi
    done
    echo "Loaded USB-serial modules:"
    lsmod | grep -E "^(cdc_acm|usbserial|ftdi_sio|ch341|cp210x|pl2303) " || true
}

do_unload() {
    for m in pl2303 cp210x ch341; do
        if is_loaded "$m"; then
            rmmod "$m"
        fi
    done
    echo "Unloaded custom USB-serial modules. Remaining:"
    lsmod | grep -E "^(cdc_acm|usbserial|ftdi_sio|ch341|cp210x|pl2303) " || true
}

do_status() {
    echo "Kernel: $REL"
    lsmod | grep -E "^(cdc_acm|usbserial|ftdi_sio|ch341|cp210x|pl2303) " || echo "(none loaded)"
}

case "$CMD" in
    load)   do_load ;;
    unload) do_unload ;;
    status) do_status ;;
    *)      echo "Usage: $0 [load|unload|status]" >&2; exit 2 ;;
esac

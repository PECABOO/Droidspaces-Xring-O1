# SPDX-License-Identifier: LicenseRef-MITNC-1.0
# shellcheck shell=sh
# u2604-vaapi.sh - select the T74 Phase 2 pure-userspace u2604 VA-API driver
# when the ARM64 driver library is installed in the container.
if [ -z "${LIBVA_DRIVER_NAME:-}" ] && \
   [ -r /usr/lib/aarch64-linux-gnu/dri/u2604_drv_video.so ]; then
    export LIBVA_DRIVER_NAME=u2604
fi

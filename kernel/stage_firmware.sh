#!/bin/bash
# Copy a linux-firmware tree into the source tree (Soong refuses PRODUCT_COPY_FILES from outside it),
# and stage Broadcom b43 firmware (omitted by linux-firmware) so Broadcom BCM4331 Wi-Fi on
# MacBookPro10,1 works out of the box in the live ISO and installed system.
#   device/pc/pc_x86_64/kernel/stage_firmware.sh [SRC]   (default SRC: the build host's /lib/firmware)
# Output: vendor/pc/firmware (local, not in git), the default PC_FIRMWARE_DIR of device.mk.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../../../.." && pwd)
SRC=${1:-/lib/firmware}
DEST=${PC_FIRMWARE_OUT:-$TOP/vendor/pc/firmware}

mkdir -p "$DEST"
if command -v rsync >/dev/null 2>&1; then
    rsync -a --delete "$SRC"/ "$DEST"/
else
    rm -rf "$DEST"/*
    cp -a "$SRC"/. "$DEST"/
fi

if [ "${PC_SKIP_B43_FIRMWARE:-0}" != "1" ] && [ ! -f "$DEST/b43/ucode29_mimo.fw" ]; then
    "$HERE/../firmware/fetch_b43_firmware.sh" "$DEST"
fi

echo "firmware: $(find "$DEST" -type f | wc -l) files staged in $DEST"

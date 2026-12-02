#!/bin/bash
# Optional out-of-tree Broadcom STA (wl.ko) builder for Linux 7.2 (5 GHz BCM4331 / BCM4360).
#
# Stock MacBookPro10,1 (BCM4331 [14e4:4331]) works out of the box and across official upstream OTAs
# using the in-tree signed b43 driver + /vendor/firmware/b43 (staged by stage_firmware.sh).
# Builders who compile a custom kernel and also want 5 GHz on BCM4331 or upgraded BCM4360 [14e4:43a0]
# cards can set PC_BUILD_BROADCOM_WL=1 when running build_kernel.sh. Notice that official upstream OTA
# kernel updates replace /vendor/lib/modules with upstream's modules, where pc-mbp101.sh automatically
# falls back to b43 so Wi-Fi stays working.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../../../.." && pwd)
OUT=${KERNEL_OUT:-$TOP/out/kernel-pc}
CLANG=${KERNEL_CLANG:-$TOP/prebuilts/clang/host/linux-x86/clang-r596125/bin}
SIGNING_KEY=$(python3 "$HERE/../secureboot/secureboot.py" kernel-key --top "$TOP")

WL_REPO=${BROADCOM_STA_REPO:-https://github.com/Nitrux/broadcom-sta-dkms.git}
WL_COMMIT=${BROADCOM_STA_COMMIT:-f6d99341f1da07ad612a7c3d4cda11bfd40d54b1}
WORK=$OUT/broadcom-sta-src

rm -rf "$WORK"
git clone -q "$WL_REPO" "$WORK"
git -C "$WORK" checkout -q "$WL_COMMIT"

SRC="$WORK/usr/src/broadcom-sta-6.30.223.271"
patch -d "$SRC" -p1 --forward < "$HERE/../firmware/wl-failed-roam-disconnect.patch"
grep -q 'BRCM_WLAN_IFNAME wlan%d' "$SRC/src/wl/sys/wl_linux.c"

KREL=$(cat "$OUT/include/config/kernel.release")
MOD_ROOT=${1:-$OUT/modules-install}
DEST_DIR="$MOD_ROOT/lib/modules/$KREL/extra"

env PATH="$CLANG:$PATH" KBUILD_MODPOST_WARN=1 make -C "$OUT" M="$SRC" LLVM=1 -j"$(nproc)" modules
mkdir -p "$DEST_DIR"
cp "$SRC/wl.ko" "$DEST_DIR/wl.ko"
"$OUT/scripts/sign-file" sha256 "$SIGNING_KEY" "$SIGNING_KEY" "$DEST_DIR/wl.ko"
depmod -b "$MOD_ROOT" "$KREL"

echo "broadcom-wl: signed wl.ko installed in $DEST_DIR/wl.ko ($KREL)"

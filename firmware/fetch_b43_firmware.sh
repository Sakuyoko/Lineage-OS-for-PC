#!/bin/bash
# Fetch and extract Broadcom b43 firmware (microcode 784.2, including HT-PHY r29 for BCM4331
# [14e4:4331] in MacBookPro10,1) for staging into /vendor/firmware/b43 and the persistent OTA addon.
#
#   device/pc/pc_x86_64/firmware/fetch_b43_firmware.sh [OUT_DIR]
#
# Output: ${OUT_DIR}/b43/*.fw (default: $TOP/out/firmware-b43/b43).
# Linux's linux-firmware package omits b43/ because Broadcom does not allow redistributing the raw
# extracted blobs, while upstream's fedora-7.2.config already builds CONFIG_B43=m, CONFIG_B43_BCMA=y
# and CONFIG_B43_PHY_HT=y. Extracting b43/ at ISO/addon build time makes stock MacBookPro10,1 Wi-Fi
# work out of the box and survive official upstream kernel/system OTA updates.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
if [ -d "$HERE/../../../.." ] && [ -f "$HERE/../../../../build/envsetup.sh" ]; then
    TOP=$(cd "$HERE/../../../.." && pwd)
else
    TOP=$(cd "$HERE/.." && pwd)
fi

OUT=${1:-${PC_B43_FIRMWARE_DIR:-$TOP/out/firmware-b43}}

WL_SHA256=${B43_WL_SHA256:-a07c3b6b277833c7dbe61daa511f908cd66c5e2763eb7a0859abc36cd9335c2d}
WL_URLS=(
    "${B43_WL_URL:-https://github.com/asylumlinux/brcwl/raw/main/broadcom-wl-6.30.163.46.tar.bz2}"
    "https://mirror2.openwrt.org/sources/broadcom-wl-6.30.163.46.tar.bz2"
)

FWCUTTER_SHA256=${B43_FWCUTTER_SHA256:-d6ea85310df6ae08e7f7e46d8b975e17fc867145ee249307413cfbe15d7121ce}
FWCUTTER_URLS=(
    "${B43_FWCUTTER_URL:-https://github.com/minios-linux/b43-firmware/raw/master/b43-fwcutter_019.orig.tar.bz2}"
    "https://bues.ch/b43/fwcutter/b43-fwcutter-019.tar.bz2"
)

# Exact SHA-256 pins of the extracted BCM4331 HT-PHY r29 firmware files.
UCODE29_SHA256="df16911e9ec2ae2173bcdea06e49977b544ba666222c5e5fab5be0cca47bce03"
HT0INIT29_SHA256="1ee846e61c27505bc55d68bd1ff8155affc2771eb8244d935d329ed8c08ad764"
HT0BSINIT29_SHA256="c45a240b9bb97df9f99550abe4a2904908931c5266cf7874869e8cdf6db8a7c5"

verify_extracted() {
    local dir="$1"
    [ -f "$dir/b43/ucode29_mimo.fw" ] || return 1
    [ -f "$dir/b43/ht0initvals29.fw" ] || return 1
    [ -f "$dir/b43/ht0bsinitvals29.fw" ] || return 1
    printf '%s  %s\n%s  %s\n%s  %s\n' \
        "$UCODE29_SHA256" "$dir/b43/ucode29_mimo.fw" \
        "$HT0INIT29_SHA256" "$dir/b43/ht0initvals29.fw" \
        "$HT0BSINIT29_SHA256" "$dir/b43/ht0bsinitvals29.fw" | sha256sum -c --quiet 2>/dev/null
}

if verify_extracted "$OUT"; then
    echo "b43 firmware: $OUT/b43 (cached, verified)"
    exit 0
fi

download_verified() {
    local dest="$1"
    local expected_sha="$2"
    shift 2
    for url in "$@"; do
        [ -n "$url" ] || continue
        if curl -sSfL --connect-timeout 15 --retry 2 -o "$dest" "$url" 2>/dev/null; then
            if printf '%s  %s\n' "$expected_sha" "$dest" | sha256sum -c --quiet 2>/dev/null; then
                return 0
            fi
        fi
    done
    return 1
}

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

WL_ARCHIVE="$WORK/broadcom-wl-6.30.163.46.tar.bz2"
if [ -n "${B43_WL_TARBALL:-}" ] && [ -f "${B43_WL_TARBALL}" ]; then
    cp "${B43_WL_TARBALL}" "$WL_ARCHIVE"
    printf '%s  %s\n' "$WL_SHA256" "$WL_ARCHIVE" | sha256sum -c --quiet
else
    download_verified "$WL_ARCHIVE" "$WL_SHA256" "${WL_URLS[@]}" || {
        echo "error: failed to download or verify broadcom-wl-6.30.163.46.tar.bz2" >&2
        exit 1
    }
fi

FWCUTTER_BIN=$(command -v b43-fwcutter || true)
if [ -z "$FWCUTTER_BIN" ]; then
    CC_BIN=${CC:-$(command -v cc || command -v gcc || true)}
    [ -n "$CC_BIN" ] || { echo "error: need b43-fwcutter or a C compiler (cc/gcc)" >&2; exit 1; }
    FWC_ARCHIVE="$WORK/b43-fwcutter-019.tar.bz2"
    if [ -n "${B43_FWCUTTER_TARBALL:-}" ] && [ -f "${B43_FWCUTTER_TARBALL}" ]; then
        cp "${B43_FWCUTTER_TARBALL}" "$FWC_ARCHIVE"
        printf '%s  %s\n' "$FWCUTTER_SHA256" "$FWC_ARCHIVE" | sha256sum -c --quiet
    else
        download_verified "$FWC_ARCHIVE" "$FWCUTTER_SHA256" "${FWCUTTER_URLS[@]}" || {
            echo "error: failed to download or verify b43-fwcutter-019.tar.bz2" >&2
            exit 1
        }
    fi
    mkdir -p "$WORK/fwcutter-src"
    tar -xjf "$FWC_ARCHIVE" -C "$WORK/fwcutter-src"
    SRC_DIR=$(find "$WORK/fwcutter-src" -maxdepth 2 -name fwcutter.c -printf '%h\n' | head -1)
    make -s -C "$SRC_DIR" CC="$CC_BIN"
    FWCUTTER_BIN="$SRC_DIR/b43-fwcutter"
fi

mkdir -p "$WORK/wl" "$WORK/extracted"
tar -xjf "$WL_ARCHIVE" -C "$WORK/wl"
APSTA_OBJ=$(find "$WORK/wl" -type f \( -name '*.wl_apsta.o' -o -name 'wl_apsta.o' \) | head -1)
[ -n "$APSTA_OBJ" ] || { echo "error: wl_apsta.o not found in archive" >&2; exit 1; }

"$FWCUTTER_BIN" -w "$WORK/extracted" "$APSTA_OBJ" >/dev/null
verify_extracted "$WORK/extracted" || {
    echo "error: extracted b43 HT-PHY r29 firmware failed SHA-256 verification" >&2
    exit 1
}

mkdir -p "$OUT"
rm -rf "$OUT/b43"
cp -a "$WORK/extracted/b43" "$OUT/b43"
chmod 0755 "$OUT/b43"
chmod 0644 "$OUT/b43"/*.fw
echo "b43 firmware: $OUT/b43 ($(ls -1 "$OUT/b43"/*.fw | wc -l) files, BCM4331 HT-PHY r29 verified)"

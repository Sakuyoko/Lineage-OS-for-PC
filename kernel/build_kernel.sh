#!/bin/bash
# Build the PC kernel: Fedora's config + Android's android-base.config + pc.config, with AOSP's clang.
#   device/pc/pc_x86_64/kernel/build_kernel.sh [config|all]   (run from the top of the Lineage tree)
# Output: $KERNEL_OUT (out/kernel-pc): arch/x86/boot/bzImage and modules-install/lib/modules/<release>.
# Modules are signed with the builder's Secure Boot key: $PC_SECUREBOOT_KEYS/pc-secureboot.pem
# (secureboot/make_keys.sh); the build stops when it is missing. build_iso.py signs bzImage itself.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../../../.." && pwd)
SIGNING_KEY=$(python3 "$HERE/../secureboot/secureboot.py" kernel-key --top "$TOP")
SRC=${KERNEL_SRC:-$TOP/kernel/pc}
OUT=${KERNEL_OUT:-$TOP/out/kernel-pc}
CLANG=${KERNEL_CLANG:-$TOP/prebuilts/clang/host/linux-x86/clang-r596125/bin}
REQUIRED=${KERNEL_ANDROID_BASE:-$TOP/kernel/configs/b/android-6.12/android-base.config}
JOBS=${KERNEL_JOBS:-$(nproc)}
# Who built it, as /proc/version and Settings > About show it: the builder's git name as a user name
# (no spaces, lower case), on "lineage-pc".
export KBUILD_BUILD_USER=${KBUILD_BUILD_USER:-$( (git config user.name || id -un) | tr -d ' ' | tr '[:upper:]' '[:lower:]')}
export KBUILD_BUILD_HOST=${KBUILD_BUILD_HOST:-lineage-pc}
# The release is the version plus CONFIG_LOCALVERSION only: kernel/patches/ leave the tree modified,
# and an unset LOCALVERSION makes setlocalversion append "-dirty".
export LOCALVERSION=
MAKE=(make -C "$SRC" O="$OUT" LLVM=1 PATH="$CLANG:$PATH")

mkdir -p "$OUT"
# Our fixes on top of upstream (kernel/patches/*.patch), each applied once.
for patch in "$HERE"/patches/*.patch; do
    git -C "$SRC" apply --reverse --check "$patch" 2>/dev/null || git -C "$SRC" apply "$patch"
done

# Microsoft Surface support from linux-surface (external/linux-surface, our fork of
# github.com/linux-surface/linux-surface), its patch sets for this kernel version: the IPTS and ITHC
# touch screens, Marvell Wi-Fi and Bluetooth quirks, the Surface Aggregator's RTC and devices, buttons,
# Type Cover, shutdown and GPE quirks. They act on Surface hardware only. Left out: secureboot (its NX
# revert does nothing with CONFIG_EFI_DXE_MEM_ATTRIBUTES, and Android does not hibernate) and cameras
# (no camera HAL for IPU3, and it changes ACPI device enumeration on every PC).
SURFACE=${KERNEL_SURFACE_PATCHES:-$TOP/external/linux-surface/patches/7.2}
SURFACE_SETS=(surface3 mwifiex ath10k ipts ithc surface-sam surface-sam-over-hid surface-button
    surface-typecover surface-shutdown surface-gpe amd-gpio hid-surface)
SURFACE_FILES=()
for set in "${SURFACE_SETS[@]}"; do
    found=("$SURFACE"/[0-9][0-9][0-9][0-9]-"$set".patch)
    [[ -f ${found[0]} ]] || { echo "build_kernel: no linux-surface patch set $set in $SURFACE" >&2; exit 1; }
    SURFACE_FILES+=("${found[0]}")
done
surface_series() { cat "${SURFACE_FILES[@]}"; }
# Upstream's copy of each file the series touches, with the whole series on top, in folder $1. Later
# sets change lines earlier ones changed, which `git apply --reverse --check` cannot follow: the series
# counts as applied when the source tree's files match these. Our own patches touch none of these files.
surface_expected() {
    local file
    surface_series | git apply --numstat | cut -f3 | sort -u | while read -r file; do
        git -C "$SRC" cat-file -e "HEAD:$file" 2>/dev/null || continue
        mkdir -p "$1/$(dirname "$file")"
        git -C "$SRC" show "HEAD:$file" > "$1/$file"
    done
    surface_series | (cd "$1" && GIT_CEILING_DIRECTORIES=$(dirname "$1") git apply --whitespace=nowarn)
}
surface_applied() {
    local file
    while read -r file; do
        cmp -s "$1/$file" "$SRC/$file" || return 1
    done < <(cd "$1" && find . -type f)
}
EXPECTED=$OUT/surface-patched
rm -rf "$EXPECTED"
mkdir -p "$EXPECTED"
surface_expected "$EXPECTED"
surface_applied "$EXPECTED" || surface_series | git -C "$SRC" apply --whitespace=nowarn
rm -rf "$EXPECTED"
python3 "$HERE/kconfig.py" signing "$OUT/signing.config" "$SIGNING_KEY"
python3 "$HERE/kconfig.py" merge "$OUT/.config" "$HERE/fedora-7.2.config" "$REQUIRED" "$HERE/pc.config" \
    "$OUT/signing.config"
env PATH="$CLANG:$PATH" "${MAKE[@]}" olddefconfig >/dev/null
python3 "$HERE/kconfig.py" check "$REQUIRED" "$OUT/.config" "$HERE/not-applicable.txt"
# Our own fragment too: a dependency can silently turn a =y into =m.
python3 "$HERE/kconfig.py" check "$HERE/pc.config" "$OUT/.config"
python3 "$HERE/kconfig.py" check "$OUT/signing.config" "$OUT/.config"
[[ ${1:-all} == config ]] && exit 0
env PATH="$CLANG:$PATH" "${MAKE[@]}" -j"$JOBS" bzImage modules
rm -rf "$OUT/modules-install"
env PATH="$CLANG:$PATH" "${MAKE[@]}" INSTALL_MOD_PATH="$OUT/modules-install" INSTALL_MOD_STRIP=1 modules_install >/dev/null
if [[ "${PC_BUILD_BROADCOM_WL:-0}" == "1" ]]; then
    "$HERE/build_broadcom_wl.sh" "$OUT/modules-install"
fi
echo "kernel: $OUT/arch/x86/boot/bzImage ($("${MAKE[@]}" -s kernelrelease))"

#!/system/bin/sh
# Seeds /vendor/etc/mbp101/00-mbp101.img into <install_folder>/addons/00-mbp101.img on the installed
# system partition so MacBookPro10,1 drivers, b43 Wi-Fi firmware, GPU power-off and policies survive
# official upstream OTA updates (https://raw.githubusercontent.com/mateusseiboth/lineage-pc-updates/main/updates.json).
#
# Why this works:
#   1. PcInstaller's commit_update() replaces system.img, kernel and initrd.img and clears patches/,
#      while preserving <install_folder>/addons/*.img untouched.
#   2. Upstream's own initrd (pc-init) automatically mounts every <install_folder>/addons/*.img
#      as an overlayfs lowerdir above the new system.img on every installed boot.

PROCFS=${MBP_PROCFS:-/proc}
DEV_BLOCK=${MBP_DEV_BLOCK:-/dev/block}
ADDON_SRC=${MBP_ADDON_SRC:-/vendor/etc/mbp101/00-mbp101.img}
ADDON_NAME="00-mbp101.img"
KMSG=${MBP_KMSG:-/dev/kmsg}

log() {
    if [ -w "$KMSG" ] || [ -n "${MBP_KMSG:-}" ]; then
        echo "pc-mbp101-ota: $*" >> "$KMSG" 2>/dev/null || true
    fi
}

[ -f "$ADDON_SRC" ] || exit 0
[ -r "$PROCFS/cmdline" ] || exit 0

cmdline=$(cat "$PROCFS/cmdline" 2>/dev/null || echo "")
src_folder=""
install_id=""
is_live=0

for tok in $cmdline; do
    case "$tok" in
        pc.live=1) is_live=1 ;;
        pc.src=*)  src_folder=${tok#pc.src=} ;;
        pc.id=*)   install_id=${tok#pc.id=} ;;
    esac
done

# Live USB/ISO boots have no installed target partition yet.
[ "$is_live" = "1" ] && exit 0
src_folder=${src_folder#/}
[ -n "$src_folder" ] || exit 0

install_into_root() {
    # $1 = mounted filesystem root containing $src_folder/system.img
    target_root="$1/$src_folder"
    [ -f "$target_root/system.img" ] || return 1
    if [ -n "$install_id" ] && [ ! -f "$target_root/install-$install_id.id" ]; then
        return 1
    fi

    mkdir -p "$target_root/addons" || return 1
    dest="$target_root/addons/$ADDON_NAME"
    # Never overwrite an existing addons/00-mbp101.img (which may be a newer user-installed addon pack)
    # unless MBP_FORCE_ADDON_SYNC=1 is explicitly set.
    if [ -f "$dest" ] && [ "${MBP_FORCE_ADDON_SYNC:-0}" != "1" ]; then
        log "$src_folder/addons/$ADDON_NAME already present; keeping installed addon"
        return 0
    fi

    tmp="$dest.tmp.$$"
    if cp "$ADDON_SRC" "$tmp" && chmod 0644 "$tmp" && sync && mv -f "$tmp" "$dest"; then
        sync
        log "installed persistent OTA addon $src_folder/addons/$ADDON_NAME"
        return 0
    fi
    rm -f "$tmp" 2>/dev/null || true
    return 1
}

# Test mode: MBP_INSTALL_PART_DIR points directly at a directory representing the install partition.
if [ -n "${MBP_INSTALL_PART_DIR:-}" ]; then
    install_into_root "$MBP_INSTALL_PART_DIR"
    exit $?
fi

mnt_dir="/mnt/vendor/mbp101-persist.$$"
mkdir -p "$mnt_dir" 2>/dev/null || exit 0
cleanup() {
    umount "$mnt_dir" 2>/dev/null || true
    rmdir "$mnt_dir" 2>/dev/null || true
}
trap cleanup EXIT

for bdev in "$DEV_BLOCK"/nvme*n*p* "$DEV_BLOCK"/sd*[0-9] "$DEV_BLOCK"/vd*[0-9] "$DEV_BLOCK"/mmcblk*p*; do
    [ -b "$bdev" ] || continue
    if mount -o rw,noatime "$bdev" "$mnt_dir" 2>/dev/null; then
        if install_into_root "$mnt_dir"; then
            umount "$mnt_dir" 2>/dev/null || true
            rmdir "$mnt_dir" 2>/dev/null || true
            trap - EXIT
            exit 0
        fi
        umount "$mnt_dir" 2>/dev/null || true
    fi
done

exit 0

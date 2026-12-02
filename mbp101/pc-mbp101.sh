#!/system/bin/sh
# Hardware enablement and policy optimizer for Apple MacBook Pro 15-inch Retina Early 2013
# (MacBookPro10,1: Ivy Bridge Core i7, 16 GB DDR3L RAM, 512 GB SATA SSD, Intel HD 4000 +
# NVIDIA GeForce GT 650M behind apple-gmux, Broadcom BCM4331 Wi-Fi, Cirrus Logic CS4206 HDA).
#
# Subcommands:
#   early-init | modprobe | drivers | audio | wakeup | charge-limit | post-boot | status
#
# On any non-MacBookPro10,1 PC this script exits 0 without touching hardware or properties.

SYSFS=${MBP_SYSFS:-/sys}
DEVFS=${MBP_DEVFS:-/dev}
PROCFS=${MBP_PROCFS:-/proc}
EFIVARS=${MBP_EFIVARS:-$SYSFS/firmware/efi/efivars}
DEBUGFS=${MBP_DEBUGFS:-$SYSFS/kernel/debug}
VENDOR_DIR=${MBP_VENDOR_DIR:-/vendor}
KMSG=${MBP_KMSG:-/dev/kmsg}

GPU_PREFS_VAR="gpu-power-prefs-fa4ce28d-b62f-4c99-9cc3-6815686e30f9"

log() {
    if [ -w "$KMSG" ] || [ -n "${MBP_KMSG:-}" ]; then
        echo "pc-mbp101: $*" >> "$KMSG" 2>/dev/null || true
    fi
}

prop_get() {
    if [ -n "${MBP_CMD_GETPROP:-}" ]; then
        "$MBP_CMD_GETPROP" "$1" "$2"
    elif command -v getprop >/dev/null 2>&1; then
        val=$(getprop "$1" 2>/dev/null)
        [ -n "$val" ] && printf '%s\n' "$val" || printf '%s\n' "${2:-}"
    else
        printf '%s\n' "${2:-}"
    fi
}

prop_set() {
    if [ -n "${MBP_CMD_SETPROP:-}" ]; then
        "$MBP_CMD_SETPROP" "$1" "$2"
    elif command -v setprop >/dev/null 2>&1; then
        setprop "$1" "$2" 2>/dev/null || true
    fi
}

run_modprobe() {
    if [ -n "${MBP_CMD_MODPROBE:-}" ]; then
        "$MBP_CMD_MODPROBE" "$@" 2>/dev/null || true
    elif [ -x "$VENDOR_DIR/bin/modprobe" ]; then
        "$VENDOR_DIR/bin/modprobe" -d "$VENDOR_DIR/lib/modules" "$@" 2>/dev/null || true
    elif command -v modprobe >/dev/null 2>&1; then
        modprobe -d "$VENDOR_DIR/lib/modules" "$@" 2>/dev/null || true
    fi
}

read_trimmed() {
    [ -r "$1" ] || return 1
    line=""
    read -r line < "$1" || [ -n "$line" ] || return 1
    printf '%s' "$line"
}

is_mbp101() {
    [ "$(prop_get persist.vendor.pc.mbp101.disable 0)" = "1" ] && return 1
    [ "$(prop_get persist.vendor.pc.mbp101.force 0)" = "1" ] && return 0
    vendor=$(read_trimmed "$SYSFS/class/dmi/id/sys_vendor" 2>/dev/null) || return 1
    product=$(read_trimmed "$SYSFS/class/dmi/id/product_name" 2>/dev/null) || return 1
    [ "$vendor" = "Apple Inc." ] && [ "$product" = "MacBookPro10,1" ]
}

# ---- early-init: Retina HiDPI density & Ivy Bridge graphics policy ------------------------------

do_early_init() {
    is_mbp101 || return 0
    [ "$(prop_get vendor.pc.mbp101.early_init_done 0)" = "1" ] && return 0
    prop_set vendor.pc.mbp101.detected 1

    # 15.4" 2880x1800 Retina (220.5 PPI): 240 dpi is exact 1.5x scaling (1920x1200 dp desktop).
    boot_density=$(prop_get ro.boot.lcd_density "")
    if [ -z "$boot_density" ]; then
        target_density=$(prop_get persist.vendor.pc.mbp.density 240)
        prop_set ro.sf.lcd_density "$target_density"
        log "Retina display density set to $target_density dpi"
    fi

    prop_set vendor.hwc.drm.force_p3_support 1
    # Triple buffering prevents 60 -> 30 fps VSync halving on 2880x1800 Retina scanout.
    prop_set ro.surface_flinger.max_frame_buffer_acquired_buffers 3

    # Ivy Bridge HD 4000 implements OpenGL ES 3.0 (Mesa crocus) and Vulkan 1.2 (Mesa intel_hasvk),
    # whereas Android 17's SkiaVK HWUI targets Vulkan 1.3+. Always default HWUI to Mesa crocus
    # OpenGL ES on MacBookPro10,1 (unless overridden via persist.vendor.pc.mbp.vulkan_hwui=1), while
    # keeping vulkan.intel_hasvk.so available for Vulkan 1.1/1.2 apps and games.
    if [ "$(prop_get persist.vendor.pc.mbp.vulkan_hwui 0)" != "1" ]; then
        prop_set ro.hwui.use_vulkan false
        prop_set debug.hwui.renderer opengl
        log "configured SkiaGL (Mesa crocus OpenGL ES 3.0) for Ivy Bridge Retina HWUI"
    fi

    prop_set vendor.pc.mbp101.early_init_done 1
}

# ---- modprobe: deterministic Apple mux/SMC/input & Broadcom Wi-Fi bring-up ----------------------

unblock_soft_rfkill() {
    for rf in "$SYSFS"/class/rfkill/rfkill*; do
        [ -d "$rf" ] || continue
        rtype=$(read_trimmed "$rf/type" 2>/dev/null) || continue
        case "$rtype" in
            wlan|bluetooth)
                hard=$(read_trimmed "$rf/hard" 2>/dev/null || echo 0)
                soft=$(read_trimmed "$rf/soft" 2>/dev/null || echo 0)
                if [ "$hard" = "0" ] && [ "$soft" = "1" ] && [ -w "$rf/soft" ]; then
                    echo 0 > "$rf/soft" 2>/dev/null || true
                    log "cleared soft rfkill on ${rf##*/} ($rtype)"
                fi
                ;;
        esac
    done
}

probe_broadcom_wifi() {
    wifi_pref=$(prop_get persist.vendor.pc.mbp.wifi_driver auto)
    has_wl=0
    for ko in "$VENDOR_DIR"/lib/modules/extra/wl.ko "$VENDOR_DIR"/lib/modules/*/extra/wl.ko; do
        [ -f "$ko" ] && { has_wl=1; break; }
    done

    for pdev in "$SYSFS"/bus/pci/devices/*; do
        [ -d "$pdev" ] || continue
        pvendor=$(read_trimmed "$pdev/vendor" 2>/dev/null) || continue
        [ "$pvendor" = "0x14e4" ] || continue
        pdevice=$(read_trimmed "$pdev/device" 2>/dev/null) || continue

        case "$pdevice" in
            0x4331)
                # Stock MacBookPro10,1 Broadcom BCM4331 802.11a/b/g/n.
                # Default to in-tree signed b43 + /vendor/firmware/b43/ucode29_mimo.fw so Wi-Fi
                # works both out of the box and after official upstream kernel OTAs.
                if [ "$wifi_pref" = "wl" ] && [ "$has_wl" = "1" ]; then
                    [ -e "$pdev/driver/unbind" ] && echo "${pdev##*/}" > "$pdev/driver/unbind" 2>/dev/null || true
                    run_modprobe -q cfg80211
                    run_modprobe -q wl
                    log "BCM4331 (${pdev##*/}): loaded out-of-tree wl driver"
                else
                    if [ ! -f "$VENDOR_DIR/firmware/b43/ucode29_mimo.fw" ]; then
                        log "warning: $VENDOR_DIR/firmware/b43/ucode29_mimo.fw missing for BCM4331"
                    fi
                    run_modprobe -q cfg80211
                    run_modprobe -q bcma
                    run_modprobe -q b43
                    log "BCM4331 (${pdev##*/}): loaded in-tree bcma + b43 driver"
                fi
                ;;
            0x43ba|0x43a3)
                # Common MacBookPro10,1 AirPort upgrade card (BCM43602, 802.11ac PCIE fullmac).
                run_modprobe -q cfg80211
                run_modprobe -q brcmfmac
                log "BCM43602 (${pdev##*/}): loaded brcmfmac driver"
                ;;
            0x43a0)
                # Upgraded BCM4360 802.11ac card (supported only by wl.ko).
                if [ "$has_wl" = "1" ]; then
                    [ -e "$pdev/driver/unbind" ] && echo "${pdev##*/}" > "$pdev/driver/unbind" 2>/dev/null || true
                    run_modprobe -q cfg80211
                    run_modprobe -q wl
                    log "BCM4360 (${pdev##*/}): loaded wl driver"
                else
                    log "BCM4360 (${pdev##*/}) detected, but wl.ko is not installed for this kernel"
                fi
                ;;
        esac
    done
}

do_modprobe() {
    is_mbp101 || return 0
    [ "$(prop_get vendor.pc.mbp101.modprobe_done 0)" = "1" ] && return 0

    # Load apple-gmux and applesmc BEFORE GPU KMS and HALs so vga_switcheroo, gmux_backlight,
    # smc::kbd_backlight, fans and ALS exist before composer-drm, lights-pc and power-pc start.
    for mod in efivarfs apple-gmux apple_bl applesmc hid-apple bcm5974 coretemp \
               snd-hda-codec-cirrus btusb uvcvideo sdhci-pci mmc_block tg3; do
        run_modprobe -q "$mod"
    done

    probe_broadcom_wifi
    unblock_soft_rfkill
    prop_set vendor.pc.mbp101.modprobe_done 1
}

# ---- drivers: arm Apple EFI gpu-power-prefs=IGD & safely power off NVIDIA GT 650M ---------------

arm_efi_gpu_prefs_igd() {
    if [ ! -d "$EFIVARS" ] && [ -d "$SYSFS/firmware/efi" ]; then
        mkdir -p "$EFIVARS" 2>/dev/null || true
    fi
    if [ -d "$EFIVARS" ] && [ -z "$(ls -A "$EFIVARS" 2>/dev/null)" ] && [ -z "${MBP_EFIVARS:-}" ]; then
        mount -t efivarfs efivarfs "$EFIVARS" 2>/dev/null || true
    fi
    [ -d "$EFIVARS" ] || return 1

    target="$EFIVARS/$GPU_PREFS_VAR"
    if [ -f "$target" ]; then
        # Bytes 0..3 = EFI variable attributes (07 00 00 00), byte 4 = 01 for IGD (00 for DIS).
        hex=$(od -An -tx1 -N8 "$target" 2>/dev/null | tr -d ' \n')
        if [ "$hex" = "0700000001000000" ]; then
            log "EFI $GPU_PREFS_VAR already set to IGD"
            return 0
        fi
        command -v chattr >/dev/null 2>&1 && chattr -i "$target" 2>/dev/null || true
    fi

    if printf '\007\000\000\000\001\000\000\000' > "$target" 2>/dev/null; then
        log "armed EFI $GPU_PREFS_VAR = IGD (Intel HD 4000) for boot firmware"
        return 0
    fi
    log "could not write EFI $GPU_PREFS_VAR (NVRAM read-only or unavailable)"
    return 1
}

find_pci_drm_card() {
    # $1 = PCI sysfs directory (e.g. /sys/bus/pci/devices/0000:00:02.0)
    for c in "$1"/drm/card*; do
        [ -d "$c" ] || continue
        name=${c##*/}
        case "$name" in
            card*-*) continue ;;
            card[0-9]*) printf '%s' "$name"; return 0 ;;
        esac
    done
    return 1
}

find_pci_render_node() {
    for r in "$1"/drm/renderD*; do
        [ -d "$r" ] || continue
        printf '%s' "${r##*/}"
        return 0
    done
    return 1
}

card_has_connected_output() {
    # $1 = card name (e.g. card0)
    for conn in "$SYSFS"/class/drm/"$1"-*; do
        [ -f "$conn/status" ] || continue
        st=$(read_trimmed "$conn/status" 2>/dev/null) || continue
        [ "$st" = "connected" ] && return 0
    done
    return 1
}

disable_nvidia_audio_functions() {
    for pdev in "$SYSFS"/bus/pci/devices/*; do
        [ -d "$pdev" ] || continue
        [ "$(read_trimmed "$pdev/vendor" 2>/dev/null)" = "0x10de" ] || continue
        pclass=$(read_trimmed "$pdev/class" 2>/dev/null) || continue
        # 0x040300 = Audio device (GK107 HDMI Audio 0000:01:00.1 [10de:0e1b]).
        case "$pclass" in
            0x0403*)
                if [ -e "$pdev/driver/unbind" ]; then
                    echo "${pdev##*/}" > "$pdev/driver/unbind" 2>/dev/null || true
                fi
                [ -w "$pdev/power/control" ] && echo auto > "$pdev/power/control" 2>/dev/null || true
                log "disabled NVIDIA HDMI audio ${pdev##*/} before ALSA card setup"
                ;;
        esac
    done
}

isolate_nvidia_drm_nodes() {
    # $1 = NVIDIA PCI sysfs directory
    # Move NVIDIA's cardX / renderDX out of /dev/dri/{card*,renderD*} glob patterns in addition
    # to chmod 0000: minigbm_gbm_mesa globs /dev/dri/renderD* and keeps the LAST accessible node,
    # and CAP_DAC_OVERRIDE daemons bypass chmod 0000 if the renderD* filename still matches.
    nv_card=$(find_pci_drm_card "$1" || true)
    nv_render=$(find_pci_render_node "$1" || true)
    if [ -n "$nv_card" ] && [ -e "$DEVFS/dri/$nv_card" ]; then
        chmod 0000 "$DEVFS/dri/$nv_card" 2>/dev/null || true
        mv -f "$DEVFS/dri/$nv_card" "$DEVFS/dri/.isolated_$nv_card" 2>/dev/null || true
        log "isolated $DEVFS/dri/$nv_card -> .isolated_$nv_card"
    fi
    if [ -n "$nv_render" ] && [ -e "$DEVFS/dri/$nv_render" ]; then
        chmod 0000 "$DEVFS/dri/$nv_render" 2>/dev/null || true
        mv -f "$DEVFS/dri/$nv_render" "$DEVFS/dri/.isolated_$nv_render" 2>/dev/null || true
        log "isolated $DEVFS/dri/$nv_render -> .isolated_$nv_render"
    fi
}

power_off_nvidia_dgpu() {
    # $1 = NVIDIA PCI sysfs directory
    switch_file="$DEBUGFS/vgaswitcheroo/switch"
    if [ ! -f "$switch_file" ] && [ -z "${MBP_DEBUGFS:-}" ]; then
        mkdir -p "$DEBUGFS" 2>/dev/null || true
        mount -t debugfs debugfs "$DEBUGFS" 2>/dev/null || true
    fi

    if [ -w "$switch_file" ]; then
        # Ensure apple-gmux keeps DDC + panel routed to IGD, then cut discrete GPU rails (OFF).
        # Using vgaswitcheroo OFF also sets gmux_data->power_state = VGA_SWITCHEROO_OFF so
        # apple-gmux's gmux_resume() automatically cuts GT 650M power again after S3 sleep.
        grep -q '^.*IGD:+:' "$switch_file" 2>/dev/null || echo IGD > "$switch_file" 2>/dev/null || true
        if echo OFF > "$switch_file" 2>/dev/null; then
            [ -w "$1/power/control" ] && echo auto > "$1/power/control" 2>/dev/null || true
            log "powered off NVIDIA GT 650M (${1##*/}) via apple-gmux vgaswitcheroo OFF"
            return 0
        fi
    fi

    # Fallback when vgaswitcheroo is not registered: unbind nouveau and allow PCI D3.
    if [ -e "$1/driver/unbind" ]; then
        echo "${1##*/}" > "$1/driver/unbind" 2>/dev/null || true
    fi
    [ -w "$1/power/control" ] && echo auto > "$1/power/control" 2>/dev/null || true
    log "unbound NVIDIA GT 650M (${1##*/}) and enabled PCI runtime PM"
    return 0
}

do_drivers() {
    is_mbp101 || return 0
    [ "$(prop_get vendor.pc.mbp101.drivers_done 0)" = "1" ] && return 0

    arm_efi_gpu_prefs_igd || true

    igd_pci=""
    nv_pci=""
    for pdev in "$SYSFS"/bus/pci/devices/*; do
        [ -d "$pdev" ] || continue
        pclass=$(read_trimmed "$pdev/class" 2>/dev/null) || continue
        case "$pclass" in
            0x030000|0x030200|0x038000) ;;
            *) continue ;;
        esac
        pvendor=$(read_trimmed "$pdev/vendor" 2>/dev/null) || continue
        case "$pvendor" in
            0x8086) [ -z "$igd_pci" ] && igd_pci="$pdev" ;;
            0x10de) [ -z "$nv_pci" ] && nv_pci="$pdev" ;;
        esac
    done

    if [ -z "$nv_pci" ]; then
        log "no discrete NVIDIA GPU found on PCI bus"
        prop_set vendor.pc.mbp101.dgpu absent
        prop_set vendor.pc.mbp101.drivers_done 1
        return 0
    fi

    igd_card=""
    [ -n "$igd_pci" ] && igd_card=$(find_pci_drm_card "$igd_pci" || true)

    # During early-fs, i915 KMS may still be probing asynchronously in a worker thread; wait briefly
    # on real hardware so NVIDIA's renderD* node is isolated BEFORE minigbm_gbm_mesa starts in `on fs`.
    if [ -z "${MBP_SYSFS:-}" ] && [ -n "$igd_pci" ]; then
        wait_tries=0
        while [ "$wait_tries" -lt 30 ]; do
            [ -n "$igd_card" ] && card_has_connected_output "$igd_card" && break
            nv_tmp=$(find_pci_drm_card "$nv_pci" || true)
            [ -n "$nv_tmp" ] && card_has_connected_output "$nv_tmp" && break
            sleep 0.1 2>/dev/null || sleep 1
            igd_card=$(find_pci_drm_card "$igd_pci" || true)
            wait_tries=$((wait_tries + 1))
        done
    fi

    if [ -n "$igd_card" ] && card_has_connected_output "$igd_card"; then
        # Safe path: Intel HD 4000 owns the connected panel. Pin drm_hwcomposer to i915,
        # isolate NVIDIA's DRM/render nodes, disable NVIDIA HDMI audio, and power off GT 650M.
        prop_set vendor.hwc.drm.device "$DEVFS/dri/$igd_card"
        if [ -z "${MBP_SYSFS:-}" ] && [ -f "$VENDOR_DIR/lib64/hw/vulkan.intel_hasvk.so" ] && \
           [ -f "$VENDOR_DIR/lib64/hw/vulkan.intel.so" ] && \
           ! grep -qa "vulkan.intel_hasvk.so" "$VENDOR_DIR/lib64/hw/vulkan.pc.so" 2>/dev/null; then
            mount -o bind,ro "$VENDOR_DIR/lib64/hw/vulkan.intel_hasvk.so" "$VENDOR_DIR/lib64/hw/vulkan.intel.so" 2>/dev/null || true
            if [ -f "$VENDOR_DIR/lib/hw/vulkan.intel_hasvk.so" ] && [ -f "$VENDOR_DIR/lib/hw/vulkan.intel.so" ]; then
                mount -o bind,ro "$VENDOR_DIR/lib/hw/vulkan.intel_hasvk.so" "$VENDOR_DIR/lib/hw/vulkan.intel.so" 2>/dev/null || true
            fi
            log "bound vulkan.intel_hasvk.so for Ivy Bridge Vulkan apps"
        fi
        disable_nvidia_audio_functions
        isolate_nvidia_drm_nodes "$nv_pci"
        power_off_nvidia_dgpu "$nv_pci"
        prop_set vendor.pc.mbp101.dgpu off
        prop_set vendor.pc.mbp101.drivers_done 1
    else
        # First cold boot from USB right after macOS before EFI gpu-power-prefs has taken effect:
        # apple-gmux currently routes eDP-1 to NVIDIA. Never unbind nouveau here (would black-screen
        # the display); gpu-power-prefs=IGD is now armed so the next boot runs on Intel HD 4000.
        nv_card=$(find_pci_drm_card "$nv_pci" || true)
        if [ -n "$nv_card" ] && card_has_connected_output "$nv_card"; then
            log "panel is currently routed to NVIDIA ($nv_card); keeping display active for this session (gpu-power-prefs=IGD armed for next boot)"
            prop_set vendor.pc.mbp101.dgpu armed_for_reboot
            prop_set vendor.pc.mbp101.drivers_done 1
        else
            log "neither i915 nor nouveau reports connected output yet; will retry once KMS probes"
            prop_set vendor.pc.mbp101.dgpu unknown
        fi
    fi
}

# ---- audio: Cirrus Logic CS4206 speaker + bass transducer + headphone unmuting ------------------

do_audio() {
    is_mbp101 || return 0
    card_num=0
    for cdir in "$SYSFS"/class/sound/card*; do
        [ -d "$cdir" ] || continue
        num=${cdir##*card}
        case "$num" in
            ''|*[!0-9]*) continue ;;
        esac
        # Prefer the Intel PCH HDA controller (0x8086) carrying Cirrus Logic CS4206.
        v=$(read_trimmed "$cdir/device/vendor" 2>/dev/null || echo "")
        if [ "$v" = "0x8086" ]; then
            card_num="$num"
            break
        fi
    done

    if [ -x "$VENDOR_DIR/bin/pc-mbp101-mixer" ]; then
        "$VENDOR_DIR/bin/pc-mbp101-mixer" "$card_num" >/dev/null 2>&1 || true
        log "unmuted Cirrus Logic CS4206 controls (Front/Surround Speaker, Headphone, Mic) on card $card_num"
    elif [ -x "$VENDOR_DIR/bin/pc-mixer" ]; then
        "$VENDOR_DIR/bin/pc-mixer" "$card_num" >/dev/null 2>&1 || true
    fi
}

# ---- wakeup: prevent spurious XHC1 USB3 & bcm5974 trackpad wakeups during S3 sleep --------------

disable_acpi_wakeup_dev() {
    # $1 = ACPI 4-char device name (e.g. XHC1)
    [ -r "$PROCFS/acpi/wakeup" ] && [ -w "$PROCFS/acpi/wakeup" ] || return 0
    if grep -q "^$1[[:space:]].*\*enabled" "$PROCFS/acpi/wakeup" 2>/dev/null; then
        echo "$1" > "$PROCFS/acpi/wakeup" 2>/dev/null &&
            log "disabled spurious ACPI wakeup source $1" || true
    fi
}

do_wakeup() {
    is_mbp101 || return 0
    # XHC1 (Panther Point USB 3.0 xHCI) triggers immediate spurious wakeups after S3 suspend on MacBookPro10,1.
    disable_acpi_wakeup_dev XHC1

    if [ "$(prop_get persist.vendor.pc.mbp.lid_wakeup 1)" = "0" ]; then
        disable_acpi_wakeup_dev LID0
    fi

    # Prevent closed-lid chassis flex on the internal USB glass trackpad (05ac:0262/0263/0264) from waking S3.
    for udev in "$SYSFS"/bus/usb/devices/*; do
        [ -f "$udev/idVendor" ] && [ -f "$udev/idProduct" ] || continue
        vid=$(read_trimmed "$udev/idVendor" 2>/dev/null) || continue
        pid=$(read_trimmed "$udev/idProduct" 2>/dev/null) || continue
        if [ "$vid" = "05ac" ]; then
            case "$pid" in
                0262|0263|0264)
                    if [ -w "$udev/power/wakeup" ]; then
                        echo disabled > "$udev/power/wakeup" 2>/dev/null &&
                            log "wakeup off on Apple internal trackpad ${udev##*/} (05ac:$pid)" || true
                    fi
                    ;;
            esac
        fi
    done
}

# ---- charge-limit: apply battery ceiling via sysfs or Apple SMC BCLM/BFCL fallback --------------

do_charge_limit() {
    is_mbp101 || return 0
    limit=$(prop_get persist.sys.pc.power.charge_limit "")
    [ -n "$limit" ] || return 0

    wrote_sysfs=0
    for bat in "$SYSFS"/class/power_supply/BAT*; do
        [ -w "$bat/charge_control_end_threshold" ] || continue
        target_val="$limit"
        [ "$target_val" = "0" ] && target_val="100"
        if echo "$target_val" > "$bat/charge_control_end_threshold" 2>/dev/null; then
            wrote_sysfs=1
            log "applied battery charge limit ${target_val}% via ${bat##*/}/charge_control_end_threshold"
        fi
    done

    if [ "$wrote_sysfs" = "0" ] && [ -x "$VENDOR_DIR/bin/pc-mbp101-smc" ]; then
        if "$VENDOR_DIR/bin/pc-mbp101-smc" set "$limit" >/dev/null 2>&1; then
            log "applied battery charge limit ${limit}% via Apple SMC BCLM/BFCL"
        fi
    fi
}

# ---- post-boot: keyboard, backlight, 16GB RAM, 512GB SSD, Ivy Bridge thermal & OTA persistence --

tune_keyboard_and_leds() {
    fnmode=$(prop_get persist.vendor.pc.mbp.fnmode 1)
    if [ -w "$SYSFS/module/hid_apple/parameters/fnmode" ]; then
        echo "$fnmode" > "$SYSFS/module/hid_apple/parameters/fnmode" 2>/dev/null || true
    fi
    swap_cmd=$(prop_get persist.vendor.pc.mbp.swap_opt_cmd "")
    if [ -n "$swap_cmd" ] && [ -w "$SYSFS/module/hid_apple/parameters/swap_opt_cmd" ]; then
        echo "$swap_cmd" > "$SYSFS/module/hid_apple/parameters/swap_opt_cmd" 2>/dev/null || true
    fi

    kbd_led="$SYSFS/class/leds/smc::kbd_backlight"
    if [ -d "$kbd_led" ] && [ -w "$kbd_led/brightness" ]; then
        chown system:system "$kbd_led/brightness" 2>/dev/null || true
        chmod 0664 "$kbd_led/brightness" 2>/dev/null || true
        kbd_level=$(prop_get persist.vendor.pc.mbp.kbd_backlight 96)
        echo "$kbd_level" > "$kbd_led/brightness" 2>/dev/null || true
    fi

    for bl in "$SYSFS"/class/backlight/*; do
        [ -d "$bl" ] || continue
        for node in brightness bl_power; do
            if [ -e "$bl/$node" ]; then
                chown system:system "$bl/$node" 2>/dev/null || true
                chmod 0664 "$bl/$node" 2>/dev/null || true
            fi
        done
    done
}

tune_cpu_and_igpu_thermals() {
    # Expose all 3 power profiles + charge limit + Apple SMC dual-fan curves to Settings > System > Power
    # on Ivy Bridge (whose CPU uses energy_perf_bias rather than Skylake+ HWP energy_performance_preference).
    prop_set vendor.pc.power.profiles "balanced,saving,performance"
    prop_set vendor.pc.power.charge_limit 1
    prop_set vendor.pc.power.fan_curve 1

    profile=$(prop_get persist.sys.pc.power.profile balanced)
    turbo_pref=$(prop_get persist.sys.pc.power.turbo "")
    if [ -z "$turbo_pref" ]; then
        prop_set persist.sys.pc.power.turbo 1
        turbo_pref="1"
    fi

    # With GT 650M powered off via apple-gmux, the dual-fan 45W heatsink has ample thermal
    # headroom for full Core i7 Turbo (3.4-3.7 GHz) + full Intel HD 4000 RP0 clock (1150-1250 MHz)
    # + RP1 base floor (~650 MHz; hardware RC6 still gates idle power to ~0W between frames).
    # Never set scaling_governor=powersave on Ivy Bridge intel_cpufreq (pins 800 MHz).
    target_gov="schedutil"
    target_epb="4"
    default_no_turbo="0"
    igpu_cap_mhz=""
    igpu_raise_min="1"
    max_cstate_lat="95"
    keep_io_unthrottled="1"
    case "$profile" in
        performance)
            target_gov="performance"
            target_epb="0"
            default_no_turbo="0"
            igpu_cap_mhz=""
            igpu_raise_min="1"
            max_cstate_lat="85"
            keep_io_unthrottled="1"
            ;;
        saving)
            target_gov="schedutil"
            target_epb="15"
            default_no_turbo="1"
            igpu_cap_mhz="800"
            igpu_raise_min="0"
            max_cstate_lat=""
            keep_io_unthrottled="0"
            ;;
    esac

    for pol in "$SYSFS"/devices/system/cpu/cpufreq/policy*; do
        [ -d "$pol" ] || continue
        avail=$(read_trimmed "$pol/scaling_available_governors" 2>/dev/null || echo "")
        case " $avail " in
            *" $target_gov "*)
                [ -w "$pol/scaling_governor" ] && echo "$target_gov" > "$pol/scaling_governor" 2>/dev/null || true
                ;;
        esac
    done

    for epb in "$SYSFS"/devices/system/cpu/cpu*/power/energy_perf_bias; do
        [ -w "$epb" ] && echo "$target_epb" > "$epb" 2>/dev/null || true
    done

    if [ -w "$SYSFS/devices/system/cpu/intel_pstate/no_turbo" ]; then
        if [ "$profile" = "saving" ] || [ "$turbo_pref" = "0" ]; then
            echo 1 > "$SYSFS/devices/system/cpu/intel_pstate/no_turbo" 2>/dev/null || true
        else
            echo "$default_no_turbo" > "$SYSFS/devices/system/cpu/intel_pstate/no_turbo" 2>/dev/null || true
        fi
    fi

    # Ivy Bridge C7-IVB reports latency=109us (missed by upstream's 200us `light` threshold),
    # flushing L3 slices and adding wake jitter during 60Hz VSync; disable C7 while keeping C1..C6.
    cstate_pref=$(prop_get persist.sys.pc.power.cstates "")
    if [ -n "$max_cstate_lat" ] && [ "$cstate_pref" != "all" ] && [ "$cstate_pref" != "shallow" ]; then
        for st in "$SYSFS"/devices/system/cpu/cpu[0-9]*/cpuidle/state[1-9]*; do
            [ -f "$st/latency" ] && [ -w "$st/disable" ] || continue
            lat=$(read_trimmed "$st/latency" 2>/dev/null || echo 0)
            if [ "${lat:-0}" -gt "$max_cstate_lat" ] 2>/dev/null; then
                echo 1 > "$st/disable" 2>/dev/null || true
            else
                echo 0 > "$st/disable" 2>/dev/null || true
            fi
        done
    fi

    # Unlock full Intel HD 4000 RP0 max & boost clock + RP1 wake floor in balanced/performance.
    for card in "$SYSFS"/class/drm/card[0-9]*; do
        [ -f "$card/gt_max_freq_mhz" ] || continue
        [ "$(read_trimmed "$card/device/vendor" 2>/dev/null)" = "0x8086" ] || continue
        rp0=$(read_trimmed "$card/gt_RP0_freq_mhz" 2>/dev/null || echo "")
        rp1=$(read_trimmed "$card/gt_RP1_freq_mhz" 2>/dev/null || echo "")
        rpn=$(read_trimmed "$card/gt_RPn_freq_mhz" 2>/dev/null || echo "")
        target_mhz="$igpu_cap_mhz"
        [ -z "$target_mhz" ] && target_mhz="$rp0"
        if [ -n "$target_mhz" ]; then
            [ -w "$card/gt_max_freq_mhz" ] && echo "$target_mhz" > "$card/gt_max_freq_mhz" 2>/dev/null || true
            [ -w "$card/gt_boost_freq_mhz" ] && echo "$target_mhz" > "$card/gt_boost_freq_mhz" 2>/dev/null || true
        fi
        if [ "$igpu_raise_min" = "1" ] && [ -n "$rp1" ] && [ -w "$card/gt_min_freq_mhz" ]; then
            echo "$rp1" > "$card/gt_min_freq_mhz" 2>/dev/null || true
        elif [ -n "$rpn" ] && [ -w "$card/gt_min_freq_mhz" ]; then
            echo "$rpn" > "$card/gt_min_freq_mhz" 2>/dev/null || true
        fi
    done

    # Prevent upstream DeviceTuning from throttling Apple SM512E SATA-III SSD (DIPM slumber stalls),
    # Broadcom BCM4331 PCIe ASPM, and Intel HD 4000 runtime PM when unplugged on battery.
    if [ "$keep_io_unthrottled" = "1" ]; then
        for lpm in "$SYSFS"/class/scsi_host/host*/link_power_management_policy; do
            [ -w "$lpm" ] && echo max_performance > "$lpm" 2>/dev/null || true
        done
        if [ -w "$SYSFS/module/pcie_aspm/parameters/policy" ]; then
            echo default > "$SYSFS/module/pcie_aspm/parameters/policy" 2>/dev/null || true
        fi
        for pdev in "$SYSFS"/bus/pci/devices/*; do
            [ -d "$pdev" ] || continue
            pv=$(read_trimmed "$pdev/vendor" 2>/dev/null || echo "")
            case "$pv" in
                0x8086|0x14e4)
                    [ -w "$pdev/power/control" ] && echo on > "$pdev/power/control" 2>/dev/null || true
                    ;;
            esac
        done
        # Keep internal USB 2.0 hubs (0424/0a5c) & Apple bcm5974 trackpad/BT (05ac) out of USB autosuspend
        # on battery so cursor motion never stalls on USB hub resume.
        for udev in "$SYSFS"/bus/usb/devices/*; do
            [ -f "$udev/idVendor" ] && [ -w "$udev/power/control" ] || continue
            uv=$(read_trimmed "$udev/idVendor" 2>/dev/null || echo "")
            ub=$(read_trimmed "$udev/bDeviceClass" 2>/dev/null || echo "")
            case "$uv:$ub" in
                05ac:*|0a5c:*|0424:*|*:09)
                    echo on > "$udev/power/control" 2>/dev/null || true
                    ;;
            esac
        done
        if [ "$profile" = "performance" ] && [ -w "$SYSFS/module/snd_hda_intel/parameters/power_save" ]; then
            echo 0 > "$SYSFS/module/snd_hda_intel/parameters/power_save" 2>/dev/null || true
        fi
    fi
}

tune_memory_and_ssd() {
    # 16 GB DDR3L RAM tuning: avoid unnecessary ZRAM swap CPU overhead on Ivy Bridge and keep
    # desktop multi-window apps resident in physical memory.
    mem_kb=$(awk '/^MemTotal:/ { print $2 }' "$PROCFS/meminfo" 2>/dev/null || echo 0)
    if [ "${mem_kb:-0}" -ge 12000000 ]; then
        [ -w "$PROCFS/sys/vm/swappiness" ] && echo 10 > "$PROCFS/sys/vm/swappiness" 2>/dev/null || true
        [ -w "$PROCFS/sys/vm/vfs_cache_pressure" ] && echo 50 > "$PROCFS/sys/vm/vfs_cache_pressure" 2>/dev/null || true
        [ -w "$PROCFS/sys/vm/dirty_ratio" ] && echo 15 > "$PROCFS/sys/vm/dirty_ratio" 2>/dev/null || true
        [ -w "$PROCFS/sys/vm/dirty_background_ratio" ] && echo 5 > "$PROCFS/sys/vm/dirty_background_ratio" 2>/dev/null || true
        [ -w "$PROCFS/sys/vm/extra_free_kbytes" ] && echo 65536 > "$PROCFS/sys/vm/extra_free_kbytes" 2>/dev/null || true
        if [ -z "${MBP_SYSFS:-}" ] && command -v device_config >/dev/null 2>&1; then
            device_config put activity_manager max_cached_processes 64 >/dev/null 2>&1 || true
        fi
        log "applied 16GB RAM VM & cached-app policy (MemTotal=${mem_kb}kB)"
    fi

    # 512 GB Apple SATA-III SSD (SM512E / SD512E) block queue optimization.
    for q in "$SYSFS"/block/sd*/queue; do
        [ -d "$q" ] || continue
        rot=$(read_trimmed "$q/rotational" 2>/dev/null || echo 1)
        [ "$rot" = "0" ] || continue
        scheds=$(read_trimmed "$q/scheduler" 2>/dev/null || echo "")
        case "$scheds" in
            *mq-deadline*)
                [ -w "$q/scheduler" ] && echo mq-deadline > "$q/scheduler" 2>/dev/null || true
                ;;
        esac
        [ -w "$q/read_ahead_kb" ] && echo 512 > "$q/read_ahead_kb" 2>/dev/null || true
        [ -w "$q/rq_affinity" ] && echo 2 > "$q/rq_affinity" 2>/dev/null || true
        [ -w "$q/nomerges" ] && echo 0 > "$q/nomerges" 2>/dev/null || true
        [ -w "$q/iostats" ] && echo 0 > "$q/iostats" 2>/dev/null || true
    done
}

ensure_retina_density_post_ota() {
    # After an official upstream OTA, init.pc.rc reverts to upstream's 160 dpi while addons/00-mbp101.img
    # remains mounted. Persist 240 dpi via WindowManager if the user has not customized display density.
    [ -n "${MBP_SYSFS:-}" ] && return 0
    sf_density=$(prop_get ro.sf.lcd_density 160)
    if [ "$sf_density" = "160" ] && [ -x /system/bin/settings ] && [ -x /system/bin/wm ]; then
        forced=$(/system/bin/settings get secure display_density_forced 2>/dev/null || echo null)
        if [ "$forced" = "null" ] || [ -z "$forced" ]; then
            target_density=$(prop_get persist.vendor.pc.mbp.density 240)
            /system/bin/wm density "$target_density" >/dev/null 2>&1 || true
            log "persisted Retina WindowManager density ($target_density dpi) across upstream OTA"
        fi
    fi
}

tune_applesmc_fans() {
    # Drive Apple SMC dual-fan curves (`fan1` + `fan2`) while ALWAYS keeping `fanN_manual=0`
    # so SMC's closed-loop hardware thermal protection ramps up to 5900/5500 RPM under load.
    fan_curve=$(prop_get persist.sys.pc.power.fan_curve auto)
    target_min_rpm=2000
    [ "$fan_curve" = "cool" ] && target_min_rpm=3200

    for hw in "$SYSFS"/class/hwmon/hwmon*; do
        [ -f "$hw/name" ] || continue
        [ "$(read_trimmed "$hw/name" 2>/dev/null)" = "applesmc" ] || continue
        for idx in 1 2 3; do
            [ -f "$hw/fan${idx}_min" ] || continue
            [ -w "$hw/fan${idx}_manual" ] && echo 0 > "$hw/fan${idx}_manual" 2>/dev/null || true
            min_rpm="$target_min_rpm"
            max_rpm=$(read_trimmed "$hw/fan${idx}_max" 2>/dev/null || echo "")
            if [ -n "$max_rpm" ] && [ "$min_rpm" -gt "$max_rpm" ] 2>/dev/null; then
                min_rpm="$max_rpm"
            fi
            [ -w "$hw/fan${idx}_min" ] && echo "$min_rpm" > "$hw/fan${idx}_min" 2>/dev/null || true
        done
    done
}

do_post_boot() {
    is_mbp101 || return 0
    # Default to light C-states on Ivy Bridge if unset BEFORE tune_cpu_and_igpu_thermals runs,
    # so any asynchronous power-service.pc reaction settles before we disable C7-IVB (109us).
    cur_cstates=$(prop_get persist.sys.pc.power.cstates "")
    if [ -z "$cur_cstates" ]; then
        prop_set persist.sys.pc.power.cstates light
        [ -z "${MBP_SYSFS:-}" ] && { sleep 0.1 2>/dev/null || true; }
    fi

    tune_keyboard_and_leds
    tune_cpu_and_igpu_thermals
    tune_applesmc_fans
    tune_memory_and_ssd

    # Snappier 0.5x window/transition/animator scales once on first boot unless already customized.
    if [ -z "${MBP_SYSFS:-}" ] && [ "$(prop_get persist.vendor.pc.mbp.ui_tuned 0)" != "1" ] && \
       [ -x /system/bin/settings ]; then
        for anim_key in window_animation_scale transition_animation_scale animator_duration_scale; do
            /system/bin/settings put global "$anim_key" 0.5 >/dev/null 2>&1 || true
        done
        prop_set persist.vendor.pc.mbp.ui_tuned 1
    fi

    # Default battery health protection cap of 80% on first boot if unset by user.
    cur_limit=$(prop_get persist.sys.pc.power.charge_limit "")
    if [ -z "$cur_limit" ]; then
        default_limit=$(prop_get persist.vendor.pc.mbp.default_charge_limit 80)
        prop_set persist.sys.pc.power.charge_limit "$default_limit"
    fi
    do_charge_limit
    ensure_retina_density_post_ota

    # Disable Wi-Fi power-save on Broadcom BCM4331/BCM4360 to prevent beacon stalls.
    if [ -z "${MBP_SYSFS:-}" ] && command -v iw >/dev/null 2>&1; then
        iw dev wlan0 set power_save off >/dev/null 2>&1 || true
    fi

    if [ -f "$VENDOR_DIR/bin/pc-mbp101-ota-persist.sh" ] && [ -z "${MBP_SKIP_OTA_PERSIST:-}" ]; then
        if [ -x /system/bin/sh ]; then
            /system/bin/sh "$VENDOR_DIR/bin/pc-mbp101-ota-persist.sh" || true
        else
            sh "$VENDOR_DIR/bin/pc-mbp101-ota-persist.sh" || true
        fi
    fi
}

do_status() {
    printf 'detected=%s\n' "$(is_mbp101 && echo 1 || echo 0)"
    printf 'dgpu=%s\n' "$(prop_get vendor.pc.mbp101.dgpu unknown)"
    printf 'drm_device=%s\n' "$(prop_get vendor.hwc.drm.device auto)"
    printf 'density=%s\n' "$(prop_get ro.sf.lcd_density "")"
    printf 'charge_limit=%s\n' "$(prop_get persist.sys.pc.power.charge_limit "")"
}

case "${1:-}" in
    early-init)   do_early_init ;;
    modprobe)     do_modprobe ;;
    drivers)      do_drivers ;;
    audio)        do_audio ;;
    wakeup)       do_wakeup ;;
    charge-limit) do_charge_limit ;;
    post-boot)    do_post_boot ;;
    status)       do_status ;;
    *)
        echo "Usage: $0 {early-init|modprobe|drivers|audio|wakeup|charge-limit|post-boot|status}" >&2
        exit 2
        ;;
esac

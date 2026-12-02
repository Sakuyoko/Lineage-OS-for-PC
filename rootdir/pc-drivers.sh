#!/system/bin/sh
# Drivers ready before the framework starts (init.pc.rc, post-fs: ueventd has loaded the drivers of
# every device the kernel found).

modules=/vendor/lib/modules

# Modules the kernel asks for by name (a filesystem, a network protocol or link type, a crypto
# algorithm, netfilter parts): the names pc-modprobe.sh loads from now on. Every other request fails
# at once, without running modprobe.
grep -E '^alias (fs-|net-pf-|rtnl-link-|crypto-|nft-|nf-|ipt_|ip6t_|xt_|tcp-|bt-proto-|snd-)' \
    $modules/modules.alias | cut -d' ' -f2 | grep -v '[*?[]' > /dev/pc-modules.byname

# The Wi-Fi module sets up its nl80211 once, when the framework starts: without cfg80211 loaded by
# then (a driver that loads late, a USB adapter plugged in later), Wi-Fi never turns on.
/system/bin/modprobe -d $modules cfg80211

# Drivers that load a second module by name while they probe: ueventd loads them before init gives
# the kernel its module loader back, so that request failed. Each part binds to the driver waiting
# for it, the others stay unused.
[ -d /sys/module/iwlwifi ] && /system/bin/modprobe -a -d $modules iwlmvm iwldvm iwlmld
[ -d /sys/module/brcmfmac ] && /system/bin/modprobe -a -d $modules brcmfmac-wcc brcmfmac-cyw brcmfmac-bca

# MacBookPro10,1: load apple-gmux/applesmc/b43 and safely power off the discrete NVIDIA GT 650M
# (PCI class 0x030000 behind apple-gmux) once i915 owns the panel.
[ -f /vendor/bin/pc-mbp101.sh ] && /system/bin/sh /vendor/bin/pc-mbp101.sh modprobe
[ -f /vendor/bin/pc-mbp101.sh ] && /system/bin/sh /vendor/bin/pc-mbp101.sh drivers

# A laptop's second GPU from NVIDIA, a 3D controller only (PCI class 0x0302: no outputs), draws nothing
# here, and with nouveau bound it took card0 on the starts where it probed after the integrated GPU:
# SurfaceFlinger and the composer then crashed over and over (the screen flashing, #27). Without a
# driver it has no card, and the integrated GPU is the only one.
for gpu in /sys/bus/pci/drivers/nouveau/0000:*; do
    [ "$(cat "$gpu/class" 2>/dev/null)" = 0x030200 ] && echo "${gpu##*/}" > /sys/bus/pci/drivers/nouveau/unbind
done
# Without nouveau (unbound here, or kept off with nouveau.modeset=0) nothing powers that card down, and it
# stayed on at idle: the laptop ran hot with the fan spinning (#53). Runtime power management lets the PCI
# core turn the card off while no driver uses it, and the bridge above it with it.
for gpu in /sys/bus/pci/devices/0000:*; do
    [ "$(cat "$gpu/vendor" 2>/dev/null)" = 0x10de ] || continue
    [ "$(cat "$gpu/class" 2>/dev/null)" = 0x030200 ] || continue
    [ -e "$gpu/driver" ] && continue
    echo auto > "$gpu/power/control"
    bridge=$(readlink -f "$gpu/..")
    [ -w "$bridge/power/control" ] && echo auto > "$bridge/power/control"
done

# Devices only a module creates, which no uevent asks for: /dev/uinput (Bluetooth remote controls and
# media keys) and /dev/vhost-net (networking of the Linux terminal's VMs).
/system/bin/modprobe -a -d $modules uinput vhost_net

# Android does not use rfkill for Wi-Fi: a radio another system left blocked (airplane mode, the
# laptop's Wi-Fi key) kept the Wi-Fi toggle from ever turning on, and a laptop's own switch blocks
# every radio of its kind, Bluetooth too. Unblock them all, and the default for adapters plugged in
# later (RFKILL_OP_CHANGE_ALL with type 0, every kind).
printf '\000\000\000\000\000\003\000\000' > /dev/rfkill
for radio in /sys/class/rfkill/rfkill*; do
    echo 0 > "$radio/soft"
done
# VMware's VMMouse (psmouse's VirtualPS/2 protocol) reports absolute positions without BTN_TOUCH,
# which Android has no class for: the pointer did nothing. Switched back to plain ImPS/2 the VMMouse
# turns off, and VMware hands over a relative mouse (its USB mouse, or the PS/2 port). Touchpads on
# real hardware use other protocols and are left alone.
for proto in /sys/bus/serio/devices/serio*/protocol; do
    [ "$(cat "$proto" 2>/dev/null)" = VirtualPS/2 ] && echo -n imps > "$proto"
done
exit 0

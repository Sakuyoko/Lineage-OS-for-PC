#!/system/bin/sh
# Touchpads do not wake the PC from sleep (init.pc.rc, once the boot completed and every driver bound).
# An I2C touchpad (i2c-hid) is a wakeup source by default, and some send events while the PC goes to
# sleep or under a closed lid: a Dell Latitude 7490's woke it right after it slept. Keyboards and the
# power button still wake it. A touchpad is an input device with INPUT_PROP_POINTER (bit 0 of its
# properties); its I2C device is the one that holds the wakeup switch.
for props in /sys/bus/i2c/devices/*/*/input/input*/properties \
             /sys/bus/i2c/devices/*/*/*/input/input*/properties; do
    [ -r "$props" ] || continue
    # Bit 0 set: the last hex digit is odd.
    case $(cat "$props") in *[13579bdfBDF]) ;; *) continue ;; esac
    dev=${props%%/input/*}
    while [ "$dev" != /sys/bus/i2c/devices ] && [ ! -w "$dev/power/wakeup" ]; do
        dev=${dev%/*}
    done
    [ -w "$dev/power/wakeup" ] && echo disabled > "$dev/power/wakeup"
done
# Wired network cards (PCI class 0x0200) wake the PC when their link changes, and the link changes while
# the PC goes to sleep: every suspend of a Latitude 7490 (e1000e) aborted at once. Android has no use for
# wake-on-LAN; Wi-Fi cards are left as they are.
for dev in /sys/bus/pci/devices/*; do
    case $(cat "$dev/class" 2>/dev/null) in 0x0200*) ;; *) continue ;; esac
    [ -w "$dev/power/wakeup" ] && echo disabled > "$dev/power/wakeup"
done
[ -f /vendor/bin/pc-mbp101.sh ] && /system/bin/sh /vendor/bin/pc-mbp101.sh wakeup
exit 0

#!/vendor/bin/sh
# Finds the IPTS touch screen (and touch pad) of a Microsoft Surface for iptsd (pc-iptsd.rc, from boot).
# The kernel's IPTS and ITHC drivers hand the raw touch data to user space on a hidraw node; this hands
# that node to the iptsd service through vendor.iptsd.touchscreen or vendor.iptsd.touchpad, as udev
# does on Linux (iptsd-check-device decides). The node shows up a few seconds after boot, once the
# Management Engine answers, and again under a NEW name after every suspend (the MEI bus resets and IPTS
# restarts), so the script keeps running: it drops a node that is gone or no longer touch, and hands
# over the new one (the service restarts on the property, pc-iptsd.rc). Other PCs leave at once.
# A node it has not seen before keeps the system awake for 15 s (a wake lock with a timeout): iptsd
# switches IPTS to its multitouch mode as it starts, and a suspend attempt in the middle leaves the
# Management Engine without an answer (SET_MEM_WINDOW -11) and the touch screen dead until the next
# resume (#61). Once per node, never every round, or the PC would never suspend.
#   pc-iptsd.sh [SYSFS] [CHECK] [SECONDS]   (default /sys, /vendor/bin/iptsd-check-device and 3)
sysfs=${1:-/sys}
check=${2:-/vendor/bin/iptsd-check-device}
interval=${3:-3}

read -r vendor 2>/dev/null < "$sysfs/class/dmi/id/sys_vendor"
[ "$vendor" = "Microsoft Corporation" ] || exit 0

hold_awake() {
    echo "pc-iptsd 15000000000" > "$sysfs/power/wake_lock" 2>/dev/null
}

is_known() {
    case "$known" in *" $1 "*) return 0 ;; esac
    return 1
}

is_node() {
    [ -e "$sysfs/class/hidraw/${1##*/}" ] && "$check" --quiet --type="$2" "$1"
}

touchscreen=
touchpad=
# The nodes of the last round, " hidraw0 hidraw2 ": one missing from it is new.
known=

while :; do
    [ -n "$touchscreen" ] && ! is_node "$touchscreen" touchscreen && touchscreen=
    [ -n "$touchpad" ] && ! is_node "$touchpad" touchpad && touchpad=
    present=
    for entry in "$sysfs"/class/hidraw/hidraw*; do
        [ -e "$entry" ] || continue
        name=${entry##*/}
        present="$present $name "
        is_known "$name" || hold_awake
        node=/dev/$name
        [ "$node" = "$touchscreen" ] || [ "$node" = "$touchpad" ] && continue
        if [ -z "$touchscreen" ] && "$check" --quiet --type=touchscreen "$node"; then
            touchscreen=$node
            setprop vendor.iptsd.touchscreen "$node"
        elif [ -z "$touchpad" ] && "$check" --quiet --type=touchpad "$node"; then
            touchpad=$node
            setprop vendor.iptsd.touchpad "$node"
        fi
    done
    known=$present
    sleep "$interval"
done

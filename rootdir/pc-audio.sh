#!/system/bin/sh
# Sound at boot (init.pc.rc, post-fs, in the background). Android's audio HAL plays and sets levels on
# card 0 only, and a PC's sound card is often not card 0: a GPU's HDMI controller probes first (AMD
# laptops), or the PC speaker took it. Once the cards have settled, the first card with an analog codec
# becomes card 0 (a card keeps its number until its device is bound again), then its playback levels go up
# (pc-mixer: the kernel leaves them at silence).

log() { echo "pc-audio: $*" > /dev/kmsg; }

# A card that plays through speakers or a headphone jack: an HD Audio codec that is not HDMI or
# DisplayPort, an AC'97 codec (older PCs, and VMware's default ES1371, whose mixer the kernel leaves
# muted: #50), or Intel's SOF.
is_analog() {
    [ -d "$1/codec97#0" ] && return 0
    for codec in "$1"/codec#*; do
        [ -f "$codec" ] && grep -m1 '^Codec:' "$codec" | grep -qviE 'hdmi|displayport' && return 0
    done
    case "$(cat "$1/id")" in sof*) return 0 ;; esac
    is_avs_output "$1"
}

# Intel AVS (Chromebooks from Apollo Lake on) makes a card per codec, with no HD Audio codec file, and
# its probe card takes card 0 with no playback at all (#59): a card of an avs_* driver with a playback
# PCM that is not HDMI drives the speakers or the headset.
is_avs_output() {
    case "$(readlink "/sys/class/sound/${1##*/}/device/driver")" in */avs_*) ;; *) return 1 ;; esac
    grep -h '^name:' "$1"/pcm*p/info 2>/dev/null | grep -qviE 'hdmi|displayport'
}

# VMware's and VirtualBox's emulated sound cards take the audio in bursts and stutter with the HAL's
# usual ALSA buffer (#50). The HAL's buffer is the multiplier times 4096 frames, split in period_count
# periods; tinyalsa starts a stream once half the buffer is filled, and about that much stays queued, so
# the margin against a burst is half the buffer. A VM gets four times the buffer (16384 frames, about
# 170 ms queued) in 8 periods. persist.vendor.pc.audio.period_count and .period_size_multiplier override
# both, to try other sizes on a host. The HAL reads these when it opens the card, so setting them before
# anything plays is in time.
widen_vm_buffer() {
    case "$(cat /sys/class/dmi/id/sys_vendor 2>/dev/null)" in
        "VMware, Inc."|"innotek GmbH"|"Oracle Corporation") ;;
        *) return ;;
    esac
    for _ in $(seq 60); do
        [ "$(getprop ro.persistent_properties.ready)" = true ] && break
        sleep 0.5
    done
    count=$(getprop persist.vendor.pc.audio.period_count 8)
    multiplier=$(getprop persist.vendor.pc.audio.period_size_multiplier 4)
    setprop ro.hardware.audio.tinyalsa.period_count "$count"
    setprop ro.hardware.audio.tinyalsa.period_size_multiplier "$multiplier"
    log "virtual machine: ALSA buffer of $count periods, $multiplier times the HAL's size"
}

find_analog() {
    for card in /proc/asound/card[0-9]*; do
        is_analog "$card" && { echo "${card#/proc/asound/card}"; return; }
    done
}

# Codecs answer a few seconds after their controller: wait until nothing changed for 2 s (20 s at most).
wait_for_cards() {
    previous=- quiet=0
    for _ in $(seq 40); do
        now=$(ls /proc/asound/card*/codec#* /proc/asound/card*/id 2>/dev/null)
        [ "$now" = "$previous" ] && quiet=$((quiet + 1)) || quiet=0
        [ $quiet -ge 4 ] && return
        previous=$now
        sleep 0.5
    done
}

wait_for_card0() {
    for _ in $(seq 40); do
        # An AVS card has its PCMs but no codec file.
        [ -f /proc/asound/card0/id ] && [ -n "$(ls -d /proc/asound/card0/codec#* /proc/asound/card0/pcm*p 2>/dev/null)" ] && return
        sleep 0.25
    done
}

# Unbinds the devices of cards 0..N, binds card N's first (it gets 0), then the others.
move_to_card0() {
    analog_device=$(readlink -f "/sys/class/sound/card$1/device")
    analog_driver=$(readlink -f "/sys/class/sound/card$1/device/driver")
    others=
    for n in $(seq 0 "$1"); do
        device=$(readlink -f "/sys/class/sound/card$n/device")
        driver=$(readlink -f "/sys/class/sound/card$n/device/driver")
        [ -n "$driver" ] || continue
        echo "${device##*/}" > "$driver/unbind"
        [ "$n" = "$1" ] || others="$others $driver/bind:${device##*/}"
    done
    echo "${analog_device##*/}" > "$analog_driver/bind"
    wait_for_card0
    for other in $others; do
        echo "${other#*:}" > "${other%%:*}"
    done
}

# An HD Audio controller asks for its codec's driver by name while it probes. During coldboot nothing
# dynamic runs yet (the runtime APEX mounts meanwhile), so the request fails and the controller gives up
# without a card: probe those again, now that the module loader works.
probe_again() {
    driver=/sys/bus/pci/drivers/snd_hda_intel
    again=
    for device in "$driver"/0000:*; do
        [ -e "$device" ] || continue
        ls -d "$device"/sound/card* >/dev/null 2>&1 && continue
        echo "${device##*/}" > "$driver/unbind"
        echo "${device##*/}" > "$driver/bind"
        again="$again ${device##*/}"
    done
    [ -n "$again" ] && log "probed again:$again" && wait_for_cards
}

# On a card with a DSP (SOF) the built-in microphones are their own capture PCM, named DMIC, and not the
# headset's on device 0 that the audio HAL opens by default; Intel AVS makes them a card of their own,
# named DMIC (#59). Hand the HAL that PCM (vendor.audio.mic.alsa, read each time a stream opens).
find_mic() {
    grep -l '^id: DMIC$' /proc/asound/card0/pcm*c/info 2>/dev/null | head -n 1 | grep . && return
    for card in /proc/asound/card[0-9]*; do
        [ "$(cat "$card/id")" = DMIC ] || continue
        ls -d "$card"/pcm*c 2>/dev/null | head -n 1 | sed 's|$|/info|'
        return
    done
}

publish_mic() {
    pcm=$(find_mic)
    [ -n "$pcm" ] || return 0
    card=${pcm#/proc/asound/card}
    card=${card%%/*}
    device=${pcm%c/info}
    device=${device##*/pcm}
    mic="CARD_${card}_DEV_$device"
    setprop vendor.audio.mic.alsa "$mic"
    log "built-in microphone on $mic"
}

widen_vm_buffer
wait_for_cards
probe_again
card=$(find_analog)
[ -n "$card" ] || { log "no analog sound card"; exit 0; }
if [ "$card" != 0 ]; then
    log "card $card ($(cat /proc/asound/card$card/id)) becomes card 0"
    move_to_card0 "$card"
    wait_for_cards
    # The HAL keeps a card it failed to open: start it again (audioserver follows).
    [ "$(getprop init.svc.vendor.audio-hal-aidl)" = running ] && setprop ctl.restart vendor.audio-hal-aidl
fi
publish_mic
log "card 0 is $(cat /proc/asound/card0/id): $(/vendor/bin/pc-mixer 0 | tr '\n' ' ')"
[ -f /vendor/bin/pc-mbp101.sh ] && /system/bin/sh /vendor/bin/pc-mbp101.sh audio
exit 0

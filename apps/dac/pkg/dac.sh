#!/bin/sh
# dac.sh on dac|both|keys RATE|auto BYTES|auto | off | status
# Turns the bottom USB port into a sound card and/or a keyboard for a computer, and back.
# This kernel supports ONE gadget only: creating a second one fails and leaves a dangling pointer
# that crashes the next USB connection. So the stock gadget g1 is borrowed: its settings go to SAVE
# and "off" puts them back. Nothing survives a reboot.
D="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
G=/sys/kernel/config/usb_gadget/g1
CFG=$G/configs/c.1
SAVE=/tmp/brick_dac.save
ATTRS="idVendor idProduct bDeviceClass bDeviceSubClass bDeviceProtocol strings/0x409/product strings/0x409/serialnumber"

usb_mode() { /usr/trimui/bin/systemval usbmode 2>/dev/null; }

# The controller holds two packets at most, 0.5 ms of sound at 384 kHz / 32 bit, and its interrupt has to
# fetch each one in time. By default it shares CPU 0 with the port of the USB DAC: give it CPU 1.
udc_irq() { sed -n 's/^ *\([0-9][0-9]*\):.*sunxi_usb_udc *$/\1/p' /proc/interrupts | head -n 1; }
irq_apart() {
    n=$(udc_irq)
    [ -n "$n" ] || return 0
    cat /proc/irq/$n/smp_affinity > $SAVE/irqmask
    echo 2 > /proc/irq/$n/smp_affinity || echo "dac.sh: interrupt $n stays where it is" >&2
}
irq_back() {
    n=$(udc_irq)
    [ -n "$n" ] && [ -s $SAVE/irqmask ] && cat $SAVE/irqmask > /proc/irq/$n/smp_affinity
    return 0
}

off() {
    [ -f $SAVE/ready ] || return 0
    irq_back
    [ -n "$(cat $G/UDC)" ] && echo "" > $G/UDC
    for f in uac2.0 brick_keys.0; do
        rm -f $CFG/$f
        [ -d $G/functions/$f ] && rmdir $G/functions/$f
    done
    for a in $ATTRS; do cat "$SAVE/$(echo $a | tr / _)" > $G/$a; done
    for f in $(cat $SAVE/links); do [ -e $CFG/$f ] || ln -s $G/functions/$f $CFG/$f; done
    for m in usb_f_uac2 usb_f_brick_keys; do grep -q "^$m " /proc/modules && rmmod $m; done
    grep -q ffs.adb $SAVE/links && ! pidof adbd > /dev/null && /etc/init.d/adbd start 2>/dev/null
    # adbd binds the gadget itself, sometimes before this line does.
    [ -n "$(cat $G/UDC)" ] || cat $SAVE/udc > $G/UDC
    case "$(cat $SAVE/mode)" in
        dock) /usr/trimui/bin/usb_dock.sh ;;
        host) /usr/trimui/bin/usb_host.sh ;;
    esac
    for f in $SAVE/*; do rm "$f"; done
    rmdir $SAVE
}

fail() { echo "dac.sh: $2" >&2; off; exit "$1"; }

on() {
    off
    case "$1" in
        dac)  SND=1 KEYS= ID=0x0104 NAME="BrickToDAP DAC" ;;
        both) SND=1 KEYS=1 ID=0x0105 NAME="BrickToDAP DAC" ;;
        keys) SND= KEYS=1 ID=0x0106 NAME="BrickToDAP Remote" ;;
        *)    fail 1 "unknown mode $1" ;;
    esac
    [ -f /tmp/vibe.usb ] || [ -f /tmp/vibe.usbbusy ] && fail 2 "USB music transfer is on"
    [ -d $CFG ] || fail 3 "no stock gadget"
    UDC=$(ls /sys/class/udc | head -n 1)
    [ -n "$UDC" ] || fail 3 "no USB device controller"

    mkdir -p $SAVE
    for a in $ATTRS; do cat $G/$a > "$SAVE/$(echo $a | tr / _)"; done
    for l in $CFG/*; do [ -L "$l" ] && echo "${l##*/}"; done > $SAVE/links
    # Not what is bound now: right after an "off" adbd may not have taken the port back yet.
    echo "$UDC" > $SAVE/udc
    usb_mode > $SAVE/mode
    : > $SAVE/ready

    case "$(cat $SAVE/mode)" in dock|host) /usr/trimui/bin/usb_device.sh ;; esac
    [ -n "$(cat $G/UDC)" ] && { echo "" > $G/UDC; sleep 1; }
    [ -z "$SND" ] || insmod "$D/usb_f_uac2.ko" || fail 4 "the module does not fit this kernel"
    [ -z "$KEYS" ] || insmod "$D/usb_f_brick_keys.ko" || fail 4 "the module does not fit this kernel"
    for f in $(cat $SAVE/links); do rm $CFG/$f; done
    echo 0x1d6b > $G/idVendor
    echo $ID > $G/idProduct
    # Interface association: Windows needs these three to load the composite driver.
    echo 0xef > $G/bDeviceClass
    echo 2 > $G/bDeviceSubClass
    echo 1 > $G/bDeviceProtocol
    echo "$NAME" > $G/strings/0x409/product
    # Windows remembers a device's formats by its serial number.
    echo "$1-$2-$3" > $G/strings/0x409/serialnumber
    if [ -n "$SND" ]; then
        mkdir $G/functions/uac2.0 || fail 5 "no sound card function"
        # auto: the computer picks; functions/uac2.0/c_now says what (bit 0 = rate, bit 1 = bytes)
        r=$2 b=$3 auto=0
        [ "$r" = auto ] && { r=384000; auto=1; }
        [ "$b" = auto ] && { b=4; auto=$((auto + 2)); }
        echo "$r" > $G/functions/uac2.0/c_srate
        echo "$b" > $G/functions/uac2.0/c_ssize
        echo "$auto" > $G/functions/uac2.0/c_auto || fail 5 "the module cannot do auto"
        ln -s $G/functions/uac2.0 $CFG/ || fail 5 "cannot link the function"
    fi
    if [ -n "$KEYS" ]; then
        mkdir $G/functions/brick_keys.0 || fail 5 "no keyboard function"
        ln -s $G/functions/brick_keys.0 $CFG/ || fail 5 "cannot link the function"
    fi
    # adbd reacts to losing its function by binding the gadget itself; if it got in between, do it over.
    echo "$UDC" > $G/UDC || { sleep 1; echo "" > $G/UDC; echo "$UDC" > $G/UDC; } || fail 6 "cannot connect the gadget"
    [ -n "$SND" ] || return 0
    i=0
    while [ ! -e /proc/asound/UAC2Gadget ] && [ $i -lt 20 ]; do sleep 0.1; i=$((i + 1)); done
    [ -e /proc/asound/UAC2Gadget ] || fail 7 "the sound card did not appear"
    irq_apart
}

case "$1" in
    on)  on "$2" "$3" "$4" ;;
    off) off ;;
    *)   if [ -f $SAVE/ready ]; then echo on; else echo off; fi ;;
esac

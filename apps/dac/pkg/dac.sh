#!/bin/sh
# dac.sh on RATE BYTES | off | status
# Turns the bottom USB port into a sound card for a computer, and back.
# This kernel supports ONE gadget only: creating a second one fails and leaves a dangling pointer
# that crashes the next USB connection. So the stock gadget g1 is borrowed: its settings go to SAVE
# and "off" puts them back. Nothing survives a reboot.
D="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
G=/sys/kernel/config/usb_gadget/g1
CFG=$G/configs/c.1
SAVE=/tmp/brick_dac.save
ATTRS="idVendor idProduct bDeviceClass bDeviceSubClass bDeviceProtocol strings/0x409/product strings/0x409/serialnumber"

usb_mode() { /usr/trimui/bin/systemval usbmode 2>/dev/null; }

off() {
    [ -f $SAVE/ready ] || return 0
    [ -n "$(cat $G/UDC)" ] && echo "" > $G/UDC
    rm -f $CFG/uac2.0
    [ -d $G/functions/uac2.0 ] && rmdir $G/functions/uac2.0
    for a in $ATTRS; do cat "$SAVE/$(echo $a | tr / _)" > $G/$a; done
    for f in $(cat $SAVE/links); do [ -e $CFG/$f ] || ln -s $G/functions/$f $CFG/$f; done
    grep -q '^usb_f_uac2 ' /proc/modules && rmmod usb_f_uac2
    [ -n "$(cat $SAVE/udc)" ] && cat $SAVE/udc > $G/UDC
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
    [ -f /tmp/vibe.usb ] || [ -f /tmp/vibe.usbbusy ] && fail 2 "USB music transfer is on"
    [ -d $CFG ] || fail 3 "no stock gadget"
    UDC=$(ls /sys/class/udc | head -n 1)
    [ -n "$UDC" ] || fail 3 "no USB device controller"

    mkdir -p $SAVE
    for a in $ATTRS; do cat $G/$a > "$SAVE/$(echo $a | tr / _)"; done
    for l in $CFG/*; do [ -L "$l" ] && echo "${l##*/}"; done > $SAVE/links
    cat $G/UDC > $SAVE/udc
    usb_mode > $SAVE/mode
    : > $SAVE/ready

    case "$(cat $SAVE/mode)" in dock|host) /usr/trimui/bin/usb_device.sh ;; esac
    [ -n "$(cat $G/UDC)" ] && { echo "" > $G/UDC; sleep 1; }
    insmod "$D/usb_f_uac2.ko" || fail 4 "the module does not fit this kernel"
    for f in $(cat $SAVE/links); do rm $CFG/$f; done
    echo 0x1d6b > $G/idVendor
    echo 0x0104 > $G/idProduct
    # Interface association: Windows needs these three to load the composite driver.
    echo 0xef > $G/bDeviceClass
    echo 2 > $G/bDeviceSubClass
    echo 1 > $G/bDeviceProtocol
    echo "BrickToDAP DAC" > $G/strings/0x409/product
    # Windows remembers a device's formats by its serial number.
    echo "dac-$1-$2" > $G/strings/0x409/serialnumber
    mkdir $G/functions/uac2.0 || fail 5 "no sound card function"
    echo "$1" > $G/functions/uac2.0/c_srate
    echo "$2" > $G/functions/uac2.0/c_ssize
    ln -s $G/functions/uac2.0 $CFG/ || fail 5 "cannot link the function"
    echo "$UDC" > $G/UDC || fail 6 "cannot connect the gadget"
    i=0
    while [ ! -e /proc/asound/UAC2Gadget ] && [ $i -lt 20 ]; do sleep 0.1; i=$((i + 1)); done
    [ -e /proc/asound/UAC2Gadget ] || fail 7 "the sound card did not appear"
}

case "$1" in
    on)  on "$2" "$3" ;;
    off) off ;;
    *)   if [ -f $SAVE/ready ]; then echo on; else echo off; fi ;;
esac

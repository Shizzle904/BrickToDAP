#!/bin/sh
# Temporary DAC-mode trial. Nothing is installed; a reboot also undoes everything.
#   dactest.sh on RATE BYTES | off | status
# The kernel allows ONE gadget only: creating a second one fails and leaves its global
# android_device pointer invalid, so the next USB connection would crash. Hence the stock gadget
# g1 is borrowed: its settings are saved in SAVE and put back by "off".
D=${0%/*}
G=/sys/kernel/config/usb_gadget/g1
CFG=$G/configs/c.1
SAVE=/tmp/dactest.save
ATTRS="idVendor idProduct bDeviceClass bDeviceSubClass bDeviceProtocol strings/0x409/product strings/0x409/serialnumber"
UDC=$(ls /sys/class/udc | head -n 1)
off() {
	[ -d $SAVE ] || return 0
	[ -n "$(cat $G/UDC)" ] && echo "" > $G/UDC
	rm -f $CFG/uac2.0
	[ -d $G/functions/uac2.0 ] && rmdir $G/functions/uac2.0
	for a in $ATTRS; do cat $SAVE/$(echo $a | tr / _) > $G/$a; done
	for f in $(cat $SAVE/links); do [ -e $CFG/$f ] || ln -s $G/functions/$f $CFG/$f; done
	grep -q '^usb_f_uac2 ' /proc/modules && rmmod usb_f_uac2
	# last: reconnect whatever used the port before (adb)
	[ -n "$(cat $SAVE/udc)" ] && cat $SAVE/udc > $G/UDC
	rm $SAVE/*; rmdir $SAVE
}
status() {
	echo "udc: $(cat /sys/class/udc/$UDC/state) $(cat /sys/class/udc/$UDC/current_speed) bound=[$(cat $G/UDC)]"
	grep usb_f_uac2 /proc/modules
	cat /proc/asound/cards
}
case $1 in
on)
	off
	[ -d $CFG ] || { echo "no stock gadget"; exit 1; }
	set -e
	mkdir $SAVE
	for a in $ATTRS; do cat $G/$a > $SAVE/$(echo $a | tr / _); done
	for l in $CFG/*; do [ -L $l ] && echo ${l##*/} || true; done > $SAVE/links
	cat $G/UDC > $SAVE/udc
	[ -s $SAVE/udc ] && [ -n "$(cat $SAVE/udc)" ] && { echo "" > $G/UDC; sleep 1; } || true
	insmod $D/usb_f_uac2.ko
	for f in $(cat $SAVE/links); do rm $CFG/$f; done
	echo 0x1d6b > $G/idVendor; echo 0x0104 > $G/idProduct
	# Interface association: Windows needs these three to load the composite driver
	echo 0xef > $G/bDeviceClass; echo 2 > $G/bDeviceSubClass; echo 1 > $G/bDeviceProtocol
	echo "BrickToDAP DAC" > $G/strings/0x409/product
	echo dac-$2-$3 > $G/strings/0x409/serialnumber
	mkdir $G/functions/uac2.0
	echo $2 > $G/functions/uac2.0/c_srate; echo $3 > $G/functions/uac2.0/c_ssize
	ln -s $G/functions/uac2.0 $CFG/
	echo $UDC > $G/UDC; sleep 2; status ;;
off) off; status ;;
*) status ;;
esac
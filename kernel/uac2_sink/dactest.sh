#!/bin/sh
# Temporary DAC-mode trial. Nothing is installed; a reboot also undoes everything.
#   dactest.sh on RATE BYTES | off | status
# Its own gadget "dactest" is used: the stock g1 (adb / MTP) is never modified, and "on" refuses to
# start while g1 owns the controller.
D=${0%/*}
C=/sys/kernel/config/usb_gadget
G=$C/dactest
UDC=$(ls /sys/class/udc | head -n 1)
off() {
	[ -d $G ] || { grep -q '^usb_f_uac2 ' /proc/modules && rmmod usb_f_uac2; return 0; }
	[ -n "$(cat $G/UDC)" ] && echo "" > $G/UDC
	rm -f $G/configs/c.1/uac2.0
	rmdir $G/configs/c.1/strings/0x409 $G/configs/c.1 $G/functions/uac2.0 $G/strings/0x409 $G
	rmmod usb_f_uac2
}
status() {
	echo "udc: $(cat /sys/class/udc/$UDC/state) $(cat /sys/class/udc/$UDC/current_speed)"
	grep usb_f_uac2 /proc/modules
	cat /proc/asound/cards
}
case $1 in
on)
	for g in $C/*; do
		[ "$g" != $G ] && [ -n "$(cat $g/UDC 2>/dev/null)" ] && { echo "busy: $g"; exit 1; }
	done
	off; set -e
	insmod $D/usb_f_uac2.ko
	mkdir $G; mkdir $G/strings/0x409 $G/configs/c.1 $G/configs/c.1/strings/0x409 $G/functions/uac2.0
	echo 0x1d6b > $G/idVendor; echo 0x0104 > $G/idProduct
	# Interface association: Windows needs these three to load the composite driver
	echo 0xef > $G/bDeviceClass; echo 2 > $G/bDeviceSubClass; echo 1 > $G/bDeviceProtocol
	echo BrickToDAP > $G/strings/0x409/manufacturer
	echo "BrickToDAP DAC" > $G/strings/0x409/product
	echo dac-$2-$3 > $G/strings/0x409/serialnumber
	echo DAC > $G/configs/c.1/strings/0x409/configuration
	echo $2 > $G/functions/uac2.0/c_srate; echo $3 > $G/functions/uac2.0/c_ssize
	ln -s $G/functions/uac2.0 $G/configs/c.1/
	echo $UDC > $G/UDC; sleep 2; status ;;
off) off; status ;;
*) status ;;
esac
G=/sys/kernel/config/usb_gadget/g1
gadget(){ # rate bytes
 mkdir -p $G/strings/0x409 $G/configs/c.1; echo 0x1d6b >$G/idVendor; echo 0x0104 >$G/idProduct; echo BrickSim >$G/strings/0x409/product
 mkdir -p $G/functions/uac2.usb0 || echo MKDIR-FAIL
 echo $1 >$G/functions/uac2.usb0/c_srate; echo $2 >$G/functions/uac2.usb0/c_ssize
 ln -s $G/functions/uac2.usb0 $G/configs/c.1/; bind; }
bind(){ echo dummy_udc.0 >$G/UDC || echo BIND-FAIL; i=0; while [ $i -lt 30 ]; do cards; [ -n "$P" ] && [ -n "$C" ] && return; sleep 0.1; i=$((i+1)); done; echo "NO-CARD P=$P C=$C"; cat /proc/asound/cards; }
cards(){ P=$(awk '/USB-Audio/{print $1;exit}' /proc/asound/cards); C=$(awk '/UAC2_Gadget/{print $1;exit}' /proc/asound/cards); }
teardown(){ echo >$G/UDC; rm $G/configs/c.1/uac2.usb0; rmdir $G/functions/uac2.usb0 $G/configs/c.1/strings/* $G/configs/c.1 $G/strings/0x409 $G 2>/dev/null; }
fmt(){ case $1 in 2) echo S16_LE;; 3) echo S24_3LE;; 4) echo S32_LE;; esac; }
play(){ # rate bytes seconds
 f=$(fmt $2); rm -f /tmp/ok
 ( arecord -q -D hw:$C,0 -t raw -f $f -r $1 -c 2 -d $(($3-1)) --buffer-size=$(($1/10)) --period-size=$(($1/100)) 2>/tmp/rec.err | snd chk $2 $1 ) & R=$!
 sleep 0.5; snd gen $2 $(($1*$3)) | aplay -q -D hw:$P,0 -t raw -f $f -r $1 -c 2 2>&1; wait $R; cat /tmp/rec.err; }
stats(){ for x in ok lost over; do echo -n " iso_$x=$(cat /sys/module/dummy_hcd/parameters/iso_$x)"; done; echo; }
check(){ dmesg | grep -E "BUG|WARNING|Oops|Call trace|lockdep|deadlock|sleeping function|Unable to handle|hung|Error!|unsupported|redzone|poison" | head -20; echo "kernel problems: $(dmesg | grep -cE 'BUG|WARNING:|Oops|Call trace|deadlock|sleeping function|Unable to handle|hung task|redzone|poison')"; }
insmod /ko/dummy_hcd.ko $DH; insmod /ko/usb_f_uac2.ko
gadget 48000 2; free|head -2
echo "== 15 full module reloads"; teardown; n=0
while [ $n -lt 15 ]; do n=$((n+1)); rmmod usb_f_uac2 || echo RMMOD-FAIL; insmod /ko/usb_f_uac2.ko; gadget 48000 2; teardown; done
free | head -2; gadget 96000 3; play 96000 3 3; teardown
echo "== refused settings"; mkdir -p $G/configs/c.1 $G/functions/uac2.usb0; for a in "768000 4" "48000 7" "384000 4"; do set -- $a; echo $1 >$G/functions/uac2.usb0/c_srate; echo $2 >$G/functions/uac2.usb0/c_ssize; ln -s $G/functions/uac2.usb0 $G/configs/c.1/ 2>/dev/null; echo " $a: $( (echo dummy_udc.0 >$G/UDC) 2>&1 )"; echo >$G/UDC 2>/dev/null; rm -f $G/configs/c.1/uac2.usb0; done
check
G=/sys/kernel/config/usb_gadget/g1
gadget(){ # rate bytes
 mkdir -p $G/strings/0x409 $G/configs/c.1; echo 0x1d6b >$G/idVendor; echo 0x0104 >$G/idProduct; echo BrickSim >$G/strings/0x409/product
 mkdir -p $G/functions/uac2.usb0 || echo MKDIR-FAIL
 echo $1 >$G/functions/uac2.usb0/c_srate; echo $2 >$G/functions/uac2.usb0/c_ssize
 echo ${AUTO:-0} >$G/functions/uac2.usb0/c_auto; ln -s $G/functions/uac2.usb0 $G/configs/c.1/; bind; }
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
AUTO=3; N=$G/functions/uac2.usb0/c_now
# one: rate bytes seconds : the host plays, the device follows what c_now says
one(){ snd gen $2 $(($1*$3)) | aplay -q -D hw:$P,0 -t raw -f $(fmt $2) -r $1 -c 2 2>&1 & A=$!
 i=0; while [ "$(cat $N)" != "$1 $2 1" ] && [ $i -lt 60 ]; do sleep 0.05; i=$((i+1)); done; set -- $1 $2 $3 $(cat $N)
 echo "host $1/$2 -> device $4/$5 streaming $6 after $((i*50)) ms"
 arecord -q -D hw:$C,0 -t raw -f $(fmt $5) -r $4 -c 2 -d $(($3-1)) --buffer-size=$(($4/10)) --period-size=$(($4/100)) 2>/tmp/rec.err | snd chk $2 $1; cat /tmp/rec.err; wait $A; }
echo "== recorder always reopening, host changes and unplugs"; gadget 384000 4
( while [ ! -e /tmp/stop ]; do set -- $(cat $N 2>/dev/null); [ -n "$1" ] && [ -n "$C" ] && timeout 1 arecord -q -D hw:$C,0 -t raw -f $(fmt $2) -r $1 -c 2 /dev/null 2>/dev/null; sleep 0.01; done ) & L=$!
n=0; while [ $n -lt 40 ]; do for a in "44100 2" "384000 4" "96000 3" "192000 4"; do set -- $a; timeout 1 aplay -q -D hw:$P,0 -t raw -f $(fmt $2) -r $1 -c 2 -s $(($1/10)) /dev/zero 2>/dev/null; done
 [ $((n%4)) = 3 ] && { echo >$G/UDC; bind; }; n=$((n+1)); done; touch /tmp/stop; wait $L; echo " done, now $(cat $N)"; one 192000 3 4; teardown; rmmod usb_f_uac2 && echo unloaded; check

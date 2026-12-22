# the real dac.sh in all modes, on a stand-in for the stock gadget
G=/sys/kernel/config/usb_gadget/g1
insmod /ko/dummy_hcd.ko; mkdir -p /app; cp /ko/dac.sh /ko/usb_f_uac2.ko /ko/usb_f_brick_keys.ko /app/; cd /app
mkdir -p $G/strings/0x409 $G/configs/c.1; echo 0x18d1 >$G/idVendor; echo 0xd002 >$G/idProduct
echo "TRIMUI ADB" >$G/strings/0x409/product; echo stock1 >$G/strings/0x409/serialnumber
for k in mass_storage acm rndis mtp; do mkdir $G/functions/$k.adb 2>/dev/null && ln -s $G/functions/$k.adb $G/configs/c.1/ && break; done; echo "stand-in: $k"; echo dummy_udc.0 >$G/UDC; sleep 0.5
snap(){ for a in idVendor idProduct bDeviceClass bDeviceSubClass bDeviceProtocol strings/0x409/product strings/0x409/serialnumber UDC; do echo "$a=$(cat $G/$a)"; done; ls $G/functions $G/configs/c.1; grep -c '^usb_f_' /proc/modules; }
snap >/tmp/before; cat /tmp/before
hex(){ printf "$1" >/dev/brick_keys || echo WRITE-FAIL; }
press(){ hex '\001\000\004\000\000\000\000\000'; hex '\001\000\000\000\000\000\000\000'   # A
 hex '\001\001\006\000\000\000\000\000'; hex '\001\000\000\000\000\000\000\000'            # Ctrl+C
 for u in 315 265 266 351 352 342; do hex "\\002\\$u\\000"; hex '\002\000\000'; done; }      # play next prev vol+ vol- mute
stock(){ sh dac.sh off; snap >/tmp/after; cmp /tmp/before /tmp/after && echo "RESTORED ok"; ls -d /tmp/brick_dac.save 2>/dev/null; }
wavs(){ P=$(awk '/USB-Audio/{print $1;exit}' /proc/asound/cards); C=$(awk '/UAC2_Gadget/{print $1;exit}' /proc/asound/cards)
 ( arecord -q -D hw:$C,0 -t raw -f S24_3LE -r 96000 -c 2 -d 5 --buffer-size=9600 --period-size=960 | snd chk 3 96000 ) & R=$!; sleep 0.4
 snd gen 3 576000 | aplay -q -D hw:$P,0 -t raw -f S24_3LE -r 96000 -c 2; wait $R; }
echo "== keys"; sh dac.sh on keys 96000 3; echo "rc=$? $(sh dac.sh status)"; sleep 1; for l in 64 65 128 129 255; do kt desc $l; done; sleep 1; kt read 3 & K=$!; sleep 0.5; press; wait $K
echo bad reports:; printf '\003\000' >/dev/brick_keys; printf '\001\000' >/dev/brick_keys
stock
echo "== both"; sh dac.sh on both 96000 3; echo "rc=$?"; sleep 1; ( kt spam 300 ) & S=$!; kt read 7 >/tmp/k & K=$!; wavs; wait $S $K; tail -1 /tmp/k
echo "== 25 unplug/replug while keys are sent"; ( kt spam 9000 ) & S=$!; n=0
while [ $n -lt 25 ]; do n=$((n+1)); echo >$G/UDC; sleep 0.05; echo dummy_udc.0 >$G/UDC; sleep 0.$((n%5+4)); done; wait $S
sleep 1; kt read 2 >/tmp/k & K=$!; sleep 0.5; press; wait $K; tail -1 /tmp/k; stock
echo "== 6 mode changes"; for m in dac both keys both dac keys; do sh dac.sh on $m 48000 2 || echo "FAIL $m"; done; stock
echo "== refusals"; touch /tmp/vibe.usb; sh dac.sh on dac 96000 3; echo "rc=$? (want 2)"; rm /tmp/vibe.usb; cp dac.sh x.sh; mkdir y; cp dac.sh y/; sh y/dac.sh on keys 96000 3; echo "rc=$? (want 4)"; stock
dmesg | grep -E "BUG|WARNING|Oops|Call trace|deadlock|sleeping function|Unable to handle|hung" | head; echo "kernel problems: $(dmesg | grep -cE 'BUG|WARNING:|Oops|Call trace|deadlock|sleeping function|Unable to handle|hung task')"
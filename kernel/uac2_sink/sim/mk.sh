set -e; . /w/env.sh
cp $K/drivers/usb/gadget/udc/dummy_hcd.c /m/sim/; python3 /w/sim/patch_dummy.py /m/sim/dummy_hcd.c
make -s -C /b M=/m/sim modules 2>&1 | grep -E "error|dummy_hcd.c.*warning" || true
cp /m/sim/dummy_hcd.ko /w/ko/
mkdir -p /r/root; cd /r
for d in /w/dl/arm64deb/*.deb; do dpkg-deb -x "$d" /r/root; done
C=${CROSS_COMPILE}gcc; $C -O2 -static -o root/init /w/sim/init.c; $C -O2 -static -o root/bin/snd /w/sim/snd.c
mkdir -p root/ko; for m in usb_f_uac2 dummy_hcd; do ${CROSS_COMPILE}strip -g -o root/ko/$m.ko /w/ko/$m.ko; done
ls -l root/ko; root=root; ls root/bin | head; 
for a in sh cat ls insmod rmmod dmesg grep tail head sleep mkdir rmdir ln rm kill killall echo mount seq awk wc date cp sort free ps find lsmod cut tr od; do ln -sf busybox root/bin/$a; done
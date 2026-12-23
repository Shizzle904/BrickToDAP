. /w/env.sh; set -e
F=$K/drivers/usb/gadget/function; U=$K/drivers/usb/gadget/udc
mkdir -p /m/uac /m/sim
cp /w/Kbuild /w/f_uac2_sink.c $F/u_audio.c $F/u_audio.h /m/uac/
# 64 KB of buffer is only 21 ms at 384 kHz / 32 bit; 256 KB is 85 ms
sed -i 's/^#define BUFF_SIZE_MAX.*/#define BUFF_SIZE_MAX	(PAGE_SIZE * 64)/' /m/uac/u_audio.c
grep -q '^#define BUFF_SIZE_MAX.*\* 64)$' /m/uac/u_audio.c
cp /w/sim/Kbuild $U/dummy_hcd.c /m/sim/
for d in uac sim; do make -C /b M=/m/$d W=1 modules 2>&1 | grep -vE 'WARNING: ".*undefined' ; done
mkdir -p /w/ko; cp /m/uac/*.ko /m/sim/*.ko /w/ko/
cd /w/ko
python3 - <<'E'
import subprocess
img=open('/w/boot.img','rb').read()[0x800:0x800+11864072]; open('/w/Image.device','wb').write(img)
nm='/opt/gcc-linaro-7.4.1-2019.02-x86_64_aarch64-linux-gnu/bin/aarch64-linux-gnu-nm'
for m in ('usb_f_uac2.ko','dummy_hcd.ko'):
    s=[l.split()[-1] for l in subprocess.check_output([nm,'-u',m],text=True).splitlines()]
    miss=[x for x in s if b'\0'+x.encode()+b'\0' not in img]
    print(m,'needs',len(s),'missing',miss)
E
for m in *.ko; do modinfo $m | grep -E 'vermagic|depends|alias'; ls -l $m; done; sha256sum *.ko
sed -n 1,350p $F/u_audio.c > /w/u_audio_head.c
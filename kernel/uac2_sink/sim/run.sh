# run.sh NAME TIMEOUT [Image]
. /w/env.sh; N=$1; D=/r/$N; mkdir -p $D; cp /w/sim/test/$N.sh /r/$N/test.sh
( cd /r/root && find . | cpio -o -H newc --quiet; cd $D && echo test.sh | cpio -o -H newc --quiet ) | gzip -1 > $D/rd.gz
IMG=${3:-/w/Image.device}
timeout $2 qemu-system-aarch64 -M virt,gic-version=2 -cpu cortex-a53 -smp 4 -m 1024 -kernel $IMG -initrd $D/rd.gz \
 -append "loglevel=1 rdinit=/init panic=1 log_buf_len=1M initcall_blacklist=alpu_init $EXTRA" -nic none -display none -serial none -monitor unix:$D/mon,server,nowait \
 -semihosting-config enable=on,userspace=on,target=native -no-reboot > /w/$N.out 2>&1
echo "qemu rc=$?"
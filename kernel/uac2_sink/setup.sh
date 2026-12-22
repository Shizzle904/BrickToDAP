#!/bin/bash
set -e
cd /w
exec > setup.log 2>&1
dpkg --add-architecture arm64
apt-get update -q
apt-get install -qy --no-install-recommends build-essential bc flex bison libssl-dev git ca-certificates curl xz-utils cpio kmod python3 python3-pip qemu-system-arm device-tree-compiler gdb-multiarch file rsync
mkdir -p dl && (cd dl
 curl -fsSLO https://mirrors.tuna.tsinghua.edu.cn/armbian-releases/_toolchain/gcc-linaro-7.4.1-2019.02-x86_64_aarch64-linux-gnu.tar.xz
 mkdir -p arm64deb && cd arm64deb && apt-get download busybox-static:arm64 alsa-utils:arm64 libasound2:arm64 libasound2-data libc6:arm64 libncursesw6:arm64 libtinfo6:arm64 libatopology2:arm64 libfftw3-single3:arm64 libsamplerate0:arm64 libgomp1:arm64 libgcc-s1:arm64 libsndfile1:arm64 ) &
A=$!
( git clone -q --filter=blob:none --sparse https://github.com/CrealityTech/sonic_pad_os.git /src/pad
  cd /src/pad && git sparse-checkout set lichee/linux-4.9 && git checkout -q 7f37a7fbf4ad59907034715e3d967b9177de1cd4 ) &
B=$!
wait $A; wait $B
echo '27f1dc2c491ed61ae8f0d4b0c11de59cd2f7dd9c94761ee7153006fcac1bf9ab  dl/gcc-linaro-7.4.1-2019.02-x86_64_aarch64-linux-gnu.tar.xz' | sha256sum -c
tar -C /opt -xf dl/*.xz
/opt/gcc-linaro*/bin/aarch64-linux-gnu-gcc --version | head -1
. /w/env.sh; cd $K; mkdir -p /b; cp /w/device.config /b/.config
yes "" | make O=/b HOSTCFLAGS="-fcommon -O2" olddefconfig >/dev/null
make O=/b HOSTCFLAGS="-fcommon -O2" -j8 modules_prepare >/dev/null
echo SETUP_DONE
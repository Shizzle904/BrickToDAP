#!/bin/bash
# Standalone build inside the tg5040-toolchain container. /work holds these
# sources plus deps/ (a copy of BrickToDAP's build/deps: install, host_install,
# r8brain-free-src). Nothing here touches the apps.
set -euo pipefail
cd /work
CROSS="${CROSS_COMPILE:-$(ls /opt/*/bin/*-gcc | head -n1 | sed 's/gcc$//')}"
FFT=deps/r8brain-free-src/fft
rm -rf out && mkdir -p out/host out/arm
rm -f build_status.txt
trap 'echo "exit=$?" > build_status.txt' EXIT

CFLAGS="-std=gnu99 -O3 -Wall -Wextra -Wno-unused-parameter -I. -I$FFT"

echo "== host tests (no av_tx on the host) =="
(
  unset CC AR LDFLAGS CPPFLAGS
  gcc -O3 -w -I$FFT -c $FFT/pffft.c -o out/host/pffft.o
  gcc -O3 -w -I$FFT -c $FFT/pffft_double.c -o out/host/pffft_double.o
  gcc $CFLAGS -DCV_NO_AVTX -Ideps/host_install/include test_convolver.c convolver.c cv_pffft_f.c irwav.c \
      out/host/pffft.o out/host/pffft_double.o deps/host_install/lib/libsoxr.a -lm -lpthread -o out/host/test_convolver
)
./out/host/test_convolver out/host

echo "== aarch64 =="
A="-mcpu=cortex-a53"
${CROSS}gcc -O3 $A -w -I$FFT -c $FFT/pffft.c -o out/arm/pffft.o
${CROSS}gcc -O3 $A -w -I$FFT -DPFFFT_SIMD_DISABLE -c $FFT/pffft.c -o out/arm/pffft_scalar.o
${CROSS}gcc -O3 $A -w -I$FFT -c $FFT/pffft_double.c -o out/arm/pffft_double.o
LIBS="-Wl,--wrap=fcntl64 glibc_compat.c deps/install/lib/libsoxr.a deps/install/lib/libavutil.a -lm -lpthread -lrt"
INC="-Ideps/install/include"
for t in test_convolver irbench; do
  ${CROSS}gcc $CFLAGS $A $INC $t.c convolver.c cv_pffft_f.c irwav.c out/arm/pffft.o out/arm/pffft_double.o $LIBS -o out/arm/$t
done
# Same engine with PFFFT's SIMD switched off: what a portable scalar FFT library costs.
${CROSS}gcc $CFLAGS $A $INC irbench.c convolver.c cv_pffft_f.c irwav.c out/arm/pffft_scalar.o out/arm/pffft_double.o $LIBS -o out/arm/irbench_scalar

echo "== max GLIBC =="
for f in out/arm/test_convolver out/arm/irbench out/arm/irbench_scalar; do
  v=$(${CROSS}readelf -V "$f" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)
  echo "$f $v"
  case "$(printf '%s\nGLIBC_2.27\n' "$v" | sort -V | tail -1)" in GLIBC_2.27) ;; *) echo "too new"; exit 1;; esac
done

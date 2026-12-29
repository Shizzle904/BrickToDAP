#!/bin/bash
# Cross-compile the static third-party libraries the apps link against.
# Runs INSIDE the tg5040-toolchain container; build/docker-build.sh calls it.
# Every step is skipped when its output already exists. Needs network access on first run.
#   build/deps/install       aarch64: zlib, FFmpeg (audio decoders), libsoxr, r8brain
#   build/deps/host_install  build host: zlib, libsoxr, r8brain (for `make host-tests`)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CROSS_COMPILE="${CROSS_COMPILE:-$(ls /opt/*/bin/*-gcc 2>/dev/null | head -n1 | sed 's/gcc$//')}"
[ -n "$CROSS_COMPILE" ] || { echo "No aarch64 cross compiler found in /opt"; exit 1; }
CC="$(command -v "${CROSS_COMPILE}gcc")"
AR="$(command -v "${CROSS_COMPILE}ar")"
RANLIB="$(command -v "${CROSS_COMPILE}ranlib")"

DEPS="$ROOT/build/deps"; PREFIX="$DEPS/install"; HOST_PREFIX="$DEPS/host_install"
mkdir -p "$PREFIX/include" "$PREFIX/lib" "$HOST_PREFIX/include" "$HOST_PREFIX/lib"
cd "$DEPS"

fetch() {
  local out="$1"; shift
  [ -s "$out" ] && return 0
  for u in "$@"; do
    echo "Downloading $u"
    if command -v curl >/dev/null 2>&1; then
      if curl -fL --retry 3 --connect-timeout 20 -o "$out.part" "$u" && [ -s "$out.part" ]; then mv "$out.part" "$out"; return 0; fi
    elif command -v wget >/dev/null 2>&1; then
      if wget -q -O "$out.part" "$u" && [ -s "$out.part" ]; then mv "$out.part" "$out"; return 0; fi
    fi
  done
  echo "!! Could not download $out"; return 1
}
unpack() {
  rm -rf "$2"; mkdir -p "$2"; tar xf "$1" -C "$2" --strip-components=1
}

# ---- zlib (target + host) ----
if [ ! -f "$PREFIX/lib/libz.a" ] || [ ! -f "$HOST_PREFIX/lib/libz.a" ]; then
  fetch zlib-1.3.1.tar.gz https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz https://zlib.net/zlib-1.3.1.tar.gz
  if [ ! -f "$PREFIX/lib/libz.a" ]; then
    unpack zlib-1.3.1.tar.gz zlib-1.3.1
    (cd zlib-1.3.1 && CC="$CC" AR="$AR" RANLIB="$RANLIB" \
       CFLAGS="-O2 -fPIC" ./configure --prefix="$PREFIX" --static && make -j"$(nproc)" && make install)
  fi
  if [ ! -f "$HOST_PREFIX/lib/libz.a" ] && command -v gcc >/dev/null 2>&1; then
    unpack zlib-1.3.1.tar.gz zlib-1.3.1-host
    (cd zlib-1.3.1-host && unset CROSS_COMPILE CC CXX AR RANLIB CFLAGS CXXFLAGS LDFLAGS CPPFLAGS \
       && CC=gcc AR=ar RANLIB=ranlib CFLAGS="-O2 -fPIC" ./configure --prefix="$HOST_PREFIX" --static \
       && make -j"$(nproc)" && make install)
  fi
fi

# ---- FFmpeg: minimal static decoders + cover art ----
FFSTAMP="muxers-3"
if [ ! -f "$PREFIX/lib/libavcodec.a" ] || [ "$(cat "$PREFIX/.ffstamp" 2>/dev/null)" != "$FFSTAMP" ]; then
  fetch ffmpeg-6.1.1.tar.gz https://github.com/FFmpeg/FFmpeg/archive/refs/tags/n6.1.1.tar.gz \
        https://ffmpeg.org/releases/ffmpeg-6.1.1.tar.gz
  unpack ffmpeg-6.1.1.tar.gz ffmpeg-6.1.1
  (cd ffmpeg-6.1.1 && (make distclean >/dev/null 2>&1 || true) && ./configure --prefix="$PREFIX" \
     --enable-cross-compile --arch=aarch64 --target-os=linux --cross-prefix="$CROSS_COMPILE" \
     --disable-everything --disable-autodetect --disable-programs --disable-doc --disable-debug \
     --disable-avdevice --disable-avfilter --disable-network \
     --enable-static --disable-shared --enable-pic --enable-zlib \
     --enable-protocol=file \
     --enable-demuxer=mp3,flac,ogg,mov,wav,image_jpeg_pipe,image_png_pipe,image_webp_pipe,image_bmp_pipe --enable-muxer=mp3,flac,ogg,opus,ipod,wav \
     --enable-parser=mpegaudio,flac,vorbis,opus,aac,mjpeg,png,bmp \
     --enable-decoder=mp3float,mp3,flac,vorbis,opus,aac,alac,pcm_s16le,pcm_s24le,pcm_s32le,pcm_u8,pcm_f32le,pcm_f64le,pcm_s16be,pcm_s24be,mjpeg,png,bmp,webp,vp8 \
     --extra-cflags="-O2 -I$PREFIX/include" --extra-ldflags="-L$PREFIX/lib" \
   && make -j"$(nproc)" && make install) && echo "$FFSTAMP" > "$PREFIX/.ffstamp"
fi

# ---- libsoxr 0.1.3 (VHQ static, target + host) ----
if [ ! -f "$PREFIX/lib/libsoxr.a" ] || [ ! -f "$HOST_PREFIX/lib/libsoxr.a" ]; then
  if ! command -v cmake >/dev/null 2>&1 && command -v apt-get >/dev/null 2>&1; then
    echo "Installing cmake for libsoxr build..."
    apt-get update -qq && apt-get install -y -qq cmake >/dev/null
  fi
  fetch soxr-0.1.3.tar.gz \
        https://github.com/chirlu/soxr/archive/refs/tags/0.1.3.tar.gz \
        https://sourceforge.net/projects/soxr/files/soxr-0.1.3-Source.tar.xz/download
  unpack soxr-0.1.3.tar.gz soxr-0.1.3
  # Fix cmake_minimum_required if modern cmake complains
  sed -i 's/cmake_minimum_required([^)]*)/cmake_minimum_required(VERSION 3.5)/' soxr-0.1.3/CMakeLists.txt || true
  SOXR_OPTS="-DBUILD_SHARED_LIBS=OFF -DWITH_OPENMP=OFF -DWITH_LSR_BINDINGS=OFF -DWITH_AVFFT=OFF
             -DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF -DWITH_CR32=ON -DWITH_CR64=ON -DWITH_CR32S=OFF -DWITH_CR64S=OFF"
  if [ ! -f "$PREFIX/lib/libsoxr.a" ]; then
    rm -rf soxr-build-arm && mkdir -p soxr-build-arm
    # shellcheck disable=SC2086
    (cd soxr-build-arm && cmake ../soxr-0.1.3 \
       -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
       -DCMAKE_C_COMPILER="$CC" -DCMAKE_AR="$AR" -DCMAKE_RANLIB="$RANLIB" \
       -DCMAKE_C_FLAGS="-O3 -mcpu=cortex-a53 -fPIC" -DCMAKE_INSTALL_PREFIX="$PREFIX" $SOXR_OPTS \
     && make -j"$(nproc)" && make install)
  fi
  if [ ! -f "$HOST_PREFIX/lib/libsoxr.a" ] && command -v gcc >/dev/null 2>&1; then
    rm -rf soxr-build-host && mkdir -p soxr-build-host
    # The toolchain image exports cross settings (CMAKE_TOOLCHAIN_FILE, CC, ...) that would
    # silently turn this into a second aarch64 build.
    # shellcheck disable=SC2086
    (cd soxr-build-host && unset CMAKE_TOOLCHAIN_FILE CC CXX AR RANLIB CFLAGS CXXFLAGS LDFLAGS CPPFLAGS \
     && cmake ../soxr-0.1.3 \
       -DCMAKE_C_COMPILER=gcc -DCMAKE_C_FLAGS="-O2 -fPIC" -DCMAKE_INSTALL_PREFIX="$HOST_PREFIX" $SOXR_OPTS \
     && make -j"$(nproc)" && make install)
  fi
fi

# ---- r8brain-free-src (header-only + PFFFT-Double NEON static lib, target + host) ----
if [ ! -f "$PREFIX/lib/libr8brain.a" ] || [ ! -f "$HOST_PREFIX/lib/libr8brain.a" ]; then
  fetch r8brain-free-src.tar.gz \
        https://github.com/avaneev/r8brain-free-src/archive/refs/heads/master.tar.gz
  unpack r8brain-free-src.tar.gz r8brain-free-src
  rm -rf "$PREFIX/include/r8brain" "$HOST_PREFIX/include/r8brain"
  mkdir -p "$PREFIX/include/r8brain" "$HOST_PREFIX/include/r8brain"
  cp -a r8brain-free-src/*.h r8brain-free-src/*.inc r8brain-free-src/fft "$PREFIX/include/r8brain/"
  cp -a r8brain-free-src/*.h r8brain-free-src/*.inc r8brain-free-src/fft "$HOST_PREFIX/include/r8brain/"
  if [ ! -f "$PREFIX/lib/libr8brain.a" ]; then
    "$CC" -O3 -mcpu=cortex-a53 -DNDEBUG -fPIC -Ir8brain-free-src/fft \
      -c r8brain-free-src/fft/pffft_double.c -o r8brain-free-src/pffft_double_arm.o
    "$AR" rcs "$PREFIX/lib/libr8brain.a" r8brain-free-src/pffft_double_arm.o
    "$RANLIB" "$PREFIX/lib/libr8brain.a"
  fi
  if [ ! -f "$HOST_PREFIX/lib/libr8brain.a" ] && command -v gcc >/dev/null 2>&1; then
    gcc -O2 -DNDEBUG -fPIC -Ir8brain-free-src/fft \
      -c r8brain-free-src/fft/pffft_double.c -o r8brain-free-src/pffft_double_host.o
    ar rcs "$HOST_PREFIX/lib/libr8brain.a" r8brain-free-src/pffft_double_host.o
    ranlib "$HOST_PREFIX/lib/libr8brain.a"
  fi
fi
# `make host-tests` links PFFFT under this name when the host has no g++ for r8brain itself.
if [ -f "$HOST_PREFIX/lib/libr8brain.a" ]; then
  cp -f "$HOST_PREFIX/lib/libr8brain.a" "$HOST_PREFIX/lib/libpffftd.a"
fi

echo "=== Dependencies ready in $DEPS ==="

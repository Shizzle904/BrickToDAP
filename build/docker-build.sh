#!/bin/bash
set -euo pipefail
cd /work

BUILD_TARGET="${BUILD_TARGET:-libs}"
RUN_HOST_TESTS="${RUN_HOST_TESTS:-0}"
STATUS_FILE="/work/build_status.json"
rm -f "$STATUS_FILE"

BUILD_RC=1
TOOLCHAIN_STR=""
SYSROOT_STR=""
GLIBC_CHECK="SKIPPED"

finish() {
  local rc=$?
  if [ "$BUILD_RC" -eq 0 ] && [ "$rc" -ne 0 ]; then
    BUILD_RC=$rc
  fi
  local ts
  ts="$(date -u +%Y-%m-%dT%H:%M:%SZ 2>/dev/null || echo unknown)"
  cat > "${STATUS_FILE}.tmp" <<EOF
{
  "exit_code": $BUILD_RC,
  "target": "$(printf '%s' "${BUILD_TARGET:-}" | tr '"' "'")",
  "toolchain": "$(printf '%s' "$TOOLCHAIN_STR" | tr '"' "'")",
  "sysroot": "$(printf '%s' "$SYSROOT_STR" | tr '"' "'")",
  "glibc_check": "$GLIBC_CHECK",
  "timestamp": "$ts"
}
EOF
  mv -f "${STATUS_FILE}.tmp" "$STATUS_FILE"
}
trap finish EXIT

if [ -f /work/.build_env ]; then
  # shellcheck disable=SC1091
  source /work/.build_env
fi

CROSS_COMPILE="${CROSS_COMPILE:-$(ls /opt/*/bin/*-gcc 2>/dev/null | head -n1 | sed 's/gcc$//')}"
[ -n "$CROSS_COMPILE" ] || { echo "ERROR: No aarch64 cross compiler found in /opt"; exit 1; }
CC="${CROSS_COMPILE}gcc"
READELF="${CROSS_COMPILE}readelf"
command -v "$CC" >/dev/null 2>&1 || { echo "ERROR: gcc not found for $CC"; exit 1; }
command -v "$READELF" >/dev/null 2>&1 || { echo "ERROR: readelf not found for $READELF"; exit 1; }
SYSROOT_STR="$($CC -print-sysroot)"
TOOLCHAIN_STR="$($CC --version | head -n1)"

echo "Using CC=$CC"
echo "Using TOOLCHAIN=$TOOLCHAIN_STR"
echo "Using SYSROOT=$SYSROOT_STR"

EXTRA_CFLAGS=""
if [ ! -f "$SYSROOT_STR/usr/include/SDL2/SDL_ttf.h" ]; then
  SDL_HDR_DIR="$(dirname "$(find /opt "$SYSROOT_STR" -name SDL_ttf.h 2>/dev/null | head -n1)")"
  if [ -n "$SDL_HDR_DIR" ] && [ "$SDL_HDR_DIR" != "." ]; then
    EXTRA_CFLAGS="-I$SDL_HDR_DIR"
    echo "Detected extra SDL include: $EXTRA_CFLAGS"
  fi
fi

# Static FFmpeg / soxr / r8brain / zlib (skipped when already built).
CROSS_COMPILE="$CROSS_COMPILE" bash build/build_deps.sh

make clean
# shellcheck disable=SC2086
make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT_STR" EXTRA_CFLAGS="$EXTRA_CFLAGS" $BUILD_TARGET

if [ "$RUN_HOST_TESTS" = "1" ] && command -v gcc >/dev/null 2>&1; then
  make host-tests
fi

if make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT_STR" verify-glibc; then
  GLIBC_CHECK="PASS"
else
  GLIBC_CHECK="FAIL"
  exit 1
fi

for ui_bin in /work/out/bin/bricktodap; do
  if [ -f "$ui_bin" ]; then
    echo "=== NEEDED libraries for $ui_bin ==="
    "$READELF" -d "$ui_bin" | grep NEEDED || true
    if "$READELF" -d "$ui_bin" | grep -q "libasound"; then
      echo "ERROR: $ui_bin must NOT link libasound!"
      exit 1
    fi
  fi
done

BUILD_RC=0
echo "=== BrickToDAP Docker build finished successfully ==="

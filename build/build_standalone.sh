#!/bin/bash
set -euo pipefail

# BrickToDAP Phase 5.1 — Standalone App / Daemon Packager for Stock MainUI (-DBRICK_STANDALONE_STOCK=1)
# Produces out/dist/BrickStandalone_<app>_<version>.zip (+ .sha256)

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT_DIR"

usage() {
    echo "Usage: $0 <app> [--version <ver>]"
    echo "  Supported <app>: sonata | kikoeru | jellyfin | settings_ui | btaudio | powertuner | usbaudio"
    exit 1
}

[ $# -ge 1 ] || usage
TARGET_APP="$1"
shift

VERSION=""
while [ $# -gt 0 ]; do
    case "$1" in
        --version)
            VERSION="${2:-}"
            shift 2
            ;;
        --version=*)
            VERSION="${1#*=}"
            shift
            ;;
        -h|--help)
            usage
            ;;
        *)
            echo "ERROR: Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

KIND=""
DIST_SUB=""
APP_FOLDER=""
case "$TARGET_APP" in
    sonata|vibe)
        KIND="app"; TARGET_APP="sonata"; DIST_SUB="Apps/SonataBrick"; APP_FOLDER="SonataBrick"
        ;;
    kikoeru)
        KIND="app"; DIST_SUB="Apps/Kikoeru"; APP_FOLDER="Kikoeru"
        ;;
    jellyfin)
        KIND="app"; DIST_SUB="Apps/Jellyfin"; APP_FOLDER="Jellyfin"
        ;;
    settings_ui)
        KIND="app"; DIST_SUB="Apps/SettingsUI"; APP_FOLDER="SettingsUI"
        ;;
    btaudio)
        KIND="daemon"; DIST_SUB="daemons/btaudio"; APP_FOLDER="BtAudioBrick"
        ;;
    powertuner)
        KIND="daemon"; DIST_SUB="daemons/powertuner"; APP_FOLDER="PowerTuner"
        ;;
    usbaudio)
        KIND="daemon"; DIST_SUB="daemons/usbaudio"; APP_FOLDER="UsbAudioBrick"
        ;;
    *)
        echo "ERROR: Unsupported standalone target '$TARGET_APP'" >&2
        usage
        ;;
esac

if [ -z "$VERSION" ]; then
    VERSION="$(git describe --tags --always 2>/dev/null || echo 'v1.0.0')"
fi
SAFE_VER="$(printf '%s' "$VERSION" | tr -cd 'A-Za-z0-9._-')"
[ -n "$SAFE_VER" ] || SAFE_VER="v1.0.0"

if [ -f "$ROOT_DIR/.build_env" ]; then
    # shellcheck disable=SC1091
    source "$ROOT_DIR/.build_env"
fi

CROSS_COMPILE="${CROSS_COMPILE:-$(ls /opt/*/bin/*-gcc 2>/dev/null | head -n1 | sed 's/gcc$//')}"
CC="${CROSS_COMPILE}gcc"
READELF="${CROSS_COMPILE}readelf"
SYSROOT="${SYSROOT:-}"
if [ -z "$SYSROOT" ] && command -v "$CC" >/dev/null 2>&1; then
    SYSROOT="$($CC -print-sysroot)"
fi
command -v "$CC" >/dev/null 2>&1 || { echo "ERROR: Cross compiler not found: $CC" >&2; exit 1; }
command -v "$READELF" >/dev/null 2>&1 || READELF="$(command -v readelf || true)"

EXTRA_CFLAGS="${EXTRA_CFLAGS:-}"
if [ -n "$SYSROOT" ] && [ ! -f "$SYSROOT/usr/include/SDL2/SDL_ttf.h" ]; then
    SDL_HDR_DIR="$(dirname "$(find /opt "$SYSROOT" -name SDL_ttf.h 2>/dev/null | head -n1)")"
    if [ -n "$SDL_HDR_DIR" ] && [ "$SDL_HDR_DIR" != "." ]; then
        EXTRA_CFLAGS="-I$SDL_HDR_DIR"
    fi
fi

# Standalone build with -DBRICK_STANDALONE_STOCK=1
rm -rf "$ROOT_DIR/obj/libs" "$ROOT_DIR/obj/${KIND}s/$TARGET_APP"
make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" EXTRA_CFLAGS="$EXTRA_CFLAGS" BRICK_STANDALONE_STOCK=1 libs
# shellcheck disable=SC2086
make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" EXTRA_CFLAGS="$EXTRA_CFLAGS" BRICK_STANDALONE_STOCK=1 "$KIND" "$KIND=$TARGET_APP"
make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" verify-glibc

STAGE_DIR="$ROOT_DIR/out/stage/standalone_${TARGET_APP}"
DIST_OUT="$ROOT_DIR/out/dist"
PKG_NAME="BrickStandalone_${TARGET_APP}_${SAFE_VER}.zip"
PKG_PATH="${DIST_OUT}/${PKG_NAME}"
SHA_PATH="${DIST_OUT}/BrickStandalone_${TARGET_APP}_${SAFE_VER}.sha256"

SRC_DIST="$ROOT_DIR/out/dist/${DIST_SUB}"
[ -d "$SRC_DIST" ] || { echo "ERROR: Expected dist dir missing: $SRC_DIST" >&2; exit 1; }

rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/Apps/$APP_FOLDER" "$DIST_OUT"
cp -a "$SRC_DIST/." "$STAGE_DIR/Apps/$APP_FOLDER/"

# Bundle standalone fallback resources (default theme, fonts, certs) so app works solo on Stock OS
mkdir -p "$STAGE_DIR/Apps/$APP_FOLDER/themes/hifi-dark"
cp -a "$ROOT_DIR/shared/themes/hifi-dark/." "$STAGE_DIR/Apps/$APP_FOLDER/themes/hifi-dark/"
# Default skin (turntable) + global palettes so solo apps match the desktop's colours
mkdir -p "$STAGE_DIR/Apps/$APP_FOLDER/themes/turntable" "$STAGE_DIR/Apps/$APP_FOLDER/themes/palettes"
cp -a "$ROOT_DIR/shared/themes/turntable/." "$STAGE_DIR/Apps/$APP_FOLDER/themes/turntable/"
cp -a "$ROOT_DIR/shared/themes/palettes/." "$STAGE_DIR/Apps/$APP_FOLDER/themes/palettes/"
cp -a "$ROOT_DIR/shared/themes/active_theme.conf" "$STAGE_DIR/Apps/$APP_FOLDER/themes/active_theme.conf"
if [ ! -d "$STAGE_DIR/Apps/$APP_FOLDER/fonts" ]; then
    mkdir -p "$STAGE_DIR/Apps/$APP_FOLDER/fonts"
    cp -a "$ROOT_DIR/shared/fonts/." "$STAGE_DIR/Apps/$APP_FOLDER/fonts/"
fi
if [ "$TARGET_APP" = "kikoeru" ] || [ "$TARGET_APP" = "jellyfin" ] || [ "$TARGET_APP" = "settings_ui" ]; then
    if [ -f "$ROOT_DIR/shared/certs/cacert.pem" ]; then
        mkdir -p "$STAGE_DIR/Apps/$APP_FOLDER/certs"
        cp -a "$ROOT_DIR/shared/certs/cacert.pem" "$STAGE_DIR/Apps/$APP_FOLDER/certs/cacert.pem"
    fi
fi

# Verify text encoding & GLIBC/libasound rules on standalone payload
format_bad=0
while IFS= read -r -d '' tf; do
    if LC_ALL=C grep -q $'\r' "$tf" 2>/dev/null; then
        echo "ERROR: CRLF detected in $tf" >&2
        format_bad=1
    fi
    bom_hex="$(dd if="$tf" bs=3 count=1 2>/dev/null | od -An -tx1 | tr -d ' \n')"
    if [ "$bom_hex" = "efbbbf" ]; then
        echo "ERROR: UTF-8 BOM detected in $tf" >&2
        format_bad=1
    fi
done < <(find "$STAGE_DIR" -type f \( -name '*.sh' -o -name '*.json' -o -name '*.conf' -o -name '*.ini' \) -print0)
[ "$format_bad" -eq 0 ] || exit 1

elf_bad=0
while IFS= read -r -d '' ef; do
    if file "$ef" 2>/dev/null | grep -q "ELF "; then
        vers="$($READELF -V "$ef" 2>/dev/null | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -Vu || true)"
        bad_v="$(echo "$vers" | awk -F'[_.]' 'NF>=3 { if ($2 > 2 || ($2 == 2 && $3 > 27)) print $0 }')"
        if [ -n "$bad_v" ]; then
            echo "ERROR: $ef exceeds GLIBC_2.27: $bad_v" >&2
            elf_bad=1
        fi
    fi
done < <(find "$STAGE_DIR" -type f -print0)
[ "$elf_bad" -eq 0 ] || exit 1

rm -f "$PKG_PATH" "$SHA_PATH"
if command -v python3 >/dev/null 2>&1; then
    python3 - "$STAGE_DIR" "$PKG_PATH" <<'PYEOF'
import os, sys, zipfile
src, dst = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(dst, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
    for root, dirs, files in os.walk(src):
        dirs.sort()
        for fn in sorted(files):
            full = os.path.join(root, fn)
            rel = os.path.relpath(full, src).replace(os.sep, "/")
            st = os.lstat(full)
            zi = zipfile.ZipInfo.from_file(full, rel)
            zi.external_attr = (st.st_mode & 0xFFFF) << 16
            with open(full, "rb") as f:
                zf.writestr(zi, f.read(), compress_type=zipfile.ZIP_DEFLATED)
PYEOF
elif command -v zip >/dev/null 2>&1; then
    (cd "$STAGE_DIR" && zip -q -r "$PKG_PATH" .)
else
    echo "ERROR: Neither python3 nor zip is installed to create release archive" >&2
    exit 1
fi

(cd "$DIST_OUT" && sha256sum "$PKG_NAME" > "$SHA_PATH")
echo "=== [standalone] Packaged: $PKG_PATH ($(du -h "$PKG_PATH" | awk '{print $1}')) ==="

#!/bin/bash
set -euo pipefail

# BrickToDAP stock-OS overlay packager
# Produces out/dist/BrickToDAP_<version>_StockOverlay.zip (+ .sha256 & manifest.txt).
# Unzip the archive onto the root of a stock TrimUI Brick SD card, then run
# "Install BrickToDAP" from the stock Apps list once.

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT_DIR"

VERSION=""
SKIP_BUILD=0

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
        --skip-build)
            SKIP_BUILD=1
            shift
            ;;
        -h|--help)
            echo "Usage: $0 [--version <ver>] [--skip-build]"
            exit 0
            ;;
        *)
            echo "ERROR: Unknown argument: $1" >&2
            exit 1
            ;;
    esac
done

if [ -z "$VERSION" ] && [ -f "$ROOT_DIR/VERSION" ]; then
    VERSION="v$(tr -d '\r\n ' < "$ROOT_DIR/VERSION")"
fi
if [ -z "$VERSION" ]; then
    VERSION="$(git describe --tags --always 2>/dev/null || echo 'v0.0.0')"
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
if ! command -v "$READELF" >/dev/null 2>&1; then
    READELF="$(command -v readelf || true)"
fi

if [ "$SKIP_BUILD" -eq 0 ]; then
    command -v "$CC" >/dev/null 2>&1 || { echo "ERROR: Cross compiler not found: $CC" >&2; exit 1; }
    EXTRA_CFLAGS="${EXTRA_CFLAGS:-}"
    if [ -n "$SYSROOT" ] && [ ! -f "$SYSROOT/usr/include/SDL2/SDL_ttf.h" ]; then
        SDL_HDR_DIR="$(dirname "$(find /opt "$SYSROOT" -name SDL_ttf.h 2>/dev/null | head -n1)")"
        if [ -n "$SDL_HDR_DIR" ] && [ "$SDL_HDR_DIR" != "." ]; then
            EXTRA_CFLAGS="-I$SDL_HDR_DIR"
        fi
    fi
    make clean
    # shellcheck disable=SC2086
    make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" EXTRA_CFLAGS="$EXTRA_CFLAGS" libs apps daemons
    make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" check-headers
    if command -v gcc >/dev/null 2>&1; then
        make host-tests
    fi
    make CROSS_COMPILE="$CROSS_COMPILE" SYSROOT="$SYSROOT" verify-glibc
fi

STAGE_DIR="$ROOT_DIR/out/stage/bundle"
DIST_OUT="$ROOT_DIR/out/dist"
PKG_NAME="BrickToDAP_${SAFE_VER}_StockOverlay.zip"
PKG_PATH="${DIST_OUT}/${PKG_NAME}"
MANIFEST_PATH="${DIST_OUT}/BrickToDAP_${SAFE_VER}_StockOverlay.manifest.txt"
SHA_PATH="${DIST_OUT}/BrickToDAP_${SAFE_VER}_StockOverlay.sha256"

rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/System/bricktodap/daemons" \
         "$STAGE_DIR/System/bricktodap/themes" \
         "$STAGE_DIR/System/bricktodap/fonts" \
         "$STAGE_DIR/System/bricktodap/certs" \
         "$STAGE_DIR/System/bricktodap/scripts" \
         "$STAGE_DIR/System/fonts" \
         "$STAGE_DIR/System/certs" \
         "$STAGE_DIR/Apps" \
         "$DIST_OUT"

# 1. Core Shell + Boot Guard (/mnt/SDCARD/System/bricktodap/)
[ -d "$ROOT_DIR/out/dist/BrickToDAP" ] || { echo "ERROR: Missing out/dist/BrickToDAP; run build first" >&2; exit 1; }
cp -a "$ROOT_DIR/out/dist/BrickToDAP/." "$STAGE_DIR/System/bricktodap/"

# Mirror shared assets into standard /mnt/SDCARD/System/ roots
cp -a "$ROOT_DIR/shared/themes/." "$STAGE_DIR/System/bricktodap/themes/"
cp -a "$ROOT_DIR/shared/fonts/."  "$STAGE_DIR/System/fonts/"
cp -a "$ROOT_DIR/shared/fonts/."  "$STAGE_DIR/System/bricktodap/fonts/"
if [ -f "$ROOT_DIR/shared/certs/cacert.pem" ]; then
    cp -a "$ROOT_DIR/shared/certs/cacert.pem" "$STAGE_DIR/System/certs/cacert.pem"
    cp -a "$ROOT_DIR/shared/certs/cacert.pem" "$STAGE_DIR/System/bricktodap/certs/cacert.pem"
fi
cp -a "$ROOT_DIR/shared/scripts/." "$STAGE_DIR/System/bricktodap/scripts/"

# 2. Resident Daemons (/mnt/SDCARD/System/bricktodap/daemons/<name>/)
for d in usbaudio btaudio powertuner tailscale; do
    if [ -d "$ROOT_DIR/out/dist/daemons/$d" ]; then
        mkdir -p "$STAGE_DIR/System/bricktodap/daemons/$d"
        cp -a "$ROOT_DIR/out/dist/daemons/$d/." "$STAGE_DIR/System/bricktodap/daemons/$d/"
    else
        echo "ERROR: Missing staged daemon out/dist/daemons/$d" >&2
        exit 1
    fi
done

# 3. Integrated Apps (/mnt/SDCARD/Apps/<AppName>/)
for app_dir in SonataBrick Kikoeru Jellyfin BrickDAC BrickBT BrickGamepad BrickBootBoost SettingsUI; do
    if [ -d "$ROOT_DIR/out/dist/Apps/$app_dir" ]; then
        mkdir -p "$STAGE_DIR/Apps/$app_dir"
        cp -a "$ROOT_DIR/out/dist/Apps/$app_dir/." "$STAGE_DIR/Apps/$app_dir/"
    else
        echo "ERROR: Missing staged app out/dist/Apps/$app_dir" >&2
        exit 1
    fi
done

# 3b. Stock launcher entries (install / restore), version stamp, install notes
cp -a "$ROOT_DIR/shared/overlay/." "$STAGE_DIR/"
# The desktop writes this file when the user picks a skin or palette; shipping it would reset
# that choice on every upgrade. Without it bu_theme uses the same default (turntable + vinyl).
rm -f "$STAGE_DIR/System/bricktodap/themes/active_theme.conf"
chmod +x "$STAGE_DIR"/Apps/BrickToDAPSetup/launch.sh "$STAGE_DIR"/Apps/BrickToDAPRestore/launch.sh
printf '%s\n' "${SAFE_VER#v}" > "$STAGE_DIR/System/bricktodap/VERSION"
# License texts and third-party notices travel with the binaries.
mkdir -p "$STAGE_DIR/System/bricktodap/licenses"
cp "$ROOT_DIR"/LICENSES/*.txt "$ROOT_DIR/LICENSE.md" "$ROOT_DIR/THIRD_PARTY_LICENSES.md" \
   "$STAGE_DIR/System/bricktodap/licenses/"
if [ ! -f "$STAGE_DIR/System/bricktodap/daemons/tailscale/bin/tailscaled" ]; then
    echo "WARNING: daemons/tailscale/pkg/bin/ has no tailscale/tailscaled; Tailscale will not work" >&2
fi

# 3c. Kikoeru decodes through a standalone ffmpeg (./bin/ffmpeg). The 51 MB binary is not
#     tracked in git; drop it at build/assets/kikoeru/ffmpeg (or set KIKOERU_FFMPEG).
KIKOERU_FFMPEG="${KIKOERU_FFMPEG:-$ROOT_DIR/build/assets/kikoeru/ffmpeg}"
if [ -f "$KIKOERU_FFMPEG" ]; then
    mkdir -p "$STAGE_DIR/Apps/Kikoeru/bin"
    cp -a "$KIKOERU_FFMPEG" "$STAGE_DIR/Apps/Kikoeru/bin/ffmpeg"
    chmod +x "$STAGE_DIR/Apps/Kikoeru/bin/ffmpeg"
else
    echo "WARNING: $KIKOERU_FFMPEG not found; Kikoeru playback will need Apps/Kikoeru/bin/ffmpeg" >&2
fi

# 4. Pre-pack Format & Binary Verification Gates (UTF-8 no-BOM, Unix LF, <= GLIBC_2.27, ZERO libasound)
echo "[bundle] Verifying text encoding (no UTF-8 BOM, Unix LF) across staged scripts/configs..."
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
done < <(find "$STAGE_DIR" -type f \( -name '*.sh' -o -name '*.json' -o -name '*.conf' -o -name '*.ini' -o -name '*.dist' -o -name '*.txt' -o -name 'VERSION' \) -print0)
[ "$format_bad" -eq 0 ] || exit 1

echo "[bundle] Verifying ARM64 ELF GLIBC <= 2.27 and ZERO libasound invariants..."
elf_bad=0
while IFS= read -r -d '' ef; do
    if file "$ef" 2>/dev/null | grep -q "ELF "; then
        vers="$($READELF -V "$ef" 2>/dev/null | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -Vu || true)"
        bad_v="$(echo "$vers" | awk -F'[_.]' 'NF>=3 { if ($2 > 2 || ($2 == 2 && $3 > 27)) print $0 }')"
        if [ -n "$bad_v" ]; then
            echo "ERROR: $ef exceeds GLIBC_2.27: $bad_v" >&2
            elf_bad=1
        fi
        case "$(basename "$ef")" in
            bricktodap|brick_boot_check|settings_ui|powertuner_daemon|brick_osd|brick_idle|btaudio_daemon|tailscale_state_pub|brick_gamepad)
                if "$READELF" -d "$ef" 2>/dev/null | grep -q "libasound"; then
                    echo "ERROR: Protected binary $ef dynamically links libasound!" >&2
                    elf_bad=1
                fi
                ;;
        esac
    fi
done < <(find "$STAGE_DIR" -type f -print0)
[ "$elf_bad" -eq 0 ] || exit 1

# 5. Archive Bundle ZIP + Manifest + SHA256
rm -f "$PKG_PATH" "$SHA_PATH" "$MANIFEST_PATH"
(
    cd "$STAGE_DIR"
    find . -type f | sort | sed 's|^\./||' > "$MANIFEST_PATH"
)

if command -v python3 >/dev/null 2>&1; then
    python3 - "$STAGE_DIR" "$PKG_PATH" <<'PYEOF'
import os, stat, sys, zipfile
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
echo "=== [bundle] Packaged: $PKG_PATH ($(du -h "$PKG_PATH" | awk '{print $1}')) ==="

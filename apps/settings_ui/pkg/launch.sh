#!/bin/sh
APP_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
cd "$APP_DIR" || exit 1

export SDL_NOMOUSE=1
export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"

if [ -d /mnt/SDCARD/System/bricktodap/themes ]; then
    export BRICK_THEME_DIR="/mnt/SDCARD/System/bricktodap/themes"
fi
if [ -d /mnt/SDCARD/System/bricktodap/fonts ]; then
    export BRICK_FONT_DIR="/mnt/SDCARD/System/bricktodap/fonts"
elif [ -d /mnt/SDCARD/System/fonts ]; then
    export BRICK_FONT_DIR="/mnt/SDCARD/System/fonts"
fi
if [ -r /mnt/SDCARD/System/certs/cacert.pem ]; then
    export SSL_CERT_FILE="/mnt/SDCARD/System/certs/cacert.pem"
fi

chmod +x "$APP_DIR/settings_ui" 2>/dev/null || true
exec "$APP_DIR/settings_ui" "$@" >/tmp/settings_ui.log 2>&1

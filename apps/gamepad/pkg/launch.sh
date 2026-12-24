#!/bin/sh
APP_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
cd "$APP_DIR" || exit 1

export SDL_NOMOUSE=1
export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"
SYS=/mnt/SDCARD/System
[ -d "$SYS/bricktodap/themes" ] && export BRICK_THEME_DIR="$SYS/bricktodap/themes"
[ -d "$SYS/bricktodap" ] && export BRICK_CONFIG_DIR="$SYS/bricktodap"
if [ -d "$SYS/bricktodap/fonts" ]; then export BRICK_FONT_DIR="$SYS/bricktodap/fonts"
elif [ -d "$SYS/fonts" ]; then export BRICK_FONT_DIR="$SYS/fonts"; fi

chmod +x ./brick_gamepad ./btpad.sh 2>/dev/null || true

./brick_gamepad "$@" >/tmp/brick_gamepad.log 2>&1
RC=$?

# Safety net: restore Bluetooth even if brick_gamepad crashed or was killed with SIGKILL.
sh ./btpad.sh off >>/tmp/brick_gamepad.log 2>&1
exit $RC

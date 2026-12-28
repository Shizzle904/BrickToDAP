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

chmod +x ./brick_bootboost ./bootboost.sh 2>/dev/null || true
exec ./brick_bootboost "$@" >/tmp/brick_bootboost.log 2>&1

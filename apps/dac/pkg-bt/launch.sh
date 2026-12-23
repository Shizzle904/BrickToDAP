#!/bin/sh
APP_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
cd "$APP_DIR" || exit 1

export SDL_NOMOUSE=1
export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"
SYS=/mnt/SDCARD/System
[ -d $SYS/bricktodap/themes ] && export BRICK_THEME_DIR="$SYS/bricktodap/themes"
[ -d $SYS/bricktodap ] && export BRICK_CONFIG_DIR="$SYS/bricktodap"
if [ -d $SYS/bricktodap/fonts ]; then export BRICK_FONT_DIR="$SYS/bricktodap/fonts"
elif [ -d $SYS/fonts ]; then export BRICK_FONT_DIR="$SYS/fonts"; fi

chmod +x ./brick_bt 2>/dev/null || true
# Kernel messages on the slow serial console stall interrupts long enough to be heard.
PRINTK="$(cat /proc/sys/kernel/printk 2>/dev/null)"
echo "1 4 1 7" > /proc/sys/kernel/printk 2>/dev/null || true

./brick_bt --bt "$@" >/tmp/brick_bt.log 2>&1
RC=$?

# Does nothing after a normal exit; after a crash it puts Bluetooth back to feeding headphones.
BTCTL=$SYS/bricktodap/daemons/btaudio/scripts/daemon.sh
[ -f /tmp/btaudio_role ] && sh "$BTCTL" role source >>/tmp/brick_bt.log 2>&1
rm -f /tmp/usbeq_app_dac.bin
[ -n "$PRINTK" ] && echo "$PRINTK" > /proc/sys/kernel/printk 2>/dev/null
exit $RC

#!/bin/sh
set -e

STOCK="/usr/trimui/bin/MainUI.stock"
TARGET="/usr/trimui/bin/MainUI"
STARTS_DIR="/mnt/SDCARD/System/starts"

if [ ! -s "$STOCK" ]; then
    echo "ERROR: $STOCK not found or empty; aborting restore!"
    exit 1
fi

cp -p "$STOCK" "${TARGET}.restore.tmp"
chmod 0755 "${TARGET}.restore.tmp"
mv -f "${TARGET}.restore.tmp" "$TARGET"

if [ -d "$STARTS_DIR" ]; then
    for s in ledmode_boot.sh cpumax_boot.sh btaudio_boot.sh usbaudio_boot.sh tailscale_boot.sh; do
        if [ -f "$STARTS_DIR/${s}.disabled" ]; then
            mv -f "$STARTS_DIR/${s}.disabled" "$STARTS_DIR/$s"
            chmod +x "$STARTS_DIR/$s"
        fi
    done
fi

if [ -f /mnt/SDCARD/Apps/BrickBootBoost/bootboost.sh ]; then
    sh /mnt/SDCARD/Apps/BrickBootBoost/bootboost.sh restore_all || true
fi

killall -CONT led_daemon.sh trimui_scened 2>/dev/null || true
killall brick_osd brick_idle 2>/dev/null || true
killall -CONT trimui_osdd 2>/dev/null || true
rm -f /tmp/bricktodap_stock_mode /tmp/bricktodap_crash_cnt /tmp/bricktodap.pid /tmp/brick_shell.pid
sync
echo "Stock MainUI restored cleanly."

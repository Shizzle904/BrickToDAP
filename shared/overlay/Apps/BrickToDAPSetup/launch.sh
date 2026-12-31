#!/bin/sh
# BrickToDAP one-tap installer for the stock TrimUI launcher.
# Installs the MainUI boot wrapper (stock MainUI is kept as MainUI.stock), then reboots
# straight into the BrickToDAP desktop. On failure it returns to the stock launcher and
# leaves the reason in /mnt/SDCARD/System/bricktodap/install.log.

SYS_DIR="/mnt/SDCARD/System/bricktodap"
LOG="$SYS_DIR/install.log"
LED="/sys/class/led_anim"

led() {
    [ -d "$LED" ] || return 0
    echo 1 > "$LED/effect_enable" 2>/dev/null
    for z in lr m; do
        echo "$1" > "$LED/effect_rgb_hex_$z" 2>/dev/null
        echo "$2" > "$LED/effect_cycles_$z" 2>/dev/null
        echo 600 > "$LED/effect_duration_$z" 2>/dev/null
        echo 1 > "$LED/effect_$z" 2>/dev/null
    done
}

[ -f "$LOG" ] && mv -f "$LOG" "$LOG.old" 2>/dev/null

{
    echo "=== BrickToDAP$(cat "$SYS_DIR/VERSION" 2>/dev/null || echo '?') install $(date) ==="
    echo "firmware: $(cat /etc/version 2>/dev/null || echo unknown)"
} > "$LOG" 2>&1

if [ ! -f "$SYS_DIR/bricktodap" ] || [ ! -f "$SYS_DIR/scripts/install_bricktodap.sh" ]; then
    echo "ERROR: $SYS_DIR is incomplete; copy the whole overlay package to the SD card root first." >> "$LOG"
    led FF3030 3
    sync
    exit 1
fi

rm -f /tmp/bricktodap_install_step
led FFB000 2
sh "$SYS_DIR/scripts/install_bricktodap.sh" >> "$LOG" 2>&1
RC=$?
echo "install_bricktodap.sh rc=$RC" >> "$LOG"

UI="$SYS_DIR/brick_install_ui"

if [ "$RC" -ne 0 ]; then
    led FF3030 3
    sync
    # Leave the failed step and the log location on screen before the stock UI comes back.
    STEP="$(cat /tmp/bricktodap_install_step 2>/dev/null || echo 1)"
    if [ -x "$UI" ]; then "$UI" fail "$STEP" >/dev/null 2>&1 && sleep 8; fi
    exit 1
fi
if [ -x "$UI" ]; then "$UI" 7 >/dev/null 2>&1 || true; fi

rm -f /tmp/bricktodap_stock_mode /tmp/bricktodap_crash_cnt
led 30FF60 2
echo "OK: rebooting into BrickToDAP" >> "$LOG"
sync
sleep 2
reboot

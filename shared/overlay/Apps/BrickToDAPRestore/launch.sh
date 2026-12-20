#!/bin/sh
# Restore the stock TrimUI launcher as the boot UI, then reboot.
# BrickToDAP files stay on the SD card; run "Install BrickToDAP" again to switch back.

SYS_DIR="/mnt/SDCARD/System/bricktodap"
LOG="$SYS_DIR/restore.log"

echo "=== BrickToDAP restore $(date) ===" > "$LOG" 2>&1

if [ ! -s /usr/trimui/bin/MainUI.stock ]; then
    echo "Nothing to restore: /usr/trimui/bin/MainUI.stock not found (stock UI already active)." >> "$LOG"
    sync
    exit 0
fi

# Stop the resident BrickToDAP daemons so they do not keep running under the stock UI.
for d in powertuner btaudio usbaudio tailscale; do
    s="$SYS_DIR/daemons/$d/scripts/daemon.sh"
    [ -f "$s" ] && sh "$s" stop >> "$LOG" 2>&1
done

sh "$SYS_DIR/scripts/restore_stock.sh" >> "$LOG" 2>&1
RC=$?
echo "restore_stock.sh rc=$RC" >> "$LOG"
sync
[ "$RC" -eq 0 ] || exit 1
sleep 1
reboot

#!/bin/sh
APP_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
cd "$APP_DIR" || exit 1

export SDL_NOMOUSE=1
export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"

if [ -d /mnt/SDCARD/System/bricktodap/themes ]; then
    export BRICK_THEME_DIR="/mnt/SDCARD/System/bricktodap/themes"
else
    export BRICK_THEME_DIR="$APP_DIR/themes"
fi

if [ -d /mnt/SDCARD/System/fonts ]; then
    export BRICK_FONT_DIR="/mnt/SDCARD/System/fonts"
else
    export BRICK_FONT_DIR="$APP_DIR/fonts"
fi

if [ -f /mnt/SDCARD/System/certs/cacert.pem ]; then
    export SSL_CERT_FILE="/mnt/SDCARD/System/certs/cacert.pem"
elif [ -f "$APP_DIR/certs/cacert.pem" ]; then
    export SSL_CERT_FILE="$APP_DIR/certs/cacert.pem"
fi

STOPPED_FILE="/tmp/bricktodap_stopped_pids"
rm -f "$STOPPED_FILE" /tmp/bricktodap_stock_mode

pause_matching() {
    pat="$1"
    for p in /proc/[0-9]*; do
        pid="${p#/proc/}"
        [ "$pid" = "$$" ] && continue
        [ -r "$p/cmdline" ] || continue
        cmd=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)
        case "$cmd" in
            *"$pat"*)
                if kill -STOP "$pid" 2>/dev/null; then
                    echo "$pid" >> "$STOPPED_FILE"
                fi
                ;;
        esac
    done
}

pause_matching "led_daemon.sh"
pause_matching "trimui_scened"
killall -STOP led_daemon.sh trimui_scened 2>/dev/null || true

LOG="/tmp/bricktodap.log"
echo "=== BrickToDAP start $(date) ===" > "$LOG"
"$APP_DIR/bricktodap" >> "$LOG" 2>&1
RC=$?
echo "=== BrickToDAP exit RC=$RC ===" >> "$LOG"

if [ -f "$STOPPED_FILE" ]; then
    while read -r pid; do
        [ -n "$pid" ] && kill -CONT "$pid" 2>/dev/null || true
    done < "$STOPPED_FILE"
    rm -f "$STOPPED_FILE"
fi
killall -CONT led_daemon.sh trimui_scened 2>/dev/null || true

exit $RC

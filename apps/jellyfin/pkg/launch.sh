#!/bin/sh
APPDIR="$(cd "$(dirname "$0")" && pwd)"
cd "$APPDIR" || exit 1

export LD_LIBRARY_PATH="/usr/trimui/lib:/mnt/SDCARD/System/lib:$APPDIR/lib:${LD_LIBRARY_PATH:-}"
export PATH="$APPDIR/bin:/mnt/SDCARD/Apps/SonataBrick/bin:$PATH"
export SDL_NOMOUSE=1

if [ -z "${BRICK_THEME_DIR:-}" ]; then
    if [ -d /mnt/SDCARD/System/themes ]; then
        export BRICK_THEME_DIR=/mnt/SDCARD/System/themes
    else
        export BRICK_THEME_DIR=/mnt/SDCARD/Apps/System/themes
    fi
fi

if [ -z "${BRICK_FONT_DIR:-}" ]; then
    if [ -d /mnt/SDCARD/System/fonts ]; then
        export BRICK_FONT_DIR=/mnt/SDCARD/System/fonts
    else
        export BRICK_FONT_DIR=/mnt/SDCARD/Apps/System/fonts
    fi
fi

if [ -z "${BRICK_CONFIG_DIR:-}" ]; then
    export BRICK_CONFIG_DIR=/mnt/SDCARD/System/config
fi

if [ -z "${SSL_CERT_FILE:-}" ]; then
    for ca in \
        /mnt/SDCARD/System/certs/cacert.pem \
        "$APPDIR/cacert.pem" \
        /mnt/SDCARD/Apps/Kikoeru/cacert.pem \
        /etc/ssl/certs/ca-certificates.crt; do
        if [ -r "$ca" ]; then
            export SSL_CERT_FILE="$ca"
            break
        fi
    done
fi

chmod +x ./jellyfin ./bin/ffmpeg 2>/dev/null || true

BRICKTODAP_ACTIVE=0
if [ -f /tmp/bricktodap.pid ]; then
    BTD_PID="$(cat /tmp/bricktodap.pid 2>/dev/null)"
    if [ -n "$BTD_PID" ] && kill -0 "$BTD_PID" 2>/dev/null; then
        BRICKTODAP_ACTIVE=1
    fi
fi

STOPPED_FILE=/tmp/jellyfin_stopped_pids
rm -f "$STOPPED_FILE"

cleanup() {
    if [ "$BRICKTODAP_ACTIVE" = "0" ]; then
        if [ -f "$STOPPED_FILE" ]; then
            while read -r pid; do
                [ -n "$pid" ] && kill -CONT "$pid" 2>/dev/null || true
            done < "$STOPPED_FILE"
            rm -f "$STOPPED_FILE"
        fi
        killall -CONT cpumax_boot.sh 2>/dev/null || true
        killall -CONT led_daemon.sh 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

if [ -f app.log ]; then
    log_sz=$(wc -c < app.log 2>/dev/null || echo 0)
    if [ "$log_sz" -gt 1048576 ]; then
        mv -f app.log app.log.old 2>/dev/null || : > app.log
    fi
fi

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

if [ "$BRICKTODAP_ACTIVE" = "0" ]; then
    pause_matching "led_daemon.sh"
    pause_matching "cpumax_boot.sh"
    killall -STOP led_daemon.sh 2>/dev/null || true
    killall -STOP cpumax_boot.sh 2>/dev/null || true
fi

echo "=== launch $(date) ===" >> app.log
./jellyfin >> app.log 2>&1
RC=$?
echo "=== exit rc=$RC ===" >> app.log
exit $RC

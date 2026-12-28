#!/bin/sh
# brick_osd controller: BrickToDAP's volume/brightness/battery pop-ups in place of trimui_osdd.
# Keep the stock OSD instead by creating /mnt/SDCARD/System/bricktodap/use_stock_osd.

APPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$APPDIR/bin/brick_osd"
PIDF="/tmp/brick_osd.pid"
LOGF="/tmp/brick_osd.log"
CONF_DIR="${BRICK_CONFIG_DIR:-/mnt/SDCARD/System/bricktodap}"

find_pid() {
    p=$(cat "$PIDF" 2>/dev/null)
    if [ -n "$p" ] && [ "$(cat "/proc/$p/comm" 2>/dev/null)" = "brick_osd" ]; then
        printf '%s' "$p"
        return 0
    fi
    pidof brick_osd 2>/dev/null | cut -d' ' -f1 | grep .
}

do_start() {
    [ -f /tmp/bricktodap_stock_mode ] && return 0
    [ -f "$CONF_DIR/use_stock_osd" ] && return 0
    [ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || return 1
    find_pid >/dev/null && return 0
    export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"
    export BRICK_CONFIG_DIR="$CONF_DIR"
    export BRICK_THEME_DIR="$CONF_DIR/themes"
    # The wrapper shell resumes the stock OSD even if brick_osd is killed outright.
    # Stock BusyBox has no setsid; an ignored SIGHUP detaches well enough.
    SETSID=""
    command -v setsid >/dev/null 2>&1 && SETSID=setsid
    ( trap '' HUP; $SETSID sh -c '"$1"; killall -CONT trimui_osdd' sh "$BIN" >> "$LOGF" 2>&1 < /dev/null & )
    return 0
}

do_stop() {
    p=$(find_pid)
    if [ -n "$p" ]; then
        kill -TERM "$p" 2>/dev/null || true
        i=0
        while [ "$i" -lt 10 ] && kill -0 "$p" 2>/dev/null; do
            i=$((i + 1))
            sleep 0.1 2>/dev/null || sleep 1
        done
        kill -KILL "$p" 2>/dev/null || true
    fi
    killall -CONT trimui_osdd 2>/dev/null || true
    rm -f "$PIDF"
    return 0
}

case "$1" in
    start|boot) do_start ;;
    stop)       do_stop ;;
    restart)    do_stop; do_start ;;
    status)
        if p=$(find_pid); then echo "running pid=$p"; else echo "stopped"; fi
        ;;
    *)
        echo "Usage: $0 {start|stop|restart|boot|status}"
        exit 1
        ;;
esac

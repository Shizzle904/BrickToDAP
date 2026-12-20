#!/bin/sh
# brick_idle controller: BrickToDAP's idle dim / deep sleep in place of the stock idle timer.
# Turn it off (or change the minutes) in Settings > System > Power; see idle.conf.

APPDIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$APPDIR/bin/brick_idle"
PIDF="/tmp/brick_idle.pid"
LOGF="/tmp/brick_idle.log"
CONF_DIR="${BRICK_CONFIG_DIR:-/mnt/SDCARD/System/bricktodap}"

find_pid() {
    p=$(cat "$PIDF" 2>/dev/null)
    if [ -n "$p" ] && [ "$(cat "/proc/$p/comm" 2>/dev/null)" = "brick_idle" ]; then
        printf '%s' "$p"
        return 0
    fi
    pidof brick_idle 2>/dev/null | cut -d' ' -f1 | grep .
}

do_start() {
    [ -f /tmp/bricktodap_stock_mode ] && return 0
    [ -x "$BIN" ] || chmod +x "$BIN" 2>/dev/null || return 1
    find_pid >/dev/null && return 0
    export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"
    export BRICK_CONFIG_DIR="$CONF_DIR"
    SETSID=""
    command -v setsid >/dev/null 2>&1 && SETSID=setsid
    # The wrapper shell hands the idle timer back to the stock system even after a hard kill.
    ( trap '' HUP; $SETSID sh -c '"$1"; "$1" --release' sh "$BIN" >> "$LOGF" 2>&1 < /dev/null & )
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
    "$BIN" --release 2>/dev/null || true
    rm -f "$PIDF"
    return 0
}

case "$1" in
    start|boot) do_start ;;
    stop)       do_stop ;;
    restart)    do_stop; do_start ;;
    status)
        if p=$(find_pid); then
            echo "running pid=$p"
            cat /tmp/brick_idle.status 2>/dev/null
        else
            echo "stopped"
        fi
        ;;
    *)
        echo "Usage: $0 {start|stop|restart|boot|status}"
        exit 1
        ;;
esac

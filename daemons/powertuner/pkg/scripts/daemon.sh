#!/bin/sh
# PowerTuner Headless Daemon controller for TrimUI Brick

APPDIR="$(cd "$(dirname "$0")/.." && pwd)"
PIDF="/tmp/powertuner_daemon.pid"
LOGF="/tmp/powertuner_daemon.log"

find_pid() {
    if [ -r "$PIDF" ]; then
        p=$(cat "$PIDF" 2>/dev/null)
        if [ -n "$p" ] && kill -0 "$p" 2>/dev/null && [ -r "/proc/$p/cmdline" ]; then
            argv0=$(tr '\0' '\n' < "/proc/$p/cmdline" 2>/dev/null | head -n 1)
            case "$argv0" in
                *powertuner_daemon) printf '%s' "$p"; return 0 ;;
            esac
        fi
    fi
    if command -v pidof >/dev/null 2>&1; then
        for p in $(pidof powertuner_daemon 2>/dev/null); do
            if [ -r "/proc/$p/cmdline" ]; then
                argv0=$(tr '\0' '\n' < "/proc/$p/cmdline" 2>/dev/null | head -n 1)
                case "$argv0" in
                    *powertuner_daemon)
                        echo "$p" > "$PIDF"
                        printf '%s' "$p"
                        return 0
                        ;;
                esac
            fi
        done
        return 1
    fi
    for p in /proc/[0-9]*; do
        pid="${p#/proc/}"
        [ "$pid" = "$$" ] && continue
        [ -r "$p/cmdline" ] || continue
        argv0=$(tr '\0' '\n' < "$p/cmdline" 2>/dev/null | head -n 1)
        case "$argv0" in
            *powertuner_daemon)
                echo "$pid" > "$PIDF"
                printf '%s' "$pid"
                return 0
                ;;
        esac
    done
    return 1
}

# The daemon switches the battery charger off for the charge limit; if it was killed, switch it
# back on here. A running daemon manages the bit itself and clears the marker.
CHG_MARK="/mnt/SDCARD/System/bricktodap/charge_hold.flag"
AXP_REGS="/sys/kernel/debug/regmap/6-0034/registers"
restore_charger() {
    [ -f "$CHG_MARK" ] || return 0
    v=$(sed -n 's/^19: *\([0-9a-fA-F][0-9a-fA-F]\).*/\1/p' "$AXP_REGS" 2>/dev/null | head -n 1)
    [ -n "$v" ] || return 0
    printf '19 %02x\n' "$((0x$v | 2))" > "$AXP_REGS" 2>/dev/null && rm -f "$CHG_MARK" /tmp/brick_charge_hold
}

do_start() {
    p=$(find_pid)
    if [ -n "$p" ]; then
        return 0
    fi
    chmod +x "$APPDIR/bin/powertuner_daemon" 2>/dev/null || true
    export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"
    export BRICK_CONFIG_DIR="/mnt/SDCARD/System/bricktodap"
    if command -v setsid >/dev/null 2>&1; then
        ( setsid "$APPDIR/bin/powertuner_daemon" >> "$LOGF" 2>&1 < /dev/null & )
    else
        ( trap '' HUP; "$APPDIR/bin/powertuner_daemon" >> "$LOGF" 2>&1 < /dev/null & )
    fi
    i=0
    while [ "$i" -lt 20 ]; do
        p=$(find_pid)
        [ -n "$p" ] && return 0
        i=$((i + 1))
        sleep 0.1 2>/dev/null || sleep 1
    done
    return 1
}

do_stop() {
    p=$(find_pid)
    # A FIFO left behind by a killed daemon has no reader: writing to it would block forever
    # (and deep_sleep.sh calls us with the screen already off and keymon stopped).
    if [ -n "$p" ] && [ -p /tmp/powertuner.ctl ]; then
        printf 'quit\n' > /tmp/powertuner.ctl 2>/dev/null || true
        sleep 0.2 2>/dev/null || true
        p=$(find_pid)
    fi
    if [ -n "$p" ]; then
        kill -TERM "$p" 2>/dev/null || true
        i=0
        while [ "$i" -lt 15 ]; do
            kill -0 "$p" 2>/dev/null || break
            i=$((i + 1))
            sleep 0.1 2>/dev/null || sleep 1
        done
        kill -0 "$p" 2>/dev/null && kill -KILL "$p" 2>/dev/null || true
    fi
    rm -f "$PIDF"
    restore_charger
    [ -p /tmp/powertuner.ctl ] && rm -f /tmp/powertuner.ctl
    return 0
}

case "$1" in
    start|boot) do_start ;;
    stop)       do_stop ;;
    restart)    do_stop; do_start ;;
    status)
        p=$(find_pid)
        if [ -n "$p" ]; then
            echo "running pid=$p"
        else
            echo "stopped"
        fi
        ;;
    *)
        echo "Usage: $0 {start|stop|restart|boot|status}"
        exit 1
        ;;
esac

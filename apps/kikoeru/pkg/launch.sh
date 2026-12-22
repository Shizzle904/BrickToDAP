#!/bin/sh
APP_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
cd "$APP_DIR" || exit 1

export HOME="$APP_DIR"
export XDG_DATA_HOME="$APP_DIR"
export SDL_NOMOUSE=1
export PATH="$APP_DIR/bin:/mnt/SDCARD/System/bin:$PATH"
export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"

if [ -d /mnt/SDCARD/System/bricktodap ]; then
    export BRICK_CONFIG_DIR="/mnt/SDCARD/System/bricktodap"
fi
if [ -d /mnt/SDCARD/System/bricktodap/themes ]; then
    export BRICK_THEME_DIR="/mnt/SDCARD/System/bricktodap/themes"
fi
if [ -d /mnt/SDCARD/System/bricktodap/fonts ]; then
    export BRICK_FONT_DIR="/mnt/SDCARD/System/bricktodap/fonts"
elif [ -d /mnt/SDCARD/System/fonts ]; then
    export BRICK_FONT_DIR="/mnt/SDCARD/System/fonts"
fi
if [ -r /mnt/SDCARD/System/certs/cacert.pem ]; then
    export SSL_CERT_FILE="/mnt/SDCARD/System/certs/cacert.pem"
fi

PID_FILE="/tmp/kikoeru.pid"
UI_FILE="/tmp/kikoeru.ui"
CTL_FILE="/tmp/kikoeru.ctl"
STATE_FILE="/tmp/kikoeru_state.json"
WAKE="/tmp/kikoeru.wake"
LOG_FILE="/tmp/kikoeru.log"

is_kikoeru_pid() {
    p="$1"
    [ -n "$p" ] || return 1
    kill -0 "$p" 2>/dev/null || return 1
    if [ -r "/proc/$p/cmdline" ]; then
        tr '\0' ' ' < "/proc/$p/cmdline" 2>/dev/null | grep -q "kikoeru" && return 0
        return 1
    fi
    return 0
}

send_ctl_show() {
    [ -p "$CTL_FILE" ] || return 1
    ( printf 'show\n' > "$CTL_FILE" ) 2>/dev/null &
    wp=$!
    n=0
    while kill -0 "$wp" 2>/dev/null && [ "$n" -lt 10 ]; do
        sleep 0.1
        n=$((n + 1))
    done
    if kill -0 "$wp" 2>/dev/null; then
        kill "$wp" 2>/dev/null || true
        wait "$wp" 2>/dev/null || true
        return 1
    fi
    wait "$wp" 2>/dev/null
    return $?
}

# Waits up to a second for the player to hand the screen over. With the pipe it answers at once and
# no process is started for it; "read -t" is tried out first, since a shell without it would spin.
rm -f "$WAKE"
FAST=0
if mkfifo "$WAKE" 2>/dev/null && ( : 9<>"$WAKE" ) 2>/dev/null; then
    exec 9<>"$WAKE"
    echo ok >&9
    _w=""
    read -r -t 1 _w <&9 2>/dev/null
    [ "$_w" = "ok" ] && FAST=1
fi
wait_step() {
    if [ "$FAST" = 1 ]; then read -r -t 1 _w <&9; else sleep 1; fi
}

wait_foreground_loop() {
    p="$1"
    is_kikoeru_pid "$p" || p=0
    while [ "$p" != 0 ] && kill -0 "$p" 2>/dev/null && [ -f "$UI_FILE" ]; do
        wait_step
    done
    rm -f "$WAKE"
    p="$1"
    if ! is_kikoeru_pid "$p"; then
        rm -f "$PID_FILE" "$UI_FILE" "$CTL_FILE" "$STATE_FILE"
    fi
}

chmod +x "$APP_DIR/kikoeru" 2>/dev/null || true
if [ -x "$APP_DIR/bin/ffmpeg" ]; then
    chmod +x "$APP_DIR/bin/ffmpeg" 2>/dev/null || true
fi

if [ -f "$PID_FILE" ]; then
    OLD_PID="$(cat "$PID_FILE" 2>/dev/null | tr -dc '0-9')"
    if is_kikoeru_pid "$OLD_PID"; then
        touch "$UI_FILE"
        if ! send_ctl_show; then
            kill -USR1 "$OLD_PID" 2>/dev/null || true
        fi
        n=0
        while is_kikoeru_pid "$OLD_PID" && [ ! -f "$UI_FILE" ] && [ "$n" -lt 20 ]; do
            sleep 0.1
            n=$((n + 1))
        done
        wait_foreground_loop "$OLD_PID"
        exit 0
    fi
    rm -f "$PID_FILE" "$UI_FILE" "$CTL_FILE" "$STATE_FILE"
fi

rm -f "$UI_FILE" "$CTL_FILE" "$STATE_FILE"
# /tmp is RAM: keep at most one previous 512 KB log
if [ -f "$LOG_FILE" ] && [ "$(wc -c < "$LOG_FILE" 2>/dev/null || echo 0)" -gt 524288 ] 2>/dev/null; then
    mv -f "$LOG_FILE" "${LOG_FILE}.old" 2>/dev/null || : > "$LOG_FILE"
fi
mkfifo "$CTL_FILE" 2>/dev/null || true
touch "$UI_FILE"

if command -v setsid >/dev/null 2>&1; then
    setsid "$APP_DIR/kikoeru" "$@" </dev/null >>"$LOG_FILE" 2>&1 9>&- &
else
    ( trap '' HUP; exec "$APP_DIR/kikoeru" "$@" </dev/null >>"$LOG_FILE" 2>&1 9>&- ) &
fi
APP_PID=$!
echo "$APP_PID" > "$PID_FILE"

# Give daemon up to 2s to enter foreground loop cleanly
n=0
while is_kikoeru_pid "$APP_PID" && [ ! -f "$UI_FILE" ] && [ "$n" -lt 20 ]; do
    sleep 0.1
    n=$((n + 1))
done

wait_foreground_loop "$APP_PID"
exit 0

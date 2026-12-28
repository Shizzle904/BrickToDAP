#!/bin/sh
# BrickOS / BrickToDAP Unified Core Daemon Launcher
# Starts usbaudio, btaudio, powertuner, and optional tailscale cleanly without
# Stock led_daemon.sh / cpumax_boot.sh SIGSTOP/CONT hacks.

SYS_DIR="${BRICK_CONFIG_DIR:-/mnt/SDCARD/System/bricktodap}"
DAEMONS_DIR="$SYS_DIR/daemons"
CERT_FILE="/mnt/SDCARD/System/certs/cacert.pem"
LOG_FILE="/tmp/brickcore_boot.log"

[ -r "$CERT_FILE" ] && export SSL_CERT_FILE="$CERT_FILE"
export BRICK_CONFIG_DIR="$SYS_DIR"

echo "=== boot_brickcore $(date 2>/dev/null || echo boot) ===" > "$LOG_FILE"

if [ -f "$DAEMONS_DIR/powertuner/scripts/osd.sh" ]; then
    echo "[boot] Starting brick_osd..." >> "$LOG_FILE"
    sh "$DAEMONS_DIR/powertuner/scripts/osd.sh" boot >> "$LOG_FILE" 2>&1 || true
fi

stop_legacy_daemons() {
    for f in $(grep -lE '/Apps/.*/(usbaudio_daemon|btaudio_daemon|powertuner_daemon|tailscaled)' /proc/[0-9]*/cmdline 2>/dev/null); do
        pid="${f#/proc/}"
        pid="${pid%/cmdline}"
        [ "$pid" = "$$" ] && continue
        echo "[boot] Stopping legacy daemon (pid=$pid)" >> "$LOG_FILE"
        kill -TERM "$pid" 2>/dev/null || true
    done
}

stop_legacy_daemons

if ! pidof dropbear >/dev/null 2>&1 && [ -f /mnt/SDCARD/System/starts/sshd_boot.sh ]; then
    echo "[boot] Starting BrickTools SSH (sshd_boot.sh)..." >> "$LOG_FILE"
    ( trap '' HUP; sh /mnt/SDCARD/System/starts/sshd_boot.sh >> "$LOG_FILE" 2>&1 < /dev/null & )
fi

if [ -x "$DAEMONS_DIR/usbaudio/scripts/daemon.sh" ]; then
    echo "[boot] Starting usbaudio_daemon (async)..." >> "$LOG_FILE"
    ( trap '' HUP; "$DAEMONS_DIR/usbaudio/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 < /dev/null || true ) &
fi

if [ -x "$DAEMONS_DIR/powertuner/scripts/daemon.sh" ]; then
    echo "[boot] Starting powertuner_daemon (async)..." >> "$LOG_FILE"
    ( trap '' HUP; "$DAEMONS_DIR/powertuner/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 < /dev/null || true ) &
fi

if [ -f "$DAEMONS_DIR/powertuner/scripts/idle.sh" ]; then
    echo "[boot] Starting brick_idle (async)..." >> "$LOG_FILE"
    ( trap '' HUP; sh "$DAEMONS_DIR/powertuner/scripts/idle.sh" boot >> "$LOG_FILE" 2>&1 < /dev/null || true ) &
fi

if [ -x "$DAEMONS_DIR/btaudio/scripts/daemon.sh" ]; then
    echo "[boot] Starting btaudio_daemon (async staggered)..." >> "$LOG_FILE"
    ( trap '' HUP; sleep 1; "$DAEMONS_DIR/btaudio/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 < /dev/null || true ) &
fi

if [ -x "$DAEMONS_DIR/tailscale/scripts/daemon.sh" ]; then
    [ -x "$DAEMONS_DIR/tailscale/bin/tailscale_state_pub" ] && "$DAEMONS_DIR/tailscale/bin/tailscale_state_pub" >/dev/null 2>&1 || true
    if [ -f "$DAEMONS_DIR/tailscale/autostart" ] || [ -f /mnt/SDCARD/System/starts/tailscale_boot.sh ]; then
        echo "[boot] Starting tailscale (background)..." >> "$LOG_FILE"
        ( trap '' HUP; "$DAEMONS_DIR/tailscale/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 < /dev/null & )
    else
        echo "[boot] tailscale autostart disabled; published offline state" >> "$LOG_FILE"
    fi
fi

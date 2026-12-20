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

stop_legacy_daemon() {
    name="$1"
    for p in /proc/[0-9]*; do
        pid="${p#/proc/}"
        [ -r "$p/cmdline" ] || continue
        cmd=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)
        case "$cmd" in
            */Apps/*"/$name"*)
                echo "[boot] Stopping legacy $name (pid=$pid)" >> "$LOG_FILE"
                kill -TERM "$pid" 2>/dev/null || true
                ;;
        esac
    done
}

stop_legacy_daemon usbaudio_daemon
stop_legacy_daemon btaudio_daemon
stop_legacy_daemon powertuner_daemon
stop_legacy_daemon tailscaled

if ! pidof dropbear >/dev/null 2>&1 && [ -f /mnt/SDCARD/System/starts/sshd_boot.sh ]; then
    echo "[boot] Starting BrickTools SSH (sshd_boot.sh)..." >> "$LOG_FILE"
    ( trap '' HUP; sh /mnt/SDCARD/System/starts/sshd_boot.sh >> "$LOG_FILE" 2>&1 < /dev/null & )
fi

if [ -x "$DAEMONS_DIR/usbaudio/scripts/daemon.sh" ]; then
    echo "[boot] Starting usbaudio_daemon..." >> "$LOG_FILE"
    "$DAEMONS_DIR/usbaudio/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 || true
fi

if [ -x "$DAEMONS_DIR/powertuner/scripts/daemon.sh" ]; then
    echo "[boot] Starting powertuner_daemon..." >> "$LOG_FILE"
    "$DAEMONS_DIR/powertuner/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 || true
fi

if [ -f "$DAEMONS_DIR/powertuner/scripts/osd.sh" ]; then
    echo "[boot] Starting brick_osd..." >> "$LOG_FILE"
    sh "$DAEMONS_DIR/powertuner/scripts/osd.sh" boot >> "$LOG_FILE" 2>&1 || true
fi

if [ -f "$DAEMONS_DIR/powertuner/scripts/idle.sh" ]; then
    echo "[boot] Starting brick_idle..." >> "$LOG_FILE"
    sh "$DAEMONS_DIR/powertuner/scripts/idle.sh" boot >> "$LOG_FILE" 2>&1 || true
fi

if [ -x "$DAEMONS_DIR/btaudio/scripts/daemon.sh" ]; then
    echo "[boot] Starting btaudio_daemon (async hook)..." >> "$LOG_FILE"
    ( trap '' HUP; "$DAEMONS_DIR/btaudio/scripts/daemon.sh" boot >> "$LOG_FILE" 2>&1 < /dev/null || true ) &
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

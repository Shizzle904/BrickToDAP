#!/bin/sh
# usbmusic.sh start|stop|status
# Exposes ONLY /mnt/SDCARD/Music to a USB host over MTP using the stock MtpDaemon.
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
APP_BASE="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
MUSIC="/mnt/SDCARD/Music"
FLAG="/tmp/vibe.usb"
BUSY="/tmp/vibe.usbbusy"
ASYNC="/tmp/vibe.usbasync"
MTPD="/usr/sbin/MtpDaemon"

find_ns_helper() {
    for c in \
        "$APP_BASE/bricktodap" \
        "/mnt/SDCARD/System/bricktodap/bricktodap" \
        "/mnt/SDCARD/Apps/BrickToDAP/bricktodap" \
        "/mnt/SDCARD/Apps/SonataBrick/vibe"; do
        if [ -x "$c" ]; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

restore_mode() {
    usbmode="$(/usr/trimui/bin/systemval usbmode 2>/dev/null)"
    if [ "$usbmode" = "dock" ]; then /usr/trimui/bin/usb_dock.sh
    elif [ "$usbmode" = "host" ]; then /usr/trimui/bin/usb_host.sh
    else /usr/trimui/bin/usb_device.sh; fi
}

# 1 if a player still holds a live reference in /tmp/stay_awake.d (libbrick_platform)
player_keeps_awake() {
    for r in /tmp/stay_awake.d/[0-9]*; do
        [ -e "$r" ] || continue
        kill -0 "${r##*/}" 2>/dev/null && return 0
    done
    return 1
}

# Stock OS mounts the card "sync", which holds MTP writes to about 2 MB/s.
# It is async only while USB Music mode is on; ASYNC marks that we changed it.
sd_async() {
    grep -q ' /mnt/SDCARD vfat rw,sync,' /proc/mounts || return 0
    mount -o remount,async /mnt/SDCARD && touch "$ASYNC"
}

sd_restore() {
    [ -f "$ASYNC" ] || return 0
    sync
    mount -o remount,sync /mnt/SDCARD && rm -f "$ASYNC"
}

wait_mtp_gone() {
    wi=0
    while pidof MtpDaemon >/dev/null 2>&1 && [ "$wi" -lt 15 ]; do
        wi=$((wi + 1))
        sleep 0.1 2>/dev/null || { sleep 1; wi=$((wi + 9)); }
    done
}

wait_mtp_up() {
    wi=0
    while ! pidof MtpDaemon >/dev/null 2>&1 && [ "$wi" -lt 20 ]; do
        wi=$((wi + 1))
        sleep 0.1 2>/dev/null || { sleep 1; wi=$((wi + 9)); }
    done
    sleep 0.15 2>/dev/null || true
}

stop_usb() {
    killall MtpDaemon 2>/dev/null
    wait_mtp_gone
    sd_restore
    if command -v setsid >/dev/null 2>&1; then
        ( cd / && setsid "$MTPD" -D </dev/null >/dev/null 2>&1 & )
    else
        ( cd / && trap '' HUP; "$MTPD" -D </dev/null >/dev/null 2>&1 & )
    fi
    wait_mtp_up
    /bin/setusbconfig adb
    if [ ! -f /tmp/vibe_keep_awake ] && ! player_keeps_awake; then
        rm -f /tmp/stay_awake
    fi
    rm -f "$FLAG"
    restore_mode
}

fix_windows() {
    G="/sys/kernel/config/usb_gadget/g1"
    UDC="$(cat "$G/UDC" 2>/dev/null)"
    [ -n "$UDC" ] || UDC="$(ls /sys/class/udc | head -n1)"
    echo "" > "$G/UDC" 2>/dev/null
    sleep 0.3 2>/dev/null || sleep 1
    echo 1 > "$G/os_desc/use" 2>/dev/null
    echo 0xcd > "$G/os_desc/b_vendor_code" 2>/dev/null
    echo MSFT100 > "$G/os_desc/qw_sign" 2>/dev/null
    if [ -d "$G/functions/mtp.gs0/os_desc/interface.MTP" ]; then
        printf "MTP" > "$G/functions/mtp.gs0/os_desc/interface.MTP/compatible_id" 2>/dev/null
    fi
    echo 0x0402 > "$G/bcdDevice" 2>/dev/null
    [ -e "$G/os_desc/c.1" ] || ln -s "$G/configs/c.1" "$G/os_desc/c.1"
    echo "$UDC" > "$G/UDC"
    sleep 0.3 2>/dev/null || sleep 1
}

start_usb() {
    [ -f "$FLAG" ] && { echo "already on"; return 0; }
    # DAC mode has borrowed the same USB gadget (Apps/BrickDAC/dac.sh)
    [ -d /tmp/brick_dac.save ] && { echo "DAC mode is using the USB port"; return 1; }
    [ -d "$MUSIC" ] || mkdir -p "$MUSIC"
    echo 1 > /tmp/stay_awake
    /usr/trimui/bin/usb_device.sh
    killall MtpDaemon 2>/dev/null
    wait_mtp_gone

    HELPER="$(find_ns_helper || true)"
    if [ -n "$HELPER" ]; then
        ( trap '' HUP; LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}" "$HELPER" --mtp-ns "$MUSIC" </dev/null >/dev/null 2>&1 & )
    elif command -v unshare >/dev/null 2>&1; then
        unshare -m sh -c "mount --make-rprivate / 2>/dev/null; mount --bind \"$MUSIC\" /mnt/UDISK && exec $MTPD -D" </dev/null >/dev/null 2>&1 &
    else
        echo "no namespace MTP helper available"; stop_usb; return 1
    fi

    wait_mtp_up
    if ! pidof MtpDaemon >/dev/null; then
        echo "MtpDaemon did not start"; stop_usb; return 1
    fi
    if [ ! -e /mnt/UDISK/system.json ]; then
        echo "mount leaked into main namespace, rolling back"
        umount /mnt/UDISK 2>/dev/null
        stop_usb; return 1
    fi
    sd_async
    /bin/setusbconfig mtp
    fix_windows
    touch "$FLAG"
    echo "USB Music mode on"
}

case "$1" in
    start)  start_usb; RC=$?; rm -f "$BUSY"; exit $RC ;;
    stop)   stop_usb; echo "USB Music mode off"; rm -f "$BUSY"; exit 0 ;;
    status) [ -f "$FLAG" ] && echo on || echo off ;;
    *)      echo "usage: $0 start|stop|status"; exit 1 ;;
esac

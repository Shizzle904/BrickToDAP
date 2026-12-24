#!/bin/sh
# btpad.sh on [NAME] | off | discoverable on [SEC]|off | disconnect | status
# Switches TrimUI Brick BlueZ 5.54 into Classic HID Device mode (Class 0x002508, -P input
# to free L2CAP PSM 17/19) and cleanly restores prior Stock OS or BrickToDAP btaudio state.
# All runtime state lives under /tmp/brick_gamepad (never writes to FAT32 SD card).

RTDIR="${BTPAD_RTDIR:-/tmp/brick_gamepad}"
SAVE="$RTDIR/save"
LOCKDIR="${BTPAD_LOCKDIR:-/tmp/brick_gamepad.lock}"
LOGF="${BTPAD_LOGF:-/tmp/brick_gamepad_bt.log}"

TGT_BTD="${BTPAD_TGT_BTD:-/usr/bin/bluetoothd}"
TGT_MAIN_CONF="${BTPAD_TGT_MAIN_CONF:-/etc/bluetooth/main.conf}"
BTD_INIT="${BTPAD_INIT_SCRIPT:-/etc/bluetooth/bluetoothd}"
RFKILL_STATE="${BTPAD_RFKILL_STATE:-/sys/class/rfkill/rfkill0/state}"
BTAUDIO_CTL="${BTPAD_BTAUDIO_CTL:-/mnt/SDCARD/System/bricktodap/daemons/btaudio/scripts/daemon.sh}"
BTAUDIO_PIDF="${BTPAD_BTAUDIO_PIDF:-/tmp/btaudio_daemon.pid}"
SYS_BT_DIR="${BTPAD_SYS_BT_DIR:-/tmp/system}"
OSD_BT_DIR="${BTPAD_OSD_BT_DIR:-/tmp/trimui_osd/toggle_bt}"
MOUNTS_FILE="${BTPAD_MOUNTS_FILE:-/proc/mounts}"
PRINTK_PATH="${BTPAD_PRINTK_PATH:-/proc/sys/kernel/printk}"

log_msg() {
    printf '[%s] [btpad.sh] %s\n' "$(date '+%H:%M:%S' 2>/dev/null || echo 00:00:00)" "$1" >> "$LOGF"
}

acquire_lock() {
    i=0
    while ! mkdir "$LOCKDIR" 2>/dev/null; do
        if [ -r "$LOCKDIR/pid" ]; then
            p="$(cat "$LOCKDIR/pid" 2>/dev/null)"
            if [ -n "$p" ] && ! kill -0 "$p" 2>/dev/null; then
                rm -f "$LOCKDIR/pid" 2>/dev/null || true
                rmdir "$LOCKDIR" 2>/dev/null || true
                continue
            fi
        fi
        i=$((i + 1))
        [ "$i" -ge 50 ] && break
        sleep 0.1 2>/dev/null || sleep 1
    done
    echo "$$" > "$LOCKDIR/pid" 2>/dev/null || true
    trap 'rm -f "$LOCKDIR/pid" 2>/dev/null; rmdir "$LOCKDIR" 2>/dev/null || true' EXIT INT TERM
}

is_mounted() {
    grep -q " $1 " "$MOUNTS_FILE" 2>/dev/null
}

sanitize_bt_name() {
    clean="$(printf '%s' "$1" | tr -cd 'A-Za-z0-9 _-' | head -c 28)"
    [ -n "$clean" ] || clean="BrickGamepad"
    printf '%s' "$clean"
}

bt_toggle() {
    mkdir -p "$SYS_BT_DIR" "$OSD_BT_DIR" 2>/dev/null || true
    if [ "$1" = "on" ]; then
        rm -f "$SYS_BT_DIR/bluetooth_turn_off"
        : > "$SYS_BT_DIR/bluetooth_turn_on"
        echo 1 > "$OSD_BT_DIR/status" 2>/dev/null || true
        log_msg "Requested Stock OS bluetooth_turn_on"
    else
        rm -f "$SYS_BT_DIR/bluetooth_turn_on"
        : > "$SYS_BT_DIR/bluetooth_turn_off"
        echo 0 > "$OSD_BT_DIR/status" 2>/dev/null || true
        log_msg "Requested Stock OS bluetooth_turn_off"
    fi
}

get_connected_macs() {
    out=""
    command -v bluetoothctl >/dev/null 2>&1 || return 0
    for mac in $(bluetoothctl devices < /dev/null 2>/dev/null | awk '$1 == "Device" {print $2}'); do
        if bluetoothctl info "$mac" < /dev/null 2>/dev/null | grep -q "Connected: yes"; then
            out="$out $mac"
        fi
    done
    printf '%s' "$out"
}

restart_bluetoothd() {
    if [ -x "$BTD_INIT" ]; then
        "$BTD_INIT" restart >/dev/null 2>&1 < /dev/null || true
    else
        killall -15 bluetoothd 2>/dev/null || true
        sleep 0.4 2>/dev/null || sleep 1
        ( trap '' HUP; "$TGT_BTD" -nd >/dev/null 2>&1 < /dev/null & )
    fi
    sleep 0.6 2>/dev/null || sleep 1
}

ensure_bondable() {
    if command -v btmgmt >/dev/null 2>&1; then
        btmgmt bondable on >/dev/null 2>&1 < /dev/null || true
        btmgmt connectable on >/dev/null 2>&1 < /dev/null || true
        btmgmt fast-conn on >/dev/null 2>&1 < /dev/null || true
    fi
}

stage_hid_files() {
    bt_name="$(sanitize_bt_name "$1")"
    mkdir -p "$RTDIR" "$SAVE"

    cat > "$RTDIR/main.conf.tmp" <<EOF
[General]
Name = $bt_name
Class = 0x002508
AlwaysPairable = true
PairableTimeout = 0
DiscoverableTimeout = 180
FastConnectable = true
JustWorksRepairing = always
ControllerMode = bredr

[Policy]
AutoEnable = true
EOF
    chmod 644 "$RTDIR/main.conf.tmp"
    mv -f "$RTDIR/main.conf.tmp" "$RTDIR/main.conf"

    # Snapshot the underlying bluetoothd binary BEFORE bind-mounting the wrapper over TGT_BTD
    # so the wrapper never recurses into itself (even if procd respawns TGT_BTD).
    if [ ! -x "$RTDIR/real_bluetoothd" ]; then
        cp -f "$TGT_BTD" "$RTDIR/real_bluetoothd.tmp" || return 1
        chmod 755 "$RTDIR/real_bluetoothd.tmp"
        mv -f "$RTDIR/real_bluetoothd.tmp" "$RTDIR/real_bluetoothd"
    fi

    cat > "$RTDIR/bluetoothd-wrap.sh.tmp" <<EOF
#!/bin/sh
exec "$RTDIR/real_bluetoothd" "\$@" -P input
EOF
    chmod 755 "$RTDIR/bluetoothd-wrap.sh.tmp"
    mv -f "$RTDIR/bluetoothd-wrap.sh.tmp" "$RTDIR/bluetoothd-wrap.sh"
    return 0
}

do_on() {
    [ -f "$SAVE/active" ] && return 0
    command -v bluetoothctl >/dev/null 2>&1 || { log_msg "ERROR: bluetoothctl missing"; return 3; }

    mkdir -p "$RTDIR" "$SAVE"
    if [ -w "$PRINTK_PATH" ]; then
        cat "$PRINTK_PATH" > "$SAVE/printk" 2>/dev/null || true
        echo "1 4 1 7" > "$PRINTK_PATH" 2>/dev/null || true
    fi

    bt_was="$(cat "$RFKILL_STATE" 2>/dev/null || echo 0)"
    btaudio_hook=0
    btaudio_daemon=0
    if is_mounted "/usr/bin/bluealsa" || is_mounted "$TGT_BTD"; then
        btaudio_hook=1
    fi
    if [ -r "$BTAUDIO_PIDF" ]; then
        dp="$(cat "$BTAUDIO_PIDF" 2>/dev/null)"
        [ -n "$dp" ] && kill -0 "$dp" 2>/dev/null && btaudio_daemon=1
    fi

    if [ "$bt_was" != "1" ]; then
        bt_toggle on
        w=0
        while [ "$w" -lt 80 ]; do
            [ "$(cat "$RFKILL_STATE" 2>/dev/null)" = "1" ] && break
            w=$((w + 1))
            sleep 0.1 2>/dev/null || sleep 1
        done
        if [ "$w" -ge 80 ]; then
            bt_toggle off
            log_msg "ERROR: Bluetooth failed to power on"
            return 2
        fi
    fi

    prev_macs="$(get_connected_macs)"
    printf '%s\n' "$bt_was"         > "$SAVE/bt_was"
    printf '%s\n' "$btaudio_hook"   > "$SAVE/btaudio_hook"
    printf '%s\n' "$btaudio_daemon" > "$SAVE/btaudio_daemon"
    printf '%s\n' "$prev_macs"      > "$SAVE/prev_macs"
    : > "$SAVE/active"

    # Pause BrickToDAP btaudio daemon & disconnect headphones so A2DP does not contend with HID
    if [ "$btaudio_daemon" = "1" ] && [ -f "$BTAUDIO_CTL" ]; then
        sh "$BTAUDIO_CTL" stop >/dev/null 2>&1 || true
    fi
    for m in $prev_macs; do
        bluetoothctl disconnect "$m" >/dev/null 2>&1 < /dev/null || true
    done
    killall -15 bluealsa 2>/dev/null || true

    stage_hid_files "$1" || { do_off; return 4; }

    # Replace existing bind mounts cleanly before mounting HID wrapper + main.conf
    if is_mounted "$TGT_MAIN_CONF"; then
        umount "$TGT_MAIN_CONF" 2>/dev/null || umount -l "$TGT_MAIN_CONF" 2>/dev/null || true
    fi
    if is_mounted "$TGT_BTD"; then
        umount "$TGT_BTD" 2>/dev/null || umount -l "$TGT_BTD" 2>/dev/null || true
    fi

    mount --bind "$RTDIR/main.conf" "$TGT_MAIN_CONF" || { log_msg "ERROR: bind main.conf failed"; do_off; return 5; }
    mount --bind "$RTDIR/bluetoothd-wrap.sh" "$TGT_BTD" || { log_msg "ERROR: bind bluetoothd failed"; do_off; return 5; }
    : > "$SAVE/mounted"

    restart_bluetoothd
    ensure_bondable
    bluetoothctl pairable on >/dev/null 2>&1 < /dev/null || true
    log_msg "Classic BT HID mode active (name=$(sanitize_bt_name "$1"))"
    return 0
}

do_off() {
    [ -f "$SAVE/active" ] || return 0

    bt_was="$(cat "$SAVE/bt_was" 2>/dev/null || echo 1)"
    btaudio_hook="$(cat "$SAVE/btaudio_hook" 2>/dev/null || echo 0)"
    btaudio_daemon="$(cat "$SAVE/btaudio_daemon" 2>/dev/null || echo 0)"
    prev_macs="$(cat "$SAVE/prev_macs" 2>/dev/null || echo "")"

    if command -v bluetoothctl >/dev/null 2>&1; then
        bluetoothctl discoverable off >/dev/null 2>&1 < /dev/null || true
        for m in $(get_connected_macs); do
            bluetoothctl disconnect "$m" >/dev/null 2>&1 < /dev/null || true
        done
    fi

    if [ -f "$SAVE/mounted" ]; then
        is_mounted "$TGT_BTD"       && { umount "$TGT_BTD" 2>/dev/null || umount -l "$TGT_BTD" 2>/dev/null || true; }
        is_mounted "$TGT_MAIN_CONF" && { umount "$TGT_MAIN_CONF" 2>/dev/null || umount -l "$TGT_MAIN_CONF" 2>/dev/null || true; }
    fi

    restart_bluetoothd

    if [ "$btaudio_hook" = "1" ] && [ -f "$BTAUDIO_CTL" ]; then
        sh "$BTAUDIO_CTL" install_hook >/dev/null 2>&1 || true
    fi
    if [ "$btaudio_daemon" = "1" ] && [ -f "$BTAUDIO_CTL" ]; then
        sh "$BTAUDIO_CTL" start >/dev/null 2>&1 || true
    fi

    if [ "$bt_was" != "1" ]; then
        bt_toggle off
    elif [ -n "$prev_macs" ]; then
        if [ -f "$BTAUDIO_CTL" ]; then
            sh "$BTAUDIO_CTL" reconnect >/dev/null 2>&1 || true
        elif command -v bluetoothctl >/dev/null 2>&1; then
            for m in $prev_macs; do
                bluetoothctl connect "$m" >/dev/null 2>&1 < /dev/null || true
            done
        fi
    fi

    if [ -r "$SAVE/printk" ] && [ -w "$PRINTK_PATH" ]; then
        cat "$SAVE/printk" > "$PRINTK_PATH" 2>/dev/null || true
    fi

    for f in "$SAVE/active" "$SAVE/mounted" "$SAVE/bt_was" "$SAVE/btaudio_hook" \
             "$SAVE/btaudio_daemon" "$SAVE/prev_macs" "$SAVE/printk" \
             "$RTDIR/main.conf" "$RTDIR/bluetoothd-wrap.sh" "$RTDIR/real_bluetoothd"; do
        rm -f "$f" 2>/dev/null || true
    done
    rmdir "$SAVE" 2>/dev/null || true
    rmdir "$RTDIR" 2>/dev/null || true
    log_msg "Classic BT HID mode stopped; prior Bluetooth state restored"
    return 0
}

do_discoverable() {
    command -v bluetoothctl >/dev/null 2>&1 || return 1
    if [ "$1" = "on" ]; then
        win="${2:-180}"
        if command -v dbus-send >/dev/null 2>&1; then
            dbus-send --system --print-reply --reply-timeout=1500 --dest=org.bluez \
                /org/bluez/hci0 org.freedesktop.DBus.Properties.Set \
                string:org.bluez.Adapter1 string:DiscoverableTimeout "variant:uint32:$win" >/dev/null 2>&1 || true
        fi
        bluetoothctl pairable on >/dev/null 2>&1 < /dev/null || true
        bluetoothctl discoverable on >/dev/null 2>&1 < /dev/null || true
        log_msg "Discoverable ON (${win}s)"
    else
        bluetoothctl discoverable off >/dev/null 2>&1 < /dev/null || true
        log_msg "Discoverable OFF"
    fi
}

do_disconnect() {
    command -v bluetoothctl >/dev/null 2>&1 || return 0
    for m in $(get_connected_macs); do
        bluetoothctl disconnect "$m" >/dev/null 2>&1 < /dev/null || true
    done
    log_msg "Disconnected active BT HID hosts"
}

case "$1" in
    on)           acquire_lock; do_on "$2" ;;
    off)          acquire_lock; do_off ;;
    discoverable) acquire_lock; do_discoverable "$2" "$3" ;;
    disconnect)   acquire_lock; do_disconnect ;;
    status)       [ -f "$SAVE/active" ] && echo on || echo off ;;
    *)
        echo "Usage: $0 {on [name]|off|discoverable on [sec]|off|disconnect|status}" >&2
        exit 1
        ;;
esac

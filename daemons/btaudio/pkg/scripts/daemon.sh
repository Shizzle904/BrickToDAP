#!/bin/sh
# Bluetooth HD Audio preemption & daemon controller for TrimUI Brick (TG3040)
# Non-destructive mount --bind replacement of BlueALSA v4.1.1 (LDAC / aptX HD / aptX / AAC / SBC-XQ)

APPDIR="$(cd "$(dirname "$0")/.." && pwd)"
PIDF="/tmp/btaudio_daemon.pid"
LOGF="/tmp/btaudio_daemon.log"
BALOGF="/tmp/btaudio_bluealsa.log"
STATEF="/tmp/btaudio_state.json"
RTDIR="/tmp/btaudio_rt"
ARGS_ENV="/tmp/btaudio_args.env"
# Present only while the radio is a receiver (phone -> Brick). Lives in /tmp: a reboot ends it.
ROLEF="/tmp/btaudio_role"
ROLE_SAVE="/tmp/btaudio_role.save"
SINK_CONF="/mnt/SDCARD/System/bricktodap/btsink.conf"
SINK_LAST_MACF="/mnt/SDCARD/System/bricktodap/btsink_last_mac"
SINK_RECONN_FLAG="/tmp/btsink_reconnecting"

BIN_HD="$APPDIR/bin/bluealsa-hd"
BIN_CLI="$APPDIR/bin/bluealsa-cli"
LIB_DIR="$APPDIR/lib"
CONF_SRC="$APPDIR/etc/20-bluealsa.conf"

TGT_BIN="/usr/bin/bluealsa"
TGT_BTD="/usr/bin/bluetoothd"
TGT_MAIN_CONF="/etc/bluetooth/main.conf"
LAST_MACF="$APPDIR/last_mac"
TGT_PCM="/usr/lib/alsa-lib/libasound_module_pcm_bluealsa.so"
TGT_CTL="/usr/lib/alsa-lib/libasound_module_ctl_bluealsa.so"
TGT_CONF="/usr/share/alsa/alsa.conf.d/20-bluealsa.conf"

log_msg() {
    if [ -f "$LOGF" ] && [ "$(wc -c < "$LOGF" 2>/dev/null || echo 0)" -gt 262144 ]; then
        mv -f "$LOGF" "${LOGF}.old" 2>/dev/null || true
    fi
    printf '[%s] [daemon.sh] %s\n' "$(date '+%H:%M:%S' 2>/dev/null || echo 00:00:00)" "$1" >> "$LOGF"
}

LOCKDIR="/tmp/btaudio_ctl.lock"
acquire_lock() {
    lk_i=0
    while ! mkdir "$LOCKDIR" 2>/dev/null; do
        if [ -r "$LOCKDIR/pid" ]; then
            lk_p=$(cat "$LOCKDIR/pid" 2>/dev/null)
            if [ -n "$lk_p" ] && ! kill -0 "$lk_p" 2>/dev/null; then
                rm -rf "$LOCKDIR" 2>/dev/null || true
                continue
            fi
        fi
        lk_i=$((lk_i + 1))
        [ "$lk_i" -ge 80 ] && break
        sleep 0.1 2>/dev/null || sleep 1
    done
    echo "$$" > "$LOCKDIR/pid" 2>/dev/null || true
    trap 'rm -f /tmp/btaudio_restarting 2>/dev/null || true; rm -rf "$LOCKDIR" 2>/dev/null || true' EXIT INT TERM
}

find_daemon_pid() {
    if [ -r "$PIDF" ]; then
        p=$(cat "$PIDF" 2>/dev/null)
        if [ -n "$p" ] && kill -0 "$p" 2>/dev/null && [ -r "/proc/$p/cmdline" ]; then
            argv0=$(tr '\0' '\n' < "/proc/$p/cmdline" 2>/dev/null | head -n 1)
            case "$argv0" in
                *btaudio_daemon) printf '%s' "$p"; return 0 ;;
            esac
        fi
    fi
    if command -v pidof >/dev/null 2>&1; then
        for p in $(pidof btaudio_daemon 2>/dev/null); do
            if [ -r "/proc/$p/cmdline" ]; then
                argv0=$(tr '\0' '\n' < "/proc/$p/cmdline" 2>/dev/null | head -n 1)
                case "$argv0" in
                    *btaudio_daemon)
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
            *btaudio_daemon)
                echo "$pid" > "$PIDF"
                printf '%s' "$pid"
                return 0
                ;;
        esac
    done
    return 1
}

find_bluealsa_pid() {
    if command -v pidof >/dev/null 2>&1; then
        bp="$(pidof bluealsa 2>/dev/null | awk '{print $1}')"
        if [ -n "$bp" ]; then
            printf '%s' "$bp"
            return 0
        fi
        return 1
    fi
    for p in /proc/[0-9]*; do
        pid="${p#/proc/}"
        [ "$pid" = "$$" ] && continue
        [ -r "$p/comm" ] || continue
        IFS= read -r comm < "$p/comm" 2>/dev/null || continue
        if [ "$comm" = "bluealsa" ]; then
            printf '%s' "$pid"
            return 0
        fi
    done
    return 1
}

is_hook_ready() {
    is_mounted "$TGT_BIN" || return 1
    is_mounted "$TGT_PCM" || return 1
    is_mounted "$TGT_CTL" || return 1
    is_mounted "$TGT_BTD" || return 1
    is_mounted "$TGT_MAIN_CONF" || return 1
    [ -x "$RTDIR/real/bluealsa" ] || return 1
    [ -x "$RTDIR/bluealsa-wrapper.sh" ] || return 1
    return 0
}

apply_bt_class() {
    cls="$1"
    [ -d /sys/class/bluetooth/hci0 ] || return 0
    major=$(( (cls >> 8) & 31 ))
    minor=$(( cls & 252 ))
    if command -v btmgmt >/dev/null 2>&1; then
        # Keep stdin open briefly: BlueZ 5.54 btmgmt exits before receiving the mgmt reply on immediate EOF
        out="$({ echo "select 0"; echo "class $major $minor"; sleep 0.3 2>/dev/null || sleep 1; echo "quit"; } | btmgmt 2>&1)"
        if printf '%s' "$out" | grep -q "Set Dev Class succeeded"; then
            log_msg "Updated hci0 CoD via btmgmt class $major $minor ($cls)"
            return 0
        fi
    fi
    if command -v hciconfig >/dev/null 2>&1 && hciconfig hci0 class "$cls" >/dev/null 2>&1 < /dev/null; then
        log_msg "Updated hci0 CoD via hciconfig class $cls"
        return 0
    fi
    log_msg "WARN: failed to update hci0 CoD ($cls)"
    return 1
}

wait_bluealsa_ready() {
    [ -x "$RTDIR/bluealsa-cli" ] || return 0
    w=0
    while [ "$w" -lt 15 ]; do
        LD_LIBRARY_PATH="$RTDIR/lib:/usr/lib:/usr/lib64" "$RTDIR/bluealsa-cli" status >/dev/null 2>&1 && return 0
        w=$((w + 1))
        sleep 0.1 2>/dev/null || sleep 1
    done
    return 1
}

is_mounted() {
    grep -q " $1 " /proc/mounts 2>/dev/null
}

silence_serial_printk() {
    # Prevent xradio <3> AP_WRN serial console bursts from stalling UART1 HCI IRQs
    if [ -w /proc/sys/kernel/printk ]; then
        echo "1 4 1 7" > /proc/sys/kernel/printk 2>/dev/null || true
    fi
}

ensure_bt_bondable() {
    # Enforce bondable=ON & connectable=ON so BlueZ persists LinkKeys and accepts reconnects,
    # while keeping fast-conn OFF to preserve standard 1.28s standby Page Scan power profile.
    if [ -d /sys/class/bluetooth/hci0 ] && command -v btmgmt >/dev/null 2>&1; then
        btmgmt bondable on >/dev/null 2>&1 < /dev/null || true
        btmgmt connectable on >/dev/null 2>&1 < /dev/null || true
        btmgmt fast-conn off >/dev/null 2>&1 < /dev/null || true
    fi
}

is_sink() {
    [ -f "$ROLEF" ]
}

sink_conf() {
    v=$(sed -n "s/^$1=//p" "$SINK_CONF" 2>/dev/null | head -n 1 | tr -d '\r')
    printf '%s' "${v:-$2}"
}

stage_bt_main_conf() {
    mkdir -p "$RTDIR"
    cat > "$RTDIR/main.conf.tmp" <<'EOF'
[General]
Name = BrickToDAP
Class = 0x00041c
AlwaysPairable = true
PairableTimeout = 0
DiscoverableTimeout = 180
FastConnectable = false
JustWorksRepairing = always
MultiProfile = multiple

[GATT]
Cache = always

[Policy]
ReconnectUUIDs=0000110b-0000-1000-8000-00805f9b34fb,0000110e-0000-1000-8000-00805f9b34fb,0000110a-0000-1000-8000-00805f9b34fb
ReconnectAttempts=3
ReconnectIntervals=2,4,8
AutoEnable=true
EOF
    # A phone only offers to play to something that calls itself a loudspeaker.
    if is_sink; then
        sed -i "s/^Class = .*/Class = $(sink_conf class 0x000414)/" "$RTDIR/main.conf.tmp"
    fi
    chmod 644 "$RTDIR/main.conf.tmp"
    if [ -f "$RTDIR/main.conf" ] && cmp -s "$RTDIR/main.conf.tmp" "$RTDIR/main.conf" 2>/dev/null; then
        rm -f "$RTDIR/main.conf.tmp"
        return 1
    fi
    if [ -f "$RTDIR/main.conf" ] && is_mounted "$TGT_MAIN_CONF"; then
        # Preserve bind-mount inode so existing mount stays synchronized
        cat "$RTDIR/main.conf.tmp" > "$RTDIR/main.conf"
        rm -f "$RTDIR/main.conf.tmp"
    else
        mv -f "$RTDIR/main.conf.tmp" "$RTDIR/main.conf"
    fi
    return 0
}

emit_bluealsa_direct() {
    cat <<'EOF'

pcm.bluealsa_direct {
	@args [ DEV PROFILE CODEC VOL SOFTVOL DELAY SRV ]
	@args.DEV { type string default { @func refer name defaults.bluealsa.device } }
	@args.PROFILE { type string default { @func refer name defaults.bluealsa.profile } }
	@args.CODEC { type string default { @func refer name defaults.bluealsa.codec } }
	@args.VOL { type string default { @func refer name defaults.bluealsa.volume } }
	@args.SOFTVOL { type string default { @func refer name defaults.bluealsa.softvol } }
	@args.DELAY { type integer default { @func refer name defaults.bluealsa.delay } }
	@args.SRV { type string default { @func refer name defaults.bluealsa.service } }
	type plug
	slave.pcm {
		type bluealsa
		device $DEV
		profile $PROFILE
		codec $CODEC
		volume $VOL
		softvol $SOFTVOL
		delay $DELAY
		service $SRV
	}
}
EOF
}

stage_alsa_confs() {
    [ -f "$CONF_SRC" ] || return 0
    mkdir -p "$RTDIR"
    # Build normal (pcm.bluealsa -> bluealsa + pcm.bluealsa_direct -> bluealsa)
    # and bg-yield (pcm.bluealsa -> null so MainUI never deadlocks while SonataBrick streams on bluealsa_direct)
    cp -f "$CONF_SRC" "$RTDIR/20-bluealsa.normal.conf.tmp"
    emit_bluealsa_direct >> "$RTDIR/20-bluealsa.normal.conf.tmp"
    mv -f "$RTDIR/20-bluealsa.normal.conf.tmp" "$RTDIR/20-bluealsa.normal.conf"

    # Generate bg-yield config: keep defaults + ctl.bluealsa + pcm.bluealsa_direct, route pcm.bluealsa -> null
    awk '/^pcm\.bluealsa \{/ { exit } { print }' "$CONF_SRC" > "$RTDIR/20-bluealsa.bg.conf.tmp"
    cat >> "$RTDIR/20-bluealsa.bg.conf.tmp" <<'EOF'
pcm.bluealsa {
	@args [ DEV PROFILE CODEC VOL SOFTVOL DELAY SRV ]
	@args.DEV { type string default "00:00:00:00:00:00" }
	@args.PROFILE { type string default "a2dp" }
	@args.CODEC { type string default "unchanged" }
	@args.VOL { type string default "unchanged" }
	@args.SOFTVOL { type string default "unchanged" }
	@args.DELAY { type integer default 0 }
	@args.SRV { type string default "org.bluealsa" }
	type null
}
EOF
    emit_bluealsa_direct >> "$RTDIR/20-bluealsa.bg.conf.tmp"
    mv -f "$RTDIR/20-bluealsa.bg.conf.tmp" "$RTDIR/20-bluealsa.bg.conf"

    # Write in-place so existing bind-mount inode on /usr/share/alsa/alsa.conf.d/20-bluealsa.conf stays valid
    cat "$RTDIR/20-bluealsa.normal.conf" > "$RTDIR/20-bluealsa.conf"
    chmod 644 "$RTDIR/20-bluealsa.conf" "$RTDIR/20-bluealsa.normal.conf" "$RTDIR/20-bluealsa.bg.conf"
}

stage_runtime() {
    if [ ! -f "$BIN_HD" ] || [ ! -f "$LIB_DIR/libasound_module_pcm_bluealsa.so" ]; then
        log_msg "ERROR: missing compiled HD BlueALSA artifacts in $APPDIR"
        return 1
    fi
    mkdir -p "$RTDIR/real" "$RTDIR/lib" "$RTDIR/alsa-lib"

    # Name the actual executable 'bluealsa' so /proc/<pid>/comm == 'bluealsa'
    # and stock keymon/hardwareservice 'killall -15 bluealsa' works natively.
    cp -f "$BIN_HD" "$RTDIR/real/bluealsa.tmp"
    chmod 755 "$RTDIR/real/bluealsa.tmp"
    mv -f "$RTDIR/real/bluealsa.tmp" "$RTDIR/real/bluealsa"

    if [ -f "$BIN_CLI" ]; then
        cp -f "$BIN_CLI" "$RTDIR/bluealsa-cli.tmp"
        chmod 755 "$RTDIR/bluealsa-cli.tmp"
        mv -f "$RTDIR/bluealsa-cli.tmp" "$RTDIR/bluealsa-cli"
    fi

    # Stage codec shared libs atomically (.tmp + mv) to prevent SIGBUS on active mmap'd .so
    for so in "$LIB_DIR"/libldacBT_enc.so* "$LIB_DIR"/libldacBT_abr.so* "$LIB_DIR"/libopenaptx.so*; do
        [ -f "$so" ] || continue
        bn=$(basename "$so")
        cp -f "$so" "$RTDIR/lib/${bn}.tmp"
        chmod 755 "$RTDIR/lib/${bn}.tmp"
        mv -f "$RTDIR/lib/${bn}.tmp" "$RTDIR/lib/$bn"
    done
    # Ensure SONAME symlinks exist in tmpfs
    [ -f "$RTDIR/lib/libldacBT_enc.so.2.0.2.3" ] && ln -sf libldacBT_enc.so.2.0.2.3 "$RTDIR/lib/libldacBT_enc.so.2"
    [ -f "$RTDIR/lib/libldacBT_abr.so.2.0.2.3" ] && ln -sf libldacBT_abr.so.2.0.2.3 "$RTDIR/lib/libldacBT_abr.so.2"
    [ -f "$RTDIR/lib/libopenaptx.so.0.2.0" ]     && ln -sf libopenaptx.so.0.2.0     "$RTDIR/lib/libopenaptx.so.0"

    cp -f "$LIB_DIR/libasound_module_pcm_bluealsa.so" "$RTDIR/alsa-lib/libasound_module_pcm_bluealsa.so.tmp"
    cp -f "$LIB_DIR/libasound_module_ctl_bluealsa.so" "$RTDIR/alsa-lib/libasound_module_ctl_bluealsa.so.tmp"
    chmod 755 "$RTDIR/alsa-lib/libasound_module_pcm_bluealsa.so.tmp" "$RTDIR/alsa-lib/libasound_module_ctl_bluealsa.so.tmp"
    mv -f "$RTDIR/alsa-lib/libasound_module_pcm_bluealsa.so.tmp" "$RTDIR/alsa-lib/libasound_module_pcm_bluealsa.so"
    mv -f "$RTDIR/alsa-lib/libasound_module_ctl_bluealsa.so.tmp" "$RTDIR/alsa-lib/libasound_module_ctl_bluealsa.so"

    stage_alsa_confs
    # Ensure default args env exists if daemon hasn't written it yet (matches C default a2dp_volume=1)
    if [ ! -f "$ARGS_ENV" ]; then
        cat > "$ARGS_ENV" <<'EOF'
EXTRA_ARGS="-c LDAC -c aptX-HD -c aptX -c AAC -c SBC --ldac-quality=standard --ldac-abr --sbc-quality=xq+ --aac-afterburner --a2dp-volume"
EOF
    fi

    # Wrapper mounted onto /usr/bin/bluealsa
    cat > "$RTDIR/bluealsa-wrapper.sh.tmp" <<'EOF'
#!/bin/sh
export LD_LIBRARY_PATH="/tmp/btaudio_rt/lib:/usr/lib:/usr/lib64:${LD_LIBRARY_PATH}"
mkdir -p /var/lib/bluealsa 2>/dev/null || true
case "$1" in
    -V|--version|-h|--help)
        exec /tmp/btaudio_rt/real/bluealsa "$@"
        ;;
esac
# Single-instance guard: prevent keymon/daemon.sh races from spawning duplicate bluealsa
if [ -f /tmp/btaudio_restarting ]; then
    exit 0
fi
for _p in $(pidof bluealsa 2>/dev/null); do
    [ "$_p" = "$$" ] && continue
    exit 0
done
EXTRA_ARGS="-c LDAC -c aptX-HD -c aptX -c AAC -c SBC --ldac-quality=standard --ldac-abr --sbc-quality=xq+ --aac-afterburner --a2dp-volume"
[ -f /tmp/btaudio_args.env ] && . /tmp/btaudio_args.env
if [ -f /tmp/btaudio_role ]; then
    # keymon always asks for a2dp-source; swap it while we are a receiver.
    n=$#
    while [ "$n" -gt 0 ]; do
        a=$1
        shift
        [ "$a" = a2dp-source ] && a=a2dp-sink
        set -- "$@" "$a"
        n=$((n - 1))
    done
    EXTRA_ARGS="$(sed -n 's/^args=//p' /mnt/SDCARD/System/bricktodap/btsink.conf 2>/dev/null | head -n 1 | tr -d '\r')"
    [ -n "$EXTRA_ARGS" ] || EXTRA_ARGS="-c SBC -c AAC -c aptX -c aptX-HD"
fi
if [ -f /tmp/btaudio_bluealsa.log ] && [ "$(wc -c < /tmp/btaudio_bluealsa.log 2>/dev/null || echo 0)" -gt 262144 ]; then
    mv -f /tmp/btaudio_bluealsa.log /tmp/btaudio_bluealsa.log.old 2>/dev/null || true
fi
printf '[%s] exec bluealsa-hd %s %s\n' "$(date '+%H:%M:%S' 2>/dev/null || echo 00:00:00)" "$*" "$EXTRA_ARGS" >> /tmp/btaudio_bluealsa.log
# shellcheck disable=SC2086
exec /tmp/btaudio_rt/real/bluealsa "$@" $EXTRA_ARGS >> /tmp/btaudio_bluealsa.log 2>&1
EOF
    chmod 755 "$RTDIR/bluealsa-wrapper.sh.tmp"
    mv -f "$RTDIR/bluealsa-wrapper.sh.tmp" "$RTDIR/bluealsa-wrapper.sh"
    return 0
}

stop_bluealsa() {
    p=$(find_bluealsa_pid)
    if [ -n "$p" ]; then
        killall -15 bluealsa 2>/dev/null || kill -TERM "$p" 2>/dev/null || true
        i=0
        while [ "$i" -lt 15 ]; do
            [ -z "$(find_bluealsa_pid)" ] && break
            i=$((i + 1))
            sleep 0.1 2>/dev/null || sleep 1
        done
        if [ -n "$(find_bluealsa_pid)" ]; then
            killall -9 bluealsa 2>/dev/null || true
            sleep 0.2 2>/dev/null || true
        fi
    fi
}

get_connected_bt_macs() {
    out=""
    for mac in $(bluetoothctl devices < /dev/null 2>/dev/null | awk '$1 == "Device" {print $2}'); do
        if bluetoothctl info "$mac" < /dev/null 2>/dev/null | grep -q "Connected: yes"; then
            out="$out $mac"
        fi
    done
    printf '%s' "$out"
}

connect_bt_mac_retry() {
    cmac="$(printf '%s' "$1" | tr '[:lower:]' '[:upper:]')"
    case "$cmac" in
        [0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]) ;;
        *) return 1 ;;
    esac
    max_try="${2:-3}"
    dev_path="/org/bluez/hci0/dev_$(printf '%s' "$cmac" | tr ':' '_')"
    ensure_bt_bondable
    if command -v dbus-send >/dev/null 2>&1; then
        dbus-send --system --print-reply --reply-timeout=1500 --dest=org.bluez \
            /org/bluez/hci0 org.bluez.Adapter1.StopDiscovery >/dev/null 2>&1 < /dev/null || true
    fi

    t_i=1
    while [ "$t_i" -le "$max_try" ]; do
        log_msg "Reconnect attempt $t_i/$max_try -> $cmac (A2DP)"
        if command -v dbus-send >/dev/null 2>&1; then
            out="$(dbus-send --system --print-reply --reply-timeout=8000 --dest=org.bluez \
                "$dev_path" org.bluez.Device1.ConnectProfile \
                "string:0000110b-0000-1000-8000-00805f9b34fb" < /dev/null 2>&1)"
            rc=$?
            if [ "$rc" -eq 0 ] || printf '%s' "$out" | grep -q 'AlreadyConnected'; then
                log_msg "Reconnect succeeded -> $cmac"
                return 0
            fi
            fallback=0
            case "$out" in
                *DoesNotExist*|*UnknownObject*|*NotSupported*|*InvalidArguments*|*NotAvailable*) fallback=1 ;;
                *Host\ is\ down*|*Page\ Timeout*|*InProgress*) fallback=0 ;;
                *) [ "$t_i" -eq "$max_try" ] && fallback=1 ;;
            esac
            if [ "$fallback" = "1" ]; then
                out2="$(dbus-send --system --print-reply --reply-timeout=8000 --dest=org.bluez \
                    "$dev_path" org.bluez.Device1.Connect < /dev/null 2>&1)"
                rc2=$?
                if [ "$rc2" -eq 0 ] || printf '%s' "$out2" | grep -q 'AlreadyConnected'; then
                    log_msg "Reconnect succeeded (generic Connect) -> $cmac"
                    return 0
                fi
                out="$out2"
            fi
            err_line="$(printf '%s' "$out" | tr '\r\n' ' ' | head -c 160)"
            log_msg "Reconnect attempt $t_i failed ($cmac): $err_line"
        else
            out="$(bluetoothctl connect "$cmac" < /dev/null 2>&1)"
            if printf '%s' "$out" | grep -q 'Connection successful'; then
                log_msg "Reconnect succeeded (bluetoothctl) -> $cmac"
                return 0
            fi
        fi
        if [ "$t_i" -lt "$max_try" ]; then
            if [ "$t_i" -eq 1 ]; then
                sleep 0.6 2>/dev/null || sleep 1
            else
                sleep 1.2 2>/dev/null || sleep 1
            fi
        fi
        t_i=$((t_i + 1))
    done
    return 1
}

reconnect_bt_macs() {
    is_sink && return 0     # never call headphones while receiving
    macs="$1"
    if [ -z "$macs" ] && [ -r /tmp/btdev_addr ]; then
        macs="$(cat /tmp/btdev_addr 2>/dev/null | tr -d '\r\n ')"
    fi
    if [ -z "$macs" ] && [ -r "$LAST_MACF" ]; then
        macs="$(cat "$LAST_MACF" 2>/dev/null | tr -d '\r\n ')"
    fi
    if [ -z "$macs" ]; then
        log_msg "reconnect skipped: no target MAC in /tmp/btdev_addr or $LAST_MACF"
        return 0
    fi
    # Wait briefly for org.bluealsa D-Bus service to register endpoints before reconnecting
    if [ -x "$RTDIR/bluealsa-cli" ]; then
        w=0
        while [ "$w" -lt 25 ]; do
            LD_LIBRARY_PATH="$RTDIR/lib:/usr/lib:/usr/lib64" "$RTDIR/bluealsa-cli" status >/dev/null 2>&1 && break
            w=$((w + 1))
            sleep 0.1 2>/dev/null || sleep 1
        done
    else
        sleep 1
    fi
    for mac in $macs; do
        log_msg "Reconnecting BT audio device: $mac"
        ( trap '' HUP; connect_bt_mac_retry "$mac" 3 >/dev/null 2>&1 < /dev/null & )
    done
}

restart_bluealsa_if_bt_on() {
    skip_reconn=0
    [ "$1" = "--no-reconnect" ] && skip_reconn=1
    rf=$(cat /sys/class/rfkill/rfkill0/state 2>/dev/null || echo 0)
    if [ "$rf" != "1" ]; then
        return 0
    fi
    if ! ps | grep -q '[b]luetoothd'; then
        return 0
    fi
    prev_macs=""
    [ "$skip_reconn" = "0" ] && prev_macs="$(get_connected_bt_macs)"
    : > /tmp/btaudio_restarting
    stop_bluealsa
    rm -f /tmp/btaudio_restarting
    if command -v setsid >/dev/null 2>&1; then
        ( setsid /usr/bin/bluealsa -p a2dp-source >/dev/null 2>&1 < /dev/null & )
    else
        ( trap '' HUP; /usr/bin/bluealsa -p a2dp-source >/dev/null 2>&1 < /dev/null & )
    fi
    i=0
    ba_pid=""
    while [ "$i" -lt 15 ]; do
        ba_pid="$(find_bluealsa_pid)"
        [ -n "$ba_pid" ] && break
        i=$((i + 1))
        sleep 0.1 2>/dev/null || sleep 1
    done
    if [ -n "$ba_pid" ]; then
        log_msg "bluealsa cleanly started (pid=$ba_pid)"
    else
        log_msg "WARN: bluealsa did not start within 1.5s"
    fi
    if [ "$skip_reconn" = "0" ] && [ -n "$prev_macs" ]; then
        reconnect_bt_macs "$prev_macs"
    fi
}

install_btd_avrcp_hook() {
    btd_changed=0
    mainconf_changed=0
    btd_prev_macs="$(get_connected_bt_macs)"

    if ! is_mounted "$TGT_BTD" && [ -x "$APPDIR/bin/btaudio_daemon" ] && [ -f "$TGT_BTD" ]; then
        mkdir -p "$RTDIR"
        if "$APPDIR/bin/btaudio_daemon" --patch-btd "$TGT_BTD" "$RTDIR/bluetoothd" 2>/dev/null; then
            if mount --bind "$RTDIR/bluetoothd" "$TGT_BTD"; then
                log_msg "BlueZ 5.54 AVRCP SetAbsoluteVolume bind-mount hook installed"
                btd_changed=1
            fi
        fi
    fi

    stage_bt_main_conf
    sc_rc=$?
    if [ "$sc_rc" -eq 0 ] || { [ -f "$TGT_MAIN_CONF" ] && ! is_mounted "$TGT_MAIN_CONF"; }; then
        if [ -f "$TGT_MAIN_CONF" ] && bind_mount_refresh "$RTDIR/main.conf" "$TGT_MAIN_CONF"; then
            log_msg "BlueZ 5.54 standby-friendly main.conf bind-mount hook installed"
            mainconf_changed=1
        fi
    fi

    if [ "$btd_changed" = "1" ] || [ "$mainconf_changed" = "1" ]; then
        if ps | grep -q '[b]luetoothd'; then
            if [ -x /etc/bluetooth/bluetoothd ]; then
                /etc/bluetooth/bluetoothd restart >/dev/null 2>&1 < /dev/null || true
            else
                killall -15 bluetoothd 2>/dev/null || true
                sleep 0.4 2>/dev/null || sleep 1
                ( trap '' HUP; /usr/bin/bluetoothd -nd >/dev/null 2>&1 < /dev/null & )
            fi
            sleep 0.8 2>/dev/null || sleep 1
            if ! ps | grep -q '[b]luetoothd'; then
                ( trap '' HUP; /usr/bin/bluetoothd -nd >/dev/null 2>&1 < /dev/null & )
                sleep 0.6 2>/dev/null || sleep 1
            fi
            ensure_bt_bondable
            # Also restart bluealsa so it re-registers A2DP endpoints with the new bluetoothd
            restart_bluealsa_if_bt_on
            if [ -n "$btd_prev_macs" ]; then
                reconnect_bt_macs "$btd_prev_macs"
            fi
        fi
        return 0
    fi
    return 1
}

bind_mount_refresh() {
    src="$1"
    tgt="$2"
    if is_mounted "$tgt"; then
        if [ "$src" -ef "$tgt" ]; then
            return 0
        fi
        umount "$tgt" 2>/dev/null || umount -l "$tgt" 2>/dev/null || true
    fi
    mount --bind "$src" "$tgt"
}

install_hook() {
    silence_serial_printk
    stage_runtime || return 1

    bind_mount_refresh "$RTDIR/bluealsa-wrapper.sh" "$TGT_BIN" || { log_msg "ERROR: bind mount $TGT_BIN failed"; return 1; }
    bind_mount_refresh "$RTDIR/alsa-lib/libasound_module_pcm_bluealsa.so" "$TGT_PCM" || { log_msg "ERROR: bind mount $TGT_PCM failed"; return 1; }
    bind_mount_refresh "$RTDIR/alsa-lib/libasound_module_ctl_bluealsa.so" "$TGT_CTL" || { log_msg "ERROR: bind mount $TGT_CTL failed"; return 1; }
    if [ -f "$RTDIR/20-bluealsa.conf" ]; then
        bind_mount_refresh "$RTDIR/20-bluealsa.conf" "$TGT_CONF" || { log_msg "ERROR: bind mount $TGT_CONF failed"; return 1; }
    fi

    log_msg "HD BlueALSA bind-mount hook installed"
    ensure_bt_bondable
    install_btd_avrcp_hook || restart_bluealsa_if_bt_on
    touch /tmp/btaudio_reload 2>/dev/null || true
    return 0
}

uninstall_hook() {
    was_running=0
    [ -n "$(find_bluealsa_pid)" ] && was_running=1
    btd_was_mounted=0
    if is_mounted "$TGT_BTD" || is_mounted "$TGT_MAIN_CONF"; then
        btd_was_mounted=1
    fi
    un_prev_macs="$(get_connected_bt_macs)"
    stop_bluealsa

    for tgt in "$TGT_CONF" "$TGT_CTL" "$TGT_PCM" "$TGT_BIN" "$TGT_BTD" "$TGT_MAIN_CONF"; do
        if is_mounted "$tgt"; then
            umount "$tgt" 2>/dev/null || umount -l "$tgt" 2>/dev/null || true
        fi
    done

    if [ "$btd_was_mounted" = "1" ] && ps | grep -q '[b]luetoothd'; then
        if [ -x /etc/bluetooth/bluetoothd ]; then
            /etc/bluetooth/bluetoothd restart >/dev/null 2>&1 < /dev/null || true
        else
            killall -15 bluetoothd 2>/dev/null || true
            sleep 0.4 2>/dev/null || sleep 1
            ( trap '' HUP; /usr/bin/bluetoothd -nd >/dev/null 2>&1 < /dev/null & )
        fi
        sleep 0.6 2>/dev/null || sleep 1
    fi

    log_msg "HD BlueALSA bind-mount hook uninstalled (restored stock)"
    if [ "$was_running" = "1" ]; then
        restart_bluealsa_if_bt_on
        if [ -n "$un_prev_macs" ]; then
            reconnect_bt_macs "$un_prev_macs"
        fi
    fi
    touch /tmp/btaudio_reload 2>/dev/null || true
    return 0
}

# Accept and trust the phone: there is no keyboard to confirm a pairing with. The "yes" lines
# only flow while the handheld is discoverable.
sink_agent() {
    window=$(sink_conf discoverable_s 180)
    (
        trap '' HUP
        {
            echo "agent off"
            echo "agent NoInputNoOutput"
            echo "default-agent"
            echo "pairable on"
            echo "discoverable on"
            t=0
            while [ -f "$ROLEF" ]; do
                [ "$t" -lt "$window" ] && echo "yes"
                sleep 2
                t=$((t + 2))
            done
            echo "discoverable off"
            echo "quit"
        } | bluetoothctl >/dev/null 2>&1
    ) >/dev/null 2>&1 < /dev/null &
    (
        trap '' HUP
        while [ -f "$ROLEF" ]; do
            for m in $(bluetoothctl paired-devices < /dev/null 2>/dev/null | awk '$1 == "Device" {print $2}'); do
                bluetoothctl info "$m" < /dev/null 2>/dev/null | grep -q "Connected: yes" && bluetoothctl trust "$m" >/dev/null 2>&1 < /dev/null
            done
            sleep 3
        done
    ) >/dev/null 2>&1 < /dev/null &
}

sink_auto_reconnect_enabled() {
    [ -r "$SINK_CONF" ] || return 0
    ar_val="$(sed -n 's/^auto_reconnect=//p' "$SINK_CONF" 2>/dev/null | head -n 1 | tr -d '\r\n ')"
    [ "$ar_val" = "0" ] && return 1
    return 0
}

connect_sink_mac_retry() {
    cmac="$(printf '%s' "$1" | tr -d '\r\n ' | tr 'a-f' 'A-F')"
    max_try="${2:-3}"
    case "$cmac" in
        [0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]) ;;
        *) return 1 ;;
    esac
    dev_path="/org/bluez/hci0/dev_$(printf '%s' "$cmac" | tr ':' '_')"
    peer_name="$(bluetoothctl info "$cmac" < /dev/null 2>/dev/null | sed -n 's/^[[:space:]]*Alias:[[:space:]]*//p' | head -n 1 | tr -d '\r')"
    [ -n "$peer_name" ] || peer_name="$cmac"
    trap 'rm -f "$SINK_RECONN_FLAG"' EXIT INT TERM
    printf '%s\n' "$peer_name" > "$SINK_RECONN_FLAG"
    t_i=1
    while [ "$t_i" -le "$max_try" ]; do
        [ -f "$ROLEF" ] || return 1
        [ -n "$(get_connected_bt_macs)" ] && return 0
        log_msg "Sink reconnect attempt $t_i/$max_try -> $cmac"
        if command -v dbus-send >/dev/null 2>&1; then
            out="$(dbus-send --system --print-reply --reply-timeout=8000 --dest=org.bluez \
                "$dev_path" org.bluez.Device1.Connect < /dev/null 2>&1)"
            rc=$?
            if [ "$rc" -eq 0 ] || printf '%s' "$out" | grep -q 'AlreadyConnected'; then
                log_msg "Sink reconnect succeeded -> $cmac"
                return 0
            fi
            out2="$(dbus-send --system --print-reply --reply-timeout=8000 --dest=org.bluez \
                "$dev_path" org.bluez.Device1.ConnectProfile \
                "string:0000110a-0000-1000-8000-00805f9b34fb" < /dev/null 2>&1)"
            rc2=$?
            if [ "$rc2" -eq 0 ] || printf '%s' "$out2" | grep -q 'AlreadyConnected'; then
                log_msg "Sink reconnect succeeded (A2DP Source profile) -> $cmac"
                return 0
            fi
            err_line="$(printf '%s' "$out2" | tr '\r\n' ' ' | head -c 160)"
            log_msg "Sink reconnect attempt $t_i failed ($cmac): $err_line"
        else
            out="$(bluetoothctl connect "$cmac" < /dev/null 2>&1)"
            if printf '%s' "$out" | grep -q 'Connection successful'; then
                log_msg "Sink reconnect succeeded (bluetoothctl) -> $cmac"
                return 0
            fi
        fi
        if [ "$t_i" -lt "$max_try" ]; then
            if [ "$t_i" -eq 1 ]; then
                sleep 0.8 2>/dev/null || sleep 1
            else
                sleep 1.5 2>/dev/null || sleep 1
            fi
        fi
        [ -f "$ROLEF" ] || return 1
        t_i=$((t_i + 1))
    done
    return 1
}

reconnect_sink_last() {
    force="${1:-0}"
    is_sink || return 0
    if [ "$force" != "1" ] && ! sink_auto_reconnect_enabled; then
        log_msg "Sink auto-reconnect disabled by btsink.conf"
        return 0
    fi
    [ -r "$SINK_LAST_MACF" ] || { log_msg "Sink reconnect skipped: no $SINK_LAST_MACF"; return 0; }
    mac="$(head -n 1 "$SINK_LAST_MACF" 2>/dev/null | tr -d '\r\n ' | tr 'a-f' 'A-F')"
    case "$mac" in
        [0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]:[0-9A-F][0-9A-F]) ;;
        *) log_msg "Sink reconnect skipped: invalid MAC '$mac'"; return 0 ;;
    esac
    if [ -x "$RTDIR/bluealsa-cli" ]; then
        w=0
        while [ "$w" -lt 25 ]; do
            LD_LIBRARY_PATH="$RTDIR/lib:/usr/lib:/usr/lib64" "$RTDIR/bluealsa-cli" status >/dev/null 2>&1 && break
            w=$((w + 1))
            sleep 0.1 2>/dev/null || sleep 1
        done
    else
        sleep 1
    fi
    [ -f "$ROLEF" ] || return 0
    [ -n "$(get_connected_bt_macs)" ] && return 0
    if command -v bluetoothctl >/dev/null 2>&1; then
        bluetoothctl paired-devices < /dev/null 2>/dev/null | tr 'a-f' 'A-F' | grep -q "$mac" || {
            log_msg "Sink reconnect skipped: $mac is not paired"
            return 0
        }
    fi
    log_msg "Reconnecting last sink peer: $mac"
    ( trap '' HUP; connect_sink_mac_retry "$mac" 3 >/dev/null 2>&1 < /dev/null & )
}

role_sink() {
    is_sink && return 0
    command -v bluetoothctl >/dev/null 2>&1 || return 3
    hooked=0
    is_mounted "$TGT_BIN" && hooked=1
    bt_was=$(cat /sys/class/rfkill/rfkill0/state 2>/dev/null || echo 0)
    if [ "$bt_was" != "1" ]; then
        bt_toggle on
        i=0
        while [ "$i" -lt 80 ]; do
            [ "$(cat /sys/class/rfkill/rfkill0/state 2>/dev/null)" = "1" ] && ps | grep -q '[b]luetoothd' && break
            i=$((i + 1))
            sleep 0.1
        done
        [ "$i" -lt 80 ] || { bt_toggle off; return 2; }
    fi
    prev="$(get_connected_bt_macs)"
    echo "$hooked $bt_was" > "$ROLE_SAVE"
    echo "$prev" > "$ROLE_SAVE.macs"
    echo sink > "$ROLEF"
    for m in $prev; do bluetoothctl disconnect "$m" >/dev/null 2>&1 < /dev/null; done
    if is_hook_ready; then
        stage_bt_main_conf || true
        restart_bluealsa_if_bt_on --no-reconnect
        wait_bluealsa_ready || true
        apply_bt_class "$(sink_conf class 0x000414)" || true
        touch /tmp/btaudio_reload 2>/dev/null || true
    else
        install_hook || { role_source; return 4; }
    fi
    sink_agent
    reconnect_sink_last 0
    log_msg "Receiver role on"
    return 0
}

role_source() {
    is_sink || return 0
    rm -f "$ROLEF"
    hooked=1
    bt_was=1
    [ -r "$ROLE_SAVE" ] && read -r hooked bt_was < "$ROLE_SAVE"
    prev="$(cat "$ROLE_SAVE.macs" 2>/dev/null)"
    for m in $(get_connected_bt_macs); do bluetoothctl disconnect "$m" >/dev/null 2>&1 < /dev/null; done
    bluetoothctl discoverable off >/dev/null 2>&1 < /dev/null || true
    if [ "$hooked" = "1" ]; then
        if is_hook_ready; then
            stage_bt_main_conf || true
            restart_bluealsa_if_bt_on --no-reconnect
            wait_bluealsa_ready || true
            apply_bt_class 0x00041c || true
            touch /tmp/btaudio_reload 2>/dev/null || true
        else
            install_hook || true
        fi
    else
        uninstall_hook || true
    fi
    if [ "$bt_was" != "1" ]; then
        bt_toggle off
    elif [ -n "$prev" ]; then
        reconnect_bt_macs "$prev"
    fi
    rm -f "$ROLE_SAVE" "$ROLE_SAVE.macs" "$SINK_RECONN_FLAG"
    log_msg "Receiver role off"
    return 0
}

do_start() {
    silence_serial_printk
    ensure_bt_bondable
    if is_mounted "$TGT_CONF" && [ ! -f "$RTDIR/20-bluealsa.bg.conf" ]; then
        stage_alsa_confs
    fi
    if is_mounted "$TGT_BIN" && { ! is_mounted "$TGT_BTD" || ! is_mounted "$TGT_MAIN_CONF"; }; then
        install_btd_avrcp_hook || true
    fi
    p=$(find_daemon_pid)
    if [ -n "$p" ]; then
        return 0
    fi
    chmod +x "$APPDIR/bin/btaudio_daemon" 2>/dev/null || true
    if command -v setsid >/dev/null 2>&1; then
        ( setsid "$APPDIR/bin/btaudio_daemon" --appdir "$APPDIR" >> "$LOGF" 2>&1 < /dev/null & )
    else
        ( trap '' HUP; "$APPDIR/bin/btaudio_daemon" --appdir "$APPDIR" >> "$LOGF" 2>&1 < /dev/null & )
    fi
    i=0
    while [ "$i" -lt 20 ]; do
        p=$(find_daemon_pid)
        [ -n "$p" ] && return 0
        i=$((i + 1))
        sleep 0.1 2>/dev/null || sleep 1
    done
    return 1
}

do_stop() {
    p=$(find_daemon_pid)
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
    return 0
}

do_boot() {
    hook_boot=1
    if [ -f "$APPDIR/settings.json" ] && grep -q '"hook_enabled"[[:space:]]*:[[:space:]]*false' "$APPDIR/settings.json" 2>/dev/null; then
        hook_boot=0
    fi
    do_start
    if [ "$hook_boot" = "1" ]; then
        sleep 0.3 2>/dev/null || true
        install_hook || true
    fi
}

bt_toggle() {
    mkdir -p /tmp/system /tmp/trimui_osd/toggle_bt
    if [ "$1" = "on" ]; then
        rm -f /tmp/system/bluetooth_turn_off
        touch /tmp/system/bluetooth_turn_on
        echo 1 > /tmp/trimui_osd/toggle_bt/status 2>/dev/null || true
        log_msg "Requested Stock OS bluetooth_turn_on"
    else
        rm -f /tmp/system/bluetooth_turn_on
        touch /tmp/system/bluetooth_turn_off
        echo 0 > /tmp/trimui_osd/toggle_bt/status 2>/dev/null || true
        log_msg "Requested Stock OS bluetooth_turn_off"
    fi
}

case "$1" in
    start)            acquire_lock; do_start ;;
    stop)             acquire_lock; do_stop ;;
    restart)          acquire_lock; do_stop; do_start ;;
    ensure_started)   acquire_lock; do_start; install_hook || true ;;
    reload)           touch /tmp/btaudio_reload ;;
    install_hook)     acquire_lock; install_hook ;;
    uninstall_hook)   acquire_lock; uninstall_hook ;;
    restart_bluealsa) acquire_lock; restart_bluealsa_if_bt_on; touch /tmp/btaudio_reload 2>/dev/null || true ;;
    bt_on)            bt_toggle on ;;
    bt_off)           bt_toggle off ;;
    has_connected)    [ -n "$(get_connected_bt_macs)" ] && exit 0 || exit 1 ;;
    reconnect)        reconnect_bt_macs "" ;;
    sink_reconnect)   acquire_lock; reconnect_sink_last 1 ;;
    role)
        acquire_lock
        case "$2" in
            sink)   role_sink ;;
            source) role_source ;;
            *)      is_sink && echo sink || echo source ;;
        esac
        ;;
    boot)             acquire_lock; do_boot ;;
    status)           cat "$STATEF" 2>/dev/null || echo '{"connected":false}' ;;
    *)
        echo "Usage: $0 {start|stop|restart|ensure_started|reload|install_hook|uninstall_hook|restart_bluealsa|bt_on|bt_off|has_connected|reconnect|role sink|source|boot|status}"
        exit 1
        ;;
esac

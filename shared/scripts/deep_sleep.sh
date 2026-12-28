#!/bin/sh
# BrickToDAP Deep Sleep (S3 suspend-to-RAM) & Wake Restore Orchestrator
# Stops all non-essential background daemons, apps, radios, and LEDs before entering
# /sys/power/state mem, with the power key left as the only PMIC interrupt that can wake it.

SYS_DIR="${BRICK_CONFIG_DIR:-/mnt/SDCARD/System/bricktodap}"
DAEMONS_DIR="$SYS_DIR/daemons"
STATE_ENV="/tmp/brick_deepsleep.env"
LOGF="/tmp/brick_deepsleep.log"
WAKE_LOGF="/tmp/brick_deepsleep_wake.log"

log_msg() {
    if [ -f "$LOGF" ] && [ "$(wc -c < "$LOGF" 2>/dev/null || echo 0)" -gt 131072 ]; then
        mv -f "$LOGF" "${LOGF}.old" 2>/dev/null || true
    fi
    printf '[%s] %s\n' "$(date '+%H:%M:%S' 2>/dev/null || echo 00:00:00)" "$1" >> "$LOGF"
}

rfkill_set() {
    target_type="$1"
    on_val="$2" # 1 = radio ON, 0 = radio OFF
    soft_val=1
    [ "$on_val" = "1" ] && soft_val=0
    for d in /sys/class/rfkill/rfkill*; do
        [ -r "$d/type" ] || continue
        t=$(cat "$d/type" 2>/dev/null)
        [ "$t" = "$target_type" ] || continue
        [ -w "$d/soft" ] && echo "$soft_val" > "$d/soft" 2>/dev/null || true
        [ -w "$d/state" ] && echo "$on_val" > "$d/state" 2>/dev/null || true
        log_msg "rfkill $d ($t) on=$on_val soft=$soft_val -> soft=$(cat "$d/soft" 2>/dev/null) state=$(cat "$d/state" 2>/dev/null)"
    done
}

wifi_is_active_now() {
    if pidof wpa_supplicant >/dev/null 2>&1; then
        return 0
    fi
    # An unblocked rfkill alone does not mean Wi-Fi is in use (e.g. booted with "systemval wifi" = 0);
    # counting it would power the radio up after every wake.
    op=$(cat /sys/class/net/wlan0/operstate 2>/dev/null)
    [ "$op" = "up" ] && return 0
    return 1
}

bt_is_active_now() {
    [ -d /sys/class/bluetooth/hci0 ] && return 0
    pidof hciattach >/dev/null 2>&1 && return 0
    pidof bluetoothd >/dev/null 2>&1 && return 0
    return 1
}

sig_stock_daemons() {
    sig="$1"
    for proc in keymon trimui_osdd musicserver trimui_btmanager trimui_inputd hardwareservice; do
        # brick_osd keeps the stock OSD frozen; waking up must not bring it back
        if [ "$sig" = "CONT" ] && [ "$proc" = "trimui_osdd" ] && pidof brick_osd >/dev/null 2>&1; then
            continue
        fi
        for p in $(pidof "$proc" 2>/dev/null); do
            kill "-$sig" "$p" 2>/dev/null || true
        done
    done
    if [ "$sig" = "STOP" ] || [ ! -f /tmp/bricktodap.pid ]; then
        for p in $(pidof trimui_scened 2>/dev/null); do
            kill "-$sig" "$p" 2>/dev/null || true
        done
    fi
}

# Run "$@" but give up after $1 seconds: a hung helper must never keep us from suspending
# (or from waking keymon again) while the screen is black.
run_bounded() {
    rb_max=$(( $1 * 5 ))
    shift
    "$@" >> "$LOGF" 2>&1 < /dev/null &
    rb_pid=$!
    rb_i=0
    while kill -0 "$rb_pid" 2>/dev/null; do
        if [ "$rb_i" -ge "$rb_max" ]; then
            log_msg "TIMEOUT: $*"
            kill -KILL "$rb_pid" 2>/dev/null || true
            break
        fi
        rb_i=$((rb_i + 1))
        sleep 0.2 2>/dev/null || { sleep 1; rb_i=$((rb_i + 4)); }
    done
    wait "$rb_pid" 2>/dev/null || true
}

# The PMIC has a single interrupt line into the SoC, so any enabled AXP2202 interrupt (cable
# plug/unplug, charge done, gauge steps...) can end S3. Mask all of them but the power key while
# asleep. 0x40-0x44 are the interrupt enables; the power key is bits 0-3 of 0x41.
# Do NOT write 0x62 here: that is the charge current setting.
PMIC_REGS="/sys/kernel/debug/regmap/6-0034/registers"
IRQ_SAVED=""

pmic_read() {
    awk -v r="$1:" '$1 == r { print $2; exit }' "$PMIC_REGS" 2>/dev/null
}

pmic_write() {
    printf '%s %s\n' "$1" "$2" > "$PMIC_REGS" 2>/dev/null
}

wake_irqs_mask() {
    pek=$(pmic_read 41)
    # Never risk a device that cannot be woken: leave everything alone unless the power key bits
    # are where we expect them
    if [ -z "$pek" ] || [ $((0x$pek & 0x0f)) -eq 0 ]; then
        log_msg "PMIC wake mask skipped (reg41='$pek')"
        return
    fi
    for r in 40 41 42 43 44; do
        v=$(pmic_read "$r")
        [ -n "$v" ] || continue
        keep=00
        [ "$r" = "41" ] && keep=$(printf '%02x' $((0x$v & 0x0f)))
        IRQ_SAVED="$IRQ_SAVED $r:$v"
        pmic_write "$r" "$keep"
    done
    log_msg "PMIC wake mask: saved$IRQ_SAVED"
}

wake_irqs_restore() {
    for e in $IRQ_SAVED; do
        pmic_write "${e%:*}" "${e#*:}"
    done
    IRQ_SAVED=""
}

echo "=== deep_sleep enter $(date 2>/dev/null || echo now) ===" > "$LOGF"

WAS_WIFI=0
WAS_BT=0
WAS_TS=0
WAS_SFTPGO=0
WAS_SYNCTHING=0
WAS_SSH=0
WAS_ADBD=0
WAS_MTP=0

wifi_is_active_now && WAS_WIFI=1
bt_is_active_now && WAS_BT=1
pidof tailscaled >/dev/null 2>&1 && WAS_TS=1
# "daemon.sh stop" runs "tailscale down": remember whether the tunnel really was up
WAS_TS_UP=0
if [ "$WAS_TS" = "1" ]; then
    if ifconfig tailscale0 2>/dev/null | grep -q 'inet ' || \
       grep -q '"backend_state":"Running"' /tmp/tailscale_state.json 2>/dev/null; then
        WAS_TS_UP=1
    fi
fi
pidof sftpgo >/dev/null 2>&1 && WAS_SFTPGO=1
pidof syncthing >/dev/null 2>&1 && WAS_SYNCTHING=1
pidof dropbear >/dev/null 2>&1 && WAS_SSH=1
pidof adbd >/dev/null 2>&1 && WAS_ADBD=1
pidof MtpDaemon >/dev/null 2>&1 && WAS_MTP=1

cat > "$STATE_ENV" <<EOF
WAS_WIFI=$WAS_WIFI
WAS_BT=$WAS_BT
WAS_TS=$WAS_TS
WAS_TS_UP=$WAS_TS_UP
WAS_SFTPGO=$WAS_SFTPGO
WAS_SYNCTHING=$WAS_SYNCTHING
WAS_SSH=$WAS_SSH
WAS_ADBD=$WAS_ADBD
WAS_MTP=$WAS_MTP
EOF

log_msg "State saved: WIFI=$WAS_WIFI BT=$WAS_BT TS=$WAS_TS SFTPGO=$WAS_SFTPGO SYNCTHING=$WAS_SYNCTHING SSH=$WAS_SSH ADBD=$WAS_ADBD MTP=$WAS_MTP"

# 1. SIGSTOP Stock input/power daemons early so keymon never races S3
sig_stock_daemons STOP

# 2. Stop BrickToDAP daemons concurrently (restores tcs4838 stock voltage & clean audio FDs)
stop_pids=""
for dname in btaudio usbaudio powertuner tailscale; do
    ds="$DAEMONS_DIR/$dname/scripts/daemon.sh"
    if [ -x "$ds" ]; then
        log_msg "Stopping daemon (parallel): $dname"
        "$ds" stop >> "$LOGF" 2>&1 < /dev/null &
        stop_pids="$stop_pids $!"
    fi
done
if [ -n "$stop_pids" ]; then
    sw_i=0
    while [ "$sw_i" -lt 80 ]; do
        alive=0
        for sp in $stop_pids; do
            if kill -0 "$sp" 2>/dev/null; then
                alive=1
                break
            fi
        done
        [ "$alive" -eq 0 ] && break
        sw_i=$((sw_i + 1))
        sleep 0.1 2>/dev/null || { sleep 1; sw_i=$((sw_i + 9)); }
    done
    for sp in $stop_pids; do
        if kill -0 "$sp" 2>/dev/null; then
            log_msg "TIMEOUT stopping daemon helper pid=$sp"
            kill -KILL "$sp" 2>/dev/null || true
        fi
        wait "$sp" 2>/dev/null || true
    done
fi

# Ensure powertuner_daemon fully exited & verify CPUs online at safe clock before S3
i=0
while pidof powertuner_daemon >/dev/null 2>&1 && [ "$i" -lt 20 ]; do
    i=$((i + 1))
    sleep 0.1 2>/dev/null || sleep 1
done
for c in /sys/devices/system/cpu/cpu[0-9]*/online; do
    [ -w "$c" ] && echo 1 > "$c" 2>/dev/null || true
done
if [ -r /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq ] && \
   [ -w /sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq ]; then
    cat /sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq > \
        /sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq 2>/dev/null || true
fi

# 3. Stop Bluetooth stack & RFKILL
killall -TERM bluealsa bluetoothd 2>/dev/null || true
[ -x /etc/init.d/hciattach ] && run_bounded 4 /etc/init.d/hciattach stop
command -v hciconfig >/dev/null 2>&1 && hciconfig hci0 down 2>/dev/null || true
rfkill_set bluetooth 0

# 4. Stop Wi-Fi stack & RFKILL
killall -TERM wpa_supplicant udhcpc 2>/dev/null || true
command -v ifconfig >/dev/null 2>&1 && ifconfig wlan0 down 2>/dev/null || true
rfkill_set wlan 0

# 5. Stop optional network/debug services
# (ntpd is left alone: it is frozen during S3 and nothing below would ever restart it)
killall -TERM syncthing sftpgo dropbear MtpDaemon adbd 2>/dev/null || true

# 6. Turn off LED animator controller
[ -w /sys/class/led_anim/enable ] && echo 0 > /sys/class/led_anim/enable 2>/dev/null || true

sleep 0.2 2>/dev/null || true
sync

wake_irqs_mask
IRQ_BEFORE="/tmp/brick_deepsleep.irq"
cat /proc/interrupts > "$IRQ_BEFORE" 2>/dev/null || true

# The foreground app creates this when the power key is pressed while we are still getting ready
CANCEL_F="/tmp/brick_sleep_cancel"
SLEEP_RC=0
if [ -f "$CANCEL_F" ]; then
    log_msg "Power key pressed: not suspending"
else
    log_msg "Entering /sys/power/state mem"
    echo mem > /sys/power/state 2>>"$LOGF"
    SLEEP_RC=$?
fi
if [ "$SLEEP_RC" -ne 0 ]; then
    # seen on device: an LED transfer still in flight makes the noirq stage fail with EBUSY
    log_msg "Suspend rejected (rc=$SLEEP_RC), retrying once"
    sleep 1
    if [ -f "$CANCEL_F" ]; then
        log_msg "Power key pressed: not retrying"
    else
        echo mem > /sys/power/state 2>>"$LOGF"
        SLEEP_RC=$?
    fi
fi
log_msg "Resumed from S3 (rc=$SLEEP_RC)"
# What woke us: interrupt counters that moved, for the wake-ups nobody asked for
[ -r /sys/power/pm_wakeup_irq ] && log_msg "wakeup irq: $(cat /sys/power/pm_wakeup_irq 2>/dev/null)"
grep -vxFf "$IRQ_BEFORE" /proc/interrupts >> "$LOGF" 2>/dev/null || true
rm -f "$IRQ_BEFORE"
wake_irqs_restore

# Immediate post-wake restore
sleep 0.25 2>/dev/null || true
# keymon reads the power press that woke us as soon as it is continued, and would take it for a
# new request to sleep. It ignores the key while /tmp/stay_alive exists.
OWN_ALIVE=0
if [ ! -e /tmp/stay_alive ]; then
    : > /tmp/stay_alive && OWN_ALIVE=1
fi
sig_stock_daemons CONT
[ -w /sys/class/led_anim/enable ] && echo 1 > /sys/class/led_anim/enable 2>/dev/null || true

# Re-acquire saved state for background hardware & service recovery
[ -r "$STATE_ENV" ] && . "$STATE_ENV"

# Detached background hardware & service restore so UI wakes immediately
(
    trap '' HUP
    echo "=== deep_sleep wake restore $(date 2>/dev/null || echo now) ==="
    if [ "$OWN_ALIVE" = "1" ]; then
        (
            sleep 3
            for f in /tmp/stay_awake.d/*; do
                kill -0 "${f##*/}" 2>/dev/null && exit 0   # someone took a reference meanwhile
            done
            rm -f /tmp/stay_alive
        ) &
    fi
    wake_pids=""
    if [ "${WAS_BT:-0}" = "1" ]; then
        (
            for d in /sys/class/rfkill/rfkill*; do
                [ -r "$d/type" ] || continue
                t=$(cat "$d/type" 2>/dev/null)
                [ "$t" = "bluetooth" ] || continue
                [ -w "$d/soft" ] && echo 0 > "$d/soft" 2>/dev/null || true
                [ -w "$d/state" ] && echo 1 > "$d/state" 2>/dev/null || true
            done
            [ -x /etc/init.d/hciattach ] && /etc/init.d/hciattach start || true
            w_i=0
            while [ ! -d /sys/class/bluetooth/hci0 ] && [ "$w_i" -lt 30 ]; do
                w_i=$((w_i + 1))
                sleep 0.1 2>/dev/null || sleep 1
            done
            command -v hciconfig >/dev/null 2>&1 && hciconfig hci0 up || true
            if ! pidof bluetoothd >/dev/null 2>&1 && [ -x /usr/bin/bluetoothd ]; then
                ( trap '' HUP; /usr/bin/bluetoothd -nd >/dev/null 2>&1 < /dev/null & )
                sleep 0.4 2>/dev/null || sleep 1
            fi
        ) &
        wake_pids="$wake_pids $!"
    fi

    if [ "${WAS_WIFI:-0}" = "1" ]; then
        (
            for d in /sys/class/rfkill/rfkill*; do
                [ -r "$d/type" ] || continue
                t=$(cat "$d/type" 2>/dev/null)
                [ "$t" = "wlan" ] || continue
                [ -w "$d/soft" ] && echo 0 > "$d/soft" 2>/dev/null || true
                [ -w "$d/state" ] && echo 1 > "$d/state" 2>/dev/null || true
            done
            sleep 0.3 2>/dev/null || sleep 1
            command -v ifconfig >/dev/null 2>&1 && ifconfig wlan0 up || true
            if [ -f /etc/wifi/wpa_supplicant.conf ] && command -v wpa_supplicant >/dev/null 2>&1; then
                mkdir -p /etc/wifi/sockets 2>/dev/null || true
                wpa_supplicant -B -D nl80211 -iwlan0 -c /etc/wifi/wpa_supplicant.conf -O /etc/wifi/sockets || true
            fi
            if command -v udhcpc >/dev/null 2>&1; then
                udhcpc -i wlan0 -S -b || true
            fi
        ) &
        wake_pids="$wake_pids $!"
    fi

    if [ -x "$SYS_DIR/scripts/boot_brickcore.sh" ]; then
        ( sh "$SYS_DIR/scripts/boot_brickcore.sh" || true ) &
        wake_pids="$wake_pids $!"
    fi

    for wp in $wake_pids; do
        wait "$wp" 2>/dev/null || true
    done

    if [ "${WAS_TS:-0}" = "1" ] && ! pidof tailscaled >/dev/null 2>&1 && \
       [ -x "$DAEMONS_DIR/tailscale/scripts/daemon.sh" ]; then
        if [ "${WAS_TS_UP:-0}" = "1" ]; then
            "$DAEMONS_DIR/tailscale/scripts/daemon.sh" up || true
        else
            "$DAEMONS_DIR/tailscale/scripts/daemon.sh" start || true
        fi
    fi

    if [ "${WAS_SSH:-0}" = "1" ] && ! pidof dropbear >/dev/null 2>&1 && \
       [ -f /mnt/SDCARD/System/starts/sshd_boot.sh ]; then
        ( trap '' HUP; sh /mnt/SDCARD/System/starts/sshd_boot.sh < /dev/null & )
    fi

    if [ "${WAS_SFTPGO:-0}" = "1" ] && ! pidof sftpgo >/dev/null 2>&1 && \
       [ -f /mnt/SDCARD/System/starts/sftpgo_boot.sh ]; then
        ( trap '' HUP; sh /mnt/SDCARD/System/starts/sftpgo_boot.sh < /dev/null & )
    fi

    if [ "${WAS_SYNCTHING:-0}" = "1" ] && ! pidof syncthing >/dev/null 2>&1 && \
       [ -f /mnt/SDCARD/System/starts/syncthing_boot.sh ]; then
        ( trap '' HUP; sh /mnt/SDCARD/System/starts/syncthing_boot.sh < /dev/null & )
    fi

    if [ "${WAS_ADBD:-0}" = "1" ] && ! pidof adbd >/dev/null 2>&1 && [ -x /usr/bin/adbd ]; then
        ( trap '' HUP; /usr/bin/adbd -D >/dev/null 2>&1 < /dev/null & )
    fi

    if [ "${WAS_MTP:-0}" = "1" ] && ! pidof MtpDaemon >/dev/null 2>&1 && [ -x /usr/sbin/MtpDaemon -o -x /usr/bin/MtpDaemon ]; then
        MTP_BIN="/usr/sbin/MtpDaemon"
        [ -x "$MTP_BIN" ] || MTP_BIN="/usr/bin/MtpDaemon"
        ( trap '' HUP; "$MTP_BIN" -D >/dev/null 2>&1 < /dev/null & )
    fi

    rm -f "$STATE_ENV"
    echo "=== deep_sleep wake restore done ==="
) > "$WAKE_LOGF" 2>&1 < /dev/null &

exit $SLEEP_RC

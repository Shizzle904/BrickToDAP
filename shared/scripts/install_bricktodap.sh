#!/bin/sh
set -e

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
SRC_BASE="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
SYS_DIR="/mnt/SDCARD/System/bricktodap"
FONT_DIR="/mnt/SDCARD/System/fonts"
CERT_DIR="/mnt/SDCARD/System/certs"
STARTS_DIR="/mnt/SDCARD/System/starts"

trap 'rm -f /usr/trimui/bin/MainUI.tmp /usr/trimui/bin/MainUI.stock.tmp' EXIT

# On-screen step list. It only draws; a missing or failing tool never stops the install.
UI="$SRC_BASE/brick_install_ui"
step() {
    echo "$1" > /tmp/bricktodap_install_step 2>/dev/null || true
    echo "step $1: $2"
    if [ -x "$UI" ]; then "$UI" "$1" >/dev/null 2>&1 || true; fi
}

step 1 "check files"
[ -x "$SRC_BASE/bricktodap" ] || { echo "ERROR: Missing $SRC_BASE/bricktodap"; exit 1; }
[ -x "$SRC_BASE/brick_boot_check" ] || { echo "ERROR: Missing $SRC_BASE/brick_boot_check"; exit 1; }

step 2 "check firmware"
if [ ! -s /usr/trimui/bin/MainUI.stock ] && [ ! -s /usr/trimui/bin/MainUI ]; then
    echo "ERROR: /usr/trimui/bin/MainUI missing!"
    exit 1
fi

# Backup Stock MainUI once (never overwrite an existing MainUI.stock), before anything changes.
# Copied under a temporary name so a half-written backup can never be taken for a good one.
step 3 "back up stock MainUI"
if [ ! -s /usr/trimui/bin/MainUI.stock ]; then
    if [ "$(head -c 2 /usr/trimui/bin/MainUI 2>/dev/null)" = "#!" ]; then
        echo "ERROR: /usr/trimui/bin/MainUI is a shell script and MainUI.stock is missing; refusing to back up wrapper!"
        exit 1
    fi
    cp -p /usr/trimui/bin/MainUI /usr/trimui/bin/MainUI.stock.tmp
    cmp -s /usr/trimui/bin/MainUI /usr/trimui/bin/MainUI.stock.tmp || { echo "ERROR: MainUI backup differs"; exit 1; }
    mv -f /usr/trimui/bin/MainUI.stock.tmp /usr/trimui/bin/MainUI.stock
    sync
fi

step 4 "copy files"
mkdir -p "$SYS_DIR/themes" "$SYS_DIR/scripts" "$FONT_DIR" "$CERT_DIR"

if [ "$SRC_BASE" != "$SYS_DIR" ]; then
    cp -f "$SRC_BASE/bricktodap" "$SYS_DIR/bricktodap.tmp"
    mv -f "$SYS_DIR/bricktodap.tmp" "$SYS_DIR/bricktodap"
    cp -f "$SRC_BASE/brick_boot_check" "$SYS_DIR/brick_boot_check.tmp"
    mv -f "$SYS_DIR/brick_boot_check.tmp" "$SYS_DIR/brick_boot_check"
    chmod +x "$SYS_DIR/bricktodap" "$SYS_DIR/brick_boot_check" 2>/dev/null || true

    if [ -d "$SRC_BASE/themes" ]; then
        # keep the skin / palette the user picked
        CONF="$SYS_DIR/themes/active_theme.conf"
        if [ -f "$CONF" ]; then cp -f "$CONF" "$CONF.keep"; fi
        cp -rf "$SRC_BASE/themes/"* "$SYS_DIR/themes/"
        if [ -f "$CONF.keep" ]; then mv -f "$CONF.keep" "$CONF"; fi
    fi
    if [ -d "$SRC_BASE/scripts" ]; then
        cp -f "$SRC_BASE/scripts/"*.sh "$SYS_DIR/scripts/"
        chmod +x "$SYS_DIR/scripts/"*.sh 2>/dev/null || true
    fi
    if [ -d "$SRC_BASE/daemons" ]; then
        mkdir -p "$SYS_DIR/daemons"
        cp -rf "$SRC_BASE/daemons/"* "$SYS_DIR/daemons/"
        chmod +x "$SYS_DIR/daemons/"*/bin/* "$SYS_DIR/daemons/"*/scripts/*.sh 2>/dev/null || true
    fi
fi

if [ -d "$SRC_BASE/fonts" ]; then
    for ff in "$SRC_BASE/fonts/"*; do
        [ -f "$ff" ] || continue
        bn="$(basename "$ff")"
        [ -f "$FONT_DIR/$bn" ] || cp -f "$ff" "$FONT_DIR/$bn"
    done
fi

if [ -f "$SRC_BASE/certs/cacert.pem" ] && [ ! -f "$CERT_DIR/cacert.pem" ]; then
    cp -f "$SRC_BASE/certs/cacert.pem" "$CERT_DIR/cacert.pem"
fi

# Disable conflicting Stock / legacy standalone startup daemons safely
if [ -d "$STARTS_DIR" ]; then
    if [ -f "$STARTS_DIR/tailscale_boot.sh" ] && [ -d "$SYS_DIR/daemons/tailscale" ]; then
        touch "$SYS_DIR/daemons/tailscale/autostart" 2>/dev/null || true
    fi
    for s in ledmode_boot.sh cpumax_boot.sh btaudio_boot.sh usbaudio_boot.sh tailscale_boot.sh; do
        if [ -f "$STARTS_DIR/$s" ]; then
            mv -f "$STARTS_DIR/$s" "$STARTS_DIR/${s}.disabled"
        fi
    done
fi

# Preserve user EQ / BT / Tailscale settings into unified daemon dirs once if not already present
[ -f /mnt/SDCARD/Apps/UsbAudio/settings.json ] && [ ! -f "$SYS_DIR/daemons/usbaudio/settings.json" ] && \
    cp -f /mnt/SDCARD/Apps/UsbAudio/settings.json "$SYS_DIR/daemons/usbaudio/settings.json" 2>/dev/null || true
[ -f /mnt/SDCARD/Apps/UsbAudio/eq_presets.json ] && [ ! -f "$SYS_DIR/daemons/usbaudio/eq_presets.json" ] && \
    cp -f /mnt/SDCARD/Apps/UsbAudio/eq_presets.json "$SYS_DIR/daemons/usbaudio/eq_presets.json" 2>/dev/null || true
[ -f /mnt/SDCARD/Apps/BtAudio/settings.json ] && [ ! -f "$SYS_DIR/daemons/btaudio/settings.json" ] && \
    cp -f /mnt/SDCARD/Apps/BtAudio/settings.json "$SYS_DIR/daemons/btaudio/settings.json" 2>/dev/null || true
[ -f /mnt/SDCARD/Apps/Tailscale/config.ini ] && [ ! -f "$SYS_DIR/daemons/tailscale/config.ini" ] && \
    cp -f /mnt/SDCARD/Apps/Tailscale/config.ini "$SYS_DIR/daemons/tailscale/config.ini" 2>/dev/null || true

# Install MainUI wrapper with L2+R2 boot escape & crash-loop guard
step 5 "install boot script"
cat > /usr/trimui/bin/MainUI.tmp <<'EOF'
#!/bin/sh
STOCK="/usr/trimui/bin/MainUI.stock"
SYS_DIR="/mnt/SDCARD/System/bricktodap"
BIN="$SYS_DIR/bricktodap"
CHK="$SYS_DIR/brick_boot_check"

if [ -f /tmp/bricktodap_shutting_down ]; then
    sleep 30
    exit 0
fi

if [ -f /tmp/bricktodap_stock_mode ]; then
    killall brick_osd brick_idle 2>/dev/null; killall -CONT trimui_osdd 2>/dev/null || true
    [ -x "$STOCK" ] && exec "$STOCK" "$@"
fi

if [ -x "$CHK" ]; then
    i=0
    while [ ! -e /dev/input/js0 ] && [ "$i" -lt 30 ]; do
        sleep 0.1 2>/dev/null || sleep 1
        i=$((i + 1))
    done
    "$CHK"
    CHK_RC=$?
    echo "boot_check rc=$CHK_RC js0=$(ls -1 /dev/input/js0 2>/dev/null || echo none)" > /tmp/bricktodap_boot.log
    if [ "$CHK_RC" -eq 0 ]; then
        touch /tmp/bricktodap_stock_mode
        killall -CONT led_daemon.sh trimui_scened 2>/dev/null || true
        [ -x "$STOCK" ] && exec "$STOCK" "$@"
    fi
fi

CNT_FILE="/tmp/bricktodap_crash_cnt"
CNT=$(cat "$CNT_FILE" 2>/dev/null || echo 0)
case "$CNT" in ''|*[!0-9]*) CNT=0 ;; esac
if [ ! -x "$BIN" ] || [ "$CNT" -ge 2 ]; then
    [ -x "$STOCK" ] && exec "$STOCK" "$@"
    exit 1
fi

(
    trap '' HUP
    WIFION="$(/usr/trimui/bin/systemval wifi 2>/dev/null || echo 1)"
    if [ "$WIFION" = "1" ] || [ -z "$WIFION" ]; then
        rfkill unblock wifi 2>/dev/null || true
        ifconfig wlan0 up 2>/dev/null || true
        mkdir -p /etc/wifi/sockets
        if ! pidof wpa_supplicant >/dev/null 2>&1; then
            rm -f /etc/wifi/sockets/wlan0
            wpa_supplicant -B -D nl80211 -iwlan0 -c /etc/wifi/wpa_supplicant.conf -I /etc/wifi/wpa_supplicant_overlay.conf -O /etc/wifi/sockets >/dev/null 2>&1 || true
        fi
        if ! pidof udhcpc >/dev/null 2>&1; then
            /sbin/udhcpc -i wlan0 -S -b >/dev/null 2>&1 || true
        fi
    fi
) >/dev/null 2>&1 < /dev/null &

if ! pidof dropbear >/dev/null 2>&1 && [ -f /mnt/SDCARD/System/starts/sshd_boot.sh ]; then
    ( trap '' HUP; sh /mnt/SDCARD/System/starts/sshd_boot.sh >> /tmp/bricktodap_boot.log 2>&1 < /dev/null & )
fi

export SDL_NOMOUSE=1
export LD_LIBRARY_PATH="/usr/trimui/lib:${LD_LIBRARY_PATH:-}"
export BRICK_THEME_DIR="$SYS_DIR/themes"
export BRICK_FONT_DIR="/mnt/SDCARD/System/fonts"
export BRICK_CONFIG_DIR="$SYS_DIR"
[ -f /mnt/SDCARD/System/certs/cacert.pem ] && export SSL_CERT_FILE="/mnt/SDCARD/System/certs/cacert.pem"

if [ -x "$SYS_DIR/scripts/boot_brickcore.sh" ]; then
    "$SYS_DIR/scripts/boot_brickcore.sh" >/dev/null 2>&1 &
fi

# BrickTools may re-create ledmode_boot.sh / cpumax_boot.sh at any time. Their loops run as
# "sh xxx.sh", which BusyBox killall cannot match by name, so scan cmdlines in a single grep pass:
# led_daemon.sh would fight our LED frames and cpumax_boot.sh would pin the CPU at max clock.
STOPPED=/tmp/bricktodap_stopped_pids
: > "$STOPPED"
for f in $(grep -lE 'led_daemon\.sh|cpumax_boot\.sh' /proc/[0-9]*/cmdline 2>/dev/null); do
    pid="${f#/proc/}"
    pid="${pid%/cmdline}"
    [ "$pid" = "$$" ] && continue
    kill -STOP "$pid" 2>/dev/null && echo "$pid" >> "$STOPPED"
done
killall -STOP trimui_scened 2>/dev/null || true
"$BIN" >> /tmp/bricktodap.log 2>&1
RC=$?
if [ -f /tmp/bricktodap_shutting_down ]; then
    sleep 30
    exit 0
fi
while read -r pid; do
    [ -n "$pid" ] && kill -CONT "$pid" 2>/dev/null
done < "$STOPPED"
rm -f "$STOPPED"
killall -CONT trimui_scened 2>/dev/null || true

if [ -f /tmp/bricktodap_stock_mode ]; then
    rm -f "$CNT_FILE"
    killall brick_osd brick_idle 2>/dev/null; killall -CONT trimui_osdd 2>/dev/null || true
    [ -x "$STOCK" ] && exec "$STOCK" "$@"
fi

if [ "$RC" -eq 0 ] || [ "$RC" -eq 137 ] || [ "$RC" -eq 143 ]; then
    echo 0 > "$CNT_FILE"
else
    echo $((CNT + 1)) > "$CNT_FILE"
fi
exit $RC
EOF
chmod 0755 /usr/trimui/bin/MainUI.tmp

step 6 "verify"
if ! sh -n /usr/trimui/bin/MainUI.tmp || [ ! -s /usr/trimui/bin/MainUI.stock ]; then
    rm -f /usr/trimui/bin/MainUI.tmp
    echo "ERROR: verification failed, MainUI left unchanged"
    exit 1
fi
mv -f /usr/trimui/bin/MainUI.tmp /usr/trimui/bin/MainUI
sync
echo "BrickToDAP MainUI boot wrapper installed safely (L2+R2 hold on boot escapes to MainUI.stock)."

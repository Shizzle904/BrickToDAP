#!/bin/sh
# USB Audio Volume Sync & Global EQ daemon controller for TrimUI Brick

APPDIR="$(cd "$(dirname "$0")/.." && pwd)"
PIDF="/tmp/usbaudio_daemon.pid"
LOGF="/tmp/usbaudio_daemon.log"
STATEF="/tmp/usbaudio_state.json"
PLUGIN_SRC="$APPDIR/lib/libasound_module_pcm_usbeq.so"
PLUGIN_DST="/usr/lib/alsa-lib/libasound_module_pcm_usbeq.so"
ASOUND="/etc/asound.conf"
ASOUND_ORIG="/etc/asound.conf.orig"

find_pid() {
    if [ -r "$PIDF" ]; then
        p=$(cat "$PIDF" 2>/dev/null)
        if [ -n "$p" ] && kill -0 "$p" 2>/dev/null && [ -r "/proc/$p/cmdline" ]; then
            argv0=$(tr '\0' '\n' < "/proc/$p/cmdline" 2>/dev/null | head -n 1)
            case "$argv0" in
                *usbaudio_daemon) printf '%s' "$p"; return 0 ;;
            esac
        fi
    fi
    if command -v pidof >/dev/null 2>&1; then
        for p in $(pidof usbaudio_daemon 2>/dev/null); do
            if [ -r "/proc/$p/cmdline" ]; then
                argv0=$(tr '\0' '\n' < "/proc/$p/cmdline" 2>/dev/null | head -n 1)
                case "$argv0" in
                    *usbaudio_daemon)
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
            *usbaudio_daemon)
                echo "$pid" > "$PIDF"
                printf '%s' "$pid"
                return 0
                ;;
        esac
    done
    return 1
}

install_eq() {
    if [ ! -f "$PLUGIN_SRC" ]; then
        echo "Missing plugin: $PLUGIN_SRC" >&2
        return 1
    fi
    # Idempotent fast path: skip rewriting sync-mounted /overlay when plugin & asound.conf match.
    if [ -f "$PLUGIN_DST" ] && cmp -s "$PLUGIN_SRC" "$PLUGIN_DST" 2>/dev/null && \
       grep -q "BEGIN USBAUDIO_EQ" "$ASOUND" 2>/dev/null; then
        return 0
    fi
    mkdir -p /usr/lib/alsa-lib
    cp -f "$PLUGIN_SRC" "${PLUGIN_DST}.tmp"
    chmod 755 "${PLUGIN_DST}.tmp"
    mv -f "${PLUGIN_DST}.tmp" "$PLUGIN_DST"

    if [ ! -f "$ASOUND_ORIG" ] && [ -f "$ASOUND" ]; then
        if grep -q "BEGIN USBAUDIO_EQ" "$ASOUND" 2>/dev/null; then
            awk '/# BEGIN USBAUDIO_EQ/{skip=1} !skip{print} /# END USBAUDIO_EQ/{skip=0}' "$ASOUND" > "$ASOUND_ORIG"
        else
            cp -f "$ASOUND" "$ASOUND_ORIG"
        fi
    fi

    if [ -f "$ASOUND_ORIG" ]; then
        sed -e 's/pcm "hw:audiocodec,0"/pcm { type hw card audiocodec device 0 }/g' \
            -e 's/pcm "hw:sndac10710036"/pcm { type hw card sndac10710036 }/g' \
            "$ASOUND_ORIG" > "${ASOUND}.tmp"
    else
        : > "${ASOUND}.tmp"
    fi

    cat >> "${ASOUND}.tmp" <<'EOF'

# BEGIN USBAUDIO_EQ
pcm.!hw {
    @args [ CARD DEV SUBDEV ]
    @args.CARD {
        type string
        default {
            @func getenv
            vars [ ALSA_PCM_CARD ALSA_CARD ]
            default { @func refer name defaults.pcm.card }
        }
    }
    @args.DEV {
        type integer
        default {
            @func igetenv
            vars [ ALSA_PCM_DEVICE ]
            default { @func refer name defaults.pcm.device }
        }
    }
    @args.SUBDEV {
        type integer
        default { @func refer name defaults.pcm.subdevice }
    }
    type usbeq
    card $CARD
    slave.pcm {
        type hw
        card $CARD
        device $DEV
        subdevice $SUBDEV
    }
}
pcm.!plughw {
    @args [ CARD DEV SUBDEV ]
    @args.CARD {
        type string
        default {
            @func getenv
            vars [ ALSA_PCM_CARD ALSA_CARD ]
            default { @func refer name defaults.pcm.card }
        }
    }
    @args.DEV {
        type integer
        default {
            @func igetenv
            vars [ ALSA_PCM_DEVICE ]
            default { @func refer name defaults.pcm.device }
        }
    }
    @args.SUBDEV {
        type integer
        default { @func refer name defaults.pcm.subdevice }
    }
    type plug
    slave.pcm {
        type usbeq
        card $CARD
        slave.pcm {
            type hw
            card $CARD
            device $DEV
            subdevice $SUBDEV
        }
    }
}
pcm.!Playback {
    type plug
    slave.pcm {
        type usbeq
        card audiocodec
        slave.pcm {
            type softvol
            slave.pcm PlaybackDmix
            control {
                name "Soft Volume Master"
                card audiocodec
            }
            min_dB -51.0
            max_dB 0.0
            resolution 256
        }
    }
}
pcm.!bluealsa {
    @args [ DEV PROFILE CODEC VOL SOFTVOL DELAY SRV ]
    @args.DEV { type string default "00:00:00:00:00:00" }
    @args.PROFILE { type string default "a2dp" }
    @args.CODEC { type string default "unchanged" }
    @args.VOL { type string default "unchanged" }
    @args.SOFTVOL { type string default "unchanged" }
    @args.DELAY { type integer default 0 }
    @args.SRV { type string default "org.bluealsa" }
    type plug
    slave.pcm {
        type usbeq
        card "bluetooth"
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
}
pcm.!bluealsa_direct {
    @args [ DEV PROFILE CODEC VOL SOFTVOL DELAY SRV ]
    @args.DEV { type string default "00:00:00:00:00:00" }
    @args.PROFILE { type string default "a2dp" }
    @args.CODEC { type string default "unchanged" }
    @args.VOL { type string default "unchanged" }
    @args.SOFTVOL { type string default "unchanged" }
    @args.DELAY { type integer default 0 }
    @args.SRV { type string default "org.bluealsa" }
    type plug
    slave.pcm {
        type usbeq
        card "bluetooth"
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
}
# END USBAUDIO_EQ
EOF
    mv -f "${ASOUND}.tmp" "$ASOUND"
    chmod 644 "$ASOUND"
    return 0
}

uninstall_eq() {
    if [ -f "$ASOUND_ORIG" ]; then
        cp -f "$ASOUND_ORIG" "${ASOUND}.tmp"
        mv -f "${ASOUND}.tmp" "$ASOUND"
        chmod 644 "$ASOUND"
    elif [ -f "$ASOUND" ]; then
        awk '/# BEGIN USBAUDIO_EQ/{skip=1} !skip{print} /# END USBAUDIO_EQ/{skip=0}' "$ASOUND" > "${ASOUND}.tmp"
        mv -f "${ASOUND}.tmp" "$ASOUND"
        chmod 644 "$ASOUND"
    fi
    rm -f "$PLUGIN_DST"
    return 0
}

silence_serial_printk() {
    # Stock TrimUI Brick kernel boots with console=ttyS0,115200 loglevel=8.
    # Wi-Fi (xradio) <3> AP_WRN bursts busy-wait UART with IRQs disabled for 30-46 ms,
    # starving USB EHCI/OHCI isochronous URBs and causing brief USB DAC audio stutters.
    # Level 1 silences unused ttyS0 console output while keeping dmesg intact.
    if [ -w /proc/sys/kernel/printk ]; then
        echo "1 4 1 7" > /proc/sys/kernel/printk 2>/dev/null || true
    fi
}

do_start() {
    silence_serial_printk
    p=$(find_pid)
    if [ -n "$p" ]; then
        return 0
    fi
    chmod +x "$APPDIR/bin/usbaudio_daemon" 2>/dev/null || true
    if command -v setsid >/dev/null 2>&1; then
        ( setsid "$APPDIR/bin/usbaudio_daemon" --appdir "$APPDIR" >> "$LOGF" 2>&1 < /dev/null & )
    else
        ( trap '' HUP; "$APPDIR/bin/usbaudio_daemon" --appdir "$APPDIR" >> "$LOGF" 2>&1 < /dev/null & )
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
    install_eq_boot=1
    if [ -f "$APPDIR/settings.json" ] && grep -q '"eq_install_on_boot"[[:space:]]*:[[:space:]]*false' "$APPDIR/settings.json" 2>/dev/null; then
        install_eq_boot=0
    fi
    if [ "$install_eq_boot" = "1" ]; then
        install_eq || true
    fi
    do_start
}

case "$1" in
    start)        do_start ;;
    stop)         do_stop ;;
    restart)      do_stop; do_start ;;
    reload)       touch /tmp/usbaudio_reload ;;
    install_eq)   install_eq ;;
    uninstall_eq) uninstall_eq ;;
    boot)         do_boot ;;
    status)       cat "$STATEF" 2>/dev/null || echo '{"connected":false}' ;;
    *)
        echo "Usage: $0 {start|stop|restart|reload|install_eq|uninstall_eq|boot|status}"
        exit 1
        ;;
esac

#!/bin/sh
# Runs on the handheld. Puts it into a safe test state and, above all, puts it back:
# the watchdog started by `enter` owns the restore, so a lost connection changes nothing.
#
#   guard.sh enter <minutes> <mute 0|1> <cover 0|1> <grab 0|1>
#   guard.sh exit | status
#   guard.sh player-start <os_out> <os_filter> | player-stop
#   guard.sh soak <name:os_out:os_filter:minutes> ...
#
# Upload and drive it with tools/devtest/testkit.py. KIT_ROOT / KIT_SHIMS are for the host tests.
[ -n "$KIT_SHIMS" ] && . "$KIT_SHIMS"
R=$KIT_ROOT
SD=$R/mnt/SDCARD
SYS=$SD/System/bricktodap
BAK=$SD/System/bricktodap_bak
APP=$SD/Apps/SonataBrick
T=$R/tmp/brickkit
S=$T/session
POINTER=$BAK/kit-active
STAY=$R/tmp/stay_awake
BANNER=$R/tmp/testbanner
PLAYERS="vibe kikoeru jellyfin brick_dac brick_bt"
MIN_BATTERY=20
ME=$0

die() { echo "ABORT: $*"; exit 1; }
say() { echo "$(date +%s) $*" >> "$(cat "$S/bak")/events.log"; }
get() { cat "$S/$1" 2>/dev/null; }
alive() { [ -n "$1" ] && kill -0 "$1" 2>/dev/null; }
active() { alive "$(get watch.pid)"; }
playing() { cat "$R"/proc/asound/card*/pcm*p/sub*/status 2>/dev/null | grep -q RUNNING; }
card_ids() { sed -n 's/^ *[0-9][0-9]* \[\([^] ]*\) *\]: .*/\1/p' "$R/proc/asound/cards" 2>/dev/null; }
usb_card() { sed -n 's/^ *[0-9][0-9]* \[\([^] ]*\) *\]: USB-Audio.*/\1/p' "$R/proc/asound/cards" 2>/dev/null | head -n 1; }
# Card numbers swap between boots, so cards are always addressed by their id
control_of() { if [ "$1" = audiocodec ]; then echo "digital volume"; else echo "PCM Playback Volume"; fi; }
volume() { amixer -c "$1" cget name="$(control_of "$1")" 2>/dev/null | sed -n 's/.*: values=//p'; }
set_volume() { amixer -c "$1" cset name="$(control_of "$1")" "$2" >/dev/null 2>&1; }
battery() { cat "$R/sys/class/power_supply/axp2202-battery/capacity" 2>/dev/null; }
cpu_temp() { cat "$R/sys/class/thermal/thermal_zone0/temp" 2>/dev/null; }
backlight() { sed -n 's/.*backlight( *\([0-9]*\)).*/\1/p' "$R/sys/class/disp/disp/attr/sys" 2>/dev/null | head -n 1; }
paused() { grep -q '^State:[[:space:]]*T' "$R/proc/$1/status" 2>/dev/null; }

setting_files() {
    for f in "$SYS"/*.conf "$SYS"/*.cfg "$SYS"/*.ini "$SYS"/themes/active_theme.conf \
             "$SD"/Apps/*/*.ini "$SD"/Apps/*/*.cfg "$SD"/Apps/SonataBrick/*.txt; do
        [ -f "$f" ] && echo "${f#"$R"}"
    done
}

mute_all() {
    saved=$(get bak)/volumes
    for c in $(card_ids); do
        v=$(volume "$c")
        [ -n "$v" ] || continue
        # A DAC plugged in after `enter` is remembered before it is silenced
        grep -q "^$c " "$saved" 2>/dev/null || echo "$c $v" >> "$saved"
        case $v in *,*) set_volume "$c" 0,0 ;; *) set_volume "$c" 0 ;; esac
    done
}

precheck() {
    active && die "a test session is already active (guard.sh exit first)"
    pidof testbanner >/dev/null 2>&1 && die "a test cover is on screen: another test is running"
    playing && die "something is playing"
    for p in $PLAYERS; do pidof $p >/dev/null 2>&1 && die "$p is running, go back to the desktop first"; done
    desk=$(pidof bricktodap) || die "the desktop is not running"
    paused "${desk%% *}" && die "the desktop is paused: an earlier test did not finish"
    cap=$(battery)
    [ -z "$cap" ] || [ "$cap" -ge $MIN_BATTERY ] || die "battery $cap% is below $MIN_BATTERY%"
}

enter() {
    minutes=$1
    precheck
    rm -rf "$S"
    mkdir -p "$S" || die "cannot create $S"
    bak=$BAK/$(date +%Y%m%d-%H%M%S)-session
    mkdir -p "$bak/files" || die "cannot create $bak"
    echo "$bak" > "$S/bak"
    echo "$2" > "$S/mute"
    for c in $(card_ids); do v=$(volume "$c"); [ -n "$v" ] && echo "$c $v"; done > "$bak/volumes"
    setting_files | while read -r f; do
        mkdir -p "$bak/files$(dirname "$f")" && cp "$R$f" "$bak/files$f" && cmp -s "$R$f" "$bak/files$f" ||
            { echo "$f" >> "$S/backup-failed"; continue; }
        echo "$f" >> "$bak/MANIFEST"
    done
    [ -s "$S/backup-failed" ] && die "backup failed: $(cat "$S/backup-failed")"
    [ -f "$STAY" ] && : > "$S/had-stay"
    echo "$bak" > "$POINTER"
    sync
    (trap '' HUP; exec sh "$ME" watch "$minutes" "$3" "$4") > "$S/watch.log" 2>&1 < /dev/null &
    i=0
    while [ ! -f "$S/ready" ]; do
        i=$((i + 1))
        [ $i -le 20 ] || die "watchdog did not start: $(cat "$S/watch.log")"
        sleep 0.5
    done
    [ -f "$S/cover-failed" ] && echo "WARNING: no cover on screen; keys pressed by hand are not blocked"
    echo "entered: backup $bak, restores by itself after $minutes min"
}

stop_player() {
    p=$(get player.pid)
    if alive "$p"; then
        kill "$p" 2>/dev/null
        i=0
        while alive "$p" && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
        alive "$p" && kill -9 "$p" 2>/dev/null
    fi
    rm -f "$S/player.pid" "$R/tmp/vibe.ui"
}

resume_desktop() {
    d=$(get desktop.paused)
    [ -n "$d" ] || return 0
    kill -CONT "$d" 2>/dev/null
    rm -f "$S/desktop.paused"
    : > "$S/desktop-was-paused"
}

# Volumes and settings from a backup directory
restore_saved() {
    bak=$1
    while read -r c v; do set_volume "$c" "$v"; echo "volume $c=$(volume "$c") (was $v)"; done < "$bak/volumes"
    power=
    [ -f "$bak/MANIFEST" ] && while read -r f; do
        cmp -s "$R$f" "$bak/files$f" && continue
        # keep what the test left, so nothing is lost if the change was wanted
        [ -f "$R$f" ] && { mkdir -p "$bak/after$(dirname "$f")"; cp "$R$f" "$bak/after$f"; }
        if cp "$bak/files$f" "$R$f" && cmp -s "$R$f" "$bak/files$f"; then echo "restored $f"; else echo "FAILED to restore $f"; fi
        echo "$f" >> "$bak/restored"
    done < "$bak/MANIFEST"
    grep -q '/power\.conf$' "$bak/restored" 2>/dev/null &&
        sh "$SYS/daemons/powertuner/scripts/daemon.sh" restart >/dev/null 2>&1
    sync
}

restore() {
    mkdir "$S/restoring" 2>/dev/null || return 0
    stop_player
    # resume before the cover lets go of the keys, so none can queue up in a paused desktop
    resume_desktop
    cover=$(get cover.pid)
    alive "$cover" && { kill "$cover" 2>/dev/null; sleep 1; "$BANNER/testbanner" clear 2>/dev/null; }
    restore_saved "$(get bak)" > "$S/result" 2>&1
    rm -f "$R/tmp/stay_awake.d/$(get watch.pid)"
    [ -f "$S/had-stay" ] || rm -f "$STAY"
    cp "$S/result" "$(get bak)/result" 2>/dev/null
    rm -f "$POINTER"
    say "restored"
    : > "$S/done"
    sync
}

watch() {
    deadline=$(($(date +%s) + $1 * 60))
    echo $$ > "$S/watch.pid"
    trap 'restore; exit 0' EXIT
    # A signal is usually the system going down: the card may be about to be unmounted, so write
    # nothing to it. The pointer on the card stays, and `exit` restores from it afterwards.
    trap 'trap - EXIT; exit 0' INT TERM
    mkdir -p "$R/tmp/stay_awake.d"
    : > "$R/tmp/stay_awake.d/$$"
    : > "$STAY"
    if [ "$2" = 1 ]; then
        # --hold: on SELECT + START the cover keeps the keys until the desktop has been resumed
        grab=
        [ "$3" = 1 ] || grab=--no-grab
        if [ -x "$BANNER/testbanner" ] && [ -f "$BANNER/banner.bgra" ]; then
            "$BANNER/testbanner" run --image "$BANNER/banner.bgra" --parent $$ --max $(($1 * 60 + 60)) \
                --stop "$S/stop" --hold 60 $grab &
            echo $! > "$S/cover.pid"
            sleep 1
        fi
        alive "$(get cover.pid)" || : > "$S/cover-failed"
    fi
    say "entered, pid $$"
    : > "$S/ready"
    fast=0
    while [ "$(date +%s)" -lt $deadline ] && [ ! -f "$S/stop" ]; do
        [ -f "$STAY" ] || : > "$STAY"
        # The system puts a DAC back to 100% when playback starts: mute fast for a while after that
        [ -f "$S/player-started" ] && { rm -f "$S/player-started"; fast=40; }
        [ "$(get mute)" = 1 ] && mute_all
        if [ $fast -gt 0 ]; then fast=$((fast - 1)); sleep 0.3; else sleep 1; fi
    done
    [ -f "$S/stop" ] && say "stop asked for" || say "time is up"
}

leave() {
    if active; then
        : > "$S/stop"
        i=0
        while [ ! -f "$S/done" ] && [ $i -lt 60 ]; do sleep 1; i=$((i + 1)); done
        [ -f "$S/done" ] || die "the watchdog did not finish restoring, see $S/watch.log"
    elif [ -f "$S/bak" ] && [ ! -f "$S/done" ]; then
        rm -rf "$S/restoring"
        restore
    elif [ -f "$POINTER" ]; then
        # /tmp was lost (reboot or power loss): the card still knows what was there
        restore_saved "$(cat "$POINTER")"
        rm -f "$POINTER"
        echo "restored from the card"
        return 0
    elif [ ! -f "$S/done" ]; then
        echo "no test session"
        return 0
    fi
    cat "$S/result"
    [ -f "$S/desktop-was-paused" ] && echo "desktop-was-paused"
    grep -q FAILED "$S/result" && exit 1
    return 0
}

ending() { [ -f "$S/stop" ] || [ -d "$S/restoring" ]; }

player_start() {
    active || die "no test session (guard.sh enter first)"
    ending && die "the session is ending"
    [ "$1" -lt 2 ] || [ -n "$(usb_card)" ] || die "no USB DAC"
    [ -f "$T/music/tone.wav" ] || die "no test tone at $T/music/tone.wav"
    stop_player
    rm -rf "$T/app" "$T/cfg"
    mkdir -p "$T/app" "$T/cfg"
    { cat "$APP/buttons.ini" 2>/dev/null; echo; echo audio_log=1; } > "$T/app/buttons.ini"
    own='usb_link_enabled|os_out_mode|os_filter|os_mult|style|xfeed|tube|ir|keep_awake|led|lrc_view|cpu_mode|eco_mode'
    grep -v -E "^($own)=" "$APP/settings.cfg" > "$T/app/settings.cfg" 2>/dev/null
    usb=0
    [ "$1" -lt 2 ] || usb=1
    printf 'usb_link_enabled=%s\nos_out_mode=%s\nos_filter=%s\nos_mult=2\nstyle=0\nxfeed=0\ntube=0\nir=0\nkeep_awake=1\nled=0\nlrc_view=0\ncpu_mode=0\neco_mode=0\n' \
        $usb "$1" "$2" >> "$T/app/settings.cfg"
    printf 'kind=1\nshuffle=0\nrepeat=1\npos=0.0\npath=%s\nplaylist=\nfolder=\n' "$T/music/tone.wav" > "$T/app/resume.cfg"
    if [ ! -f "$S/desktop.paused" ]; then
        d=$(pidof bricktodap) || die "the desktop is not running"
        echo "${d%% *}" > "$S/desktop.paused"
        kill -STOP "${d%% *}"
    fi
    [ "$(get mute)" = 1 ] && mute_all
    : > "$S/player-started"
    : > "$R/tmp/vibe.ui"
    (cd "$T/app" && LD_LIBRARY_PATH=/usr/trimui/lib:$APP/lib SDL_NOMOUSE=1 BRICK_FONT_DIR=$SD/System/fonts \
        BRICK_THEME_DIR=$SYS/themes BRICK_CONFIG_DIR=$T/cfg MUSIC_DIR=$T/music \
        exec "$APP/vibe" > app.log 2>&1 < /dev/null) &
    echo $! > "$S/player.pid"
    sleep "${KIT_START_WAIT:-8}"
    alive "$(get player.pid)" || die "the test player exited: $(tail -n 5 "$T/app/app.log")"
    ctl resume
    sleep 4
    grep -q "track plan: .* mode=$1" "$T/app/app.log" || die "not playing as os_out=$1: $(grep 'track plan' "$T/app/app.log" | tail -n 1)"
    grep 'track plan' "$T/app/app.log" | tail -n 1
}

# One command to the test player through its control pipe; no key goes through the input devices
ctl() { pidof vibe >/dev/null && [ -p "$R/tmp/vibe.ctl" ] && echo "$1" > "$R/tmp/vibe.ctl"; }

underruns() { grep -o 'underruns=[0-9]*' "$T/app/audio.log" 2>/dev/null | awk -F= '{s += $2} END {print s + 0}'; }

soak() {
    active || die "no test session"
    bak=$(get bak)
    echo $$ > "$S/soak.pid"
    trap ': > "$S/stop"' EXIT
    trap 'exit 1' INT TERM
    csv=$bak/monitor.csv
    echo "epoch,phase,elapsed_s,underruns,khz,cpus,cpu_mC,bat_pct,backlight" > "$csv"
    first_cap=$(battery)
    for spec in "$@"; do
        IFS=: read -r name os_out filter minutes <<EOF
$spec
EOF
        ending && { say "stop: session ending"; exit 0; }
        say "$name: start os_out=$os_out filter=$filter minutes=$minutes"
        plan=$(player_start "$os_out" "$filter") || { say "$name: SKIPPED $plan"; continue; }
        say "$name: $plan"
        ctl screenoff
        start=$(date +%s)
        end=$((start + minutes * 60))
        base=$(underruns)
        while :; do
            ending && { say "stop: asked to or time is up"; exit 0; }
            now=$(date +%s)
            u=$(underruns)
            cap=$(battery)
            t=$(cpu_temp)
            bl=$(backlight)
            echo "$now,$name,$((now - start)),$u,$(cat "$R/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq" 2>/dev/null),$(tr ',' ' ' < "$R/sys/devices/system/cpu/online" 2>/dev/null),$t,$cap,$bl" >> "$csv"
            alive "$(get player.pid)" || { say "$name: PLAYER EXITED"; break; }
            [ -z "$cap" ] || [ "$cap" -ge $MIN_BATTERY ] || { say "stop: battery $cap%"; exit 0; }
            [ -z "$cap" ] || [ $((first_cap - cap)) -lt 15 ] || { say "stop: battery fell from $first_cap% to $cap%"; exit 0; }
            [ -z "$t" ] || [ "$t" -lt 75000 ] || { say "stop: cpu temperature $t"; exit 0; }
            sync
            [ "$now" -ge $end ] && break
            sleep "${KIT_SAMPLE:-30}"
        done
        cp "$T/app/audio.log" "$bak/$name.audio.log" 2>/dev/null
        say "$name: ran $(($(date +%s) - start)) s, underruns $(underruns) (at start $base)"
        ctl screenon
        sleep 2
        stop_player
    done
    say "all phases finished"
}

status() {
    if active; then
        echo "session: active, backup $(get bak)"
        [ -f "$S/player.pid" ] && echo "player: pid $(get player.pid)"
        alive "$(get soak.pid)" && echo "soak: running"
    elif [ -f "$POINTER" ]; then
        echo "session: NOT restored ($(cat "$POINTER")); run guard.sh exit"
    else
        echo "session: none"
    fi
}

cmd=$1
[ $# -gt 0 ] && shift
case $cmd in
    enter) enter "$@" ;;
    watch) watch "$@" ;;
    exit) leave ;;
    status) status ;;
    player-start) player_start "$@" ;;
    player-stop) stop_player; resume_desktop; echo stopped ;;
    soak) soak "$@" ;;
    *) die "usage: guard.sh enter|exit|status|player-start|player-stop|soak" ;;
esac

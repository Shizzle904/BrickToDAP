#!/bin/sh
# BrickBootBoost backend: reversible stock OS boot-time optimizations for TrimUI Brick (TG3040).
# Uses BOOTBOOST_ROOT (default "/") so host unit tests can run safely inside a temp sandbox.
set -u

ROOT="${BOOTBOOST_ROOT:-/}"
# Strip trailing slash unless ROOT is literally "/"
case "$ROOT" in
    /) R="" ;;
    */) R="${ROOT%/}" ;;
    *) R="$ROOT" ;;
esac

ORIG_DIR="${R}/usr/trimui/bootboost_orig"
RC_DIR="${R}/etc/rc.d"
INIT_DIR="${R}/etc/init.d"
WPA_INIT="${INIT_DIR}/wpa_supplicant"
RUNTRIMUI="${R}/usr/trimui/bin/runtrimui.sh"

WPA_MARK="# BOOTBOOST_WPA_FIX=1"
RUN_MARK="# BOOTBOOST_STOCK_DAEMONS=1"

rc_link_for() {
    case "$1" in
        fontconfig) echo "S50fontconfig" ;;
        avahi)      echo "S61avahi-daemon" ;;
        dnsmasq)    echo "S60dnsmasq" ;;
        stock_mtp)  echo "S98mtp" ;;
        adbd)       echo "S80adbd" ;;
        *)          return 1 ;;
    esac
}

init_target_for() {
    case "$1" in
        fontconfig) echo "../init.d/fontconfig" ;;
        avahi)      echo "../init.d/avahi-daemon" ;;
        dnsmasq)    echo "../init.d/dnsmasq" ;;
        stock_mtp)  echo "../init.d/mtp" ;;
        adbd)       echo "../init.d/adbd" ;;
        *)          return 1 ;;
    esac
}

file_sha256() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        return 1
    fi
}

backup_once() {
    src="$1"
    name="$2"
    [ -f "$src" ] || return 1
    mkdir -p "$ORIG_DIR" || return 1
    if [ ! -f "$ORIG_DIR/$name" ]; then
        cp -p "$src" "$ORIG_DIR/$name.tmp" || return 1
        mv -f "$ORIG_DIR/$name.tmp" "$ORIG_DIR/$name" || return 1
        if h=$(file_sha256 "$ORIG_DIR/$name"); then
            printf '%s  %s\n' "$h" "$name" > "$ORIG_DIR/${name}.sha256"
        fi
    fi
    return 0
}

verify_backup() {
    name="$1"
    [ -f "$ORIG_DIR/$name" ] || return 1
    if [ -f "$ORIG_DIR/${name}.sha256" ] && command -v sha256sum >/dev/null 2>&1; then
        want=$(awk '{print $1}' "$ORIG_DIR/${name}.sha256")
        got=$(file_sha256 "$ORIG_DIR/$name")
        [ -n "$want" ] && [ "$want" = "$got" ] || return 1
    fi
    return 0
}

check_backup_ok() {
    ok=1
    if [ -f "$ORIG_DIR/wpa_supplicant" ]; then
        verify_backup "wpa_supplicant" || ok=0
    fi
    if [ -f "$ORIG_DIR/runtrimui.sh" ]; then
        verify_backup "runtrimui.sh" || ok=0
    fi
    echo "$ok"
}

is_item_active() {
    key="$1"
    case "$key" in
        fontconfig|avahi|dnsmasq|stock_mtp|adbd)
            lk=$(rc_link_for "$key") || return 1
            if [ ! -e "$RC_DIR/$lk" ] && [ ! -L "$RC_DIR/$lk" ]; then
                echo 1
            else
                echo 0
            fi
            ;;
        wpa_fix)
            if [ -f "$WPA_INIT" ] && grep -q "$WPA_MARK" "$WPA_INIT" 2>/dev/null; then
                echo 1
            else
                echo 0
            fi
            ;;
        stock_daemons)
            if [ -f "$RUNTRIMUI" ] && grep -q "$RUN_MARK" "$RUNTRIMUI" 2>/dev/null; then
                echo 1
            else
                echo 0
            fi
            ;;
        *)
            echo 0
            ;;
    esac
}

set_rc_disabled() {
    key="$1"
    disable="$2"
    lk=$(rc_link_for "$key") || return 1
    tgt=$(init_target_for "$key") || return 1
    mkdir -p "$RC_DIR" || return 1
    if [ "$disable" = "1" ]; then
        if [ -L "$RC_DIR/$lk" ] || [ -f "$RC_DIR/$lk" ]; then
            if [ -L "$RC_DIR/$lk" ] && [ ! -f "$ORIG_DIR/${lk}.target" ]; then
                mkdir -p "$ORIG_DIR" || return 1
                readlink "$RC_DIR/$lk" > "$ORIG_DIR/${lk}.target" 2>/dev/null || printf '%s\n' "$tgt" > "$ORIG_DIR/${lk}.target"
            fi
            rm -f "$RC_DIR/$lk" || return 1
        fi
    else
        if [ -f "$ORIG_DIR/${lk}.target" ]; then
            rtgt=$(cat "$ORIG_DIR/${lk}.target" 2>/dev/null)
            [ -n "$rtgt" ] && tgt="$rtgt"
        fi
        if [ ! -L "$RC_DIR/$lk" ] && [ ! -e "$RC_DIR/$lk" ]; then
            ln -s "$tgt" "$RC_DIR/$lk" || return 1
        fi
        rm -f "$ORIG_DIR/${lk}.target" 2>/dev/null || true
    fi
    return 0
}

apply_wpa_fix() {
    want="$1"
    [ -f "$WPA_INIT" ] || { echo "Missing $WPA_INIT" >&2; return 1; }
    if [ "$want" = "1" ]; then
        if grep -q "$WPA_MARK" "$WPA_INIT" 2>/dev/null; then
            return 0
        fi
        backup_once "$WPA_INIT" "wpa_supplicant" || return 1
        tmp="${WPA_INIT}.bb_tmp"
        awk -v mark="$WPA_MARK" '
            NR==1 { print; print mark; next }
            /\[ x\$wlan=="xwlan0" \]/ {
                sub(/\[ x\$wlan=="xwlan0" \]/, "[ \"$wlan\" = \"wlan0\" ]")
            }
            /usleep 500000/ && !fixed_sleep {
                sub(/usleep 500000/, "usleep 50000")
                fixed_sleep=1
                print
                in_fast=1
                next
            }
            in_fast && /procd_close_instance/ {
                print
                print "\t\tbreak"
                in_fast=0
                next
            }
            { print }
        ' "$ORIG_DIR/wpa_supplicant" > "$tmp" || { rm -f "$tmp"; return 1; }
        if ! sh -n "$tmp" 2>/dev/null; then
            echo "Syntax check failed for patched wpa_supplicant" >&2
            rm -f "$tmp"
            return 1
        fi
        chmod 0755 "$tmp" 2>/dev/null || true
        mv -f "$tmp" "$WPA_INIT" || { rm -f "$tmp"; return 1; }
    else
        if [ -f "$ORIG_DIR/wpa_supplicant" ]; then
            verify_backup "wpa_supplicant" || { echo "Backup verification failed for wpa_supplicant" >&2; return 1; }
            tmp="${WPA_INIT}.bb_tmp"
            cp -p "$ORIG_DIR/wpa_supplicant" "$tmp" || return 1
            mv -f "$tmp" "$WPA_INIT" || { rm -f "$tmp"; return 1; }
        fi
    fi
    return 0
}

apply_stock_daemons() {
    want="$1"
    [ -f "$RUNTRIMUI" ] || { echo "Missing $RUNTRIMUI" >&2; return 1; }
    if [ "$want" = "1" ]; then
        if grep -q "$RUN_MARK" "$RUNTRIMUI" 2>/dev/null; then
            return 0
        fi
        backup_once "$RUNTRIMUI" "runtrimui.sh" || return 1
        tmp="${RUNTRIMUI}.bb_tmp"
        awk -v mark="$RUN_MARK" '
            NR==1 { print; print mark; next }
            /runifnecessary "(scened|trimui_btmanager|musicserver)"/ {
                print "          if [ ! -x /mnt/SDCARD/System/bricktodap/bricktodap ] || [ -f /tmp/bricktodap_stock_mode ]; then"
                print "              " $0
                print "          fi"
                next
            }
            { print }
        ' "$ORIG_DIR/runtrimui.sh" > "$tmp" || { rm -f "$tmp"; return 1; }
        if ! sh -n "$tmp" 2>/dev/null; then
            echo "Syntax check failed for patched runtrimui.sh" >&2
            rm -f "$tmp"
            return 1
        fi
        chmod 0755 "$tmp" 2>/dev/null || true
        mv -f "$tmp" "$RUNTRIMUI" || { rm -f "$tmp"; return 1; }
    else
        if [ -f "$ORIG_DIR/runtrimui.sh" ]; then
            verify_backup "runtrimui.sh" || { echo "Backup verification failed for runtrimui.sh" >&2; return 1; }
            tmp="${RUNTRIMUI}.bb_tmp"
            cp -p "$ORIG_DIR/runtrimui.sh" "$tmp" || return 1
            mv -f "$tmp" "$RUNTRIMUI" || { rm -f "$tmp"; return 1; }
        fi
    fi
    return 0
}

do_set() {
    key="$1"
    val="$2"
    case "$val" in 0|1) ;; *) echo "Invalid value: $val" >&2; return 2 ;; esac
    case "$key" in
        fontconfig|avahi|dnsmasq|stock_mtp|adbd)
            set_rc_disabled "$key" "$val"
            ;;
        wpa_fix)
            apply_wpa_fix "$val"
            ;;
        stock_daemons)
            apply_stock_daemons "$val"
            ;;
        *)
            echo "Unknown key: $key" >&2
            return 2
            ;;
    esac
}

do_status() {
    rec=0
    tot=0
    for k in fontconfig wpa_fix stock_daemons avahi dnsmasq stock_mtp; do
        v=$(is_item_active "$k")
        echo "${k}=${v}"
        if [ "$v" = "1" ]; then
            rec=$((rec + 1))
            tot=$((tot + 1))
        fi
    done
    v=$(is_item_active adbd)
    echo "adbd=${v}"
    [ "$v" = "1" ] && tot=$((tot + 1))
    echo "recommended_active=${rec}"
    echo "total_active=${tot}"
    echo "backup_ok=$(check_backup_ok)"
}

do_apply_recommended() {
    rc=0
    for k in fontconfig wpa_fix stock_daemons avahi dnsmasq stock_mtp; do
        do_set "$k" 1 || rc=1
    done
    sync 2>/dev/null || true
    return $rc
}

do_restore_all() {
    rc=0
    for k in fontconfig wpa_fix stock_daemons avahi dnsmasq stock_mtp adbd; do
        do_set "$k" 0 || rc=1
    done
    if [ "$rc" -eq 0 ] && [ -d "$ORIG_DIR" ]; then
        rm -f "$ORIG_DIR/wpa_supplicant" "$ORIG_DIR/wpa_supplicant.sha256" \
              "$ORIG_DIR/runtrimui.sh" "$ORIG_DIR/runtrimui.sh.sha256" \
              "$ORIG_DIR"/*.target 2>/dev/null || true
        rmdir "$ORIG_DIR" 2>/dev/null || true
    fi
    sync 2>/dev/null || true
    return $rc
}

case "${1:-status}" in
    status)            do_status ;;
    set)               [ $# -eq 3 ] || { echo "Usage: $0 set <key> <0|1>" >&2; exit 2; }; do_set "$2" "$3"; rc=$?; sync 2>/dev/null || true; exit $rc ;;
    apply_recommended) do_apply_recommended ;;
    restore_all)       do_restore_all ;;
    *)                 echo "Usage: $0 {status|set <key> <0|1>|apply_recommended|restore_all}" >&2; exit 2 ;;
esac

#!/usr/bin/env python3
"""brickdbg - Trimui Brick (TG3040) remote debug tool over SSH (Dropbear, no SFTP).

Usage:  python brickdbg.py <command> [args]      (python brickdbg.py -h for full list)

  run  "<cmd>" [-t SEC]         run a shell command ('-' reads the command from stdin)
  put  <local> <remote>         upload via SSH pipe, atomic mv, sha256 verified
  get  <remote> <local>         download a file
  shot [out.png] [--crop x,y,w,h]   framebuffer screenshot (honours fb0 pan offset)
  key  <k> [k ...]              inject input: up down left right a b x y l1 r1 l2 r2
                                select start menu power f1 f2 volup voldown,
                                a bare number = sleep secs
  cpu  <sec> <proc> [proc ...]  CPU% of one core + voluntary wakeups/s per process
  ps   [pattern]                processes with nice/state/RSS (busybox friendly)
  info                          uptime, battery, governor/freq, temps, mem, disk, audio
  state                         who is playing, apps, volumes, battery, keep-awake
  script <file.sh> [args] [-d]  run a local shell file (no quoting trouble); -d = keep running
  collect [dir]                 pull logs and states into local/test-records
  log  <file> [-n N] [-f]       tail a remote file (-f follows until Ctrl+C)
  shell                         interactive shell (raw PTY)
  banner on|off|status|push|render  "test running" cover on the handheld (banner -h)

Connection: BRICK_HOST, BRICK_USER (root), BRICK_PASS.
BRICK_HOST may instead live in %USERPROFILE%\\.brickdbg_host (one line: the device address).
BRICK_PASS may instead live in %USERPROFILE%\\.brickdbg (one line: the password).
Never commit the password into any repository file.

Runtime helpers are written to /tmp/.brickdbg_* on the device (never to the SD card).
Requires: pip install paramiko pillow
"""
import argparse
import datetime
import hashlib
import os
import posixpath
import shlex
import sys
import time

try:
    import paramiko
except ImportError:
    sys.exit("missing dependency: pip install paramiko")

try:  # state / script / collect and the check before keys live next to this file
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import brickkit
except ImportError:
    brickkit = None

def _host() -> str:
    host = os.environ.get("BRICK_HOST", "").strip()
    f = os.path.join(os.path.expanduser("~"), ".brickdbg_host")
    if not host and os.path.isfile(f):
        with open(f, encoding="utf-8-sig") as fh:
            host = fh.read().strip()
    return host


HOST = _host()
USER = os.environ.get("BRICK_USER", "root")
FB_W, FB_H, FB_STRIDE = 1024, 768, 4096

# ---------------------------------------------------------------- device-side helpers
INJ_SH = r"""#!/bin/sh
# evdev injector: struct input_event on aarch64 = 16 B timeval + u16 type + u16 code + s32 value
Z='\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0'
# Event numbers shift when a USB DAC/keyboard enumerates first: resolve by device name.
dev_of() { awk -v n="$1" '/^N: Name=/ { m = index($0, n) > 0 }
  m && /^H: Handlers=/ { for (i = 1; i <= NF; i++) if ($i ~ /^event[0-9]+$/) { print "/dev/input/" $i; exit } }' /proc/bus/input/devices; }
J=$(dev_of "TRIMUI Player1"); [ -n "$J" ] || J=/dev/input/event3   # uinput gamepad
P=$(dev_of "axp2202-pek");    [ -n "$P" ] || P=/dev/input/event1   # power key
V=$(dev_of "sunxi-keyboard"); [ -n "$V" ] || V=/dev/input/event0   # volume keys
HOLD=${HOLD:-0.12}; GAP=${GAP:-0.35}
ev()  { printf "$Z$1$2$3" > "$4"; }
syn() { ev '\0\0' '\0\0' '\0\0\0\0' "$1"; }
key() { ev '\001\0' "$1" "$2" "$3"; syn "$3"; }
tap() { key "$1" '\001\0\0\0' "$2"; sleep $HOLD; key "$1" '\0\0\0\0' "$2"; }
hat() { ev '\003\0' "$1" "$2" $J; syn $J; sleep $HOLD; ev '\003\0' "$1" '\0\0\0\0' $J; syn $J; }
for k in "$@"; do
  case "$k" in
    up)     hat '\021\0' '\377\377\377\377' ;;
    down)   hat '\021\0' '\001\0\0\0' ;;
    left)   hat '\020\0' '\377\377\377\377' ;;
    right)  hat '\020\0' '\001\0\0\0' ;;
    a)      tap '\061\001' $J ;;   # 0x131 BTN_EAST  = A
    b)      tap '\060\001' $J ;;   # 0x130 BTN_SOUTH = B
    x)      tap '\064\001' $J ;;   # 0x134
    y)      tap '\063\001' $J ;;   # 0x133
    l1)     tap '\066\001' $J ;;   # 0x136 BTN_TL
    r1)     tap '\067\001' $J ;;   # 0x137 BTN_TR
    l2)     tap '\070\001' $J ;;   # 0x138 BTN_TL2
    r2)     tap '\071\001' $J ;;   # 0x139 BTN_TR2
    select) tap '\072\001' $J ;;   # 0x13a
    start)  tap '\073\001' $J ;;   # 0x13b
    menu)   tap '\074\001' $J ;;   # 0x13c BTN_MODE
    f1)     tap '\075\001' $J ;;   # 0x13d BTN_THUMBL: what the physical F1 key sends
    f2)     tap '\076\001' $J ;;   # 0x13e BTN_THUMBR: physical F2
    power)  tap '\164\0' $P ;;     # KEY_POWER 116
    voldown) tap '\162\0' $V ;;    # KEY_VOLUMEDOWN 114
    volup)  tap '\163\0' $V ;;     # KEY_VOLUMEUP 115
    menu+select)                   # Chord: PowerTuner overlay hotkey
            key '\074\001' '\001\0\0\0' $J; key '\072\001' '\001\0\0\0' $J; sleep $HOLD
            key '\072\001' '\0\0\0\0' $J; key '\074\001' '\0\0\0\0' $J ;;
    menu+start)                    # Chord: Sonata sound panel
            key '\074\001' '\001\0\0\0' $J; key '\073\001' '\001\0\0\0' $J; sleep $HOLD
            key '\073\001' '\0\0\0\0' $J; key '\074\001' '\0\0\0\0' $J ;;
    *[!0-9.]*) echo "unknown key: $k" >&2; exit 2 ;;
    *) sleep "$k"; continue ;;
  esac
  sleep $GAP
done
"""

CPU_SH = r"""#!/bin/sh
DUR=$1; shift; HZ=100
snap() {
  for n in "$@"; do
    p=$(pidof "$n" | awk '{print $1}')
    [ -z "$p" ] && { echo "$n - 0 0"; continue; }
    t=$(awk '{print $14+$15}' /proc/$p/stat)
    v=0
    for s in /proc/$p/task/*/status; do
      c=$(awk '/^voluntary_ctxt_switches/ {print $2}' "$s"); v=$((v + c))
    done
    echo "$n $p $t $v"
  done
}
snap "$@" > /tmp/.brickdbg_cm1; sleep "$DUR"; snap "$@" > /tmp/.brickdbg_cm2
awk -v d="$DUR" -v hz="$HZ" 'NR==FNR {t[$1]=$3; v[$1]=$4; p[$1]=$2; next}
  { if ($2 == "-") { printf "%-22s not running\n", $1; next }
    if ($2 != p[$1]) { printf "%-22s pid changed\n", $1; next }
    printf "%-22s pid=%-6s cpu=%5.1f%%  wakeups/s=%6.1f\n", $1, $2, ($3-t[$1])*100/hz/d, ($4-v[$1])/d }' \
  /tmp/.brickdbg_cm1 /tmp/.brickdbg_cm2
rm -f /tmp/.brickdbg_cm1 /tmp/.brickdbg_cm2
"""

INFO_SH = r"""
r() { [ -r "$1" ] && cat "$1" 2>/dev/null || echo "?"; }
echo "== uptime";  uptime
B=/sys/class/power_supply/axp2202-battery
echo "== battery";  echo "cap=$(r $B/capacity)% status=$(r $B/status) volt_uV=$(r $B/voltage_now) cur_uA=$(r $B/current_now)"
echo "== cpu"
for c in /sys/devices/system/cpu/cpu[0-9]*; do
  echo "$(basename $c) online=$(r $c/online) gov=$(r $c/cpufreq/scaling_governor) cur=$(r $c/cpufreq/scaling_cur_freq) min=$(r $c/cpufreq/scaling_min_freq) max=$(r $c/cpufreq/scaling_max_freq)"
done
echo "== thermal"
for z in /sys/class/thermal/thermal_zone*; do echo "$(r $z/type)=$(r $z/temp)"; done
echo "== backlight"; for b in /sys/class/backlight/* /sys/class/disp/disp/attr/lcdbl; do [ -e "$b" ] || continue; if [ -d "$b" ]; then echo "$(basename $b) $(r $b/brightness)/$(r $b/max_brightness)"; else echo "lcdbl $(r $b)"; fi; done
echo "== fb0 pan"; r /sys/class/graphics/fb0/pan
echo "== mem";  free 2>/dev/null || head -5 /proc/meminfo
echo "== disk"; df -h /mnt/SDCARD /tmp 2>/dev/null
echo "== audio (open PCM)"
for f in /proc/asound/card*/pcm*/sub*/status; do s=$(head -1 $f); [ "$s" != "closed" ] && echo "$f: $(cat $f | tr '\n' ' ')"; done
echo "== wifi"; ip -4 addr show wlan0 2>/dev/null | grep inet
"""


# ---------------------------------------------------------------- "test running" cover
# The device program is scripts/testbanner/testbanner.c (`make testbanner`). The picture is
# drawn here, so the handheld needs no font or layout code.
BANNER_DIR = "/tmp/testbanner"
BANNER_LANG_CONF = "/mnt/SDCARD/System/bricktodap/lang.conf"
BANNER_FONTS = {
    True: (r"C:\Windows\Fonts\msyhbd.ttc", "/System/Library/Fonts/PingFang.ttc",
           "/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc"),
    False: (r"C:\Windows\Fonts\msyh.ttc", "/System/Library/Fonts/PingFang.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"),
}
BANNER_TEXT = {
    "zh": ("正在自动测试", "请勿按键、关机或重启", "请勿拔掉充电线和小尾巴", "预计结束（{zone}）· 约 {n} 分钟后",
           "要提前停止：同时按住 SELECT + START 两秒", "停止后会自动还原，画面消失即可正常使用",
           "这项测试需要模拟按键，实体按键没有锁住", "请不要触碰掌机", "{m}月{d}日 {t}"),
    "en": ("TEST IN PROGRESS", "Do not press keys, power off or restart",
           "Leave the charger and DAC plugged in", "Expected to finish ({zone}), in about {n} min",
           "To stop early: hold SELECT + START for 2 s", "Settings are restored; use it once this screen is gone",
           "This test simulates keys, so yours are not locked", "Please do not touch the handheld", "{d} {month} {t}"),
}


def banner_binary():
    here = os.path.dirname(os.path.abspath(__file__))
    for path in (os.environ.get("BRICK_TESTBANNER", ""), os.path.join(here, "testbanner.aarch64"),
                 os.path.join(here, "..", "out", "bin", "testbanner")):
        if path and os.path.isfile(path):
            return path
    sys.exit("testbanner binary not found: run `make testbanner`, or set BRICK_TESTBANNER")


def banner_end(minutes, lang):
    """(end time, zone text). The zone is this PC's unless BRICK_TZ or ~/.brickdbg_tz says otherwise:
    one line "Chinese name|English name|IANA zone", the zone optional."""
    conf = os.environ.get("BRICK_TZ", "").strip()
    f = os.path.join(os.path.expanduser("~"), ".brickdbg_tz")
    if not conf and os.path.isfile(f):
        with open(f, encoding="utf-8-sig") as fh:
            conf = fh.read().strip()
    zh, en, iana = (conf.split("|") + ["", "", ""])[:3]
    end = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(minutes=minutes)
    zone = None
    if iana:
        try:
            from zoneinfo import ZoneInfo
            zone = ZoneInfo(iana)
        except Exception:  # Windows has no zone database without the tzdata package
            print(f"time zone {iana} not available, using this PC's time", file=sys.stderr)
            zh = en = ""
    end = end.astimezone(zone)  # per instant, so daylight saving is right
    hours = end.utcoffset().total_seconds() / 3600
    offset = f"UTC{hours:+g}"
    name = f"{zh}时间 " if lang == "zh" and zh else f"{en} time, " if lang == "en" and en else ""
    return end, name + offset


def banner_render(minutes, lang, grab=True, title=None):
    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError:
        sys.exit("missing dependency: pip install pillow")
    w = BANNER_TEXT[lang]
    end, zone = banner_end(minutes, lang)
    image = Image.new("RGBA", (FB_W, FB_H), (24, 18, 8, 255))
    draw = ImageDraw.Draw(image)

    def line(y, text, size, color, bold=False):
        path = next((p for p in BANNER_FONTS[bold] if os.path.isfile(p)), None)
        if not path:
            sys.exit("no font with Chinese glyphs found for the banner")
        font = ImageFont.truetype(path, size)
        while draw.textlength(text, font=font) > FB_W - 90 and size > 16:
            size -= 2
            font = ImageFont.truetype(path, size)
        draw.text((FB_W // 2, y), text, font=font, fill=color, anchor="mm")

    amber, white, grey = (240, 176, 56, 255), (240, 236, 228, 255), (170, 160, 145, 255)
    draw.rectangle((12, 12, FB_W - 13, FB_H - 13), outline=amber, width=8)
    line(130, title or w[0], 84, amber, True)
    line(262, w[1], 56, white, True)
    line(340, w[2], 40, white)
    line(454, w[3].format(zone=zone, n=f"{minutes:g}"), 32, grey)
    month = ("Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec")[end.month - 1]
    line(530, w[8].format(m=end.month, d=end.day, month=month, t=f"{end:%H:%M}"), 80, white, True)
    line(648, w[4] if grab else w[6], 36, amber, True)
    line(702, w[5] if grab else w[7], 28, grey)
    return image


def banner_push(c, a):
    """Program and picture onto the handheld, in the language its own interface uses."""
    lang = a.lang
    if lang == "auto":
        _, out, _ = sh(c, f"head -c 2 {BANNER_LANG_CONF} 2>/dev/null")
        lang = "en" if out.strip().lower() == b"en" else "zh"  # same rule as the product (bu_lang_reload)
    with open(banner_binary(), "rb") as f:
        program = f.read()
    picture = banner_render(a.minutes, lang, not a.no_grab, a.title).tobytes("raw", "BGRA")
    for name, data in (("testbanner", program), ("banner.bgra", picture)):
        rc, out, err = sh(c, f"mkdir -p {BANNER_DIR} && cat > {BANNER_DIR}/{name}.new && "
                             f"mv -f {BANNER_DIR}/{name}.new {BANNER_DIR}/{name} && sha256sum {BANNER_DIR}/{name}",
                          timeout=120, stdin=data)
        if rc or out.decode().split()[:1] != [hashlib.sha256(data).hexdigest()]:
            sys.exit(f"upload of {name} failed: {err.decode(errors='replace')}")
    sh(c, f"chmod 755 {BANNER_DIR}/testbanner")
    return lang


# parent.pid is the `sleep` that `banner on` started; the name check guards against a reused pid
BANNER_OFF = (f"for p in $(pidof testbanner); do kill $p 2>/dev/null; done; "
              f"p=$(cat {BANNER_DIR}/parent.pid 2>/dev/null); "
              f"[ -n \"$p\" ] && [ \"$(cat /proc/$p/comm 2>/dev/null)\" = sleep ] && kill $p; "
              f"sleep 1; [ -x {BANNER_DIR}/testbanner ] && {BANNER_DIR}/testbanner clear; rm -f {BANNER_DIR}/parent.pid")


def cmd_banner(a):
    if a.action == "render":
        if not a.out:
            sys.exit("banner render needs an output PNG")
        banner_render(a.minutes, "zh" if a.lang == "auto" else a.lang, not a.no_grab, a.title).save(a.out)
        return 0
    c = connect()
    if a.action == "status":
        rc, out, _ = sh(c, f"pidof testbanner >/dev/null && echo shown || echo off; "
                           f"[ -f {BANNER_DIR}/stop ] && echo stop-requested; true")
        sys.stdout.write(out.decode())
    elif a.action == "off":
        rc, _, _ = sh(c, BANNER_OFF)
        print("banner off")
    else:
        sh(c, BANNER_OFF)
        lang = banner_push(c, a)
        rc = 0
        if a.action == "on":
            seconds = int(a.minutes * 60) + 300  # leaves by itself if nobody calls `banner off`
            grab = " --no-grab" if a.no_grab else ""
            start = (f"cd {BANNER_DIR} || exit 1; rm -f stop; sleep {seconds} </dev/null >/dev/null 2>&1 & "
                     f"P=$!; echo $P > parent.pid; (trap \"\" HUP; exec ./testbanner run "
                     f"--image banner.bgra --parent $P --max {seconds} --stop {BANNER_DIR}/stop{grab} "
                     f"</dev/null >log 2>&1) >/dev/null 2>&1 & sleep 1; pidof testbanner >/dev/null")
            rc, _, _ = sh(c, start)
            if rc:
                _, out, _ = sh(c, f"cat {BANNER_DIR}/log 2>/dev/null")
                sys.exit(f"banner did not start: {out.decode(errors='replace')}")
        print(f"banner {a.action}: {lang}, {a.minutes:g} min")
    c.close()
    return rc


# ---------------------------------------------------------------- connection
def _password():
    pw = os.environ.get("BRICK_PASS")
    if pw:
        return pw
    f = os.path.join(os.path.expanduser("~"), ".brickdbg")
    if os.path.isfile(f):
        return open(f, encoding="utf-8").read().strip()
    sys.exit("BRICK_PASS not set (env var or %USERPROFILE%\\.brickdbg)")


def connect():
    c = paramiko.SSHClient()
    c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    if not HOST:
        sys.exit("BRICK_HOST not set (env var or %USERPROFILE%\\.brickdbg_host)")
    c.connect(HOST, username=USER, password=_password(), timeout=15,
              look_for_keys=False, allow_agent=False)
    return c


def sh(c, cmd, timeout=60, stdin=None):
    i, o, e = c.exec_command(cmd, timeout=timeout)
    if stdin is not None:
        i.write(stdin)
        i.flush()
    i.channel.shutdown_write()
    out = o.read()
    err = e.read()
    return o.channel.recv_exit_status(), out, err


def ensure_helper(c, name, body):
    path = f"/tmp/.brickdbg_{name}.sh"
    digest = hashlib.md5(body.encode()).hexdigest()[:8]
    rc, out, _ = sh(c, f"head -1 {path}.ver 2>/dev/null")
    if out.decode().strip() != digest:
        sh(c, f"cat > {path} && chmod +x {path} && echo {digest} > {path}.ver", stdin=body.encode())
    return path


# ---------------------------------------------------------------- commands
def cmd_run(a):
    cmd = sys.stdin.read() if a.cmd == "-" else a.cmd
    c = connect()
    rc, out, err = sh(c, cmd, timeout=a.timeout)
    sys.stdout.write(out.decode("utf-8", "replace"))
    if err.strip():
        sys.stderr.write(err.decode("utf-8", "replace"))
    c.close()
    return rc


def cmd_put(a):
    data = open(a.local, "rb").read()
    digest = hashlib.sha256(data).hexdigest()
    remote = a.remote
    if remote.endswith("/"):
        remote += os.path.basename(a.local)
    tmp = remote + ".brickdbg_tmp"
    c = connect()
    q, qt = shlex.quote(remote), shlex.quote(tmp)
    rc, _, err = sh(c, f"mkdir -p {shlex.quote(posixpath.dirname(remote) or '/')} && cat > {qt}",
                    timeout=300, stdin=data)
    if rc:
        sys.exit(f"upload failed rc={rc}: {err.decode(errors='replace')}")
    rc, out, _ = sh(c, f"sha256sum {qt}")
    got = out.decode().split()[0] if out else ""
    if got != digest:
        sh(c, f"rm -f {qt}")
        sys.exit(f"sha256 mismatch: local {digest} remote {got}")
    mode = f"chmod +x {qt} && " if a.exec else ""
    rc, _, err = sh(c, f"{mode}mv -f {qt} {q} && sync")
    c.close()
    print(f"put {len(data)} B -> {remote} sha256={digest[:16]} rc={rc}")
    return rc


def cmd_get(a):
    c = connect()
    rc, out, err = sh(c, f"cat {shlex.quote(a.remote)}", timeout=300)
    c.close()
    if rc:
        sys.exit(err.decode(errors="replace"))
    local = a.local or os.path.basename(a.remote)
    open(local, "wb").write(out)
    print(f"get {len(out)} B -> {local}")
    return 0


def cmd_shot(a):
    try:
        from PIL import Image
    except ImportError:
        sys.exit("missing dependency: pip install pillow")
    c = connect()
    # Read pan + copy the visible page into RAM in one go: streaming fb0 straight over SSH
    # takes long enough for an animating app to flip pages mid-read (torn, striped shots).
    _, o, _ = sh(c, f"Y=$(cut -d, -f2 /sys/class/graphics/fb0/pan); echo ${{Y:-0}}; "
                    f"dd if=/dev/fb0 of=/tmp/.bdshot bs={FB_STRIDE} skip=${{Y:-0}} count={FB_H} 2>/dev/null")
    yoff = int(o.decode().strip().splitlines()[-1] or 0)
    _, raw, _ = sh(c, "cat /tmp/.bdshot; rm -f /tmp/.bdshot", timeout=30)
    c.close()
    img = Image.frombuffer("RGBA", (FB_W, len(raw) // FB_STRIDE), raw, "raw", "BGRA", 0, 1).convert("RGB")
    if a.crop:
        x, y, w, h = (int(v) for v in a.crop.split(","))
        img = img.crop((x, y, x + w, y + h))
    out = a.out or time.strftime("brick_%Y%m%d_%H%M%S.png")
    img.save(out)
    print(f"pan_y={yoff} {img.size[0]}x{img.size[1]} -> {os.path.abspath(out)}")
    return 0


def cmd_key(a):
    c = connect()
    if brickkit and not a.force:
        problem = brickkit.key_problem(brickkit.read_state(sys.modules[__name__], c), a.keys, a.expect)
        if problem:
            sys.exit(f"没有按键：{problem}（确认无误可加 --force）")
    p = ensure_helper(c, "inj", INJ_SH)
    env = f"HOLD={a.hold} GAP={a.gap} "
    rc, out, err = sh(c, env + "sh " + p + " " + " ".join(shlex.quote(k.lower()) for k in a.keys), timeout=600)
    sys.stdout.write(out.decode()); sys.stderr.write(err.decode())
    c.close()
    if a.shot:
        a.out, a.crop = a.shot, None
        cmd_shot(a)
    return rc


def cmd_cpu(a):
    c = connect()
    p = ensure_helper(c, "cpu", CPU_SH)
    rc, out, err = sh(c, f"sh {p} {a.sec} " + " ".join(shlex.quote(n) for n in a.procs), timeout=a.sec + 30)
    sys.stdout.write(out.decode()); sys.stderr.write(err.decode())
    c.close()
    return rc


def cmd_ps(a):
    script = (r"""for d in /proc/[0-9]*; do p=${d#/proc/}; [ -r $d/stat ] || continue;
set -- $(cat $d/stat 2>/dev/null | sed 's/^.*) //'); st=$1; ni=${17}; rss=$(( ${22} * 4 ));
cmd=$(tr '\0' ' ' < $d/cmdline 2>/dev/null); [ -z "$cmd" ] && continue;
printf '%6s %2s %4s %7sK  %s\n' $p $st $ni $rss "$cmd"; done""")
    c = connect()
    rc, out, _ = sh(c, script)
    c.close()
    lines = out.decode("utf-8", "replace").splitlines()
    pat = (a.pattern or "").lower()
    print(f"{'PID':>6} ST NICE     RSS  CMD")
    for ln in lines:
        if pat in ln.lower():
            print(ln)
    return rc


def cmd_info(a):
    c = connect()
    rc, out, err = sh(c, INFO_SH)
    sys.stdout.write(out.decode("utf-8", "replace"))
    c.close()
    return rc


def cmd_log(a):
    c = connect()
    q = shlex.quote(a.file)
    if not a.follow:
        rc, out, err = sh(c, f"tail -n {a.n} {q}")
        sys.stdout.write(out.decode("utf-8", "replace")); sys.stderr.write(err.decode())
        c.close()
        return rc
    ch = c.get_transport().open_session()
    ch.exec_command(f"tail -n {a.n} -f {q}")
    try:
        while True:
            data = ch.recv(4096)
            if not data:
                break
            sys.stdout.write(data.decode("utf-8", "replace")); sys.stdout.flush()
    except KeyboardInterrupt:
        pass
    ch.close(); c.close()
    return 0


def cmd_shell(a):
    import threading
    c = connect()
    ch = c.invoke_shell(term="xterm", width=160, height=48)

    def pump():
        while True:
            d = ch.recv(4096)
            if not d:
                break
            sys.stdout.write(d.decode("utf-8", "replace")); sys.stdout.flush()
    threading.Thread(target=pump, daemon=True).start()
    try:
        for line in sys.stdin:
            ch.send(line)
            if line.strip() == "exit":
                break
    except KeyboardInterrupt:
        pass
    time.sleep(0.3)
    ch.close(); c.close()
    return 0


def main():
    ap = argparse.ArgumentParser(prog="brickdbg", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    s = ap.add_subparsers(dest="sub", required=True)

    p = s.add_parser("run"); p.add_argument("cmd"); p.add_argument("-t", "--timeout", type=int, default=60)
    p.set_defaults(fn=cmd_run)
    p = s.add_parser("put"); p.add_argument("local"); p.add_argument("remote")
    p.add_argument("-x", "--exec", action="store_true", help="chmod +x after upload"); p.set_defaults(fn=cmd_put)
    p = s.add_parser("get"); p.add_argument("remote"); p.add_argument("local", nargs="?"); p.set_defaults(fn=cmd_get)
    p = s.add_parser("shot"); p.add_argument("out", nargs="?"); p.add_argument("--crop")
    p.set_defaults(fn=cmd_shot)
    p = s.add_parser("key"); p.add_argument("keys", nargs="+")
    p.add_argument("--hold", default="0.12"); p.add_argument("--gap", default="0.35")
    p.add_argument("--shot", metavar="PNG", help="take a screenshot after the keys"); p.set_defaults(fn=cmd_key)
    p.add_argument("--expect", metavar="APP", help="only press when this app is in front")
    p.add_argument("--force", action="store_true", help="press even if the screen or desktop state says no")
    p = s.add_parser("cpu"); p.add_argument("sec", type=int); p.add_argument("procs", nargs="+")
    p.set_defaults(fn=cmd_cpu)
    p = s.add_parser("ps"); p.add_argument("pattern", nargs="?"); p.set_defaults(fn=cmd_ps)
    p = s.add_parser("info"); p.set_defaults(fn=cmd_info)
    if brickkit:
        brickkit.register(s, sys.modules[__name__])
    p = s.add_parser("log"); p.add_argument("file"); p.add_argument("-n", type=int, default=50)
    p.add_argument("-f", "--follow", action="store_true"); p.set_defaults(fn=cmd_log)
    p = s.add_parser("shell"); p.set_defaults(fn=cmd_shell)
    p = s.add_parser("banner", description="\"Test running\" cover. on/off from the PC; push + "
                     "/tmp/testbanner/testbanner run ... for scripts on the handheld; render = local preview.")
    p.add_argument("action", choices=("on", "off", "status", "push", "render"))
    p.add_argument("out", nargs="?", help="render: PNG to write")
    p.add_argument("--minutes", type=float, default=30, help="shown as the expected end time")
    p.add_argument("--lang", choices=("auto", "zh", "en"), default="auto", help="auto = the handheld's setting")
    p.add_argument("--title")
    p.add_argument("--no-grab", action="store_true", help="for tests that inject keys")
    p.set_defaults(fn=cmd_banner)

    a = ap.parse_args()
    try:
        sys.exit(a.fn(a) or 0)
    except (paramiko.SSHException, OSError) as e:
        sys.exit(f"ssh error ({HOST}): {e}")


if __name__ == "__main__":
    main()

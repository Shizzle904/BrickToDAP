"""brickdbg's `state`, `script` and `collect` commands and the check before injected keys.

Kept out of brickdbg.py so that a copy of brickdbg.py alone still works without them.
"""
import io
import os
import re
import shlex
import subprocess
import sys
import tarfile
import time

STATE_SH = r"""
[ -n "$KIT_SHIMS" ] && . "$KIT_SHIMS"
R=$KIT_ROOT
echo "time $(date +%s)"
for f in "$R"/proc/asound/card*/pcm*p/sub*/status; do
    grep -q RUNNING "$f" 2>/dev/null && echo "playing ${f#"$R"/proc/asound/}"
done
for p in bricktodap brick_idle vibe kikoeru jellyfin brick_dac brick_bt settings_ui testbanner powertuner_daemon; do
    for i in $(pidof $p 2>/dev/null); do
        echo "proc $p $i $(sed -n 's/^State:[[:space:]]*\([A-Za-z]\).*/\1/p' "$R/proc/$i/status" 2>/dev/null)"
    done
done
for c in $(sed -n 's/^ *[0-9][0-9]* \[\([^] ]*\) *\]: .*/\1/p' "$R/proc/asound/cards" 2>/dev/null); do
    if [ "$c" = audiocodec ]; then n="digital volume"; else n="PCM Playback Volume"; fi
    echo "volume $c $(amixer -c "$c" cget name="$n" 2>/dev/null | sed -n 's/.*: values=//p')"
done
B=$R/sys/class/power_supply/axp2202-battery
echo "battery $(cat $B/capacity 2>/dev/null) $(cat $B/status 2>/dev/null)"
echo "temp $(cat "$R/sys/class/thermal/thermal_zone0/temp" 2>/dev/null)"
[ -f "$R/tmp/stay_awake" ] && echo "stay_awake file"
for h in "$R"/tmp/stay_awake.d/*; do
    [ -e "$h" ] || continue
    n=${h##*/}
    [ -d "$R/proc/$n" ] && echo "holder $n $(cat "$R/proc/$n/comm" 2>/dev/null)"
done
echo "dim $(cut -d' ' -f1 "$R/tmp/brick_dim.state" 2>/dev/null)"
echo "backlight $(sed -n 's/.*backlight( *\([0-9]*\)).*/\1/p' "$R/sys/class/disp/disp/attr/sys" 2>/dev/null | head -n 1)"
[ -f "$R/tmp/vibe.ui" ] && echo "ui vibe"
[ -f "$R/tmp/kikoeru.ui" ] && echo "ui kikoeru"
[ -f "$R/mnt/SDCARD/System/bricktodap_bak/kit-active" ] && echo "session $(cat "$R/mnt/SDCARD/System/bricktodap_bak/kit-active")"
true
"""

# Logs and states only. Settings files stay on the device: some contain logins.
COLLECT_SH = r"""
D=/tmp/.brickkit_collect
rm -rf $D; mkdir -p $D
for f in /tmp/*.log /tmp/*_state.json /tmp/brickkit/session/watch.log /tmp/brickkit/app/*.log; do
    [ -f "$f" ] && tail -c 400000 "$f" > "$D/$(echo "${f#/tmp/}" | tr / _)"
done
dmesg | tail -n 800 > $D/dmesg.txt
logread 2>/dev/null | tail -n 1500 > $D/logread.txt
ps w > $D/ps.txt
cat /proc/asound/cards > $D/cards.txt
for f in /proc/asound/card*/pcm*/sub*/status /proc/asound/card*/pcm*/sub*/hw_params; do echo "== $f"; cat $f; done > $D/pcm.txt 2>/dev/null
free > $D/mem.txt; df -h > $D/disk.txt
tar -C /tmp -czf - .brickkit_collect
rm -rf $D
"""

_SECRET = re.compile(rb"(?i)((?:api_?key|access_?token|token|password|passwd|pwd|authorization)[\"']?\s*[=:]\s*[\"']?"
                     rb"(?:(?:bearer|mediabrowser|basic)\s+)?)[^\s&\"',;]+")


def redact(data):
    return _SECRET.sub(rb"\1***", data)


def parse_state(text):
    got = {"playing": [], "proc": {}, "volume": {}, "holder": [], "ui": []}
    for line in text.splitlines():
        key, _, rest = line.partition(" ")
        if key == "playing":
            got["playing"].append(rest)
        elif key == "proc":
            name, pid, state = (rest.split() + ["?"])[:3]
            got["proc"][name] = (int(pid), state)
        elif key == "volume":
            card, _, value = rest.partition(" ")
            got["volume"][card] = value
        elif key == "holder":
            got["holder"].append(rest)
        elif key == "ui":
            got["ui"].append(rest)
        else:
            got[key] = rest
    return got


def front_app(got):
    """Same order as tools/devtest/core.screen_state."""
    procs = got["proc"]
    for name in ("brick_bt", "brick_dac", "vibe", "kikoeru", "jellyfin", "settings_ui", "bricktodap"):
        if name in procs and (name not in ("vibe", "kikoeru") or name in got["ui"]):
            return name
    return "none"


def key_problem(got, keys, expect=None):
    """Why these keys must not be injected now, or None."""
    paused = [n for n, (_, state) in got["proc"].items() if state == "T"]
    if paused:
        return f"{', '.join(paused)} 处于暂停状态，按键会排队，恢复后一起执行"
    if "testbanner" in got["proc"]:
        return "提示画面在屏幕上：有测试在跑（自己用 enter --no-grab 开的测试可加 --force）"
    pressed = [k for k in keys if not k.replace(".", "").isdigit()]
    if got.get("dim") == "1" or got.get("backlight") == "0":
        if pressed != ["power"]:
            return "屏幕是暗的，第一个键只会唤醒；先单独按 power"
    if expect and front_app(got) != expect:
        return f"前台是 {front_app(got)}，不是 {expect}"
    return None


def format_state(got, now=None):
    now = now or time.time()
    device = int(got.get("time") or now)
    lines = [f"时间      掌机记录时刻 = 本机 {time.strftime('%m-%d %H:%M:%S', time.localtime(device))}"]
    if abs(now - device) > 90:
        lines.append(f"          注意：掌机时钟和本机相差 {int(device - now)} 秒")
    lines.append("播放      " + (", ".join(got["playing"]) or "没有"))
    apps = [f"{n}{'（已暂停）' if s == 'T' else ''}" for n, (_, s) in got["proc"].items()]
    lines.append("进程      " + (", ".join(apps) or "无"))
    lines.append("前台      " + front_app(got))
    lines.append("音量      " + (", ".join(f"{c}={v}" for c, v in got["volume"].items()) or "读不到"))
    temp = got.get("temp", "")
    lines.append(f"电量/温度  {got.get('battery', '?')}" + (f"，CPU {int(temp) // 1000}°C" if temp.isdigit() else ""))
    lines.append(f"屏幕      背光 {got.get('backlight', '?')}" + ("，已调暗" if got.get("dim") == "1" else ""))
    awake = got["holder"] and "有保持者：" + ", ".join(got["holder"])
    lines.append("保持唤醒  " + (awake or ("只有标记文件" if got.get("stay_awake") else "没有，可能会自己睡眠")))
    lines.append("测试现场  " + (got.get("session") or "无"))
    return "\n".join(lines)


def read_state(dbg, client):
    rc, out, err = dbg.sh(client, "sh -s", stdin=STATE_SH.encode())
    if rc:
        sys.exit(f"state failed rc={rc}: {err.decode(errors='replace')}")
    return parse_state(out.decode("utf-8", "replace"))


def cmd_state(dbg, a):
    c = dbg.connect()
    print(format_state(read_state(dbg, c)))
    c.close()
    return 0


def load_script(path):
    """The file as the handheld's shell wants it: no BOM, LF line ends."""
    with open(path, "rb") as f:
        data = f.read()
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    return data.replace(b"\r\n", b"\n")


def cmd_script(dbg, a):
    """Runs a local shell file on the handheld, so no quoting goes through two shells."""
    name = re.sub(r"[^A-Za-z0-9._-]", "_", os.path.basename(a.file))
    remote = f"/tmp/.brickkit_script_{name}"
    args = " ".join(shlex.quote(x) for x in a.args)
    c = dbg.connect()
    rc, _, err = dbg.sh(c, f"cat > {remote}.new && mv -f {remote}.new {remote}", stdin=load_script(a.file))
    if rc:
        sys.exit(f"upload failed: {err.decode(errors='replace')}")
    rc, _, err = dbg.sh(c, f"sh -n {remote}")
    if rc:
        sys.exit(f"语法错误，没有执行：{err.decode(errors='replace')}")
    if a.detach:
        rc, out, _ = dbg.sh(c, f"(trap '' HUP; exec sh {remote} {args}) > {remote}.log 2>&1 < /dev/null & echo $!")
        print(f"running as pid {out.decode().strip()}, log {remote}.log")
    else:
        rc, out, err = dbg.sh(c, f"sh {remote} {args}", timeout=a.timeout)
        sys.stdout.write(out.decode("utf-8", "replace"))
        sys.stderr.write(err.decode("utf-8", "replace"))
    c.close()
    return rc


def records_dir():
    root = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    got = subprocess.run(["git", "-C", root, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                         capture_output=True, text=True).stdout.strip()
    # a lone copy of the tools (no repository around it) keeps records where it is run from
    root = os.path.dirname(got) if got.endswith(".git") else os.getcwd()
    return os.path.join(root, "local", "test-records")


def unpack(blob, out):
    """Writes the files of a collect archive flat into `out`, with secrets blanked."""
    os.makedirs(out, exist_ok=True)
    names = []
    with tarfile.open(fileobj=io.BytesIO(blob), mode="r:gz") as tar:
        for member in tar.getmembers():
            name = os.path.basename(member.name)
            if not member.isfile() or not re.fullmatch(r"[A-Za-z0-9._-]+", name):
                continue
            with open(os.path.join(out, name), "wb") as f:
                f.write(redact(tar.extractfile(member).read()))
            names.append(name)
    return names


def cmd_collect(dbg, a):
    c = dbg.connect()
    state = format_state(read_state(dbg, c))
    rc, out, err = dbg.sh(c, "sh -s", timeout=180, stdin=COLLECT_SH.encode())
    c.close()
    if rc:
        sys.exit(f"collect failed rc={rc}: {err.decode(errors='replace')}")
    dest = a.out or os.path.join(records_dir(), "collect-" + time.strftime("%Y%m%d-%H%M%S"))
    names = unpack(out, dest)
    with open(os.path.join(dest, "state.txt"), "w", encoding="utf-8") as f:
        f.write(state + "\n")
    print(state)
    print(f"收集了 {len(names)} 个文件 -> {dest}")
    return 0


def register(sub, dbg):
    p = sub.add_parser("state", help="who is playing, apps, volumes, battery, keep-awake")
    p.set_defaults(fn=lambda a: cmd_state(dbg, a))
    p = sub.add_parser("script", help="run a local shell file on the handheld")
    p.add_argument("file")
    p.add_argument("args", nargs="*")
    p.add_argument("-d", "--detach", action="store_true", help="keep running after this computer leaves")
    p.add_argument("-t", "--timeout", type=int, default=120)
    p.set_defaults(fn=lambda a: cmd_script(dbg, a))
    p = sub.add_parser("collect", help="pull logs and states after a problem")
    p.add_argument("out", nargs="?")
    p.set_defaults(fn=lambda a: cmd_collect(dbg, a))

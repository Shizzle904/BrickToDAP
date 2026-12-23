"""The on-device test cases. Each one records PASS / FAIL / SKIP / MANUAL and undoes what it set."""
import json
import posixpath
import time

import core

PMIC = "/sys/kernel/debug/regmap/6-0034/registers"
BATT = "/sys/class/power_supply/axp2202-battery"
USB = "/sys/class/power_supply/axp2202-usb/online"
CPU0 = "/sys/devices/system/cpu/cpu0/cpufreq"
FIFO = "/tmp/powertuner.ctl"
PT_STATE = "/tmp/powertuner_state.json"
PT_SH = core.SYS + "/daemons/powertuner/scripts/daemon.sh"
BT_SH = core.SYS + "/daemons/btaudio/scripts/daemon.sh"
BT_CLI = "LD_LIBRARY_PATH=/tmp/btaudio_rt/lib:/usr/lib /tmp/btaudio_rt/bluealsa-cli"


class Report:
    def __init__(self, log=print):
        self.rows = []
        self.log = log

    def add(self, status, name, note=""):
        self.rows.append((status, name, note))
        self.log(f"[{status}] {name} {note}".rstrip())

    def check(self, ok, name, note=""):
        self.add("PASS" if ok else "FAIL", name, note)
        return ok

    def markdown(self):
        lines = ["| 结果 | 项目 | 说明 |", "|---|---|---|"]
        lines += [f"| {s} | {n} | {t} |" for s, n, t in self.rows]
        return "\n".join(lines) + "\n"


def wait_for(fn, seconds, step=1.0):
    end = time.time() + seconds
    while True:
        got = fn()
        if got or time.time() >= end:
            return got
        time.sleep(step)


def reg(dev, addr):
    """One AXP2202 register, read only."""
    got = dev.out(f"awk '$1 == \"{addr}:\" {{ print $2; exit }}' {dev.q(PMIC)} 2>/dev/null")
    return int(got, 16) if got else None


def number(dev, path):
    got = (dev.read(path) or "").strip()
    return int(got) if got.lstrip("-").isdigit() else None


def pt_state(dev):
    try:
        return json.loads(dev.read(PT_STATE) or "")
    except ValueError:
        return {}


def pt_send(dev, line):
    """Writing the FIFO blocks when nobody reads it, so make sure the daemon is there."""
    dev.check(f"pidof powertuner_daemon >/dev/null && test -p {FIFO} && echo '{line}' > {FIFO}",
              f"powertuner '{line}'", timeout=10)


def charge_expected(stop, holding, capacity, usb, floor=20, resume=0):
    """Same decision as daemons/powertuner/src/charge_limit.c (without the DAC level)."""
    if stop <= 0 or not usb or capacity <= 0 or capacity > 100 or capacity < floor:
        return 0
    resume = resume if resume > 0 else stop - 5
    resume = min(resume, stop - 1)
    if capacity >= stop:
        return 1
    if capacity <= resume:
        return 0
    return 1 if holding else 0


# ------------------------------------------------------------------ cases
def post(dev, rep, stage=None):
    """After installing: files, libraries, daemons, crash lines."""
    if stage:
        left = [r for _, r, _ in core.plan_install(dev, stage)]
        rep.check(not left, "装机文件与编译产物一致", ", ".join(left[:5]))
        for local, remote in core.stage_files(stage):
            with open(local, "rb") as f:
                if f.read(4) != b"\x7fELF" or remote.endswith(".ko"):
                    continue
            out = dev.out(f"LD_LIBRARY_PATH=/usr/trimui/lib:{posixpath.dirname(remote)}/../lib "
                          f"/lib/ld-linux-aarch64.so.1 --list {dev.q(remote)} 2>&1")
            rep.check("not found" not in out, "动态库依赖 " + posixpath.basename(remote))
    for name in ("powertuner_daemon", "brick_osd", "brick_idle", "usbaudio_daemon"):
        rep.check(dev.sh(f"pidof {name}")[0] == 0, "守护进程在运行 " + name)
    crashes = dev.out("grep -il 'segmentation\\|SIGSEGV\\|SIGABRT\\|caught signal' /tmp/*.log 2>/dev/null; true")
    rep.check(not crashes, "日志里没有崩溃记录", crashes.replace("\n", " "))


def charge(dev, rep):
    """#6: the three levels, the charger bit, persistence and the daemon.sh safety net."""
    if (number(dev, USB) or 0) != 1:
        return rep.add("SKIP", "护电", "需要插着电源")
    cap = number(dev, BATT + "/capacity")
    if cap is None or "charge_stop" not in pt_state(dev):
        return rep.add("SKIP", "护电", "读不到电量或守护进程状态（版本不对？）")
    original = pt_state(dev)["charge_stop"]
    try:
        for stop in (80, 60, 0):
            holding = pt_state(dev).get("charge_hold", 0)
            pt_send(dev, f"charge_limit {stop}")
            want = charge_expected(stop, holding, cap, 1)
            time.sleep(12)  # the daemon looks every 5 s
            st, r19 = pt_state(dev), reg(dev, "19")
            status = (dev.read(BATT + "/status") or "").strip()
            enabled = None if r19 is None else (r19 >> 1) & 1
            rep.check(st.get("charge_stop") == stop and st.get("charge_hold") == want
                      and enabled == (0 if want else 1) and st.get("charge_ok") == 1,
                      f"护电上限 {stop or '关'}", f"电量 {cap}% 应停充={want} 充电位={enabled} 状态={status}")
            if stop and cap < stop:
                rep.add("SKIP", f"停充行为（{stop}%）", f"电量 {cap}% 还没到上限")
        stop = 60 if cap >= 60 else 0
        if not stop:
            return rep.add("SKIP", "重启守护进程与停止兜底", "电量不足 60%")
        pt_send(dev, f"charge_limit {stop}")
        time.sleep(12)
        dev.check(f"sh {PT_SH} restart", "daemon restart", timeout=30)
        time.sleep(12)
        rep.check(pt_state(dev).get("charge_hold") == 1 and (reg(dev, "19") >> 1) & 1 == 0,
                  "守护进程重启后护电保持")
        dev.check(f"sh {PT_SH} stop", "daemon stop", timeout=30)
        rep.check((reg(dev, "19") >> 1) & 1 == 1 and not dev.exists(core.SYS + "/charge_hold.flag"),
                  "停止守护进程后恢复充电")
    finally:
        dev.sh(f"sh {PT_SH} start", timeout=30)
        time.sleep(3)
        pt_send(dev, f"charge_limit {original}")
        time.sleep(7)
        r19 = reg(dev, "19")
        if original == 0:
            rep.check(r19 is not None and r19 & 2, "收尾：护电关回原值且在充电")


def screen_off(dev, rep):
    """#10: screen off with the power key lowers the clock, screen on restores it."""
    dimmed, front = core.screen_state(dev)
    if dimmed or front != "bricktodap":
        return rep.add("SKIP", "息屏降频", f"请先停在亮屏桌面（现在 front={front} dimmed={dimmed}）")
    st = pt_state(dev)
    saved = st.get("eco_mode")
    if saved is None:
        return rep.add("SKIP", "息屏降频", "读不到守护进程状态")
    rep.add("MANUAL" if saved == 0 else "PASS", "掌机保存的息屏省电档", f"eco_mode={saved}（0=关，沿用旧设置）")

    def freq():
        return number(dev, CPU0 + "/scaling_max_freq")

    def cores():
        return dev.out("cat /sys/devices/system/cpu/online")

    before = (freq(), cores())
    pressed = False
    try:
        if saved != 2:
            pt_send(dev, "eco 2")
        core.press(dev, "power", "bricktodap")
        pressed = True
        low = wait_for(lambda: freq() is not None and freq() <= 600000, 8)
        rep.check(low, "息屏后降到均衡档", f"亮屏 {before}，息屏 ({freq()}, '{cores()}')")
    finally:
        if pressed:
            core.press(dev, "power", "bricktodap")
            back = wait_for(lambda: freq() == before[0], 8)
            rep.check(back, "亮屏后频率恢复", f"({freq()}, '{cores()}')")
        if saved != 2:
            pt_send(dev, f"eco {saved}")


def soak(dev, rep, minutes, out_csv, interval=30):
    """Temperature / battery / clock samples: heat with the screen off, long charge hold."""
    rows = ["t_s,temp_mC,capacity,status,charge_bit,max_khz,cpus"]
    start = time.time()
    while time.time() - start < minutes * 60:
        r19 = reg(dev, "19")
        rows.append(",".join(str(v) for v in (
            int(time.time() - start), number(dev, "/sys/class/thermal/thermal_zone0/temp"),
            number(dev, BATT + "/capacity"), (dev.read(BATT + "/status") or "").strip(),
            "" if r19 is None else (r19 >> 1) & 1, number(dev, CPU0 + "/scaling_max_freq"),
            dev.out("cat /sys/devices/system/cpu/online").replace(",", " "))))
        with open(out_csv, "w", encoding="utf-8") as f:
            f.write("\n".join(rows) + "\n")
        time.sleep(interval)
    rep.add("MANUAL", "长时间采样", f"{minutes} 分钟，{len(rows) - 1} 个点，见 {out_csv}")


SLEEP_REGS = ("19", "40", "41", "42", "43", "44", "62")


def sleep_before(dev, rep):
    """#11: remember the PMIC registers on the card before the user picks deep sleep."""
    values = {r: reg(dev, r) for r in SLEEP_REGS}
    values["time"] = int(dev.check("date +%s", "date"))
    dev.put_verified(json.dumps(values).encode(), core.BAK_ROOT + "/devtest-sleep.json")
    rep.add("MANUAL", "深度休眠", "现在长按电源键选「深度休眠」，充着电放 30 分钟以上，不要碰；再按电源键唤醒")


def sleep_after(dev, rep):
    try:
        before = json.loads(dev.read(core.BAK_ROOT + "/devtest-sleep.json") or "")
    except ValueError:
        return rep.add("SKIP", "深度休眠", "没有休眠前记录")
    time.sleep(3)
    diff = [r for r in SLEEP_REGS if reg(dev, r) != before.get(r)]
    rep.check(not set(diff) & {"40", "41", "42", "43", "44"}, "唤醒后中断寄存器已恢复", "变化: " + ",".join(diff))
    log = dev.read("/tmp/brick_deepsleep.log") or ""
    rep.check("PMIC wake mask: saved" in log, "休眠时屏蔽了 PMIC 中断")
    rep.check("Resumed from S3 (rc=0)" in log, "确实进入过 S3")
    wake = [l.split("] ", 1)[-1] for l in log.splitlines() if "wakeup irq" in l or "Resumed" in l]
    minutes = (int(dev.check("date +%s", "date")) - before["time"]) / 60
    rep.add("MANUAL", "唤醒来源", f"记录开始至今 {minutes:.0f} 分钟；{'; '.join(wake)}。中途有没有自己亮屏要你确认")
    dev.put_verified(log.encode(), core.BAK_ROOT + f"/devtest-sleep-{dev.stamp()}.log")


def bt(dev, rep):
    """#9 receiver app. The user opens it and connects a phone; the rest is checked here."""
    print(">>> 请在掌机上打开「蓝牙接收」(3 分钟内)")
    if not wait_for(lambda: dev.exists("/tmp/btaudio_role") and dev.sh("pidof brick_bt")[0] == 0, 180, 2):
        return rep.add("SKIP", "蓝牙接收", "应用没有打开")
    rep.add("PASS", "从图标打开后切到接收角色")
    print(">>> 请用手机配对 / 连接掌机并开始放歌 (3 分钟内)")
    pcms = wait_for(lambda: [l for l in dev.out(f"{BT_CLI} list-pcms 2>/dev/null").splitlines()
                             if "a2dpsnk" in l or "a2dp" in l], 180, 2)
    if not rep.check(pcms, "手机连接并建立音频通道"):
        return
    info = dev.out(f"{BT_CLI} info '{pcms[0]}' 2>/dev/null")
    keys = ("Selected codec", "Sampling", "Rate")
    rep.add("PASS", "编码与采样率", "; ".join(l.strip() for l in info.splitlines() if l.startswith(keys)))
    running = "grep -h hw_ptr /proc/asound/card*/pcm*p/sub*/status 2>/dev/null"
    first = dev.out(running)
    time.sleep(3)
    rep.check(first and dev.out(running) != first, "声音在输出（播放指针前进）")

    mac = pcms[0].split("dev_")[-1][:17]

    def player(prop):
        path = dev.out("dbus-send --system --print-reply --dest=org.bluez / "
                       "org.freedesktop.DBus.ObjectManager.GetManagedObjects 2>/dev/null | "
                       f"grep -o '/org/bluez/hci0/dev_{mac}/player[0-9]*' | head -n 1")
        if not path:
            return ""
        return dev.out(f"dbus-send --system --print-reply --dest=org.bluez {path} "
                       "org.freedesktop.DBus.Properties.Get string:org.bluez.MediaPlayer1 "
                       f"string:{prop} 2>/dev/null | tail -n +2")

    for key, prop, label in (("a", "Status", "A 键暂停/继续"), ("a", "Status", "A 键再按一次"),
                             ("right", "Track", "右键下一首"), ("left", "Track", "左键上一首")):
        old = player(prop)
        if not old:
            rep.add("SKIP", label, "手机没有提供播放器信息")
            continue
        try:
            core.press(dev, key, "brick_bt")
        except core.DevError as e:
            rep.add("SKIP", label, str(e))
            continue
        rep.check(wait_for(lambda: player(prop) != old, 6), label)

    dev.sh("kill -9 $(pidof brick_bt)")
    rep.check(wait_for(lambda: not dev.exists("/tmp/btaudio_role"), 30), "强杀应用后自动切回耳机模式")
    print(">>> 请再打开一次「蓝牙接收」，等画面出来后按正常方式退出 (3 分钟内)")
    if wait_for(lambda: dev.exists("/tmp/btaudio_role"), 120):
        rep.check(wait_for(lambda: not dev.exists("/tmp/btaudio_role"), 120), "正常退出后切回耳机模式")
    else:
        rep.add("SKIP", "正常退出后切回耳机模式", "应用没有再打开")


def dac(dev, rep, minutes):
    """DAC mode while the computer plays (pick 384 kHz on both sides for the crackle check)."""
    print(">>> 请打开 DAC 应用并让电脑开始播放 (3 分钟内)")
    if not wait_for(lambda: dev.sh("pidof brick_dac")[0] == 0 and dev.exists("/proc/asound/UAC2Gadget"), 180, 2):
        return rep.add("SKIP", "DAC 播放", "应用或声卡没有出现")
    status = "cat /proc/asound/card*/pcm*p/sub*/status 2>/dev/null"
    stalls = xruns = samples = 0
    last = ""
    end = time.time() + minutes * 60
    while time.time() < end:
        now = dev.out(status)
        ptr = " ".join(l for l in now.splitlines() if l.startswith("hw_ptr"))
        xruns += "XRUN" in now
        stalls += not ptr or ptr == last
        last = ptr
        samples += 1
        time.sleep(2)
    rep.check(samples and not stalls and not xruns, f"DAC 连续播放 {minutes} 分钟", f"停顿 {stalls} 欠载 {xruns}")
    errors = dev.out("grep -ci 'xrun\\|underrun\\|overrun' /tmp/brick_dac.log 2>/dev/null; true")
    rep.add("MANUAL", "DAC 日志里的欠载行数", errors or "0")


def background(dev, rep):
    """Playback keeps going when a player is sent to the background (never tested on device)."""
    ptr = "grep -h hw_ptr /proc/asound/card*/pcm*p/sub*/status 2>/dev/null"

    def advancing():
        a = dev.out(ptr)
        time.sleep(2)
        return bool(a) and dev.out(ptr) != a

    print(">>> 请在 Sonata 里放一首歌 (2 分钟内)")
    if not wait_for(lambda: core.screen_state(dev)[1] == "vibe" and advancing(), 120):
        return rep.add("SKIP", "后台播放", "没有检测到 Sonata 在播放")
    print(">>> 现在按 START 回到桌面")
    if not wait_for(lambda: core.screen_state(dev)[1] == "bricktodap", 120):
        return rep.add("SKIP", "后台播放", "没有回到桌面")
    rep.check(advancing(), "切到后台后继续播放")

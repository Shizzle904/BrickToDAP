"""Lowest clock and core count that play each setup without underruns with the panel off.

    python tools/devtest/screenoff.py pcm     built-in output, nothing to plug in (about 12 min)
    python tools/devtest/screenoff.py dsd     USB DAC plugged in (about 20 min, estimate)
    python tools/devtest/screenoff.py bt      Bluetooth headphones connected (about 8 min, estimate)

An isolated Sonata plays generated tones from /tmp; the user's library and settings are not touched.
The powertuner daemon is stopped for the run so that this script is the only one setting the clock
(stock voltage). Everything is put back afterwards, and a watchdog on the device does the same if
the connection is lost. Nothing may be playing when it starts.

Do not inject keys while the desktop is stopped (kill -STOP): the stopped process still receives them,
queues them and acts on all of them after kill -CONT, which can open an app and resume the user's
music. This script still does that; until it is changed, after a run check that no player has been
opened (pidof vibe kikoeru) before calling the handheld free. ALSA card numbers can swap after a
reboot, so the amixer -c0 / -c1 calls here need checking against /proc/asound/cards.
"""
import argparse
import io
import math
import os
import re
import struct
import sys
import subprocess
import tempfile
import time
import wave

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import core  # noqa: E402
from cases import CPU0, PT_SH, pt_send, pt_state  # noqa: E402

OPP = (408000, 600000, 816000, 1008000, 1200000, 1416000, 1608000, 1800000, 2000000)
T = "/tmp/screenoff"
APP = core.SD + "/Apps/SonataBrick"
CONF = core.SYS + "/power.conf"
INPUT_CONF = core.SYS + "/input.conf"
CPUS = "/sys/devices/system/cpu"
MIN_CORES = 2
USB_VOLUME = "amixer -c1 cset name='PCM Playback Volume'"  # a DAC may be on somebody's ears
RUN_S, SOAK_S, SETTLE_S = 40, 60, 6

# name, os_out, os_filter (os_engine.h), source rate, bits, starting clock, cores (the adaptive table)
PCM = (
    ("原始 44.1k", 0, 5, 44100, 16, 408000, 2),
    ("PCM SoXR 44.1k", 1, 5, 44100, 16, 408000, 2),
    ("PCM 131K 44.1k", 1, 10, 44100, 16, 408000, 2),
    ("PCM Gauss 44.1k", 1, 9, 44100, 16, 600000, 2),
    ("原始 192k", 0, 5, 192000, 24, 816000, 2),
)
DSD = (  # filter 11: the direct path the DSD presets use
    ("DSD64 直通", 2, 11, 44100, 16, 816000, 3),
    ("DSD64-EC 直通", 3, 11, 44100, 16, 1008000, 3),
    ("DSD128 直通", 4, 11, 44100, 16, 1200000, 3),
    ("DSD128-EC 直通", 5, 11, 44100, 16, 1608000, 3),
    ("DSD256 直通", 6, 11, 44100, 16, 2000000, 4),
)


BT = (
    ("蓝牙 原始 44.1k", 0, 5, 44100, 16, 600000, 2),
    ("蓝牙 PCM SoXR 44.1k", 1, 5, 44100, 16, 600000, 2),
    ("蓝牙 原始 192k", 0, 5, 192000, 24, 816000, 2),
)


def search(passes, start_khz, start_cores):
    """(khz, cores) with the lowest clock, then the fewest cores, that passes; None if nothing does.
    Goes up from the start while it fails, then down while it still passes."""
    i = OPP.index(start_khz)
    while not passes(OPP[i], start_cores):
        i += 1
        if i == len(OPP):
            return None
    if OPP[i] == start_khz:
        while i > 0 and passes(OPP[i - 1], start_cores):
            i -= 1
    cores = start_cores
    while cores > MIN_CORES and passes(OPP[i], cores - 1):
        cores -= 1
    return OPP[i], cores


def underruns(log):
    return sum(int(n) for n in re.findall(r"underruns=(\d+)", log or ""))


def tone(rate, bits, seconds):
    """A quiet (-60 dBFS) 1 kHz stereo sine."""
    amp = (2 ** (bits - 1) - 1) / 1000.0
    period = bytearray()
    for n in range(rate // 100):
        v = int(amp * math.sin(2 * math.pi * 1000 * n / rate))
        period += struct.pack("<i", v)[: bits // 8] * 2
    out = io.BytesIO()
    with wave.open(out, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(bits // 8)
        w.setframerate(rate)
        w.writeframes(bytes(period) * (100 * seconds))
    return out.getvalue()


def set_clock(dev, khz, cores):
    on = " ".join(f"echo {int(i < cores)} > {CPUS}/cpu{i}/online;" for i in range(1, 4))
    p = CPU0
    dev.check(f"{on} echo 408000 > {p}/scaling_min_freq; echo {khz} > {p}/scaling_max_freq; "
              f"echo {khz} > {p}/scaling_min_freq", "set clock")


def clock_is(dev, khz, cores):
    got = dev.out(f"cat {CPU0}/scaling_cur_freq {CPUS}/cpu[1-3]/online; pidof powertuner_daemon; true").split()
    return got[:1] == [str(khz)] and got[1:4].count("1") == cores - 1 and len(got) == 4


def backlight(dev):
    got = re.search(r"backlight\(\s*(\d+)\)", dev.out("grep backlight /sys/class/disp/disp/attr/sys; true"))
    return int(got.group(1)) if got else None


def tracks_started(log):
    return log.count("] track: ")


def bt_position(dev):
    got = re.search(r'"position_ms":(\d+)', dev.read("/tmp/vibe_state.json") or "")
    return int(got.group(1)) if got else None


def playing(dev, by_position=False):
    if by_position:  # Bluetooth and direct USB DSD have no ALSA hw_ptr to watch
        first = bt_position(dev)
        time.sleep(1.5)
        return first is not None and bt_position(dev) != first
    cmd = "grep -h hw_ptr /proc/asound/card*/pcm*p/sub*/status 2>/dev/null"
    first = dev.out(cmd)
    time.sleep(1.5)
    return bool(first) and dev.out(cmd) != first


class Player:
    """The isolated Sonata of one setup."""

    def __init__(self, dev, base_cfg):
        self.dev, self.base = dev, base_cfg

    def stop(self):
        self.dev.sh(f"p=$(cat {T}/pid 2>/dev/null) && kill $p 2>/dev/null; sleep 2; rm -f {T}/pid /tmp/vibe.ui")

    def start(self, os_out, os_filter, track, usb):
        self.stop()
        own = {"usb_link_enabled": int(usb), "os_out_mode": os_out, "os_filter": os_filter, "os_mult": 2, "cpu_mode": 0, "eco_mode": 0,
               "keep_awake": 1, "led": 0, "lrc_view": 0}
        kept = [l for l in self.base.splitlines() if l.split("=")[0] not in own]
        cfg = "\n".join(kept + [f"{k}={v}" for k, v in own.items()]) + "\n"
        self.dev.put_verified(cfg.encode(), f"{T}/app/settings.cfg")
        resume = f"kind=1\nshuffle=0\nrepeat=1\npos=0.0\npath={track}\nplaylist=\nfolder=\n"
        self.dev.put_verified(resume.encode(), f"{T}/app/resume.cfg")
        self.dev.check(
            f"cd {T}/app && rm -f audio.log audio.log.old && touch /tmp/vibe.ui && "
            f"export LD_LIBRARY_PATH=/usr/trimui/lib:{APP}/lib SDL_NOMOUSE=1 BRICK_FONT_DIR={core.SD}/System/fonts "
            f"BRICK_THEME_DIR={core.SYS}/themes BRICK_CONFIG_DIR={T}/cfg MUSIC_DIR={track.rsplit('/', 1)[0]}; "
            f"{APP}/vibe > app.log 2>&1 < /dev/null & echo $! > {T}/pid", "start test player")
        time.sleep(6)

    def log(self):
        return self.dev.read(f"{T}/app/audio.log") or ""


def measure(dev, player, khz, cores, seconds, by_position=False):
    """True = played the whole time, screen off, without an underrun at exactly this clock."""
    set_clock(dev, khz, cores)
    time.sleep(SETTLE_S)
    for _ in range(3):
        log = player.log()
        started, before = tracks_started(log), underruns(log)
        ok = playing(dev, by_position)
        end = time.time() + seconds
        while ok and time.time() < end:
            time.sleep(8)
            if not clock_is(dev, khz, cores):
                raise core.DevError(f"something else changed the clock during {khz // 1000} MHz x {cores}")
            if backlight(dev) != 0:
                raise core.DevError("屏幕亮了，熄屏数据不可信")
            ok = playing(dev, by_position) and underruns(player.log()) == before
        time.sleep(3)  # the player logs a track change just after the underrun it causes
        log = player.log()
        if tracks_started(log) != started:
            print(f"    {khz // 1000:4d} MHz x {cores}: 测量中换曲，重测", flush=True)
            continue
        lost = underruns(log) - before
        print(f"    {khz // 1000:4d} MHz x {cores}: {'通过' if ok and not lost else f'断音 {lost}'}", flush=True)
        return ok and not lost
    raise core.DevError("连续三次在测量中换曲")


def on_card(dev, card):
    return "RUNNING" in dev.out(f"cat /proc/asound/card{card}/pcm0p/sub0/status 2>/dev/null; true")


def screen_hash(dev):
    return dev.out("Y=$(cut -d, -f2 /sys/class/graphics/fb0/pan); "
                   "dd if=/dev/fb0 bs=4096 skip=${Y:-0} count=768 2>/dev/null | md5sum")


def desktop_answers(dev):
    """MENU must change the picture; B closes the menu again."""
    before = screen_hash(dev)
    core.press(dev, "menu", "bricktodap")
    time.sleep(2)
    if screen_hash(dev) == before:
        return False
    core.press(dev, "b", "bricktodap")
    time.sleep(2)
    return True


def wake_desktop(dev):
    """A desktop that was paused can come back believing the screen is off: it then ignores every key
    until the power key, which looks like a hang."""
    time.sleep(3)
    if not desktop_answers(dev):
        core.press(dev, "power", "bricktodap")
        time.sleep(3)
        if not desktop_answers(dev):
            raise core.DevError("桌面按键没有反应，请看一下掌机")
        print("桌面停在熄屏状态，已用电源键唤醒")
    shot = os.path.join(tempfile.gettempdir(), "screenoff-desktop.png")
    subprocess.run([sys.executable, os.path.join("scripts", "brickdbg.py"), "shot", shot], check=False)
    print(f"桌面按键有反应，截图：{shot}")


def routed(dev, usb, bt):
    """Is the sound going where this run means it to?"""
    if bt:
        routes = re.findall(r"SDL driver=.*? route=(\d+)", dev.read(f"{T}/app/app.log") or "")
        return bool(routes) and routes[-1] == "3"
    if usb:  # the player drives the DAC itself, taking it away from ALSA
        return "[USB-DSD] Opened" in (dev.read(f"{T}/app/app.log") or "") or on_card(dev, 1)
    return on_card(dev, 0)


def run(dev, setups, usb, bt=False):
    if playing(dev):
        raise core.DevError("掌机正在放声音，先停下再测")
    if dev.sh("pidof vibe kikoeru jellyfin brick_dac >/dev/null")[0] == 0:
        raise core.DevError("请先退出播放器，停在 BrickToDAP 桌面")
    desk = dev.out("pidof bricktodap").split()
    if not desk:
        raise core.DevError("BrickToDAP 桌面没有在运行")
    desk = desk[0]
    volume = dev.out("amixer -c0 cget name='digital volume' | sed -n 's/.*: values=//p'")
    usb_volume = dev.out("amixer -c1 cget name='PCM Playback Volume' 2>/dev/null | sed -n 's/.*: values=//p'; true")
    if usb and not usb_volume:
        raise core.DevError("没有检测到小尾巴")
    conf = dev.read(CONF)
    base = dev.read(f"{APP}/settings.cfg") or ""
    buttons = (dev.read(f"{APP}/buttons.ini") or "") + "\naudio_log=1\n"
    idle = dev.out("pidof brick_idle; true")  # it would dim the panel on its own
    keys = dev.read(INPUT_CONF)
    if conf is None or keys is None:
        raise core.DevError("读不到电源或按键设置")
    restore = (f"cp {T}/power.conf.orig {CONF}; cp {T}/input.conf.orig {INPUT_CONF}; sh {PT_SH} restart; "
               f"kill -CONT {desk} {idle}; amixer -c0 cset name='digital volume' {volume} >/dev/null")
    if usb_volume:
        restore += f"; {USB_VOLUME} {usb_volume} >/dev/null"
    results = []
    dog = None
    dark = False
    player = Player(dev, base)
    try:
        dev.mkdir(f"{T}/app")
        dev.mkdir(f"{T}/cfg")
        dev.put_verified(buttons.encode(), f"{T}/app/buttons.ini")
        dev.put_verified(conf.encode(), f"{T}/power.conf.orig")
        dev.put_verified(keys.encode(), f"{T}/input.conf.orig")
        tracks = {}
        for rate, bits, secs in sorted({(s[3], s[4], 150 if s[3] > 48000 else 360) for s in setups}):
            tracks[rate] = f"{T}/music/tone{rate}/tone.wav"
            dev.put_verified(tone(rate, bits, secs), tracks[rate])
        dog = dev.out(f"(sleep 3600; {restore}) >/dev/null 2>&1 < /dev/null & echo $!")
        dev.check(f"kill -STOP {desk} {idle}; amixer -c0 cset name='digital volume' 0 >/dev/null", "pause desktop, mute")
        if usb_volume:
            dev.check(f"{USB_VOLUME} 40 >/dev/null", "lower the DAC volume")
        # The stopped desktop still holds the power key, so F1 turns the panel off and SELECT wakes it
        f1 = re.sub(r"(?m)^f1_action\s*=.*$", "f1_action = screen_off", keys)
        dev.put_verified(f1.encode(), INPUT_CONF)
        pt_send(dev, "tune 0")  # stock clock and voltage before the daemon goes away
        time.sleep(2)
        dev.check(f"sh {PT_SH} stop", "stop daemon", timeout=30)
        for name, os_out, os_filter, rate, bits, khz, cores in setups:
            print(f">>> {name}", flush=True)
            set_clock(dev, 2000000, 4)
            player.start(os_out, os_filter, tracks[rate], usb)
            core.press(dev, "start", "vibe")
            time.sleep(4)
            mode = re.findall(r"track plan: .*? mode=(\d+)", dev.read(f"{T}/app/app.log") or "")
            if not playing(dev, bt or usb) or not routed(dev, usb, bt) or not mode or int(mode[-1]) != os_out:
                results.append((name, f"跳过：没有按这个组合播放（mode={mode[-1:] or '无'}）"))
                continue
            core.press(dev, "f1", "vibe")
            dark = True
            time.sleep(2)
            if backlight(dev) != 0:
                raise core.DevError(f"屏幕没有熄灭（背光 {backlight(dev)}）")
            found = search(lambda k, c: measure(dev, player, k, c, RUN_S, bt or usb), khz, cores)
            while found and not measure(dev, player, found[0], found[1], SOAK_S, bt or usb):
                up = OPP.index(found[0]) + 1
                found = (OPP[up], found[1]) if up < len(OPP) else None
            results.append((name, f"{found[0] // 1000} MHz x {found[1]}（表内起点 {khz // 1000} x {cores}）"
                            if found else "最高频仍断音"))
            core.press(dev, "select", "vibe")
            dark = False
    finally:
        # Each step on its own: a failure in one must not leave the daemon or the desktop stopped
        steps = [lambda: core.press(dev, "select", "vibe")] if dark else []  # wake while the player runs
        steps += [player.stop, lambda: set_clock(dev, 2000000, 4), lambda: dev.check(restore, "restore", timeout=60),
                  lambda: wake_desktop(dev)]
        for step in steps:
            try:
                step()
            except core.DevError as e:
                print(f"收尾时出错: {e}")
        if dog:
            dev.sh(f"kill {int(dog)} 2>/dev/null")
        for name, value in results:
            print(f"{name}: {value}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("what", choices=("pcm", "dsd", "bt"))
    what = ap.parse_args().what
    run(core.SshDevice(), {"pcm": PCM, "dsd": DSD, "bt": BT}[what], what == "dsd", what == "bt")


if __name__ == "__main__":
    main()

"""Adaptive clock cases. Each one leaves power.conf as it found it."""
import contextlib
import time

import core
from cases import CPU0, PT_SH, number, pt_send, pt_state, wait_for

CONF = core.SYS + "/power.conf"
SOUND = core.SYS + "/sound.cfg"
OPP = (408000, 600000, 816000, 1008000, 1200000, 1416000, 1608000, 1800000, 2000000)
# (label, os_out values of os_engine.h)
COMBOS = (("原始", (0,)), ("PCM", (1,)), ("DSD64", (2, 3)), ("DSD128", (4, 5)), ("DSD256", (6,)))


@contextlib.contextmanager
def power_settings(dev, rep):
    """Puts power.conf back and restarts the daemon so it reads it again."""
    old = dev.read(CONF)
    try:
        yield
    finally:
        if old is None:
            pt_send(dev, "adaptive 0")
        else:
            dev.put_verified(old.encode(), CONF)
            dev.check(f"sh {PT_SH} restart", "daemon restart", timeout=30)
        rep.check(dev.read(CONF) == old or old is None, "收尾：电源设置恢复原样")


def ready(dev, rep, name):
    if "adaptive" not in pt_state(dev):
        rep.add("SKIP", name, "守护进程不是带自适应的版本")
        return False
    return True


def lower_opp(khz):
    below = [v for v in OPP if v < khz]
    return below[-1] if below else None


def os_out(dev):
    for line in (dev.read(SOUND) or "").splitlines():
        if line.startswith("os_out="):
            return int(line[7:])
    return None


def pid_of(dev, name):
    got = dev.out(f"pidof {name}").split()
    return int(got[0]) if got else None


def playing(dev):
    ptr = "grep -h hw_ptr /proc/asound/card*/pcm*p/sub*/status 2>/dev/null"
    first = dev.out(ptr)
    time.sleep(1.5)
    return bool(first) and dev.out(ptr) != first


def watch(dev, seconds, step=5):
    """Plays on for a while: (new underruns, [(ad_khz, ad_cores, cur_khz)], stopped samples)."""
    start = pt_state(dev).get("xruns", 0)
    seen, stopped = [], 0
    end = time.time() + seconds
    while time.time() < end:
        stopped += not playing(dev)
        st = pt_state(dev)
        seen.append((st.get("ad_khz"), st.get("ad_cores"), number(dev, CPU0 + "/scaling_cur_freq")))
        time.sleep(step)
    return pt_state(dev).get("xruns", 0) - start, seen, stopped


def load(dev, rep, minutes):
    """Items 1 and 2: every output mode at the suggested clock, then one step lower."""
    if not ready(dev, rep, "自适应负载"):
        return
    with power_settings(dev, rep):
        pt_send(dev, "adaptive 1")
        for label, values in COMBOS:
            print(f">>> Sonata：单曲循环 44.1k 测试曲，音效面板超采样输出选 {label} (3 分钟内)")
            if not wait_for(lambda: os_out(dev) in values and pid_of(dev, "vibe") and playing(dev), 180, 3):
                rep.add("SKIP", f"{label} 建议档", "没有检测到这个组合在播放")
                continue
            time.sleep(10)  # track-change boost and the 5 s step down
            st = pt_state(dev)
            if not st.get("ad_active"):
                rep.add("SKIP", f"{label} 建议档", "自适应没有接管：检查应用里是否手动选了 CPU 模式")
                continue
            khz, cores = st["ad_khz"], st["ad_cores"]
            lost, seen, stopped = watch(dev, minutes * 60)
            rep.check(lost == 0 and not stopped, f"{label} 建议档 {minutes} 分钟",
                      f"{khz // 1000}MHz×{cores} 断音+{lost} 停顿{stopped} 期间档位 {sorted({s[0] for s in seen})}")
            low = lower_opp(khz)
            if not low:
                rep.add("SKIP", f"{label} 低一档", "已经是最低档")
                continue
            pid = pid_of(dev, "vibe")
            try:
                pt_send(dev, f"app_tune {low} {cores} 0 {pid}")
                time.sleep(3)
                lost, seen, stopped = watch(dev, minutes * 60)
                rep.add("MANUAL", f"{label} 低一档（只记录余量）",
                        f"{low // 1000}MHz×{cores} 实际 {sorted({s[2] for s in seen})} 断音+{lost} 停顿{stopped}")
            finally:
                pt_send(dev, f"app_tune 0 0 0 {pid}")


def tracks(dev, rep, minutes):
    """Item 3: track changes are sent by the script; seeking and filters are the user's part."""
    if not ready(dev, rep, "切歌与长滤波"):
        return
    with power_settings(dev, rep):
        pt_send(dev, "adaptive 1")
        print(">>> Sonata 放一个含 44.1k / 96k / 192k / DSD 的队列；期间请自己跳几次进度，换 131K 和 65K 滤波")
        if not wait_for(lambda: pid_of(dev, "vibe") and playing(dev), 180, 3):
            return rep.add("SKIP", "切歌与长滤波", "没有在播放")
        start = pt_state(dev).get("xruns", 0)
        end = time.time() + minutes * 60
        sent = 0
        while time.time() < end:
            time.sleep(20)
            dev.check("pidof vibe >/dev/null && echo next > /tmp/vibe.ctl", "next", timeout=10)
            sent += 1
        lost = pt_state(dev).get("xruns", 0) - start
        rep.check(lost == 0 and playing(dev), "切歌、跳进度、长滤波无断音", f"自动切歌 {sent} 次，断音+{lost}")


def screen(dev, rep):
    """Item 4: lit >= 600 MHz, dim and off may reach 408; up at once, down after about 5 s."""
    if not ready(dev, rep, "亮暗熄屏档位"):
        return
    dimmed, front = core.screen_state(dev)
    if dimmed or front != "bricktodap" or playing(dev):
        return rep.add("SKIP", "亮暗熄屏档位", "请停在亮屏桌面且不放歌")

    def khz():
        return pt_state(dev).get("ad_khz", 0)

    with power_settings(dev, rep):
        pt_send(dev, "adaptive 1")
        time.sleep(8)
        rep.check(khz() >= 600000, "亮屏不低于 600 MHz", f"{khz()}")
        core.press(dev, "power", "bricktodap")
        try:
            t0 = time.time()
            down = wait_for(lambda: khz() == 408000, 15, 0.5)
            took = time.time() - t0
            rep.check(down and 3.5 <= took <= 10, "熄屏约 5 秒后降到 408 MHz", f"{took:.1f}s")
        finally:
            core.press(dev, "power", "bricktodap")
            t0 = time.time()
            up = wait_for(lambda: khz() >= 600000, 5, 0.3)
            rep.check(up, "亮屏后立即升频", f"{time.time() - t0:.1f}s")
        print(">>> 请让桌面进入暗屏（闲置或暗屏键）(5 分钟内)")
        if wait_for(lambda: core.screen_state(dev)[0], 300, 2):
            rep.check(wait_for(lambda: khz() == 408000, 12, 0.5), "暗屏可降到 408 MHz", f"{khz()}")
            print(">>> 请按一下键退出暗屏")
            rep.check(wait_for(lambda: khz() >= 600000, 60, 0.5), "退出暗屏后升频")
        else:
            rep.add("SKIP", "暗屏档位", "没有进入暗屏")


def release(dev, rep):
    """Item 5: a killed player or a game gives the CPU back to the preset."""
    if not ready(dev, rep, "退出接管"):
        return
    with power_settings(dev, rep):
        pt_send(dev, "adaptive 0")
        time.sleep(3)
        preset_max = number(dev, CPU0 + "/scaling_max_freq")
        pt_send(dev, "adaptive 1")
        print(">>> 请在 Sonata 里放歌，停在播放页 (2 分钟内)")
        if not wait_for(lambda: playing(dev) and pt_state(dev).get("ad_active") == 1, 120):
            return rep.add("SKIP", "杀掉播放器后回到原预设", "自适应没有接管")
        dev.check("kill -9 $(pidof vibe)", "kill vibe")
        t0 = time.time()
        back = wait_for(lambda: pt_state(dev).get("ad_active") == 0
                        and number(dev, CPU0 + "/scaling_max_freq") == preset_max, 10, 0.3)
        took = time.time() - t0
        rep.check(back and took <= 3, "杀掉播放器后回到原预设", f"{took:.1f}s（含 SSH 往返）")
        print(">>> 请启动一个游戏，进到游戏画面 (3 分钟内)")
        gone = wait_for(lambda: dev.sh("pidof retroarch")[0] == 0, 180, 1)
        if not gone:
            return rep.add("SKIP", "切到游戏后回到原预设", "没有检测到 retroarch")
        rep.check(wait_for(lambda: pt_state(dev).get("ad_active") == 0, 5, 0.3), "切到游戏后回到原预设")


def off_stays(dev, rep):
    """Item 6: picking any preset switches adaptive off, also after a daemon restart."""
    if not ready(dev, rep, "改选预设后关闭"):
        return
    with power_settings(dev, rep):
        pt_send(dev, "adaptive 1")
        time.sleep(2)
        rep.check(pt_state(dev).get("adaptive") == 1, "自适应能打开")
        pt_send(dev, f"tune {pt_state(dev).get('preset', 0)}")
        time.sleep(2)
        rep.check(pt_state(dev).get("adaptive") == 0, "改选预设后关闭")
        dev.check(f"sh {PT_SH} restart", "daemon restart", timeout=30)
        time.sleep(6)
        rep.check(pt_state(dev).get("adaptive") == 0, "重启守护进程后仍是关闭")


def jellyfin(dev, rep):
    """Item 7: video runs at 1608 MHz x 4, lit and with the panel off."""
    if not ready(dev, rep, "Jellyfin 档位"):
        return

    def full():
        st = pt_state(dev)
        return st.get("ad_khz") == 1608000 and st.get("ad_cores") == 4

    with power_settings(dev, rep):
        pt_send(dev, "adaptive 1")
        print(">>> 请用 Jellyfin 播放一个视频 (3 分钟内)")
        if not wait_for(lambda: pid_of(dev, "jellyfin") and playing(dev), 180, 3):
            return rep.add("SKIP", "Jellyfin 档位", "没有在播放")
        time.sleep(8)
        rep.check(all(full() and not time.sleep(5) for _ in range(12)), "播放中 1608 MHz × 4 核（1 分钟）")
        print(">>> 请短按电源键熄屏，1 分钟后再唤醒")
        time.sleep(15)
        rep.check(all(full() and not time.sleep(5) for _ in range(6)), "熄屏播放保持 1608 MHz × 4 核")
        rep.add("MANUAL", "Jellyfin 是否卡顿", "Jellyfin 不上报断音次数，要看和听")

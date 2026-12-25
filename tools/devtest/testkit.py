#!/usr/bin/env python3
"""One-command test sessions on the handheld. Connection settings are those of scripts/brickdbg.py.

  python tools/devtest/testkit.py enter [--minutes 60]   check, back up, keep awake, cover, mute
  python tools/devtest/testkit.py player <os_out> <os_filter>   isolated Sonata playing a quiet tone
  python tools/devtest/testkit.py player stop
  python tools/devtest/testkit.py soak direct:6:11:10 soxr:6:5:90   name:os_out:os_filter:minutes
  python tools/devtest/testkit.py watch                  follow a soak, return on trouble or progress
  python tools/devtest/testkit.py status | exit

The restore runs on the handheld (guard.sh): it happens on `exit`, when the time is up, when
SELECT + START is held on the cover, or when a soak ends, even if this computer is gone.
"""
import argparse
import os
import shlex
import sys
import time
import types

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "..", "scripts"))
import core  # noqa: E402

KIT = "/tmp/brickkit"
GUARD = KIT + "/guard.sh"


def lf_bytes(path):
    with open(path, "rb") as f:
        data = f.read()
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    return data.replace(b"\r\n", b"\n")


def guard(dev, *args, timeout=120):
    """(return code, output) of one guard.sh command, uploading the script first."""
    data = lf_bytes(os.path.join(HERE, "guard.sh"))
    if dev.read(GUARD) != data.decode("utf-8"):
        dev.put_verified(data, GUARD)
    rc, out = dev.sh("sh " + dev.q(GUARD) + " " + " ".join(shlex.quote(str(a)) for a in args), timeout=timeout)
    return rc, out.decode("utf-8", "replace")


def push_cover(dev, minutes, grab):
    """Uses `brickdbg banner` when this checkout has it; otherwise whatever is already on the handheld."""
    push = getattr(dev.dbg, "banner_push", None)
    if not push or dev.sh("pidof testbanner >/dev/null")[0] == 0:  # another test's cover: leave its files
        return
    try:
        push(dev.client, types.SimpleNamespace(lang="auto", minutes=minutes, no_grab=not grab, title=None))
    except SystemExit as e:
        print(f"没有挂上提示画面：{e}")


def upload_tone(dev, seconds=300):
    import screenoff
    dev.put_verified(screenoff.tone(44100, 16, seconds), KIT + "/music/tone.wav")


def parse_phase(spec):
    parts = spec.split(":")
    if len(parts) != 4 or not parts[0].replace("-", "").isalnum() or not all(p.isdigit() for p in parts[1:]):
        raise core.DevError(f"阶段写法是 名称:os_out:os_filter:分钟，收到 {spec!r}")
    return parts[0], int(parts[1]), int(parts[2]), int(parts[3])


def clock(epoch):
    """The handheld's time zone is not ours: samples carry epoch seconds, shown in this PC's time."""
    return time.strftime("%H:%M", time.localtime(epoch))


def judge(rows, events, seen):
    """Why the watch should return now, or None. `seen` carries what earlier polls saw."""
    for line in events[seen.get("events", 0):]:
        for mark in ("all phases finished", " stop:", "PLAYER EXITED", "SKIPPED", "time is up", "stop asked for"):
            if mark in line:
                seen["events"] = len(events)
                return "EVENT" + line[line.find(" "):]
    seen["events"] = len(events)
    if len(rows) <= seen.get("rows", 0):
        return "记录没有增长" if seen.get("rows") else None
    for row in rows[seen.get("rows", 0):]:
        epoch, phase, _, under, _, _, temp, cap, light = row.split(",")
        if phase != seen.get("phase"):
            seen["phase"], seen["under"] = phase, int(under)
        if cap:
            seen.setdefault("cap", int(cap))
        if int(under) - seen["under"] > 10:
            return f"断音 {under} 次（{phase}，{clock(int(epoch))}）"
        if light not in ("", "0"):
            return f"屏幕亮着（{clock(int(epoch))}）"
        if temp and int(temp) >= 70000:
            return f"温度 {int(temp) // 1000}°C（{clock(int(epoch))}）"
        if cap and int(cap) <= seen["cap"] - 4:
            was, seen["cap"] = seen["cap"], int(cap)
            return f"电量从 {was}% 降到 {cap}%"
    seen["rows"] = len(rows)
    return None


def watch(dev, every, report, out_dir):
    bak = dev.read(core.BAK_ROOT + "/kit-active") or dev.read(KIT + "/session/bak")
    if not bak:
        raise core.DevError("没有正在进行的测试")
    bak = bak.strip()
    local = os.path.join(out_dir, os.path.basename(bak))
    os.makedirs(local, exist_ok=True)
    seen, started, failures, why, rows = {}, time.time(), 0, None, []
    while not why:
        try:
            texts = {n: dev.read(f"{bak}/{n}") or "" for n in ("events.log", "monitor.csv")}
            failures = 0
        except Exception as e:  # any transport error: count it, reconnect
            failures += 1
            if failures >= 3:
                why = f"连不上掌机（{e}）"
                break
            time.sleep(60)
            try:
                dev = core.SshDevice()
            except Exception:
                pass
            continue
        for name, text in texts.items():
            with open(os.path.join(local, name), "w", encoding="utf-8", newline="\n") as f:
                f.write(text)
        rows = texts["monitor.csv"].splitlines()[1:]
        why = judge(rows, texts["events.log"].splitlines(), seen)
        if not why and time.time() - started >= report * 60:
            why = "例行报告"
        if not why:
            time.sleep(every)
    print("原因:", why)
    if rows:
        print("最新:", clock(int(rows[-1].split(",")[0])), rows[-1])
    print("记录:", local)


def records_dir():
    """local/test-records of the main checkout, so records outlive a temporary worktree."""
    import subprocess
    root = os.path.abspath(os.path.join(HERE, "..", ".."))
    got = subprocess.run(["git", "-C", root, "rev-parse", "--path-format=absolute", "--git-common-dir"],
                         capture_output=True, text=True).stdout.strip()
    if got.endswith(".git"):
        root = os.path.dirname(got)
    return os.path.join(root, "local", "test-records")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = ap.add_subparsers(dest="command", required=True)
    p = s.add_parser("enter")
    p.add_argument("--minutes", type=int, default=60, help="restores by itself after this long")
    p.add_argument("--no-mute", action="store_true")
    p.add_argument("--no-cover", action="store_true")
    p.add_argument("--no-grab", action="store_true", help="leave the keys usable, for tests that inject them")
    p = s.add_parser("player"); p.add_argument("os_out"); p.add_argument("os_filter", nargs="?", type=int)
    p = s.add_parser("soak"); p.add_argument("phases", nargs="+")
    p = s.add_parser("watch")
    p.add_argument("--every", type=int, default=300, help="seconds between polls")
    p.add_argument("--report", type=int, default=30, help="return after this many minutes anyway")
    s.add_parser("status"); s.add_parser("exit")
    a = ap.parse_args()
    try:
        dev = core.SshDevice()
        if a.command == "enter":
            if not a.no_cover:
                push_cover(dev, a.minutes, not a.no_grab)
            rc, out = guard(dev, "enter", a.minutes, int(not a.no_mute), int(not a.no_cover), int(not a.no_grab))
        elif a.command == "player" and a.os_out == "stop":
            rc, out = guard(dev, "player-stop")
        elif a.command == "player":
            if a.os_filter is None:
                ap.error("player <os_out> <os_filter>")
            upload_tone(dev)
            rc, out = guard(dev, "player-start", int(a.os_out), a.os_filter)
        elif a.command == "soak":
            total = sum(parse_phase(x)[3] for x in a.phases)
            upload_tone(dev)
            # the watchdog's deadline covers the whole run plus the player starts
            minutes = total + 2 * len(a.phases) + 5
            push_cover(dev, minutes, True)
            rc, out = guard(dev, "enter", minutes, 1, 1, 1)
            if not rc:
                print(out, end="")
                args = " ".join(shlex.quote(x) for x in a.phases)
                dev.check(f"(trap '' HUP; exec sh {dev.q(GUARD)} soak {args}) > {KIT}/soak.log 2>&1 < /dev/null &",
                          "start soak")
                out = f"长测在掌机上运行，约 {minutes} 分钟。用 watch 跟踪。\n"
        elif a.command == "watch":
            watch(dev, a.every, a.report, records_dir())
            return 0
        else:
            rc, out = guard(dev, a.command)
        paused = "desktop-was-paused" in out
        print(out.replace("desktop-was-paused\n", ""), end="")
        if a.command == "exit" and paused:
            import screenoff
            screenoff.wake_desktop(dev)
        return rc
    except core.DevError as e:
        print("ERROR:", e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())

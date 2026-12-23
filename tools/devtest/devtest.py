#!/usr/bin/env python3
"""On-device test run for BrickToDAP. Connection settings are the ones of scripts/brickdbg.py.

  python tools/devtest/devtest.py plan     <stage>   what an install would change (read only)
  python tools/devtest/devtest.py snapshot           save settings and playback state on the card
  python tools/devtest/devtest.py install  <stage>   verified backup, then install
  python tools/devtest/devtest.py run      post|charge|screen-off|bt|dac|background|
                                           sleep-before|sleep-after|soak  [--stage D] [--minutes N]
  python tools/devtest/devtest.py shot     <name>    screenshot into the report folder
  python tools/devtest/devtest.py restore  <snap>    put changed settings back
  python tools/devtest/devtest.py rollback <backup>  put the previous files back

<stage> is a directory with BrickToDAP/, daemons/ and Apps/ (make's out/dist layout).
Nothing is restarted or rebooted by these commands, except powertuner_daemon inside `run charge`.
Reports go to local/devtest/ (never committed).
"""
import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cases  # noqa: E402
import core   # noqa: E402

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "local", "devtest")
RUNS = ("post", "charge", "screen-off", "bt", "dac", "background", "sleep-before", "sleep-after", "soak")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("plan", "snapshot", "install", "run", "shot", "restore", "rollback"))
    ap.add_argument("what", nargs="?")
    ap.add_argument("--stage")
    ap.add_argument("--minutes", type=int, default=10)
    a = ap.parse_args()
    if a.command != "snapshot" and not a.what:
        ap.error(f"{a.command} needs an argument")
    if a.command == "run" and a.what not in RUNS:
        ap.error("run: one of " + ", ".join(RUNS))
    os.makedirs(OUT, exist_ok=True)
    dev = core.SshDevice()

    if a.command == "plan":
        for _, remote, kind in core.plan_install(dev, a.what):
            print(f"{kind:8} {remote}")
    elif a.command == "snapshot":
        print("settings saved on the device:", core.snapshot(dev))
    elif a.command == "install":
        plan = core.plan_install(dev, a.what)
        if not plan:
            print("already up to date")
            return 0
        print("rollback with:", "rollback", core.install(dev, plan))
        print("running programs keep the old code until restarted")
    elif a.command == "restore":
        core.restore(dev, a.what)
    elif a.command == "rollback":
        core.rollback(dev, a.what)
    elif a.command == "shot":
        a.out, a.crop = os.path.join(OUT, f"{dev.stamp()}-{a.what}.png"), None
        return dev.dbg.cmd_shot(a)
    else:
        rep = cases.Report()
        stamp = dev.stamp()
        try:
            if a.what == "post":
                cases.post(dev, rep, a.stage)
            elif a.what == "dac":
                cases.dac(dev, rep, a.minutes)
            elif a.what == "soak":
                cases.soak(dev, rep, a.minutes, os.path.join(OUT, f"{stamp}-soak.csv"))
            else:
                getattr(cases, a.what.replace("-", "_"))(dev, rep)
        except (core.DevError, OSError) as e:
            rep.add("FAIL", a.what, f"测试中断: {e}")
        finally:
            path = os.path.join(OUT, f"{stamp}-{a.what}.md")
            with open(path, "w", encoding="utf-8") as f:
                f.write(f"# {a.what} {time.strftime('%Y-%m-%d', time.strptime(stamp, '%Y%m%d-%H%M%S'))}\n\n"
                        + rep.markdown())
            print("report:", os.path.abspath(path))
        return 1 if any(s == "FAIL" for s, _, _ in rep.rows) else 0
    return 0


if __name__ == "__main__":
    sys.exit(main())

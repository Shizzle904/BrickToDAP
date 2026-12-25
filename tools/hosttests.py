#!/usr/bin/env python3
"""Every test that runs on this computer, in one command.

  python tools/hosttests.py          Python tests, plus `make host-tests` when make and gcc exist
  python tools/hosttests.py --nas    also run the C tests on the build server (scripts/dockge_build.py)
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))


def python_tests():
    names = sorted(glob.glob(os.path.join(ROOT, "tests", "test_*.py")) +
                   glob.glob(os.path.join(ROOT, "tests", "sim_*.py")))
    return [(os.path.relpath(n, ROOT).replace(os.sep, "/"), [sys.executable, n]) for n in names]


def c_tests(nas):
    if nas:
        return [("make host-tests（编译服务器）",
                 [sys.executable, os.path.join("scripts", "dockge_build.py"), "--target", "libs", "--host-tests"])]
    if shutil.which("make") and shutil.which("gcc"):
        return [("make host-tests", ["make", "host-tests"])]
    return []


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--nas", action="store_true")
    a = ap.parse_args()
    native = c_tests(a.nas)
    failed = []
    env = dict(os.environ, PYTHONIOENCODING="utf-8")
    for name, cmd in python_tests() + native:
        p = subprocess.run(cmd, cwd=ROOT, env=env, capture_output=True)
        print(("通过  " if not p.returncode else "失败  ") + name, flush=True)
        if p.returncode:
            failed.append(name)
            print((p.stdout + p.stderr).decode("utf-8", "replace")[-3000:])
    if not native:
        print("跳过  C 测试（本机没有 make / gcc，用 --nas 交给编译服务器）")
    print(f"失败 {len(failed)} 项" if failed else "全部通过" + ("" if native else "（不含 C 测试）"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

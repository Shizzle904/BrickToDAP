#!/usr/bin/env python3
"""Sync BrickToDAP to a build share and trigger a remote Dockge builder stack.

Only useful if you run such a builder; otherwise use build/docker-build.sh directly (see README).
The share path and the trigger script are local settings, read from --nas-share / --probe, the
NAS_SHARE / DOCKGE_PROBE environment variables, or the git-ignored scripts/dockge.local.json:
    {"nas_share": "\\\\host\\share\\BrickToDAP", "probe": "C:\\path\\to\\trigger.py"}
"""

import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
import time

LOCAL_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
LOCAL_CONFIG = os.path.join(LOCAL_ROOT, "scripts", "dockge.local.json")
STACK_NAME = "bricktodap-brick-builder"

SKIP_DIRS = {".git", "out", "dist", "obj", "__pycache__"}
LF_EXTENSIONS = {
    ".sh", ".json", ".ini", ".conf", ".glsl", ".glslp", ".md",
    ".c", ".h", ".cpp", ".hpp", ".py", ".mk", ".example", ".cfg",
}
LF_EXACT_NAMES = {"Makefile", ".gitignore", ".gitattributes"}


def needs_lf_normalization(filename: str) -> bool:
    if filename in LF_EXACT_NAMES:
        return True
    _, ext = os.path.splitext(filename)
    return ext.lower() in LF_EXTENSIONS


def copy_normalized_lf(src: str, dst: str) -> None:
    with open(src, "rb") as f:
        data = f.read()
    if data.startswith(b"\xef\xbb\xbf"):
        data = data[3:]
    data = data.replace(b"\r\n", b"\n")
    with open(dst, "wb") as f:
        f.write(data)


def sync_to_nas(nas_share: str, build_target: str, run_host_tests: bool) -> None:
    os.makedirs(nas_share, exist_ok=True)
    for stale in ("build_status.json", "build.log", ".build_env"):
        p = os.path.join(nas_share, stale)
        if os.path.exists(p):
            os.remove(p)

    keep_root = {"build_status.json", "build.log", ".build_env", "out", "dist", "obj", "build"}

    copied = 0
    removed = 0
    for root, dirs, files in os.walk(LOCAL_ROOT):
        dirs[:] = [d for d in sorted(dirs) if d not in SKIP_DIRS]
        rel = os.path.relpath(root, LOCAL_ROOT)
        dst_dir = nas_share if rel == "." else os.path.join(nas_share, rel)
        os.makedirs(dst_dir, exist_ok=True)

        expected = set(dirs) | set(files)
        for existing in os.listdir(dst_dir):
            if rel == "." and existing in keep_root:
                continue
            if rel == "build" and existing == "deps":
                continue
            if existing not in expected:
                stale_path = os.path.join(dst_dir, existing)
                if os.path.isdir(stale_path):
                    shutil.rmtree(stale_path)
                else:
                    os.remove(stale_path)
                removed += 1

        for fname in sorted(files):
            src = os.path.join(root, fname)
            dst = os.path.join(dst_dir, fname)
            if os.path.exists(dst) and os.path.getsize(src) == os.path.getsize(dst):
                if os.path.getmtime(src) <= os.path.getmtime(dst):
                    continue
            if needs_lf_normalization(fname):
                copy_normalized_lf(src, dst)
            else:
                shutil.copy2(src, dst)
            copied += 1

    env_content = (
        f"BUILD_TARGET={shlex.quote(build_target)}\n"
        f"RUN_HOST_TESTS={'1' if run_host_tests else '0'}\n"
    ).encode("utf-8")
    with open(os.path.join(nas_share, ".build_env"), "wb") as f:
        f.write(env_content)

    print(f"[sync] Synced BrickToDAP to {nas_share} ({copied} files updated, {removed} stale entries removed, target='{build_target}')")


def run_dockge_build(nas_share: str, probe_path: str, timeout: int) -> dict:
    if not os.path.isfile(probe_path):
        raise RuntimeError(f"Missing dockge_deploy_probe.py: {probe_path}")

    cmd = [
        sys.executable,
        probe_path,
        "--stack", STACK_NAME,
        "--timeout", str(timeout),
    ]
    print(f"[dockge] Triggering stack {STACK_NAME}...")
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout + 30)
    if proc.stdout.strip():
        print(proc.stdout.strip())
    if proc.stderr.strip():
        print(proc.stderr.strip(), file=sys.stderr)
    if proc.returncode != 0:
        raise RuntimeError(f"dockge_deploy_probe.py failed with rc={proc.returncode}")

    status_path = os.path.join(nas_share, "build_status.json")
    log_path = os.path.join(nas_share, "build.log")
    deadline = time.time() + timeout
    last_size = 0

    while time.time() < deadline:
        if os.path.exists(log_path):
            try:
                sz = os.path.getsize(log_path)
                if sz > last_size:
                    with open(log_path, "rb") as f:
                        f.seek(last_size)
                        chunk = f.read()
                        last_size = f.tell()
                        if chunk:
                            print(chunk.decode("utf-8", errors="replace"), end="", flush=True)
            except OSError:
                pass
        if os.path.exists(status_path):
            time.sleep(0.5)
            if os.path.exists(log_path):
                try:
                    sz = os.path.getsize(log_path)
                    if sz > last_size:
                        with open(log_path, "rb") as f:
                            f.seek(last_size)
                            chunk = f.read()
                            if chunk:
                                print(chunk.decode("utf-8", errors="replace"), end="", flush=True)
                except OSError:
                    pass
            break
        time.sleep(1.0)

    if not os.path.exists(status_path):
        raise RuntimeError("Timed out waiting for build_status.json")

    with open(status_path, "r", encoding="utf-8") as f:
        st = json.load(f)
    print("\n[build_status]", json.dumps(st, ensure_ascii=False, indent=2))
    if st.get("exit_code", 1) != 0:
        raise RuntimeError(f"Container build failed with exit_code={st.get('exit_code')}")
    if st.get("glibc_check") != "PASS":
        raise RuntimeError(f"GLIBC verification did not pass: {st.get('glibc_check')}")
    return st


def local_config() -> dict:
    if not os.path.isfile(LOCAL_CONFIG):
        return {}
    with open(LOCAL_CONFIG, "r", encoding="utf-8") as f:
        return json.load(f)


def main() -> None:
    cfg = local_config()
    parser = argparse.ArgumentParser(description="Sync BrickToDAP and trigger NAS Dockge build")
    parser.add_argument("--target", default="libs", help="Make target(s), e.g. 'libs' or 'libs app=bricktodap'")
    parser.add_argument("--host-tests", action="store_true", help="Also run make host-tests inside container")
    parser.add_argument("--nas-share", default=os.environ.get("NAS_SHARE") or cfg.get("nas_share"))
    parser.add_argument("--probe", default=os.environ.get("DOCKGE_PROBE") or cfg.get("probe"))
    parser.add_argument("--timeout", type=int, default=300)
    args = parser.parse_args()
    if not args.nas_share or not args.probe:
        parser.error("set --nas-share and --probe, NAS_SHARE and DOCKGE_PROBE, or scripts/dockge.local.json")

    sync_to_nas(args.nas_share, args.target, args.host_tests)
    run_dockge_build(args.nas_share, args.probe, args.timeout)


if __name__ == "__main__":
    main()

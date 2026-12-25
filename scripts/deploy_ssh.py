#!/usr/bin/env python3
"""
BrickToDAP Dropbear SSH Atomic Incremental Deployer for TrimUI Brick (TG3040).
- Dropbear has no sftp-server: uses `cat > tmp && mv -f tmp dst` via SSH pipe.
- Reads BRICK_HOST, BRICK_USER, BRICK_PASS strictly from environment variables.
- Never modifies ~/.ssh/known_hosts.
- Verifies remote ELF dynamic linking via /lib/ld-linux-aarch64.so.1 --list.
"""

import argparse
import hashlib
import os
import posixpath
import shlex
import paramiko

SKIP_FILES = {"config.ini", "session.ini", "app.log", "app.log.old"}
SKIP_DIRS = {"downloads", "cache", "__pycache__"}


def require_env(name: str) -> str:
    val = os.environ.get(name, "").strip()
    if not val:
        raise RuntimeError(f"Missing required environment variable: {name}")
    return val


def run_ssh(client: paramiko.SSHClient, cmd: str, timeout: int = 30):
    _, out, err = client.exec_command(cmd, timeout=timeout)
    o = out.read().decode("utf-8", "replace")
    e = err.read().decode("utf-8", "replace")
    rc = out.channel.recv_exit_status()
    return rc, o, e


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def upload_file_atomic(client: paramiko.SSHClient, local_path: str, remote_path: str) -> None:
    tmp_path = remote_path + ".tmp"
    q_tmp = shlex.quote(tmp_path)
    q_dst = shlex.quote(remote_path)
    stdin, out, err = client.exec_command(
        f"cat > {q_tmp} && mv -f {q_tmp} {q_dst}", timeout=180
    )
    with open(local_path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            stdin.write(chunk)
    stdin.flush()
    stdin.channel.shutdown_write()
    rc = out.channel.recv_exit_status()
    if rc != 0:
        err_msg = err.read().decode("utf-8", "replace")
        run_ssh(client, f"rm -f {q_tmp}", timeout=10)
        raise RuntimeError(f"Failed uploading {remote_path}: {err_msg}")


def upload_path(client: paramiko.SSHClient, local_src: str, remote_dst: str) -> None:
    if os.path.isfile(local_src):
        parent = posixpath.dirname(remote_dst)
        if parent:
            run_ssh(client, f"mkdir -p {shlex.quote(parent)}", timeout=15)
        print(f"[put]  {remote_dst} ({os.path.getsize(local_src)} B)")
        upload_file_atomic(client, local_src, remote_dst)
        return

    q_rdir = shlex.quote(remote_dst)
    prune_expr = " ".join(
        f"-path {shlex.quote(posixpath.join(remote_dst, d))} -prune -o"
        for d in sorted(SKIP_DIRS)
    )
    rc, listing, _ = run_ssh(
        client,
        f"mkdir -p {q_rdir} && find {q_rdir} -maxdepth 3 {prune_expr} "
        f"-type f -exec sha256sum {{}} + 2>/dev/null || true",
        timeout=20,
    )
    remote_hashes = {}
    if rc == 0:
        for line in listing.splitlines():
            parts = line.strip().split(None, 1)
            if len(parts) == 2:
                remote_hashes[parts[1]] = parts[0]

    for root, dirs, files in os.walk(local_src):
        dirs[:] = [d for d in sorted(dirs) if d not in SKIP_DIRS]
        rel = os.path.relpath(root, local_src)
        r_cur = remote_dst if rel == "." else posixpath.join(remote_dst, rel.replace("\\", "/"))
        mkdirs = [f"mkdir -p {shlex.quote(r_cur)}"] + [
            f"mkdir -p {shlex.quote(posixpath.join(r_cur, d))}" for d in dirs
        ]
        run_ssh(client, " && ".join(mkdirs), timeout=15)

        for fname in sorted(files):
            if rel == "." and fname in SKIP_FILES:
                continue
            lpath = os.path.join(root, fname)
            rpath = posixpath.join(r_cur, fname)
            if remote_hashes.get(rpath) == sha256_file(lpath):
                print(f"[skip] {rpath}")
                continue
            print(f"[put]  {rpath} ({os.path.getsize(lpath)} B)")
            upload_file_atomic(client, lpath, rpath)


NOTICE = ("deploy_ssh.py neither backs up nor verifies what it uploads. Prefer:\n"
          "  python tools/devtest/devtest.py install <stage>   (verified backup, sha256, rollback)")


def main() -> None:
    print(NOTICE, file=sys.stderr)
    parser = argparse.ArgumentParser(description="BrickToDAP atomic Dropbear SSH deployer")
    parser.add_argument("--src", required=True, help="Local file or directory to push")
    parser.add_argument("--dst", required=True, help="Remote destination path on device")
    parser.add_argument("--verify-bin", default=None, help="Remote ELF path to verify via ld-linux-aarch64.so.1 --list")
    parser.add_argument("--chmod-exec", action="append", default=[], help="Remote file path(s) to chmod +x")
    args = parser.parse_args()

    host = require_env("BRICK_HOST")
    user = require_env("BRICK_USER")
    password = require_env("BRICK_PASS")

    if not os.path.exists(args.src):
        raise RuntimeError(f"Missing local path: {args.src}")

    client = paramiko.SSHClient()
    if os.environ.get("BRICK_ALLOW_NEW_HOST_KEY", "").strip() != "1":
        client.load_system_host_keys()
    client.set_missing_host_key_policy(paramiko.AutoAddPolicy())
    client.connect(host, username=user, password=password, timeout=15)

    try:
        upload_path(client, args.src, args.dst)

        for ep in args.chmod_exec:
            run_ssh(client, f"chmod +x {shlex.quote(ep)}", timeout=10)

        if args.verify_bin:
            q_bin = shlex.quote(args.verify_bin)
            verify_cmd = (
                f"set -e; chmod +x {q_bin} 2>/dev/null || true; "
                f"LD_LIBRARY_PATH=/usr/trimui/lib /lib/ld-linux-aarch64.so.1 --list {q_bin}"
            )
            rc, out, err = run_ssh(client, verify_cmd, timeout=20)
            print(out)
            if err:
                print("STDERR:", err)
            if rc != 0:
                raise RuntimeError(f"Dynamic link verification failed (rc={rc})")
            print("[ok] Deploy & dynamic link check passed!")
    finally:
        client.close()


if __name__ == "__main__":
    main()

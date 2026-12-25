"""Device access, verified backup / install / rollback, settings snapshot, key-injection guard.

Everything on the device goes through Device.sh(), a POSIX shell command, so the host tests can
run the very same commands against a temporary directory (tests/test_devtest.py).
"""
import hashlib
import os
import posixpath
import shlex

SD = "/mnt/SDCARD"
SYS = SD + "/System/bricktodap"
BAK_ROOT = SD + "/System/bricktodap_bak"
ALSA_PLUGIN = "/usr/lib/alsa-lib/libasound_module_pcm_usbeq.so"

# Stage directory (make's out/dist layout) -> device directory
STAGE_MAP = (("BrickToDAP/", SYS + "/"), ("daemons/", SYS + "/daemons/"), ("Apps/", SD + "/Apps/"))
# The user's own choices: installed only when missing, never overwritten
KEEP_IF_PRESENT = {"active_theme.conf", "buttons.ini", "themes.ini", "config.ini", "session.ini"}

# Files holding settings or resume state. They stay on the device: some contain logins.
SETTING_GLOBS = (
    SYS + "/*.conf", SYS + "/*.cfg", SYS + "/*.ini", SYS + "/themes/active_theme.conf",
    SD + "/Apps/*/*.ini", SD + "/Apps/*/*.cfg", SD + "/Apps/SonataBrick/*.txt",
)


class DevError(RuntimeError):
    pass


class Device:
    """A device reached through a shell. `root` prefixes every path (host tests only)."""

    root = ""

    def sh(self, cmd, timeout=60, stdin=None):
        """Returns (rc, stdout bytes)."""
        raise NotImplementedError

    def q(self, path):
        return shlex.quote(self.root + path)

    def out(self, cmd, timeout=60):
        return self.sh(cmd, timeout)[1].decode("utf-8", "replace").strip()

    def check(self, cmd, what, timeout=60, stdin=None):
        rc, out = self.sh(cmd, timeout, stdin)
        if rc:
            raise DevError(f"{what} failed (rc={rc})")
        return out.decode("utf-8", "replace").strip()

    def exists(self, path):
        return self.sh(f"test -e {self.q(path)}")[0] == 0

    def read(self, path):
        rc, out = self.sh(f"cat {self.q(path)} 2>/dev/null")
        return out.decode("utf-8", "replace") if rc == 0 else None

    def sha(self, path):
        got = self.out(f"sha256sum {self.q(path)} 2>/dev/null")
        return got.split()[0].lstrip("\\") if got else None

    def mkdir(self, path):
        self.check(f"mkdir -p {self.q(path)}", f"mkdir {path}")

    def copy_verified(self, src, dst):
        self.mkdir(posixpath.dirname(dst))
        if self.exists(dst):
            raise DevError(f"backup target already exists: {dst}")
        self.check(f"cp {self.q(src)} {self.q(dst)}", f"copy {src}", timeout=180)
        a, b = self.sha(src), self.sha(dst)
        if not a or a != b:
            raise DevError(f"copy of {src} does not match (sha256 {a} / {b})")
        return a

    def put_verified(self, data, dst):
        """Atomic upload: write next to dst, compare sha256, rename."""
        digest = hashlib.sha256(data).hexdigest()
        tmp = dst + ".devtest_new"
        self.mkdir(posixpath.dirname(dst))
        self.check(f"cat > {self.q(tmp)}", f"upload {dst}", timeout=600, stdin=data)
        if self.sha(tmp) != digest:
            self.sh(f"rm -f {self.q(tmp)}")
            raise DevError(f"upload of {dst} is corrupt")
        self.check(f"mv -f {self.q(tmp)} {self.q(dst)} && sync", f"rename {dst}")
        return digest

    def glob(self, pattern):
        # The pattern stays unquoted so the shell expands it; ours contain no spaces.
        out = self.out(f'for f in {self.root}{pattern}; do [ -f "$f" ] && echo "$f"; done; true')
        return [line[len(self.root):] for line in out.splitlines()]

    def stamp(self):
        """Device time: the PC clock is not to be trusted."""
        return self.check("date +%Y%m%d-%H%M%S", "date")


class SshDevice(Device):
    def __init__(self):
        import sys
        sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "scripts"))
        import brickdbg
        self.dbg = brickdbg
        self.client = brickdbg.connect()

    def sh(self, cmd, timeout=60, stdin=None):
        rc, out, _ = self.dbg.sh(self.client, cmd, timeout=timeout, stdin=stdin)
        return rc, out


# ------------------------------------------------------------------ install / rollback
def stage_files(stage):
    """[(local path, device path)] for every file of a stage directory."""
    files = []
    for prefix, target in STAGE_MAP:
        base = os.path.join(stage, prefix)
        for dirpath, dirs, names in os.walk(base):
            dirs.sort()
            for name in sorted(names):
                local = os.path.join(dirpath, name)
                files.append((local, target + os.path.relpath(local, base).replace(os.sep, "/")))
    if not files:
        raise DevError(f"nothing to install in {stage}")
    return files


def local_sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def plan_install(dev, stage):
    """Returns [(local, remote, 'new' | 'replace')]; unchanged and user-owned files are left out."""
    files = stage_files(stage)
    plugin = [l for l, r in files if r.endswith("/lib/libasound_module_pcm_usbeq.so")]
    if plugin and dev.exists(ALSA_PLUGIN):
        files.append((plugin[0], ALSA_PLUGIN))
    plan = []
    for local, remote in files:
        if not dev.exists(remote):
            plan.append((local, remote, "new"))
        elif posixpath.basename(remote) in KEEP_IF_PRESENT:
            continue
        elif dev.sha(remote) != local_sha(local):
            plan.append((local, remote, "replace"))
    return plan


def refuse_while_playing(dev):
    if dev.out("grep -l RUNNING /proc/asound/card*/pcm*p/sub*/status 2>/dev/null; true"):
        raise DevError("something is playing on the handheld; stop it first (install --force to override)")


def install(dev, plan, log=print):
    """Back up everything first; only when every backup matches is the first file written."""
    bak = f"{BAK_ROOT}/{dev.stamp()}-devtest"
    need = sum(os.path.getsize(l) for l, _, _ in plan) // 1024
    free = dev.out(f"df -Pk {dev.q(SD)} | tail -n 1").split()
    if len(free) < 4 or int(free[3]) < need * 2 + 20480:
        raise DevError("not enough free space on the card for backup and install")
    dev.mkdir(bak)
    manifest = []
    for _, remote, kind in plan:
        if kind == "replace":
            digest = dev.copy_verified(remote, bak + remote)
            manifest.append(f"replace {digest} {remote}")
        else:
            manifest.append(f"new - {remote}")
    dev.put_verified(("\n".join(manifest) + "\n").encode(), bak + "/MANIFEST")
    log(f"backup verified: {bak}")
    done = []
    try:
        for local, remote, _ in plan:
            done.append(remote)
            with open(local, "rb") as f:
                dev.put_verified(f.read(), remote)
            if local.endswith((".sh",)) or "." not in posixpath.basename(remote):
                dev.sh(f"chmod +x {dev.q(remote)}")
            log(f"installed {remote}")
    except Exception:
        log("install failed, rolling back")
        rollback(dev, bak, only=set(done), log=log)
        raise
    return bak


def rollback(dev, bak, only=None, log=print):
    """Puts the backed-up files back. Files the install added are moved aside, never deleted."""
    manifest = dev.read(bak + "/MANIFEST")
    if manifest is None:
        raise DevError(f"no MANIFEST in {bak}")
    removed = f"{bak}/removed-{dev.stamp()}"
    for line in manifest.splitlines():
        kind, digest, remote = line.split(" ", 2)
        if only is not None and remote not in only:
            continue
        if kind == "replace":
            dev.check(f"cp {dev.q(bak + remote)} {dev.q(remote)} && sync", f"restore {remote}", timeout=180)
            if dev.sha(remote) != digest:
                raise DevError(f"restore of {remote} does not match its backup")
        elif dev.exists(remote):
            dev.mkdir(posixpath.dirname(removed + remote))
            dev.check(f"mv {dev.q(remote)} {dev.q(removed + remote)}", f"move aside {remote}")
        log(f"rolled back {remote}")


# ------------------------------------------------------------------ sound cards
# Card numbers follow probe order and can swap after a reboot, so never write -c0 / -c1.
INTERNAL_CARD = "audiocodec"
# Shell text giving the number of the first USB sound card (empty if there is none)
USB_CARD = r"$(sed -n 's/^ *\([0-9]*\) \[.*USB-Audio.*/\1/p' /proc/asound/cards | head -n 1)"


# ------------------------------------------------------------------ settings snapshot
def snapshot(dev):
    snap = f"{BAK_ROOT}/{dev.stamp()}-settings"
    dev.mkdir(snap)
    lines = []
    for pattern in SETTING_GLOBS:
        for path in dev.glob(pattern):
            lines.append(f"{dev.copy_verified(path, snap + path)} {path}")
    volume = dev.out(f"amixer -c {INTERNAL_CARD} cget name='digital volume' 2>/dev/null | sed -n 's/.*: values=//p'")
    playing = dev.out("grep -l RUNNING /proc/asound/card*/pcm*p/sub*/status 2>/dev/null; true")
    procs = dev.out("for p in bricktodap vibe kikoeru jellyfin brick_dac brick_bt; "
                    "do pidof $p >/dev/null 2>&1 && echo $p; done; true")
    dev.put_verified(("\n".join(lines) + "\n").encode(), snap + "/MANIFEST")
    state = f"volume={volume}\nplaying={'yes' if playing else 'no'}\nprocs={' '.join(procs.split())}\n"
    dev.put_verified(state.encode(), snap + "/STATE")
    return snap


def restore(dev, snap, log=print):
    """Copies changed settings files back. Returns the list of restored paths."""
    manifest = dev.read(snap + "/MANIFEST")
    if manifest is None:
        raise DevError(f"no MANIFEST in {snap}")
    changed = []
    for line in manifest.splitlines():
        if not line:
            continue
        digest, path = line.split(" ", 1)
        if dev.sha(path) == digest:
            continue
        dev.check(f"cp {dev.q(snap + path)} {dev.q(path)} && sync", f"restore {path}")
        if dev.sha(path) != digest:
            raise DevError(f"restore of {path} does not match")
        changed.append(path)
        log(f"restored {path}")
    state = dict(l.split("=", 1) for l in (dev.read(snap + "/STATE") or "").splitlines() if "=" in l)
    if state.get("volume"):
        dev.sh(f"amixer -c {INTERNAL_CARD} cset name='digital volume' " + shlex.quote(state["volume"]))
    log(f"before the test: playing={state.get('playing')} running={state.get('procs')}")
    return changed


# ------------------------------------------------------------------ key injection
def screen_state(dev):
    """(dimmed, foreground app name). Players that run in the background keep /tmp/<app>.ui away."""
    dim = (dev.read("/tmp/brick_dim.state") or "0").split()
    front = dev.out(
        "if pidof brick_bt >/dev/null; then echo brick_bt; "
        "elif pidof brick_dac >/dev/null; then echo brick_dac; "
        f"elif pidof vibe >/dev/null && [ -f {dev.q('/tmp/vibe.ui')} ]; then echo vibe; "
        f"elif pidof kikoeru >/dev/null && [ -f {dev.q('/tmp/kikoeru.ui')} ]; then echo kikoeru; "
        "elif pidof jellyfin >/dev/null; then echo jellyfin; "
        "elif pidof settings_ui >/dev/null; then echo settings_ui; "
        "elif pidof bricktodap >/dev/null; then echo bricktodap; else echo none; fi")
    return bool(dim and dim[0] == "1"), front


def press(dev, key, expect):
    """Injects one key only when the expected app is in front and the screen is not dimmed:
    on a dimmed screen the first key only wakes, and later ones could open apps by accident."""
    dimmed, front = screen_state(dev)
    if dimmed or front != expect:
        raise DevError(f"not pressing {key}: dimmed={dimmed} front={front}, expected {expect}")
    path = dev.dbg.ensure_helper(dev.client, "inj", dev.dbg.INJ_SH)
    dev.check(f"sh {path} {shlex.quote(key)}", f"key {key}")

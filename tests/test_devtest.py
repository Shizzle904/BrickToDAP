"""Host tests of tools/devtest: the real shell commands, run against a temporary directory.

    python tests/test_devtest.py
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "devtest"))
import adaptive  # noqa: E402
import cases  # noqa: E402
import core   # noqa: E402


def find_sh():
    sh = shutil.which("sh")
    if sh:
        return sh
    git = shutil.which("git")
    if git:
        path = subprocess.run([git, "--exec-path"], capture_output=True, text=True).stdout.strip()
        sh = os.path.abspath(os.path.join(path, "..", "..", "..", "usr", "bin", "sh.exe"))
        if os.path.isfile(sh):
            return sh
    return None


SH = find_sh()
# MinGit's sh comes without sha256sum and df (the device has both)
SHIMS = ("command -v sha256sum >/dev/null || sha256sum() { '%s' -c 'import hashlib,sys;p=sys.argv[1];"
         "print(hashlib.sha256(open(p,\"rb\").read()).hexdigest(),p)' \"$1\"; }\n"
         "sync() { :; }\n"
         "df() { echo 'card 999999999 0 999999999 0 /'; }\n") % sys.executable.replace("\\", "/")


class LocalDevice(core.Device):
    def __init__(self, root):
        self.root = root.replace(os.sep, "/")
        self.env = dict(os.environ, PATH=os.path.dirname(SH) + os.pathsep + os.environ["PATH"])
        self.broken_copy = False
        self.broken_upload = None
        self.ticks = 0

    def sh(self, cmd, timeout=60, stdin=None):
        if self.broken_copy and cmd.startswith("cp "):
            cmd += " && echo x >> " + cmd.split()[-1]
        if self.broken_upload and cmd.startswith("cat > ") and self.broken_upload in cmd:
            return 1, b""
        p = subprocess.run([SH, "-c", SHIMS + cmd], input=stdin or b"", capture_output=True, timeout=timeout, env=self.env)
        return p.returncode, p.stdout

    def stamp(self):
        self.ticks += 1
        return f"20000101-0000{self.ticks:02d}"

    def write(self, path, text):
        full = self.root + path
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w", newline="\n") as f:
            f.write(text)


@unittest.skipUnless(SH, "no POSIX sh")
class SoundCards(unittest.TestCase):
    def usb_card(self, cards):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "cards").replace(os.sep, "/")
            with open(path, "w", newline="\n") as f:
                f.write(cards)
            cmd = "echo " + core.USB_CARD.replace("/proc/asound/cards", "'" + path + "'")
            env = dict(os.environ, PATH=os.path.dirname(SH) + os.pathsep + os.environ["PATH"])
            return subprocess.run([SH, "-c", cmd], capture_output=True, text=True, env=env).stdout.strip()

    def test_usb_dac_in_either_slot(self):
        codec = " %d [audiocodec     ]: audiocodec - audiocodec\n                      audiocodec\n"
        dac = " %d [TEC            ]: USB-Audio - TE-C\n                      TTGK Technology TE-C\n"
        self.assertEqual(self.usb_card(codec % 0 + dac % 1), "1")
        self.assertEqual(self.usb_card(dac % 0 + codec % 1), "0")
        self.assertEqual(self.usb_card(codec % 0), "")


@unittest.skipUnless(SH, "no POSIX sh")
class DevTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dev = LocalDevice(os.path.join(self.tmp.name, "device"))
        self.stage = os.path.join(self.tmp.name, "stage")
        for rel, text in (("BrickToDAP/bricktodap", "new desktop"),
                          ("BrickToDAP/themes/active_theme.conf", "default"),
                          ("Apps/BrickBT/brick_bt", "new app"),
                          ("daemons/powertuner/scripts/daemon.sh", "same")):
            path = os.path.join(self.stage, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as f:
                f.write(text)
        self.dev.write(core.SYS + "/bricktodap", "old desktop")
        self.dev.write(core.SYS + "/themes/active_theme.conf", "mine")
        self.dev.write(core.SYS + "/daemons/powertuner/scripts/daemon.sh", "same")
        os.makedirs(self.dev.root + core.SD, exist_ok=True)

    def tearDown(self):
        self.tmp.cleanup()

    def plan(self):
        return core.plan_install(self.dev, self.stage)

    def test_plan_keeps_user_choices_and_unchanged_files(self):
        self.assertEqual({(r, k) for _, r, k in self.plan()},
                         {(core.SYS + "/bricktodap", "replace"), (core.SD + "/Apps/BrickBT/brick_bt", "new")})

    def test_install_then_rollback(self):
        bak = core.install(self.dev, self.plan(), log=lambda *_: None)
        self.assertEqual(self.dev.read(core.SYS + "/bricktodap"), "new desktop")
        self.assertEqual(self.dev.read(core.SYS + "/themes/active_theme.conf"), "mine")
        core.rollback(self.dev, bak, log=lambda *_: None)
        self.assertEqual(self.dev.read(core.SYS + "/bricktodap"), "old desktop")
        self.assertFalse(self.dev.exists(core.SD + "/Apps/BrickBT/brick_bt"))

    def test_bad_backup_stops_before_any_write(self):
        plan = self.plan()
        self.dev.broken_copy = True
        with self.assertRaises(core.DevError):
            core.install(self.dev, plan, log=lambda *_: None)
        self.assertEqual(self.dev.read(core.SYS + "/bricktodap"), "old desktop")
        self.assertFalse(self.dev.exists(core.SD + "/Apps/BrickBT/brick_bt"))

    def test_failed_upload_rolls_back(self):
        plan = sorted(self.plan(), key=lambda p: p[2] != "replace")
        self.dev.broken_upload = "brick_bt"
        with self.assertRaises(core.DevError):
            core.install(self.dev, plan, log=lambda *_: None)
        self.assertEqual(self.dev.read(core.SYS + "/bricktodap"), "old desktop")

    def test_snapshot_restores_changed_settings(self):
        self.dev.write(core.SYS + "/charge.conf", "stop=0\n")
        self.dev.write(core.SD + "/Apps/Kikoeru/session.ini", "secret\n")
        snap = core.snapshot(self.dev)
        self.dev.write(core.SYS + "/charge.conf", "stop=80\n")
        changed = core.restore(self.dev, snap, log=lambda *_: None)
        self.assertEqual(changed, [core.SYS + "/charge.conf"])
        self.assertEqual(self.dev.read(core.SYS + "/charge.conf"), "stop=0\n")

    def test_no_key_on_a_dimmed_screen(self):
        self.dev.write("/tmp/brick_dim.state", "1 128 2 165\n")
        with self.assertRaises(core.DevError):
            core.press(self.dev, "a", "bricktodap")

    def test_register_and_charge_rule(self):
        self.dev.write(cases.PMIC, "19: 1a\n41: 0f\n")
        self.assertEqual(cases.reg(self.dev, "19"), 0x1a)
        # the cases of tests/test_charge_limit.c that matter here
        self.assertEqual([cases.charge_expected(80, h, c, 1) for h, c in ((0, 80), (0, 78), (1, 78), (1, 75))],
                         [1, 0, 1, 0])
        self.assertEqual(cases.charge_expected(60, 1, 90, 0), 0)

    def test_adaptive_helpers(self):
        self.assertEqual([adaptive.lower_opp(v) for v in (408000, 600000, 2000000)], [None, 408000, 1800000])
        self.dev.write(adaptive.SOUND, "tube_on=1\nos_out=4\n")
        self.assertEqual(adaptive.os_out(self.dev), 4)


if __name__ == "__main__":
    unittest.main()

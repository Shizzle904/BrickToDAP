"""Host tests of the test-session tools: the real guard.sh / state script against a fake handheld.

    python tests/test_testkit.py
"""
import io
import os
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
for sub in (("tools", "devtest"), ("scripts",), ("tests",)):
    sys.path.insert(0, os.path.join(ROOT, *sub))
import brickkit  # noqa: E402
import testkit  # noqa: E402
from test_devtest import SH  # noqa: E402

SHIMS = r"""
sync() { :; }
# MinGit's sh comes without sleep (the device has it)
command -v sleep >/dev/null || sleep() { "$PY" -c 'import sys,time;time.sleep(float(sys.argv[1]))' "$1"; }
pidof() {
    found=
    for kit_name in "$@"; do
        while read -r kit_n kit_p; do
            [ "$kit_n" = "$kit_name" ] && { printf '%s ' "$kit_p"; found=1; }
        done < "$FAKE/procs"
    done
    [ -n "$found" ] && echo
    [ -n "$found" ]
}
amixer() {
    case $3 in
        cget) [ -f "$FAKE/vol_$2" ] && echo "  : values=$(cat "$FAKE/vol_$2")" ;;
        cset) echo "$5" > "$FAKE/vol_$2" ;;
    esac
}
kill() {
    case $1 in
        -STOP|-CONT) echo "$*" >> "$FAKE/signals" ;;
        *) command kill "$@" ;;
    esac
}
"""
CARDS = (" 0 [audiocodec     ]: audiocodec - audiocodec\n                      audiocodec\n"
         " 1 [TEC            ]: USB-Audio - TE-C\n                      TTGK Technology TE-C\n")
VIBE = """#!/bin/sh
mode=$(sed -n 's/^os_out_mode=//p' settings.cfg)
echo "track plan: src=44100 mode=$mode"
echo "underruns=0" > audio.log
exec "$PY" -c 'import time; time.sleep(60)'
"""


@unittest.skipUnless(SH, "no POSIX sh")
class Guard(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.root = os.path.join(self.tmp.name, "device").replace(os.sep, "/")
        self.fake = os.path.join(self.tmp.name, "fake").replace(os.sep, "/")
        self.write(self.fake + "/shims", SHIMS)
        self.write(self.fake + "/procs", "bricktodap 4242\nbrick_idle 4243\n")
        self.write(self.fake + "/vol_audiocodec", "24\n")
        self.write(self.fake + "/vol_TEC", "58,58\n")
        for path, text in (
                ("/proc/asound/cards", CARDS),
                ("/proc/asound/card0/pcm0p/sub0/status", "closed\n"),
                ("/proc/4242/status", "Name:\tbricktodap\nState:\tS (sleeping)\n"),
                ("/sys/class/power_supply/axp2202-battery/capacity", "80\n"),
                ("/sys/class/thermal/thermal_zone0/temp", "45000\n"),
                ("/sys/class/disp/disp/attr/sys", "  lcd backlight( 0)\n"),
                ("/mnt/SDCARD/System/bricktodap/sound.cfg", "os_out=1\n"),
                ("/mnt/SDCARD/Apps/SonataBrick/settings.cfg", "volume=10\nos_out_mode=1\n"),
                ("/mnt/SDCARD/Apps/SonataBrick/vibe", VIBE),
                ("/tmp/brickkit/music/tone.wav", "x")):
            self.write(self.root + path, text)
        os.chmod(self.root + "/mnt/SDCARD/Apps/SonataBrick/vibe", 0o755)
        self.env = dict(os.environ, KIT_ROOT=self.root, KIT_SHIMS=self.fake + "/shims", FAKE=self.fake,
                        PY=sys.executable.replace("\\", "/"),
                        KIT_START_WAIT="1", KIT_SAMPLE="1",
                        PATH=os.path.dirname(SH) + os.pathsep + os.environ["PATH"])

    def tearDown(self):
        self.guard("exit")
        self.tmp.cleanup()

    def write(self, path, text):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", newline="\n") as f:
            f.write(text)

    def read(self, path):
        with open(path) as f:
            return f.read().strip()

    def guard(self, *args):
        script = testkit.lf_bytes(os.path.join(ROOT, "tools", "devtest", "guard.sh"))
        self.write_bytes(self.fake + "/guard.sh", script)
        p = subprocess.run([SH, self.fake + "/guard.sh", *map(str, args)], env=self.env, capture_output=True,
                           timeout=90, stdin=subprocess.DEVNULL)
        return p.returncode, (p.stdout + p.stderr).decode("utf-8", "replace")

    def write_bytes(self, path, data):
        if not os.path.isfile(path):
            with open(path, "wb") as f:
                f.write(data)

    def session_dir(self):
        return self.root + self.read(self.root + "/mnt/SDCARD/System/bricktodap_bak/kit-active")[len(self.root):]

    def enter(self, minutes=5):
        rc, out = self.guard("enter", minutes, 1, 0, 1)
        self.assertEqual(rc, 0, out)

    def test_refuses_while_playing_or_with_a_player_open(self):
        self.write(self.root + "/proc/asound/card0/pcm0p/sub0/status", "state: RUNNING\n")
        rc, out = self.guard("enter", 5, 1, 0, 1)
        self.assertEqual((rc, "playing" in out), (1, True), out)
        self.write(self.root + "/proc/asound/card0/pcm0p/sub0/status", "closed\n")
        self.write(self.fake + "/procs", "bricktodap 4242\nvibe 5\n")
        rc, out = self.guard("enter", 5, 1, 0, 1)
        self.assertEqual((rc, "vibe is running" in out), (1, True), out)

    def test_exit_restores_volume_settings_and_keep_awake(self):
        self.enter()
        time.sleep(2)
        self.assertEqual(self.read(self.fake + "/vol_audiocodec"), "0")
        self.assertEqual(self.read(self.fake + "/vol_TEC"), "0,0")
        self.assertTrue(os.path.exists(self.root + "/tmp/stay_awake"))
        sound = self.root + "/mnt/SDCARD/System/bricktodap/sound.cfg"
        self.write(sound, "os_out=6\n")
        rc, out = self.guard("enter", 5, 1, 0, 1)
        self.assertEqual(rc, 1, "a second session must be refused: " + out)
        rc, out = self.guard("exit")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read(self.fake + "/vol_audiocodec"), "24")
        self.assertEqual(self.read(self.fake + "/vol_TEC"), "58,58")
        self.assertEqual(self.read(sound), "os_out=1")
        self.assertIn("restored /mnt/SDCARD/System/bricktodap/sound.cfg", out)
        self.assertFalse(os.path.exists(self.root + "/tmp/stay_awake"))
        self.assertIn("session: none", self.guard("status")[1])

    def test_restores_by_itself_when_time_is_up(self):
        rc, out = self.guard("enter", 0, 1, 0, 1)
        self.assertEqual(rc, 0, out)
        for _ in range(30):
            if os.path.exists(self.root + "/tmp/brickkit/session/done"):
                break
            time.sleep(0.5)
        self.assertEqual(self.read(self.fake + "/vol_audiocodec"), "24")

    def test_card_restores_after_tmp_is_lost(self):
        self.enter()
        watchdog = self.read(self.root + "/tmp/brickkit/session/watch.pid")
        time.sleep(2)
        subprocess.run([SH, "-c", f"kill -9 {watchdog}"], env=self.env)  # power loss: no trap runs
        for name in ("bak", "watch.pid"):  # /tmp forgot the session; only the card pointer is left
            os.remove(self.root + "/tmp/brickkit/session/" + name)
        rc, out = self.guard("exit")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read(self.fake + "/vol_TEC"), "58,58")

    def test_shutdown_signal_leaves_the_card_alone(self):
        self.enter()
        watchdog = self.read(self.root + "/tmp/brickkit/session/watch.pid")
        bak = self.session_dir()
        time.sleep(2)
        before = sorted(os.listdir(bak))
        subprocess.run([SH, "-c", f"kill -TERM {watchdog}"], env=self.env)
        time.sleep(3)
        self.assertEqual(sorted(os.listdir(bak)), before)
        self.assertTrue(os.path.exists(self.root + "/mnt/SDCARD/System/bricktodap_bak/kit-active"))
        rc, out = self.guard("exit")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read(self.fake + "/vol_TEC"), "58,58")

    def test_player_pauses_the_desktop_and_exit_resumes_it(self):
        self.enter()
        rc, out = self.guard("player-start", 6, 11)
        self.assertEqual(rc, 0, out)
        self.assertIn("mode=6", out)
        self.assertEqual(self.read(self.fake + "/signals"), "-STOP 4242")
        rc, out = self.guard("exit")
        self.assertIn("desktop-was-paused", out)
        self.assertEqual(self.read(self.fake + "/signals").splitlines()[-1], "-CONT 4242")

    def test_soak_records_on_the_card_then_restores(self):
        self.enter()
        bak = self.session_dir()
        rc, out = self.guard("soak", "direct:6:11:0", "soxr:6:5:0")
        self.assertEqual(rc, 0, out)
        for _ in range(30):
            if os.path.exists(self.root + "/tmp/brickkit/session/done"):
                break
            time.sleep(0.5)
        events = self.read(bak + "/events.log")
        self.assertIn("all phases finished", events)
        rows = self.read(bak + "/monitor.csv").splitlines()[1:]
        self.assertEqual([r.split(",")[1] for r in rows], ["direct", "soxr"])
        self.assertEqual(self.read(self.fake + "/vol_audiocodec"), "24")


class Watch(unittest.TestCase):
    ROW = "1000,a,0,0,2000000,0-3,45000,80,0"

    def test_reasons(self):
        self.assertIsNone(testkit.judge([self.ROW], [], {}))
        self.assertIn("断音", testkit.judge([self.ROW, self.ROW.replace("a,0,0", "a,30,20")], [], {}))
        self.assertIn("屏幕", testkit.judge([self.ROW[:-1] + "46"], [], {}))
        self.assertIn("温度", testkit.judge([self.ROW.replace("45000", "71000")], [], {}))
        self.assertIn("电量", testkit.judge([self.ROW, self.ROW.replace(",80,", ",70,")], [], {}))
        self.assertIn("all phases", testkit.judge([], ["1 all phases finished"], {}))
        seen = {}
        testkit.judge([self.ROW], [], seen)
        self.assertEqual(testkit.judge([self.ROW], [], seen), "记录没有增长")

    def test_phase_spec(self):
        self.assertEqual(testkit.parse_phase("long-soak:6:10:90"), ("long-soak", 6, 10, 90))
        for bad in ("a:6:10", "a b:6:10:1", "a:6:x:1", "$(x):6:1:1"):
            with self.assertRaises(testkit.core.DevError):
                testkit.parse_phase(bad)


class Kit(unittest.TestCase):
    def state(self, **extra):
        text = "time 1000\nproc bricktodap 1 S\nbacklight 46\ndim 0\n" + extra.get("more", "")
        return brickkit.parse_state(text)

    def test_key_check(self):
        self.assertIsNone(brickkit.key_problem(self.state(), ["a", "0.5"], "bricktodap"))
        self.assertIn("暂停", brickkit.key_problem(brickkit.parse_state("proc bricktodap 1 T\n"), ["a"]))
        self.assertIn("有测试在跑", brickkit.key_problem(self.state(more="proc testbanner 9 S\n"), ["a"]))
        dark = self.state(more="backlight 0\n")
        self.assertIn("暗", brickkit.key_problem(dark, ["a"]))
        self.assertIsNone(brickkit.key_problem(dark, ["power"]))
        self.assertIn("前台", brickkit.key_problem(self.state(), ["a"], "vibe"))

    def test_secrets_are_blanked(self):
        for line in (b"GET /x?api_key=abc123&y=1", b'"Password": "abc123"', b"Authorization: Bearer abc123",
                     b'Token="abc123"'):
            got = brickkit.redact(line)
            self.assertNotIn(b"abc123", got, got)

    def test_unpack_stays_inside_the_folder(self):
        blob = io.BytesIO()
        with tarfile.open(fileobj=blob, mode="w:gz") as tar:
            for name in ("./.brickkit_collect/app.log", "../../evil.log"):
                info = tarfile.TarInfo(name)
                info.size = 2
                tar.addfile(info, io.BytesIO(b"hi"))
        with tempfile.TemporaryDirectory() as tmp:
            out = os.path.join(tmp, "a", "b")
            brickkit.unpack(blob.getvalue(), out)
            self.assertEqual(sorted(os.listdir(out)), ["app.log", "evil.log"])
            self.assertEqual(os.listdir(tmp), ["a"])

    @unittest.skipUnless(SH, "no POSIX sh")
    def test_state_script_runs(self):
        env = dict(os.environ, KIT_ROOT="/nowhere", PATH=os.path.dirname(SH) + os.pathsep + os.environ["PATH"])
        p = subprocess.run([SH, "-s"], input=brickkit.STATE_SH.encode(), capture_output=True, env=env, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertIn("没有", brickkit.format_state(brickkit.parse_state(p.stdout.decode())))


if __name__ == "__main__":
    unittest.main()

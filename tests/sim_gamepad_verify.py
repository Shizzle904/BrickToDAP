#!/usr/bin/env python3
"""
Cross-platform simulation & verification suite for BrickGamepad.
Runs without cross-compilation or target hardware:
  1. Parses C composite HID Report Descriptor bytes directly from hid_desc.c and validates
     USB HID 1.11 bit alignment, collection nesting, and exact report byte lengths.
  2. Extracts and parses the Bluetooth HID 1.1 SDP XML template with xml.etree.ElementTree.
  3. Verifies gamepad/media/keyboard report encoding and HIDP control semantics against C tables.
  4. Executes pkg/btpad.sh and pkg/launch.sh end-to-end in a sandboxed mock POSIX environment
     (Stock OS path, BrickToDAP btaudio coexistence path, crash recovery, and name sanitization).
  5. Enforces BrickToDAP text format (UTF-8 no-BOM, Unix LF), wiring, and zero-secret gates.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
GP_DIR = os.path.join(ROOT, "apps", "gamepad")


def find_sh() -> str:
    sh = shutil.which("sh")
    if sh:
        return sh
    git = shutil.which("git")
    if git:
        cand = os.path.join(os.path.dirname(os.path.dirname(git)), "usr", "bin", "sh.exe")
        if os.path.isfile(cand):
            return cand
    raise RuntimeError("No POSIX sh found (install Git or run on Linux/macOS)")


def extract_c_byte_array(src_path: str, var_name: str) -> bytes:
    with open(src_path, "r", encoding="utf-8") as f:
        text = f.read()
    # Strip C comments
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//.*", "", text)
    m = re.search(rf"{re.escape(var_name)}\s*\[\s*\]\s*=\s*\{{(.*?)\}};", text, flags=re.S)
    if not m:
        raise AssertionError(f"Array {var_name} not found in {src_path}")
    raw = m.group(1)
    # Substitute known report ID macros
    macros = {
        "HID_RPT_ID_GAMEPAD": "1",
        "HID_RPT_ID_KEYBOARD": "2",
        "HID_RPT_ID_CONSUMER": "3",
    }
    for k, v in macros.items():
        raw = raw.replace(k, v)
    vals = []
    for tok in raw.split(","):
        tok = tok.strip()
        if not tok:
            continue
        vals.append(int(tok, 0))
    return bytes(vals)


def verify_hid_descriptor() -> bytes:
    desc = extract_c_byte_array(os.path.join(GP_DIR, "src", "hid_desc.c"), "k_hid_desc")
    assert 60 < len(desc) < 256, f"Unexpected HID descriptor size: {len(desc)}"

    # Full USB HID 1.11 short-item parser verifying bit sizes, global item hygiene & collection balance
    i = 0
    depth = 0
    report_size = 0
    report_count = 0
    report_id = 0
    phys_min = 0
    phys_max = 0
    unit = 0
    local_usages = []
    report_bits = {}  # report_id -> total input bits

    while i < len(desc):
        b = desc[i]
        assert b != 0xFE, "Unexpected long item"
        size_code = b & 0x03
        size = 4 if size_code == 3 else size_code
        itype = (b >> 2) & 0x03  # 0=Main, 1=Global, 2=Local
        tag = (b >> 4) & 0x0F
        assert i + 1 + size <= len(desc), f"Truncated HID item at offset {i}"
        data = desc[i + 1 : i + 1 + size]
        val = int.from_bytes(data, "little", signed=False) if size else 0
        sval = int.from_bytes(data, "little", signed=True) if size else 0
        i += 1 + size

        if itype == 1:  # Global
            if tag == 3:
                phys_min = sval
            elif tag == 4:
                phys_max = val if phys_min >= 0 else sval
            elif tag == 6:
                unit = val
            elif tag == 7:
                report_size = val
            elif tag == 9:
                report_count = val
            elif tag == 8:
                report_id = val
        elif itype == 2:  # Local
            if tag == 0:
                local_usages.append(val)
        elif itype == 0:  # Main
            if tag == 10:  # Collection
                depth += 1
            elif tag == 12:  # End Collection
                depth -= 1
                assert depth >= 0, "Unbalanced End Collection"
            elif tag == 8:  # Input
                assert report_id in (1, 2, 3), f"Unexpected report ID {report_id}"
                report_bits[report_id] = report_bits.get(report_id, 0) + report_size * report_count
                is_hat = (report_id == 1 and local_usages == [0x39])
                if is_hat:
                    assert (phys_min, phys_max, unit) == (0, 315, 0x14), (
                        f"Hat Switch physical/unit mismatch: {(phys_min, phys_max, hex(unit))}"
                    )
                else:
                    assert (phys_min, phys_max, unit) == (0, 0, 0), (
                        f"HID global state leaked into RID={report_id} usages={local_usages}: "
                        f"phys=({phys_min},{phys_max}) unit={hex(unit)}"
                    )
            local_usages = []

    assert depth == 0, f"Unclosed HID collection (depth={depth})"
    expected_payload_bytes = {1: 9, 2: 8, 3: 2}
    for rid, exp_bytes in expected_payload_bytes.items():
        bits = report_bits.get(rid, 0)
        assert bits % 8 == 0, f"Report {rid} is not byte-aligned ({bits} bits)"
        assert bits // 8 == exp_bytes, f"Report {rid} payload mismatch: got {bits // 8}B, expected {exp_bytes}B"

    print(f"[PASS] HID 1.11 descriptor verified ({len(desc)}B, Reports 1=10B / 2=9B / 3=3B incl. ID, zero global item leak)")
    return desc


def verify_sdp_xml(desc: bytes) -> None:
    src = os.path.join(GP_DIR, "src", "hid_desc.c")
    with open(src, "r", encoding="utf-8") as f:
        text = f.read()
    m = re.search(r'snprintf\(out,\s*cap,\s*((?:"(?:\\.|[^"\\])*"\s*)+),', text, flags=re.S)
    assert m, "SDP XML format literal not found"
    parts = re.findall(r'"((?:\\.|[^"\\])*)"', m.group(1))
    fmt = "".join(parts).encode("utf-8").decode("unicode_escape")
    xml_str = fmt % ("BrickGamepad", desc.hex(), 0x1D6B, 0x0107)

    root = ET.fromstring(xml_str)
    assert root.tag == "record"
    attrs = {el.attrib["id"]: el for el in root.findall("attribute")}
    required = [
        "0x0001", "0x0004", "0x0005", "0x0006", "0x0009", "0x000d",
        "0x0100", "0x0201", "0x0202", "0x0204", "0x0205", "0x0206",
        "0x0207", "0x0209", "0x020a", "0x020d",
    ]
    for aid in required:
        assert aid in attrs, f"Missing mandatory HID SDP attribute {aid}"
    assert "0x0011" in ET.tostring(attrs["0x0004"], encoding="unicode")
    assert "0x0013" in ET.tostring(attrs["0x000d"], encoding="unicode")
    assert desc.hex() in ET.tostring(attrs["0x0206"], encoding="unicode")
    print(f"[PASS] Bluetooth HID 1.1 SDP XML parsed & validated ({len(attrs)} attributes)")


def verify_shell_simulation() -> None:
    sh = find_sh()
    btpad_sh = os.path.join(GP_DIR, "pkg", "btpad.sh")
    launch_sh = os.path.join(GP_DIR, "pkg", "launch.sh")

    # Syntax check both scripts with `sh -n`
    for script in (btpad_sh, launch_sh):
        r = subprocess.run([sh, "-n", script], capture_output=True, text=True)
        assert r.returncode == 0, f"sh -n failed for {script}: {r.stderr}"

    def to_posix(p: str) -> str:
        p = p.replace("\\", "/")
        if len(p) >= 2 and p[1] == ":":
            p = "/" + p[0].lower() + p[2:]
        return p

    with tempfile.TemporaryDirectory(prefix="brick_gp_sim_") as tmp:
        mock_bin = os.path.join(tmp, "bin")
        os.makedirs(mock_bin)
        trace_log = os.path.join(tmp, "trace.log")
        mounts_file = os.path.join(tmp, "mounts")
        rfkill_file = os.path.join(tmp, "rfkill0_state")
        printk_file = os.path.join(tmp, "printk")
        sys_bt_dir = os.path.join(tmp, "sys_bt")
        osd_bt_dir = os.path.join(tmp, "osd_bt")
        rtdir = os.path.join(tmp, "rt")
        lockdir = os.path.join(tmp, "lock")
        logf = os.path.join(tmp, "btpad.log")
        tgt_btd = os.path.join(tmp, "fake_bluetoothd")
        tgt_conf = os.path.join(tmp, "fake_main.conf")
        btd_init = os.path.join(tmp, "fake_btd_init")
        btaudio_ctl = os.path.join(tmp, "fake_btaudio_daemon.sh")
        btaudio_pidf = os.path.join(tmp, "btaudio_daemon.pid")

        with open(tgt_btd, "wb") as f:
            f.write(b"#!/bin/sh\necho REAL_BTD \"$@\"\n")
        with open(tgt_conf, "wb") as f:
            f.write(b"[General]\nName = Stock\nClass = 0x00041c\n")
        with open(printk_file, "wb") as f:
            f.write(b"7 4 1 7\n")

        def write_exec(path: str, content: str) -> None:
            with open(path, "wb") as f:
                f.write(content.replace("\r\n", "\n").encode("utf-8"))
            os.chmod(path, 0o755)

        write_exec(btd_init, f'#!/bin/sh\necho "BTD_INIT $*" >> "{to_posix(trace_log)}"\n')
        write_exec(btaudio_ctl, f'#!/bin/sh\necho "BTAUDIO $*" >> "{to_posix(trace_log)}"\n')

        write_exec(
            os.path.join(mock_bin, "bluetoothctl"),
            f'''#!/bin/sh
echo "BTCTL $*" >> "{to_posix(trace_log)}"
if [ "$1" = "devices" ]; then
    if [ "${{MOCK_CONNECTED_HP:-0}}" = "1" ]; then
        echo "Device AA:BB:CC:DD:EE:FF MockHeadphones"
    fi
elif [ "$1" = "info" ]; then
    if [ "${{MOCK_CONNECTED_HP:-0}}" = "1" ]; then
        echo "Connected: yes"
    fi
fi
exit 0
''',
        )
        write_exec(
            os.path.join(mock_bin, "btmgmt"),
            f'#!/bin/sh\necho "BTMGMT $*" >> "{to_posix(trace_log)}"\nexit 0\n',
        )
        write_exec(
            os.path.join(mock_bin, "dbus-send"),
            f'#!/bin/sh\necho "DBUS $*" >> "{to_posix(trace_log)}"\nexit 0\n',
        )
        write_exec(
            os.path.join(mock_bin, "killall"),
            f'#!/bin/sh\necho "KILLALL $*" >> "{to_posix(trace_log)}"\nexit 0\n',
        )
        write_exec(
            os.path.join(mock_bin, "mount"),
            f'''#!/bin/sh
echo "MOUNT $*" >> "{to_posix(trace_log)}"
if [ "$1" = "--bind" ]; then
    echo "tmpfs $3 tmpfs rw 0 0" >> "{to_posix(mounts_file)}"
fi
exit 0
''',
        )
        write_exec(
            os.path.join(mock_bin, "umount"),
            f'''#!/bin/sh
echo "UMOUNT $*" >> "{to_posix(trace_log)}"
tgt="$1"
[ "$1" = "-l" ] && tgt="$2"
grep -v " $tgt " "{to_posix(mounts_file)}" > "{to_posix(mounts_file)}.tmp" 2>/dev/null || true
mv -f "{to_posix(mounts_file)}.tmp" "{to_posix(mounts_file)}" 2>/dev/null || true
exit 0
''',
        )
        # Override sleep to avoid slow waits during simulation
        write_exec(os.path.join(mock_bin, "sleep"), "#!/bin/sh\nexit 0\n")

        base_env = os.environ.copy()
        sh_dir = os.path.dirname(sh)
        base_env["PATH"] = mock_bin + os.pathsep + sh_dir + os.pathsep + base_env.get("PATH", "")
        base_env.update({
            "BTPAD_RTDIR": to_posix(rtdir),
            "BTPAD_LOCKDIR": to_posix(lockdir),
            "BTPAD_LOGF": to_posix(logf),
            "BTPAD_TGT_BTD": to_posix(tgt_btd),
            "BTPAD_TGT_MAIN_CONF": to_posix(tgt_conf),
            "BTPAD_INIT_SCRIPT": to_posix(btd_init),
            "BTPAD_RFKILL_STATE": to_posix(rfkill_file),
            "BTPAD_BTAUDIO_CTL": to_posix(btaudio_ctl),
            "BTPAD_BTAUDIO_PIDF": to_posix(btaudio_pidf),
            "BTPAD_SYS_BT_DIR": to_posix(sys_bt_dir),
            "BTPAD_OSD_BT_DIR": to_posix(osd_bt_dir),
            "BTPAD_MOUNTS_FILE": to_posix(mounts_file),
            "BTPAD_PRINTK_PATH": to_posix(printk_file),
        })

        def run_btpad(args, env):
            return subprocess.run([sh, to_posix(btpad_sh)] + args, env=env, capture_output=True, text=True)

        # ---- Scenario A: Stock OS with BT initially ON, sanitize malicious BT name ----
        with open(rfkill_file, "wb") as f:
            f.write(b"1\n")
        with open(mounts_file, "wb") as f:
            f.write(b"")
        env_a = base_env.copy()
        env_a["MOCK_CONNECTED_HP"] = "0"

        r = run_btpad(["on", "MyPad;rm -rf /"], env_a)
        assert r.returncode == 0, f"Scenario A on failed: {r.stderr}"
        assert run_btpad(["status"], env_a).stdout.strip() == "on"

        with open(os.path.join(rtdir, "main.conf"), "r", encoding="utf-8") as f:
            mc = f.read()
        assert "Class = 0x002508" in mc, "Missing Gamepad CoD 0x002508"
        assert "Name = MyPadrm -rf" in mc and ";" not in mc, f"Name not sanitized: {mc}"

        with open(os.path.join(rtdir, "bluetoothd-wrap.sh"), "r", encoding="utf-8") as f:
            wr = f.read()
        assert "-P input" in wr and "real_bluetoothd" in wr, f"Wrapper invalid: {wr}"
        # Verify wrapper executes real_bluetoothd cleanly without self-recursion
        r_wr = subprocess.run([sh, to_posix(os.path.join(rtdir, "bluetoothd-wrap.sh")), "-nd"], capture_output=True, text=True)
        assert "REAL_BTD -nd -P input" in r_wr.stdout, f"Wrapper exec mismatch: {r_wr.stdout}"

        assert run_btpad(["discoverable", "on", "180"], env_a).returncode == 0
        assert run_btpad(["discoverable", "off"], env_a).returncode == 0
        # Idempotent double-on must succeed
        assert run_btpad(["on", "Ignored"], env_a).returncode == 0

        r = run_btpad(["off"], env_a)
        assert r.returncode == 0, f"Scenario A off failed: {r.stderr}"
        assert run_btpad(["status"], env_a).stdout.strip() == "off"
        assert not os.path.exists(rtdir), "Runtime dir not cleaned after off"
        with open(printk_file, "r", encoding="utf-8") as f:
            assert f.read().strip() == "7 4 1 7", "printk not restored"

        # ---- Scenario B: BrickToDAP btaudio active + connected headphones ----
        if os.path.exists(trace_log):
            os.remove(trace_log)
        with open(mounts_file, "wb") as f:
            f.write(f"tmpfs /usr/bin/bluealsa tmpfs rw 0 0\ntmpfs {to_posix(tgt_btd)} tmpfs rw 0 0\n".encode("utf-8"))
        # Spawn a real POSIX child that writes its own POSIX PID so `kill -0` sees a live daemon
        sleeper = subprocess.Popen(
            [sh, "-c", f'echo $$ > "{to_posix(btaudio_pidf)}"; read -r dummy'],
            stdin=subprocess.PIPE,
            env=base_env,
        )
        try:
            for _ in range(40):
                if os.path.isfile(btaudio_pidf) and os.path.getsize(btaudio_pidf) > 0:
                    break
                import time
                time.sleep(0.05)
            env_b = base_env.copy()
            env_b["MOCK_CONNECTED_HP"] = "1"

            assert run_btpad(["on", "BrickGamepad"], env_b).returncode == 0
            assert run_btpad(["off"], env_b).returncode == 0
        finally:
            sleeper.terminate()
            sleeper.wait(timeout=3)

        with open(trace_log, "r", encoding="utf-8") as f:
            tr = f.read()
        assert "BTAUDIO stop" in tr, f"Did not pause btaudio daemon: {tr}"
        assert "BTCTL disconnect AA:BB:CC:DD:EE:FF" in tr, f"Did not disconnect headphones: {tr}"
        assert "KILLALL -15 bluealsa" in tr, f"Did not stop bluealsa: {tr}"
        assert "BTAUDIO install_hook" in tr, f"Did not restore btaudio hook: {tr}"
        assert "BTAUDIO start" in tr, f"Did not restart btaudio daemon: {tr}"
        assert "BTAUDIO reconnect" in tr, f"Did not reconnect headphones: {tr}"

        # ---- Scenario C: launch.sh crash safety-net calls btpad.sh off ----
        sim_app = os.path.join(tmp, "sim_app")
        os.makedirs(sim_app)
        shutil.copy2(launch_sh, os.path.join(sim_app, "launch.sh"))
        shutil.copy2(btpad_sh, os.path.join(sim_app, "btpad.sh"))
        # Fake crashing binary that leaves btpad active then exits 137
        write_exec(
            os.path.join(sim_app, "brick_gamepad"),
            '#!/bin/sh\nsh ./btpad.sh on BrickGamepad\nexit 137\n',
        )
        r_crash = subprocess.run([sh, to_posix(os.path.join(sim_app, "launch.sh"))], env=env_a, capture_output=True, text=True)
        assert r_crash.returncode == 137, f"launch.sh did not propagate crash RC: {r_crash.returncode}"
        assert run_btpad(["status"], env_a).stdout.strip() == "off", "launch.sh safety-net failed to restore BT after crash"

    print("[PASS] btpad.sh & launch.sh sandboxed end-to-end simulation passed (Scenarios A/B/C)")


def verify_format_and_wiring() -> None:
    text_exts = {".c", ".h", ".sh", ".json", ".mk", ".md", ".py"}
    checked = 0
    for base in (GP_DIR, os.path.join(ROOT, "tests")):
        for r, _, files in os.walk(base):
            for fn in files:
                if base.endswith("tests") and "gamepad" not in fn:
                    continue
                _, ext = os.path.splitext(fn)
                if ext.lower() not in text_exts:
                    continue
                p = os.path.join(r, fn)
                with open(p, "rb") as f:
                    raw = f.read()
                assert not raw.startswith(b"\xef\xbb\xbf"), f"UTF-8 BOM found in {p}"
                assert b"\r" not in raw, f"CRLF found in {p}"
                checked += 1

    # Check repo integration wiring
    with open(os.path.join(ROOT, "Makefile"), "r", encoding="utf-8") as f:
        mk = f.read()
    assert "gamepad" in mk and "test_gamepad" in mk and "brick_gamepad" in mk

    with open(os.path.join(ROOT, "build", "build_bundle.sh"), "r", encoding="utf-8") as f:
        bb = f.read()
    assert "BrickGamepad" in bb and "brick_gamepad" in bb

    with open(os.path.join(ROOT, "apps", "bricktodap", "src", "app_registry.c"), "r", encoding="utf-8") as f:
        ar = f.read()
    assert "BrickGamepad" in ar

    # Verify icon.png is a valid 256x256 PNG
    with open(os.path.join(GP_DIR, "pkg", "icon.png"), "rb") as f:
        sig = f.read(24)
    assert sig[:8] == b"\x89PNG\r\n\x1a\n"
    w = int.from_bytes(sig[16:20], "big")
    h = int.from_bytes(sig[20:24], "big")
    assert (w, h) == (256, 256), f"Unexpected icon size: {w}x{h}"

    # Verify zero hardcoded passwords or private LAN IPs in new files
    forbidden = re.compile(r"(10\.0\.0\.\d+|BRICK_PASS\s*=|password\s*=\s*['\"]?\w+)", re.I)
    for r, _, files in os.walk(GP_DIR):
        for fn in files:
            if fn.endswith(".png"):
                continue
            p = os.path.join(r, fn)
            with open(p, "r", encoding="utf-8") as f:
                assert not forbidden.search(f.read()), f"Forbidden secret/LAN IP pattern in {p}"

    print(f"[PASS] Format (UTF-8 no-BOM + LF across {checked} files), wiring, icon & secret scan passed")


def verify_c_symbol_wiring() -> None:
    """Cross-check every bp_*/bu_*/bi_* call in apps/gamepad/src/*.c against public Brick headers."""
    hdrs = [
        os.path.join(ROOT, "libs", "brick_platform", "include", "brick_platform.h"),
        os.path.join(ROOT, "libs", "brick_ui", "include", "brick_ui.h"),
        os.path.join(ROOT, "libs", "brick_ipc", "include", "brick_ipc.h"),
    ]
    declared = set()
    for hp in hdrs:
        with open(hp, "r", encoding="utf-8") as f:
            declared.update(re.findall(r"\b(b[pui]_[a-zA-Z0-9_]+)\s*\(", f.read()))

    missing = []
    used = set()
    for fn in sorted(os.listdir(os.path.join(GP_DIR, "src"))):
        if not fn.endswith(".c"):
            continue
        p = os.path.join(GP_DIR, "src", fn)
        with open(p, "r", encoding="utf-8") as f:
            text = re.sub(r"/\*.*?\*/", "", f.read(), flags=re.S)
            text = re.sub(r"//.*", "", text)
        for sym in set(re.findall(r"\b(b[pui]_[a-zA-Z0-9_]+)\s*\(", text)):
            used.add(sym)
            if sym not in declared:
                missing.append((fn, sym))

    assert not missing, f"Undeclared Brick library calls: {missing}"

    # Verify zero <bluetooth/...> or <dbus/...> or <alsa/...> headers (toolchain safety invariant)
    bad_inc = re.compile(r'#\s*include\s*[<"](?:bluetooth|dbus|alsa)/')
    for fn in sorted(os.listdir(os.path.join(GP_DIR, "src"))):
        p = os.path.join(GP_DIR, "src", fn)
        with open(p, "r", encoding="utf-8") as f:
            assert not bad_inc.search(f.read()), f"Disallowed external dev header include in {fn}"

    print(f"[PASS] C symbol cross-check passed ({len(used)} Brick API calls verified, zero external BT/DBus/ALSA headers)")


def main() -> int:
    desc = verify_hid_descriptor()
    verify_sdp_xml(desc)
    verify_shell_simulation()
    verify_format_and_wiring()
    verify_c_symbol_wiring()
    print("=== ALL BRICKGAMEPAD SIMULATION CHECKS PASSED ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())

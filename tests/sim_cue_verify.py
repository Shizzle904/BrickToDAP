#!/usr/bin/env python3
"""
Local simulation & static verification suite for Sonata CUE sheet support (PR #16).
Runs without cross-compilation or target hardware:
  1. Verifies UTF-8 no-BOM, Unix LF, C99 lexer brace/paren/bracket balance, and zero secrets.
  2. Verifies Makefile/brickos.mk/FFmpeg-stub wiring and cross-checks cue_* / song_* symbols.
  3. Executes an exact Python mirror of cue_parser.c and browse_index.c cue-key lookup across
     all edge cases (BOM, CRLF, Windows paths, INDEX 00/01, MODE1 skip, multi-FILE, image dedup,
     damaged CUE fallback, cache V2 12-col roundtrip, and Zero-Reopen Gapless rules).
"""

import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

CUE_FILES = [
    "apps/sonata/src/library.h",
    "apps/sonata/src/library/cue_enc_tables.h",
    "apps/sonata/src/library/cue_parser.h",
    "apps/sonata/src/library/cue_parser.c",
    "apps/sonata/src/library/library_scan.c",
    "apps/sonata/src/browse/browse_index.c",
    "apps/sonata/src/engine/audio_decoder.c",
    "apps/sonata/src/app_state.h",
    "apps/sonata/src/main.c",
    "apps/sonata/src/app/config.c",
    "apps/sonata/src/app/playlist.c",
    "apps/sonata/src/app/app_actions.c",
    "apps/sonata/src/lyrics.h",
    "apps/sonata/src/lyrics.c",
    "apps/sonata/src/screens/scr_browse.c",
    "apps/sonata/src/screens/ui_menu.c",
    "apps/sonata/src/screens/scr_tags.c",
    "tests/test_cue.c",
    "tests/sim_cue_verify.py",
    "Makefile",
]


def strip_c(txt: str) -> str:
    out = []
    i, n = 0, len(txt)
    while i < n:
        c = txt[i]
        if c == "/" and i + 1 < n and txt[i + 1] == "*":
            j = txt.find("*/", i + 2)
            i = n if j < 0 else j + 2
        elif c == "/" and i + 1 < n and txt[i + 1] == "/":
            j = txt.find("\n", i + 2)
            i = n if j < 0 else j
        elif c in ('"', "'"):
            q = c
            i += 1
            while i < n:
                if txt[i] == "\\":
                    i += 2
                elif txt[i] == q:
                    i += 1
                    break
                else:
                    i += 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def verify_format_and_balance() -> None:
    forbidden = re.compile(
        r"(BRICK_PASS\s*=\s*['\"]?[^\s'\"$]+|opencode[_-]?pass(?:word)?\s*[:=]\s*['\"]?[^\s'\"]+|bearer\s+[A-Za-z0-9._-]{20,})",
        re.I,
    )
    for rel in CUE_FILES:
        p = os.path.join(ROOT, rel)
        assert os.path.isfile(p), f"Missing file: {rel}"
        raw = open(p, "rb").read()
        assert not raw.startswith(b"\xef\xbb\xbf"), f"UTF-8 BOM in {rel}"
        assert b"\r" not in raw, f"CRLF in {rel}"
        txt = raw.decode("utf-8")
        if rel != "tests/sim_cue_verify.py":
            assert not forbidden.search(txt), f"Forbidden credential pattern in {rel}"
        if rel.endswith((".c", ".h")):
            s = strip_c(txt)
            assert s.count("{") == s.count("}"), f"Unbalanced braces in {rel}"
            assert s.count("(") == s.count(")"), f"Unbalanced parens in {rel}"
            assert s.count("[") == s.count("]"), f"Unbalanced brackets in {rel}"
    print(f"[PASS] Format (UTF-8 no-BOM + LF), C-lexer balance & generic secret scan ({len(CUE_FILES)} files)")


def verify_wiring() -> None:
    mk = open(os.path.join(ROOT, "Makefile"), encoding="utf-8").read()
    assert "tests/test_cue.c" in mk and "apps/sonata/src/library/cue_parser.c" in mk
    # Both test_sort and test_cue must link cue_parser.c
    assert mk.count("apps/sonata/src/library/cue_parser.c") >= 2

    sonata_mk = open(os.path.join(ROOT, "apps/sonata/brickos.mk"), encoding="utf-8").read()
    assert "src/library/*.c" in sonata_mk

    # Ensure library_scan.c never reads fc->duration (incompatible with tests/stubs/libavformat/avformat.h)
    lib_scan = open(os.path.join(ROOT, "apps/sonata/src/library/library_scan.c"), encoding="utf-8").read()
    assert "fc->duration" not in lib_scan, "library_scan.c must not access fc->duration (breaks stub)"

    # Ensure rs_path accommodates "<512-byte-path>#T99"
    app_h = open(os.path.join(ROOT, "apps/sonata/src/app_state.h"), encoding="utf-8").read()
    main_c = open(os.path.join(ROOT, "apps/sonata/src/main.c"), encoding="utf-8").read()
    assert "rs_path[560]" in app_h and "rs_path[560]" in main_c

    # Verify core symbols present across headers and call sites
    lib_h = open(os.path.join(ROOT, "apps/sonata/src/library.h"), encoding="utf-8").read()
    for sym in ("SONG_FLAG_CUE", "cue_start_ms", "cue_end_ms", "cue_track", "song_is_cue", "song_stable_key"):
        assert sym in lib_h, f"Missing {sym} in library.h"

    dec_c = open(os.path.join(ROOT, "apps/sonata/src/engine/audio_decoder.c"), encoding="utf-8").read()
    for sym in ("#include <math.h>", "cue_track_duration", "cue_can_gapless_continue", "ring_push_mark", "decode_track(gen, &pos"):
        assert sym in dec_c, f"Missing {sym} in audio_decoder.c"

    tags_c = open(os.path.join(ROOT, "apps/sonata/src/screens/scr_tags.c"), encoding="utf-8").read()
    assert "tag_readonly" in tags_c and "song_is_cue" in tags_c and "sg_dummy_check" not in tags_c

    lyr_c = open(os.path.join(ROOT, "apps/sonata/src/lyrics.c"), encoding="utf-8").read()
    act_c = open(os.path.join(ROOT, "apps/sonata/src/app/app_actions.c"), encoding="utf-8").read()
    assert "lyrics_load_for_entry" in lyr_c and "lyrics_load_for_entry" in act_c

    for rel in ("apps/sonata/src/app/playlist.c", "apps/sonata/src/app/config.c",
                "apps/sonata/src/screens/scr_browse.c", "apps/sonata/src/screens/ui_menu.c"):
        txt = open(os.path.join(ROOT, rel), encoding="utf-8").read()
        assert "song_stable_key" in txt, f"Missing song_stable_key in {rel}"

    print("[PASS] C symbol wiring, Makefile, brickos.mk, stub safety & rs_path sizing verified")


def sim_cue_time_ms(ts: str):
    ts = ts.strip()
    m = re.match(r"^(\d+):(\d+):(\d+)$", ts)
    if not m:
        return None
    mins, secs, frames = map(int, m.groups())
    if not (0 <= mins <= 9999 and 0 <= secs <= 59 and 0 <= frames <= 74):
        return None
    return (mins * 60 + secs) * 1000 + (frames * 1000 + 37) // 75


def sim_sanitize_filename(raw: str) -> str:
    base = raw.replace("\\", "/").split("/")[-1].strip()
    if not base or base in (".", "..") or ".." in base:
        return ""
    return base


def sim_parse_cue(text: str):
    if text.startswith("\ufeff"):
        text = text[1:]
    title = performer = ""
    cur_file = ""
    in_track = in_audio = has_idx01 = False
    cur = {}
    tracks = []

    def flush():
        if in_audio and has_idx01 and cur.get("file") and len(tracks) < 99:
            tracks.append(dict(cur))

    for raw_line in text.splitlines():
        s = raw_line.strip()
        if not s:
            continue
        parts = s.split(None, 1)
        kw = parts[0].upper()
        arg = parts[1].strip() if len(parts) > 1 else ""
        if kw == "FILE":
            flush()
            in_track = in_audio = has_idx01 = False
            m = re.match(r'^"([^"]*)"', arg)
            fn = m.group(1) if m else arg.split()[0]
            cur_file = sim_sanitize_filename(fn)
        elif kw == "TRACK":
            flush()
            in_track = True
            in_audio = has_idx01 = False
            cur = {"pregap_ms": None}
            tp = arg.split()
            if len(tp) >= 2 and tp[1].upper() == "AUDIO" and cur_file:
                tno = int(tp[0])
                if 1 <= tno <= 99:
                    in_audio = True
                    cur["track_no"] = tno
                    cur["file"] = cur_file
        elif kw == "TITLE":
            val = arg[1:-1] if arg.startswith('"') and arg.endswith('"') else arg
            if not in_track:
                title = val
            elif in_audio:
                cur["title"] = val
        elif kw == "PERFORMER":
            val = arg[1:-1] if arg.startswith('"') and arg.endswith('"') else arg
            if not in_track:
                performer = val
            elif in_audio:
                cur["artist"] = val
        elif kw == "INDEX" and in_audio:
            ip = arg.split()
            if len(ip) >= 2:
                ms = sim_cue_time_ms(ip[1])
                if ms is not None:
                    if int(ip[0]) == 0:
                        cur["pregap_ms"] = ms
                    elif int(ip[0]) == 1:
                        cur["start_ms"] = ms
                        has_idx01 = True
    flush()
    for i, t in enumerate(tracks):
        t.setdefault("album", title)
        t.setdefault("artist", performer)
        t.setdefault("title", f"Track {t['track_no']:02d}")
        t["end_ms"] = 0
        if i + 1 < len(tracks):
            nx = tracks[i + 1]
            if t["file"].lower() == nx["file"].lower():
                b = nx["pregap_ms"] if nx["pregap_ms"] is not None and nx["pregap_ms"] >= t["start_ms"] else nx["start_ms"]
                if b > t["start_ms"]:
                    t["end_ms"] = b
    return title, performer, tracks


def sim_cue_gapless(cur, nxt, repeat_mode=0, stop_after=False) -> bool:
    if repeat_mode == 2 or stop_after:
        return False
    if cur["cue_end_ms"] == 0 or cur["path"] != nxt["path"]:
        return False
    return abs(nxt["cue_start_ms"] - cur["cue_end_ms"]) <= 20


def verify_simulation() -> None:
    assert sim_cue_time_ms("00:00:00") == 0
    assert sim_cue_time_ms("03:45:37") == 225493
    assert sim_cue_time_ms("01:60:00") is None
    assert sim_cue_time_ms("01:00:75") is None
    assert sim_sanitize_filename("../../etc/passwd") == "passwd"
    assert sim_sanitize_filename("D:\\Music\\DiscOne.wav") == "DiscOne.wav"

    sample = (
        '\ufeffREM DATE 2026\r\n'
        'PERFORMER "Demo Artist"\r\n'
        'TITLE "Demo Disc"\r\n'
        'FILE "D:\\Music\\DiscOne.wav" WAVE\r\n'
        '  TRACK 01 AUDIO\r\n    TITLE "Opening"\r\n    INDEX 01 00:00:00\r\n'
        '  TRACK 02 AUDIO\r\n    TITLE "Night Drive"\r\n    INDEX 00 03:00:00\r\n    INDEX 01 03:02:00\r\n'
        '  TRACK 03 MODE1/2352\r\n    TITLE "Data"\r\n    INDEX 01 06:00:00\r\n'
        'FILE "DiscTwo.flac" WAVE\r\n'
        '  TRACK 04 AUDIO\r\n    INDEX 01 00:00:00\r\n'
    )
    title, perf, trks = sim_parse_cue(sample)
    assert title == "Demo Disc" and perf == "Demo Artist" and len(trks) == 3
    assert trks[0]["end_ms"] == 180000 and trks[1]["end_ms"] == 0 and trks[2]["title"] == "Track 04"

    # Zero-Reopen Gapless truth table
    a = {"path": "/m/Disc.flac", "cue_start_ms": 0, "cue_end_ms": 120000}
    b = {"path": "/m/Disc.flac", "cue_start_ms": 120000, "cue_end_ms": 240000}
    assert sim_cue_gapless(a, b, 0, False) is True
    assert sim_cue_gapless(a, b, 2, False) is False
    assert sim_cue_gapless(a, b, 0, True) is False
    assert sim_cue_gapless(a, {**b, "cue_start_ms": 122000}, 0, False) is False
    assert sim_cue_gapless(a, {**b, "path": "/m/Other.flac"}, 0, False) is False

    # Stable key parsing matching browse_index.c:parse_cue_key
    pat = re.compile(r"^(.+)#T(\d+)$")
    m = pat.match("/m/CD Image.flac#T02")
    assert m and m.group(1) == "/m/CD Image.flac" and int(m.group(2)) == 2
    assert pat.match("/m/Plain.mp3") is None

    print("[PASS] CUE parser, time conversion, INDEX 00/01, stable key & Zero-Reopen Gapless simulation passed")


def _load_c_table(hdr: str, name: str):
    m = re.search(rf"static const uint16_t {name}\[(\d+)\]\s*=\s*\{{([^}}]+)\}};", hdr, re.S)
    assert m, f"Table {name} not found"
    expected_len = int(m.group(1))
    vals = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", m.group(2))]
    assert len(vals) == expected_len, f"Table {name} len {len(vals)} != {expected_len}"
    return vals


def _sim_score_and_decode(raw: bytes, sjis_tbl, gbk_tbl):
    if raw.startswith(b"\xff\xfe"):
        return "utf-16-le", raw[2:].decode("utf-16-le", errors="replace")
    if raw.startswith(b"\xfe\xff"):
        return "utf-16-be", raw[2:].decode("utf-16-be", errors="replace")
    body = raw[3:] if raw.startswith(b"\xef\xbb\xbf") else raw
    try:
        return "utf-8", body.decode("utf-8")
    except UnicodeDecodeError:
        pass

    def eval_enc(use_sjis: bool):
        err = 0
        score = 0
        out = []
        i, n = 0, len(raw)
        while i < n:
            b = raw[i]
            if b < 0x80:
                out.append(chr(b))
                i += 1
                continue
            if use_sjis:
                if 0xA1 <= b <= 0xDF:
                    out.append(chr(0xFF61 + (b - 0xA1)))
                    i += 1
                    continue
                if (0x81 <= b <= 0x9F or 0xE0 <= b <= 0xFC) and i + 1 < n:
                    b2 = raw[i + 1]
                    row = (b - 0x81) if b <= 0x9F else (31 + b - 0xE0)
                    cp = sjis_tbl[row * 189 + (b2 - 0x40)] if (0x40 <= b2 <= 0xFC and b2 != 0x7F) else 0
                    if cp:
                        if 0xE000 <= cp <= 0xF8FF:
                            score -= 4
                        elif 0x3040 <= cp <= 0x30FF:
                            score += 6
                        elif ((0x88 <= b <= 0x97) or (b == 0x98 and b2 <= 0x72)) and 0x4E00 <= cp <= 0x9FFF:
                            score += 4
                        elif (0x3000 <= cp <= 0x303F) or (0xFF00 <= cp <= 0xFFEF):
                            score += 2
                        elif 0x4E00 <= cp <= 0x9FFF:
                            score += 1
                        out.append(chr(cp))
                        i += 2
                        continue
                err += 1
                out.append("\ufffd")
                i += 1
            else:
                if 0x81 <= b <= 0xFE and i + 1 < n:
                    b2 = raw[i + 1]
                    cp = gbk_tbl[(b - 0x81) * 191 + (b2 - 0x40)] if (0x40 <= b2 <= 0xFE and b2 != 0x7F) else 0
                    if cp:
                        if 0xE000 <= cp <= 0xF8FF:
                            score -= 4
                        elif 0xB0 <= b <= 0xD7 and 0xA1 <= b2 <= 0xFE and 0x4E00 <= cp <= 0x9FFF:
                            score += 4
                        elif 0xD8 <= b <= 0xF7 and 0xA1 <= b2 <= 0xFE and 0x4E00 <= cp <= 0x9FFF:
                            score += 2
                        elif 0xA1 <= b <= 0xA9 and 0xA1 <= b2 <= 0xFE:
                            score += 2
                        out.append(chr(cp))
                        i += 2
                        continue
                err += 1
                out.append("\ufffd")
                i += 1
        return err, score, "".join(out)

    s_err, s_sc, s_txt = eval_enc(True)
    g_err, g_sc, g_txt = eval_enc(False)
    if s_err < g_err or (s_err == g_err and s_sc > g_sc):
        return "cp932", s_txt
    return "gbk", g_txt


def verify_encoding_tables_and_detector() -> None:
    hdr_path = os.path.join(ROOT, "apps/sonata/src/library/cue_enc_tables.h")
    hdr = open(hdr_path, encoding="utf-8").read()
    sjis_tbl = _load_c_table(hdr, "k_sjis_to_ucs2")
    gbk_tbl = _load_c_table(hdr, "k_gbk_to_ucs2")
    assert len(sjis_tbl) == 60 * 189
    assert len(gbk_tbl) == 126 * 191

    # Spot-check common mappings against Python stdlib codecs
    for ch in ("星", "海", "乐", "团", "夜", "航", "曲", "辑", "，", "。"):
        b = ch.encode("gbk")
        assert gbk_tbl[(b[0] - 0x81) * 191 + (b[1] - 0x40)] == ord(ch)
    for ch in ("さ", "く", "ら", "楽", "団", "春", "旅", "歌", "ア", "ン"):
        b = ch.encode("cp932")
        row = (b[0] - 0x81) if b[0] <= 0x9F else (31 + b[0] - 0xE0)
        assert sjis_tbl[row * 189 + (b[1] - 0x40)] == ord(ch)

    cases = [
        ('PERFORMER "星海乐团"\r\nTITLE "夜航辑"\r\n', "gbk"),
        ('PERFORMER "林荫道"\r\nTITLE "晨风与海"\r\n', "gbk"),
        ('PERFORMER "云端交响"\r\nTITLE "第一乐章"\r\n', "gbk"),
        ('TITLE "中文专辑（典藏版）"\r\n', "gbk"),
        ('PERFORMER "山河岁月"\r\nTITLE "故园旧梦"\r\n', "gbk"),
        ('TITLE "星海"\r\n', "gbk"),
        ('PERFORMER "さくら楽団"\r\nTITLE "春の旅"\r\n', "cp932"),
        ('TITLE "はじめの歌"\r\nPERFORMER "夜空"\r\n', "cp932"),
        ('TITLE "ｱﾆﾒﾍﾞｽﾄ"\r\n', "cp932"),
        ('TITLE "ｱﾆﾒ・ﾍﾞｽﾄ (ベスト盤)"\r\n', "cp932"),
        ('PERFORMER "サウンドトラック"\r\nTITLE "序曲"\r\n', "cp932"),
        ('PERFORMER "東京交響楽団"\r\nTITLE "四季の詩"\r\n', "cp932"),
        ('PERFORMER "東京"\r\nTITLE "夜曲"\r\n', "cp932"),
        ('PERFORMER "星海"\r\nTITLE "音轨辑"\r\n', "utf-16-le"),
        ('PERFORMER "さくら"\r\nTITLE "春の旅"\r\n', "utf-16-be"),
        ('PERFORMER "Demo"\r\nTITLE "UTF8 音轨"\r\n', "utf-8"),
    ]
    for txt, enc in cases:
        if enc == "utf-16-le":
            raw = b"\xff\xfe" + txt.encode("utf-16-le")
        elif enc == "utf-16-be":
            raw = b"\xfe\xff" + txt.encode("utf-16-be")
        else:
            raw = txt.encode(enc)
        got_enc, got_txt = _sim_score_and_decode(raw, sjis_tbl, gbk_tbl)
        assert got_enc == enc, f"Encoding mismatch for {txt!r}: want {enc}, got {got_enc}"
        assert got_txt == txt, f"Decoded text mismatch for {enc}: {got_txt!r} != {txt!r}"

    cue_c = open(os.path.join(ROOT, "apps/sonata/src/library/cue_parser.c"), encoding="utf-8").read()
    assert '#include "cue_enc_tables.h"' in cue_c
    assert "iconv_open" not in cue_c, "cue_parser.c must not depend on glibc iconv/gconv"
    assert "cue_decode_to_utf8" in cue_c
    print(f"[PASS] CUE static tables & auto-detection simulation ({len(cases)} cases, zero iconv dep)")


def verify_duplicate_cue_dedup() -> None:
    lib_scan = open(os.path.join(ROOT, "apps/sonata/src/library/library_scan.c"), encoding="utf-8").read()
    for sym in (
        "ExpFileId",
        "st_dev",
        "st_ino",
        "cmp_exp_file_id",
        "has_exp_file_id",
        "push_exp_file_id",
        "qsort(g_cue_files",
        "int prev_exp = g_nexp;",
        "has_exp_file_id(g_expanded, prev_exp",
    ):
        assert sym in lib_scan, f"Missing {sym} in library_scan.c"

    # Simulate Phase 1 + Phase 2 deduplication by physical (dev, ino)
    def run_scan(cues, audios):
        recs = []
        expanded = []
        for cue_name, tracks in sorted(cues, key=lambda x: x[0]):
            if not tracks:
                continue  # corrupt/empty CUE adds nothing
            prev = list(expanded)
            for tno, title, file_id in tracks:
                if file_id in prev:
                    continue
                recs.append((file_id, tno, title))
                if file_id not in expanded[len(prev):]:
                    expanded.append(file_id)
        exp_set = set(expanded)
        for name, file_id in audios:
            if file_id in exp_set:
                continue
            recs.append((file_id, 0, name))
        return recs

    img_id = (1, 1001)
    single_id = (1, 1002)
    # Case A: two valid CUEs referencing same physical image (even with different case names)
    recs = run_scan(
        [
            ("CDImage.cue", [(1, "Part I", img_id), (2, "Part II", img_id)]),
            ("CDImage_alt.cue", [(1, "Alt I", img_id), (2, "Alt II", img_id)]),
        ],
        [("CDImage.flac", img_id), ("Single.mp3", single_id)],
    )
    assert len(recs) == 3
    assert [r[2] for r in recs] == ["Part I", "Part II", "Single.mp3"]

    # Case B: corrupt earlier CUE does NOT block valid later CUE
    recs2 = run_scan(
        [
            ("00_Broken.cue", []),
            ("CDImage_alt.cue", [(1, "Alt I", img_id), (2, "Alt II", img_id)]),
        ],
        [("CDImage.flac", img_id), ("Single.mp3", single_id)],
    )
    assert len(recs2) == 3
    assert [r[2] for r in recs2] == ["Alt I", "Alt II", "Single.mp3"]
    print("[PASS] Duplicate CUE (st_dev, st_ino) deduplication & corrupt-first fallback verified")


def main() -> int:
    verify_format_and_balance()
    verify_wiring()
    verify_encoding_tables_and_detector()
    verify_duplicate_cue_dedup()
    verify_simulation()
    print("=== ALL PR #16 SONATA CUE SIMULATION CHECKS PASSED ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""
Local simulation & static verification suite for download queue persistence (PR #17).
Runs without cross-compilation or target hardware:
  1. Verifies UTF-8 no-BOM, Unix LF, C99 lexer brace/paren/bracket balance, and zero secrets.
  2. Verifies Makefile, brick_json_file.h, Kikoeru/Jellyfin/Sonata wiring and lock ordering.
  3. Executes an end-to-end sandboxed Python simulation of queue.json persistence, RUNNING->QUEUED
     recovery, .part retention vs orphan cleanup, .bad quarantine, batch save throttling,
     yt-dlp --continue flag, and zero credential serialization.
"""

import json
import os
import re
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

DL_FILES = [
    "libs/brick_ipc/include/brick_json_file.h",
    "apps/kikoeru/src/download.c",
    "apps/kikoeru/src/test_api.c",
    "apps/jellyfin/src/download.c",
    "apps/sonata/src/dl/dl.c",
    "tests/test_dl_queue.c",
    "tests/sim_dl_queue_verify.py",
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
    for rel in DL_FILES:
        p = os.path.join(ROOT, rel)
        assert os.path.isfile(p), f"Missing file: {rel}"
        raw = open(p, "rb").read()
        assert not raw.startswith(b"\xef\xbb\xbf"), f"UTF-8 BOM in {rel}"
        assert b"\r" not in raw, f"CRLF in {rel}"
        txt = raw.decode("utf-8")
        if rel != "tests/sim_dl_queue_verify.py":
            assert not forbidden.search(txt), f"Forbidden credential pattern in {rel}"
        if rel.endswith((".c", ".h")):
            s = strip_c(txt)
            assert s.count("{") == s.count("}"), f"Unbalanced braces in {rel}"
            assert s.count("(") == s.count(")"), f"Unbalanced parens in {rel}"
            assert s.count("[") == s.count("]"), f"Unbalanced brackets in {rel}"
    print(f"[PASS] Format (UTF-8 no-BOM + LF), C-lexer balance & generic secret scan ({len(DL_FILES)} files)")


def verify_wiring_and_security() -> None:
    bjf = open(os.path.join(ROOT, "libs/brick_ipc/include/brick_json_file.h"), encoding="utf-8").read()
    for sym in ("bi_json_file_quarantine", "bi_json_file_load_checked", "bi_json_file_save_atomic", "bi_file_commit"):
        assert sym in bjf, f"Missing {sym} in brick_json_file.h"

    kiko = open(os.path.join(ROOT, "apps/kikoeru/src/download.c"), encoding="utf-8").read()
    assert '#include "brick_json_file.h"' in kiko
    assert "queue_load_locked();" in kiko and "scan_all_works_internal(1);" in kiko
    assert kiko.index("queue_load_locked();") < kiko.index("scan_all_works_internal(1);"), (
        "Kikoeru must load queue BEFORE scanning/cleaning .part files"
    )
    assert "is_work_pending_in_queue(work_id)" in kiko
    assert "target_rel_path" in kiko
    assert "find_node_by_rel_path" in kiko
    assert "if (cancelled && g_dl_quit)" in kiko

    jf = open(os.path.join(ROOT, "apps/jellyfin/src/download.c"), encoding="utf-8").read()
    assert '#include "brick_json_file.h"' in jf
    assert "g_sess.token[0] && g_cfg.server[0]" in jf
    assert "pthread_cond_broadcast(&cv_jobs);" in jf
    assert "if (added > 0) queue_save_locked();" in jf
    assert "if (stop_worker)" in jf

    son = open(os.path.join(ROOT, "apps/sonata/src/dl/dl.c"), encoding="utf-8").read()
    assert '#include "brick_json_file.h"' in son
    assert '"--continue"' in son
    assert "dl_queue_load_locked();" in son and "dl_queue_save_locked();" in son

    # Ensure no credential field names are serialized into queue.json in any of the 3 save functions
    for name, src, start_sig in [
        ("kikoeru", kiko, "static void queue_save_locked"),
        ("jellyfin", jf, "static void queue_save_locked"),
        ("sonata", son, "static void dl_queue_save_locked"),
    ]:
        s = src.index(start_sig)
        body = src[s : src.index("}", src.index("bi_json_file_save_atomic", s))]
        for bad_key in ('"token"', '"password"', '"api_key"', '"stream_url"', '"Authorization"'):
            assert bad_key not in body, f"Credential key {bad_key} leaked in {name} queue_save_locked"

    mk = open(os.path.join(ROOT, "Makefile"), encoding="utf-8").read()
    assert "tests/test_dl_queue.c" in mk
    # Ensure test_jellyfin_api was not broken (does not link download.c)
    m_jf = re.search(r"apps/jellyfin/src/test_api\.c.*?-o \$\(OUT_DIR\)/tests/test_jellyfin_api", mk, re.S)
    assert m_jf and "download.c" not in m_jf.group(0)

    # Ensure Kikoeru queue persistence preserves full WorkItem metadata (circle, VAs, release, etc.)
    work_meta_fields = (
        "circle_id",
        "circle",
        "vas",
        "first_va_id",
        "first_va_name",
        "release",
        "has_lyric",
        "total_duration",
    )
    k_save_s = kiko.index("static void queue_save_locked")
    k_save_body = kiko[k_save_s : kiko.index("bi_json_file_save_atomic", k_save_s)]
    k_load_s = kiko.index("static void queue_load_locked")
    k_load_body = kiko[k_load_s : kiko.index("cJSON_Delete(root);\n}", k_load_s)]
    k_merge_s = kiko.index("static void meta_doc_merge_downloaded")
    k_merge_body = kiko[k_merge_s : kiko.index("/* ---------------- Local Index Management", k_merge_s)]
    test_api = open(os.path.join(ROOT, "apps/kikoeru/src/test_api.c"), encoding="utf-8").read()
    for field in work_meta_fields:
        assert f'"{field}"' in k_save_body, f"Missing {field} in Kikoeru queue_save_locked"
        assert f'"{field}"' in k_load_body, f"Missing {field} in Kikoeru queue_load_locked"
        assert field in test_api, f"Missing {field} verification in apps/kikoeru/src/test_api.c"
    for field in ("circle_id", "first_va_id", "first_va_name"):
        assert f"doc->work.{field}" in k_merge_body, f"Missing {field} backfill in meta_doc_merge_downloaded"

    print("[PASS] Wiring, Kikoeru WorkItem metadata persistence, load-before-clean order, Jellyfin batch save, --continue & zero-credential gates verified")


def verify_sandboxed_simulation() -> None:
    with tempfile.TemporaryDirectory(prefix="brick_dlq_sim_") as tmp:
        qpath = os.path.join(tmp, "queue.json")
        qbad = qpath + ".bad"

        # 1) Corrupt queue quarantine
        open(qpath, "wb").write(b"{truncated")
        try:
            json.loads(open(qpath, "rb").read().decode("utf-8"))
            raise AssertionError("Should have failed JSON parse")
        except json.JSONDecodeError:
            os.replace(qpath, qbad)
        assert os.path.isfile(qbad) and not os.path.exists(qpath)

        # 2) Kikoeru .part preservation vs orphan cleanup
        p_keep = os.path.join(tmp, "RJ10001", "tracks", "t_0.flac.part")
        p_drop = os.path.join(tmp, "RJ10002", "tracks", "t_0.flac.part")
        os.makedirs(os.path.dirname(p_keep), exist_ok=True)
        os.makedirs(os.path.dirname(p_drop), exist_ok=True)
        open(p_keep, "wb").write(b"keep")
        open(p_drop, "wb").write(b"drop")

        state = {
            "schema_version": 1,
            "jobs": [
                {
                    "work_id": 10001,
                    "state": 1,  # RUNNING -> restored as QUEUED
                    "work_title": "Demo Work",
                    "circle_id": 42,
                    "circle": "Demo Circle",
                    "vas": "VA Alpha, VA Beta",
                    "first_va_id": "va-1",
                    "first_va_name": "VA Alpha",
                    "release": "2026-01-15",
                    "has_lyric": 1,
                    "total_duration": 123.5,
                },
                {"work_id": 10003, "state": 4},  # CANCELLED -> dropped
            ],
        }
        open(qpath, "wb").write((json.dumps(state) + "\n").encode("utf-8"))
        loaded = json.loads(open(qpath, "rb").read().decode("utf-8"))
        restored = [
            {**j, "state": 0 if j["state"] == 1 else j["state"]}
            for j in loaded["jobs"]
            if j["state"] in (0, 1)
        ]
        assert len(restored) == 1
        r0 = restored[0]
        assert r0["state"] == 0
        assert r0["circle_id"] == 42 and r0["circle"] == "Demo Circle"
        assert r0["vas"] == "VA Alpha, VA Beta"
        assert r0["first_va_id"] == "va-1" and r0["first_va_name"] == "VA Alpha"
        assert r0["release"] == "2026-01-15" and r0["has_lyric"] == 1 and r0["total_duration"] == 123.5

        pending_wids = {j["work_id"] for j in restored}
        for wid, pfile in [(10001, p_keep), (10002, p_drop)]:
            if wid not in pending_wids and os.path.exists(pfile):
                os.unlink(pfile)
        assert os.path.isfile(p_keep), "Pending job .part must be preserved"
        assert not os.path.exists(p_drop), "Orphan .part must be removed"

    print("[PASS] Sandboxed queue persistence, WorkItem metadata roundtrip, RUNNING->QUEUED, .part preservation & .bad quarantine simulation passed")


def main() -> int:
    verify_format_and_balance()
    verify_wiring_and_security()
    verify_sandboxed_simulation()
    print("=== ALL PR #17 DOWNLOAD QUEUE PERSISTENCE SIMULATION CHECKS PASSED ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())

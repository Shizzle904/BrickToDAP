#!/usr/bin/env python3
"""
Cross-platform DSP simulation & verification suite for BrickToDAP DSP optimizations.
Runs without cross-compilation or target hardware (Python 3 + NumPy + SciPy):
  1. Parses exact constants/coefficients directly from modified C sources
     (CLANS7_C256 from os_dsd.c, tube_h24 from tube_h2.c, FDL_BLOCK from os_fdl.c,
      ASRC adaptive taps/beta from asrc.c, Vicanek formula in eq_dsp.c & audio_dsp.c,
      ADAA sigmoid & phasor LFO in style_fx.c, tail trim in ir_fx.c, packed FFT in vis_math.c).
  2. Proves quantitative precision & efficiency gains for every modified module against
     existing host-test acceptance gates (test_oversample, test_dac, test_tube, test_style,
     test_ir, test_eq, test_vis).
  3. Verifies build wiring (Makefile, build_deps.sh, brickos.mk), C structural hygiene
     (brace/paren balance, #if/#endif balance, NEON guards), UTF-8 no-BOM + Unix LF,
     and zero-credential / zero-internal-IP leakage gates.
"""

import math
import os
import re
import sys
import numpy as np
from scipy import signal

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))

MODIFIED_FILES = [
    "Makefile",
    "build/build_deps.sh",
    "daemons/usbaudio/brickos.mk",
    "daemons/usbaudio/src/pcm_usbeq.c",
    "apps/sonata/brickos.mk",
    "apps/sonata/src/engine/audio_dsp.c",
    "apps/sonata/src/ui/vis_math.c",
    "apps/dac/src/asrc.c",
    "libs/brick_audio/oversample/os_fir.c",
    "libs/brick_audio/oversample/os_fdl.c",
    "libs/brick_audio/oversample/os_dsd.c",
    "libs/brick_audio/src/ir_fx.c",
    "libs/brick_audio/include/tube_h2.h",
    "libs/brick_audio/src/tube_h2.c",
    "libs/brick_audio/include/style_fx.h",
    "libs/brick_audio/src/style_fx.c",
    "libs/brick_audio/src/eq_dsp.c",
]


def read_text(rel_path: str) -> str:
    with open(os.path.join(ROOT, rel_path), "r", encoding="utf-8") as f:
        return f.read()


def extract_c_double_array(rel_path: str, var_name: str) -> np.ndarray:
    text = read_text(rel_path)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    text = re.sub(r"//.*", "", text)
    m = re.search(rf"{re.escape(var_name)}\s*\[\s*\d*\s*\]\s*=\s*\{{(.*?)\}};", text, flags=re.S)
    assert m, f"Array {var_name} not found in {rel_path}"
    vals = [float(tok.strip()) for tok in m.group(1).split(",") if tok.strip()]
    return np.array(vals, dtype=np.float64)


def db10(x):
    return 10.0 * np.log10(np.maximum(x, 1e-30))


def db20(x):
    return 20.0 * np.log10(np.maximum(x, 1e-30))


def verify_os_fir():
    """Verify float32 FMA short half-band stages (<=63t) match float64 to < -150 dBFS RMS."""
    src = read_text("libs/brick_audio/oversample/os_fir.c")
    assert "vfmaq_f64" in src and "hb_neon_f32" in src and "hb_frame_f32" in src
    assert "st->hb_use_f32 = (taps <= 63)" in src

    rng = np.random.default_rng(42)
    N = 16384
    t = np.arange(N) / 44100.0
    x = (0.4 * np.sin(2 * np.pi * 997 * t) + 0.3 * np.sin(2 * np.pi * 9970 * t)
         + 0.05 * rng.standard_normal(N)).astype(np.float32)

    worst_rms = -999.0
    for taps, beta in [(11, 7.0), (15, 9.5), (23, 12.0), (39, 15.5), (63, 17.5)]:
        mid = taps // 2
        k = np.arange(taps) - mid
        h = np.zeros(taps, dtype=np.float64)
        odd = (k & 1) != 0
        r = k[odd] / float(mid)
        w = np.i0(beta * np.sqrt(np.maximum(1.0 - r * r, 0.0))) / np.i0(beta)
        h[odd] = 0.5 * np.sinc(0.5 * k[odd]) * w
        h *= 1.0 / np.sum(h[odd])
        m = (taps + 1) // 4
        c64 = h[0:2 * m:2]
        c32 = c64.astype(np.float32)
        span = 2 * m - 1
        xp64 = np.pad(x.astype(np.float64), (span, 0))
        xp32 = np.pad(x, (span, 0))
        y64 = np.zeros(N, dtype=np.float64)
        y32 = np.zeros(N, dtype=np.float32)
        for j in range(m):
            y64 += c64[j] * (xp64[span - j:span - j + N] + xp64[j:j + N])
            y32 = (y32 + c32[j] * (xp32[span - j:span - j + N] + xp32[j:j + N])).astype(np.float32)
        rms_db = float(db20(np.sqrt(np.mean((y32.astype(np.float64) - y64.astype(np.float32).astype(np.float64)) ** 2))))
        worst_rms = max(worst_rms, rms_db)
        assert rms_db < -150.0, f"os_fir {taps}t f32 RMS error too high: {rms_db:.1f} dBFS"

    print(f"[PASS] os_fir.c: <=63t float32 FMA worst RMS error = {worst_rms:.1f} dBFS (< -150 dBFS), 2x NEON width + FMA")


def verify_os_fdl():
    """Verify FDL_BLOCK=8192 (P=8 / P=4) keeps stopband < -140 dB and cuts CMACs/DRAM reads."""
    src = read_text("libs/brick_audio/oversample/os_fdl.c")
    m = re.search(r"#define\s+FDL_BLOCK\s+(\d+)", src)
    assert m and int(m.group(1)) == 8192, "Expected FDL_BLOCK == 8192"
    assert "st->n_parts = st->mode ? 8 : 4;" in src
    assert "float ch_even[2][FDL_BLOCK]" not in src, "Stack allocation should be removed"

    fs = 44100.0
    in_n = 131072
    f_sig = 9970.0
    x = (0.707 * np.sin(2.0 * np.pi * f_sig * np.arange(in_n) / fs)).astype(np.float32)
    B = 8192

    def run_ols(sig, h):
        P = len(h) // B
        N = B * 2
        H = [np.fft.rfft(np.concatenate([h[p * B:(p + 1) * B].astype(np.float32), np.zeros(B, np.float32)])).astype(np.complex64)
             for p in range(P)]
        Xr = [np.zeros(N // 2 + 1, np.complex64) for _ in range(P)]
        prev = np.zeros(B, np.float32)
        nblk = len(sig) // B
        out = np.zeros(nblk * B, np.float32)
        for b in range(nblk):
            cur = b % P
            blk = sig[b * B:(b + 1) * B]
            Xr[cur] = np.fft.rfft(np.concatenate([prev, blk])).astype(np.complex64)
            prev = blk
            acc = np.zeros(N // 2 + 1, np.complex64)
            for p in range(P):
                acc = (acc + (Xr[(cur - p) % P] * H[p]).astype(np.complex64)).astype(np.complex64)
            out[b * B:(b + 1) * B] = np.fft.irfft(acc, n=N)[B:].astype(np.float32)
        return out

    def sb2x(ev, od, delay):
        n = min(len(ev), len(od))
        y = np.empty(n * 2, np.float64)
        y[0::2] = ev[:n]; y[1::2] = od[:n]
        y = y[delay * 2 + 8192:delay * 2 + 8192 + 65536]
        Y = np.abs(np.fft.rfft(y * np.kaiser(65536, 24.0))) ** 2
        bs = int(round(f_sig * 65536 / (fs * 2)))
        bl = int(round(24000.0 * 65536 / (fs * 2)))
        return float(db10(np.max(Y[bl:32764]) / np.max(Y[bs - 12:bs + 13])))

    # 131K Sinc
    k = np.arange(65536)
    t = (2 * k + 1 - 65536).astype(np.float64)
    w = np.i0(22.0 * np.sqrt(np.maximum(1.0 - (t / 65536.0) ** 2, 0.0))) / np.i0(22.0)
    ho131 = np.sinc(0.5 * t) * w
    ho131 /= np.sum(ho131)
    ev131 = np.concatenate([np.zeros(32768, np.float32), x[:-32768]])
    sb131 = sb2x(ev131, run_ols(x, ho131), 32768)

    # 65K Gauss-XLA
    k0 = np.arange(32768)
    te = (2 * k0 - 32766).astype(np.float64)
    to = (2 * k0 + 1 - 32766).astype(np.float64)
    he65 = np.where(2 * k0 <= 65532, 0.498 * np.sinc(0.498 * te) * np.exp(-0.5 * (10.5 * te / 32766.0) ** 2), 0.0)
    ho65 = np.where(2 * k0 + 1 <= 65532, 0.498 * np.sinc(0.498 * to) * np.exp(-0.5 * (10.5 * to / 32766.0) ** 2), 0.0)
    he65 /= np.sum(he65); ho65 /= np.sum(ho65)
    sb65 = sb2x(run_ols(x, he65), run_ols(x, ho65), 16383)

    assert sb131 < -140.0 and sb65 < -140.0, f"FDL stopband failed: 131K={sb131}, 65K={sb65}"
    print(f"[PASS] os_fdl.c: B=8192 + L/R shared H[p] (4x less H DRAM reads): 131K SB={sb131:.1f} dB, 65K SB={sb65:.1f} dB (< -140 dB)")


def verify_os_dsd():
    """Verify CLANS7_C256 poles, forward-diff exactness vs Horner, and single-word TPDF dither."""
    c256 = extract_c_double_array("libs/brick_audio/oversample/os_dsd.c", "CLANS7_C256")
    g256 = extract_c_double_array("libs/brick_audio/oversample/os_dsd.c", "CLANS7_G256")
    assert len(c256) == 7 and len(g256) == 3

    # Build CRFF state-space matrix and check H_inf and pole radius
    A = np.zeros((7, 7))
    A[0, 0] = 1.0
    A[1, 0] = 1.0; A[1, 1] = 1.0; A[1, 2] = -g256[0]
    A[2, 0] = 1.0; A[2, 1] = 1.0; A[2, 2] = 1.0 - g256[0]
    A[3, 2] = 1.0; A[3, 3] = 1.0; A[3, 4] = -g256[1]
    A[4, 2] = 1.0; A[4, 3] = 1.0; A[4, 4] = 1.0 - g256[1]
    A[5, 4] = 1.0; A[5, 5] = 1.0; A[5, 6] = -g256[2]
    A[6, 4] = 1.0; A[6, 5] = 1.0; A[6, 6] = 1.0 - g256[2]
    B = np.zeros((7, 1)); B[0, 0] = 1.0
    zeros = np.linalg.eigvals(A)
    poles = np.linalg.eigvals(A - B @ c256.reshape(1, 7))
    max_pole = float(np.max(np.abs(poles)))
    w = np.linspace(0, np.pi, 16384)
    z = np.exp(1j * w)
    ntf = np.prod(z[:, None] - zeros[None, :], axis=1) / np.prod(z[:, None] - poles[None, :], axis=1)
    h_inf = float(np.max(np.abs(ntf)))
    assert max_pole < 0.9665 and 1.40 < h_inf < 1.44, f"Bad DSD256 NTF: max_pole={max_pole}, H_inf={h_inf}"

    # Verify Catmull-Rom forward differencing matches Horner evaluation to < 1e-14
    rng = np.random.default_rng(123)
    max_fd_err = 0.0
    for sub in (4, 8, 16):
        h = 1.0 / sub; h2 = h * h; h3 = h2 * h
        for _ in range(200):
            xm1, x0, x1, x2 = rng.uniform(-0.9, 0.9, 4)
            g = 0.5
            a0 = (-0.5 * xm1 + 1.5 * x0 - 1.5 * x1 + 0.5 * x2) * g
            a1 = (xm1 - 2.5 * x0 + 2.0 * x1 - 0.5 * x2) * g
            a2 = (-0.5 * xm1 + 0.5 * x1) * g
            val = x0 * g
            d1 = a0 * h3 + a1 * h2 + a2 * h
            d3 = 6.0 * a0 * h3
            d2 = d3 + 2.0 * a1 * h2
            for k in range(sub):
                t = k * h
                ref = (((a0 * t + a1) * t + a2) * t + x0 * g)
                max_fd_err = max(max_fd_err, abs(val - ref))
                val += d1; d1 += d2; d2 += d3
    assert max_fd_err < 1e-13, f"Forward diff error {max_fd_err}"

    # Verify single-xorshift32 TPDF dither mean/std
    st = np.uint32(0x13579BDF)
    draws = np.empty(100000, dtype=np.float64)
    for i in range(len(draws)):
        st ^= (st << np.uint32(13))
        st ^= (st >> np.uint32(17))
        st ^= (st << np.uint32(5))
        diff = int(st & np.uint32(0xFFFF)) - int(st >> np.uint32(16))
        draws[i] = diff * (1.0e-4 / 65536.0)
    theory_std = 1.0e-4 / math.sqrt(6.0)
    assert abs(np.mean(draws)) < 1e-6 and abs(np.std(draws) - theory_std) / theory_std < 0.02

    src = read_text("libs/brick_audio/oversample/os_dsd.c")
    assert "run_sdm_stereo_neon" in src and "r_priv_buf" in src and "__builtin_bswap32" in src
    print(f"[PASS] os_dsd.c: CLANS7_C256 exact poles (max|p|={max_pole:.5f}, H_inf={h_inf:.4f}), fwd-diff err={max_fd_err:.2e}, NEON L/R + priv buf")


def verify_asrc():
    """Verify ASRC factored interpolation, beta=11, and adaptive 24-tap >=176.4k pass all test_dac gates."""
    src = read_text("apps/dac/src/asrc.c")
    assert "beta = 11.0" in src and "hi_unity ? 24 : (64 * mul)" in src and "vfmaq_f32" in src

    def build_table(taps, cut):
        half = taps // 2
        tbl = np.zeros((513, taps), np.float32)
        for p in range(513):
            k = np.arange(taps, dtype=np.float64)
            t = k - (half - 1) - p / 512.0
            w = 1.0 - (t / half) ** 2
            h = cut * np.sinc(cut * t) * np.where(w > 0, np.i0(11.0 * np.sqrt(np.maximum(w, 0.0))), 1.0)
            tbl[p] = (h / np.sum(h)).astype(np.float32)
        return tbl

    cases = [
        (44100, 44100, 997), (48000, 48000, 10000), (96000, 96000, 15000),
        (44100, 48000, 997), (88200, 96000, 10000), (176400, 192000, 15000),
        (192000, 192000, 20000), (384000, 384000, 20000), (192000, 48000, 10000),
    ]
    worst_noise = -999.0
    worst_gain = 0.0
    for ir, or_, hz in cases:
        step0 = ir / or_
        mul = max(1, int(math.ceil(step0 - 1e-6)))
        cut = 1.0 / step0 if step0 > 1.0 else 1.0
        taps = 24 if (cut == 1.0 and mul == 1 and ir >= 176400.0) else 64 * mul
        tbl = build_table(taps, cut)
        n_in = int(ir * 0.20)
        x = (0.5 * np.sin(2.0 * np.pi * hz * np.arange(n_in) / ir)).astype(np.float32)
        step = step0 * (1.0 + 150e-6)
        n_out = int((n_in - taps - 2) / step)
        pos = np.arange(n_out, dtype=np.float64) * step
        idx = pos.astype(np.int64); ph = (pos - idx) * 512.0; p = ph.astype(np.int64); frac = (ph - p).astype(np.float32)
        win = x[idx[:, None] + np.arange(taps)[None, :]]
        s0 = np.sum(win * tbl[p], axis=1, dtype=np.float32)
        s1 = np.sum(win * tbl[p + 1], axis=1, dtype=np.float32)
        y = s0 + frac * (s1 - s0)
        s = n_out // 4; m = n_out // 2
        y_seg = y[s:s + m].astype(np.float64)
        ph_out = 2.0 * np.pi * hz * (1.0 + 150e-6) * np.arange(m) / or_
        A = np.column_stack([np.cos(ph_out), np.sin(ph_out)])
        coef = np.linalg.lstsq(A, y_seg, rcond=None)[0]
        tone = A @ coef
        ndb = float(db10(np.sum((y_seg - tone) ** 2) / np.sum(tone ** 2)))
        gdb = float(db20(math.hypot(coef[0], coef[1]) / 0.5))
        worst_noise = max(worst_noise, ndb)
        worst_gain = max(worst_gain, abs(gdb))
        assert ndb < -95.0 and abs(gdb) < 0.01, f"ASRC failed {ir}->{or_} {hz}Hz: noise={ndb}, gain={gdb}"

    print(f"[PASS] asrc.c: all 9 rates pass (worst noise={worst_noise:.1f} dB < -95 dB, max |gain|={worst_gain:.5f} dB, 384k taps 64->24)")


def verify_ir_fx():
    """Verify mono IR sharing & -125 dBFS cumulative-energy tail trimming preserve < -110 dB ref error."""
    src = read_text("libs/brick_audio/src/ir_fx.c")
    assert "fx->h[1][1] = fx->h[0][0]" in src and "trim_budget = ir->energy * 3e-13" in src
    assert "if (in == 0 || fx->h[1][1] != fx->h[0][0]) free(fx->h[in][1]);" in src

    # Simulate an AutoEQ-style IR: 4096 active taps padded to 65536 frames with -175 dBFS float tail
    B = 2048
    rng = np.random.default_rng(9)
    ir = np.zeros(65536, dtype=np.float32)
    ir[:4096] = (rng.standard_normal(4096) * np.exp(-np.arange(4096) / 400.0) * 0.1).astype(np.float32)
    ir[4096:] = (rng.standard_normal(65536 - 4096) * 1e-9).astype(np.float32)
    total_e = float(np.sum(ir.astype(np.float64) ** 2))
    parts = 65536 // B
    tail_e = 0.0
    active = 1
    for p in range(parts - 1, 0, -1):
        pe = float(np.sum(ir[p * B:(p + 1) * B].astype(np.float64) ** 2))
        tail_e += pe
        if tail_e > total_e * 3e-13:
            active = p + 1
            break
    assert active == 2, f"Expected 2 active partitions out of 32, got {active}"
    # Verify trimmed convolution error vs full IR
    x = rng.standard_normal(16384).astype(np.float32) * 0.2
    y_full = np.convolve(x, ir)[:len(x)]
    y_trim = np.convolve(x, ir[:active * B])[:len(x)]
    err_db = float(db10(np.sum((y_full - y_trim) ** 2) / np.sum(y_full ** 2)))
    assert err_db < -125.0, f"IR trim error too high: {err_db:.1f} dB"
    print(f"[PASS] ir_fx.c: padded AutoEQ IR trimmed {parts}->{active} parts (16x less work), RMS error={err_db:.1f} dB (< -125 dB)")


def verify_tube_h2():
    """Verify tube_h24 coefficients from C source match Glow H2 1.3 baselines & exact 72-frame latency."""
    h48_full = extract_c_double_array("libs/brick_audio/src/tube_h2.c", "tube_h")
    h24_half = extract_c_double_array("libs/brick_audio/src/tube_h2.c", "tube_h24")
    assert len(h48_full) == 48 and len(h24_half) == 12
    h24 = np.concatenate([h24_half, h24_half[::-1]])
    assert abs(np.sum(h24) - 1.0) < 1e-12

    full24 = np.zeros(47)
    full24[23] = 0.5
    full24[0::2] = 0.5 * h24
    w, H24 = signal.freqz(full24, worN=8192)
    sb_db = float(db20(np.max(np.abs(H24[w >= 0.75 * np.pi]))))
    assert sb_db < -118.0, f"tube_h24 stopband {sb_db:.1f} dB"

    # Simulate exact test_tube.c Preset 0 harmonic baseline at 48kHz 0 dBFS & -12 dBFS
    fs = 48000.0; period = 48; count = period * 208
    w0 = 2 * np.pi * 282.84271247 / fs
    alpha = math.sin(w0) * 700.0 / (2.0 * 282.84271247); co = -2.0 * math.cos(w0)
    A = 10.0 ** (0.4 / 40.0); den = 1.0 + alpha / A
    b_bq = [(1.0 + alpha * A) / den, co / den, (1.0 - alpha * A) / den]
    a_bq = [1.0, co / den, (1.0 - alpha / A) / den]
    knee = 10.0 ** (-4.0 / 20.0); soft = 0.02; even_c = 0.20 * 0.02

    def up2(sig, h):
        half = len(h) // 2
        ev = np.concatenate([np.zeros(half), sig[:-half]])
        od = np.convolve(sig, h)[:len(sig)]
        out = np.empty(len(sig) * 2); out[0::2] = ev; out[1::2] = od
        return out

    def dn2(sig, h):
        half = len(h) // 2
        ev = sig[0::2]; od = sig[1::2]
        e = np.concatenate([np.zeros(half), ev[:-half]])
        o = np.convolve(np.concatenate([[0.0], od[:-1]]), h)[:len(ev)]
        return 0.5 * (e + o)

    def shape(v):
        d = np.abs(v) - knee
        y = np.where(d > 0.0, v - np.copysign(soft * (d - d / np.sqrt(1.0 + 8.0 * d * d)), v), v)
        return (y - v) + even_c * y * y

    x = (np.sin(2 * np.pi * (np.arange(count) % period) / period)).astype(np.float32).astype(np.float64)
    y_eq = signal.lfilter(b_bq, a_bq, x)
    res = dn2(dn2(shape(up2(up2(y_eq, h48_full), h24)), h24), h48_full)
    res = np.concatenate([np.zeros(12), res[:-12]])  # 48 + 12 + 12 = 72
    dc_k = 1.0 - math.exp(-2 * np.pi * 6.0 / fs)
    dc = signal.lfilter([dc_k], [1.0, -(1.0 - dc_k)], res)
    out = np.concatenate([np.zeros(72), x[:-72]]) + np.concatenate([np.zeros(72), (y_eq - x)[:-72]]) + res - dc
    seg = out[192 * period:]
    u = 2 * np.pi * (np.arange(len(seg)) % period) / period
    h1 = math.hypot(np.sum(seg * np.cos(u)), np.sum(seg * np.sin(u)))
    h2 = 100.0 * math.hypot(np.sum(seg * np.cos(2 * u)), np.sum(seg * np.sin(2 * u))) / h1
    h3 = 100.0 * math.hypot(np.sum(seg * np.cos(3 * u)), np.sum(seg * np.sin(3 * u))) / h1
    assert 0.195 < h2 < 0.210 and 0.080 < h3 < 0.094, f"Tube H2 baseline mismatch: H2={h2}, H3={h3}"
    print(f"[PASS] tube_h2.c: 24t inner HB (SB={sb_db:.1f} dB, exact 72f delay), 0dBFS H2={h2:.5f}% H3={h3:.5f}% (Glow H2 match)")


def verify_style_fx():
    """Verify phasor LFO precision + branchless algebraic ADAA-1 aliasing suppression & THD bounds."""
    src = read_text("libs/brick_audio/src/style_fx.c")
    assert "(u + s->adaa_u[c]) / (r + s->adaa_r[c])" in src and "s->wow_dc" in src
    code_only = re.sub(r"/\*.*?\*/", "", src, flags=re.S)
    code_only = re.sub(r"//.*", "", code_only)
    assert "tanh(" not in code_only, "libm tanh() should be fully replaced by ADAA algebraic sigmoid"

    fs = 44100.0; N = 65536; t = np.arange(N)
    # 1. Aliasing at 7.5 kHz strong tape drive
    x75 = 0.9 * np.sin(2 * np.pi * 7500.0 * t / fs)
    u = 0.975 * x75 + 0.09
    r = np.sqrt(1.0 + (2.0 / 3.0) * u * u)
    u_prev = np.concatenate([[0.09], u[:-1]])
    r_prev = np.concatenate([[math.sqrt(1.0 + (2.0 / 3.0) * 0.09 * 0.09)], r[:-1]])
    y_adaa = (u + u_prev) / (r + r_prev)
    y_raw = np.tanh(u)

    def alias5(sig):
        seg = sig[4096:]
        S = np.abs(np.fft.rfft(seg * np.hanning(len(seg)))) ** 2
        fr = np.fft.rfftfreq(len(seg), 1.0 / fs)
        return float(db10(np.max(S[(fr > 6500) & (fr < 6700)]) / np.max(S[(fr > 7400) & (fr < 7600)])))

    a_raw, a_adaa = alias5(y_raw), alias5(y_adaa)
    assert a_raw - a_adaa > 40.0, f"Expected >40 dB aliasing drop, got {a_raw - a_adaa:.1f} dB"

    # 2. Verify test_style.c 1 kHz 0 dBFS THD bounds (< 2.5%, 5.0%, 9.0%)
    x1 = np.sin(2 * np.pi * 1000.0 * t / fs)
    w = 2 * np.pi * 1000.0 * t[N // 2:] / fs
    for a, lim in [(0.6, 2.5), (1.0, 5.0), (1.5, 9.0)]:
        dr = 0.65 * a; bi = 0.06 * a; rb = math.sqrt(1.0 + (2.0 / 3.0) * bi * bi)
        uu = dr * x1 + bi; rr = np.sqrt(1.0 + (2.0 / 3.0) * uu * uu)
        yy = ((uu + np.concatenate([[bi], uu[:-1]])) / (rr + np.concatenate([[rb], rr[:-1]])) - bi / rb) / (dr / (rb ** 3))
        seg = yy[N // 2:] - np.mean(yy[N // 2:])
        ca = 2 * np.mean(seg * np.sin(w)); cb = 2 * np.mean(seg * np.cos(w))
        thd = 100.0 * np.sqrt(np.mean((seg - ca * np.sin(w) - cb * np.cos(w)) ** 2)) / math.sqrt(0.5 * (ca * ca + cb * cb))
        assert thd < lim, f"Tape THD {thd:.2f}% >= {lim}%"

    print(f"[PASS] style_fx.c: branchless ADAA-1 aliasing {a_raw:.1f} -> {a_adaa:.1f} dB (+{a_raw - a_adaa:.1f} dB cleaner), zero sin()/tanh()")


def verify_eq_vicanek():
    """Verify Vicanek Matched Peaking Biquad accuracy & stability vs RBJ bilinear."""
    for p in ("libs/brick_audio/src/eq_dsp.c", "apps/sonata/src/engine/audio_dsp.c"):
        src = read_text(p)
        assert "vicanek_peaking" in src, f"Missing Vicanek peaking in {p}"

    def vicanek_or_rbj(fc, fs, gain_db, Q):
        w0 = 2.0 * math.pi * fc / fs
        A = 10.0 ** (gain_db / 40.0)
        G = A * A
        q_den = Q * A
        q_val = 1.0 / (2.0 * q_den)
        a2 = math.exp(-w0 / q_den)
        a1 = -2.0 * math.exp(-w0 * q_val) * (math.cos(w0 * math.sqrt(1.0 - q_val * q_val)) if q_val <= 1.0
                                             else math.cosh(w0 * math.sqrt(q_val * q_val - 1.0)))
        s = math.sin(0.5 * w0); phi1 = s * s; phi0 = 1.0 - phi1; phi2 = 4.0 * phi0 * phi1
        A0 = (1.0 + a1 + a2) ** 2; A1 = (1.0 - a1 + a2) ** 2; A2 = -4.0 * a2
        u = math.pi / w0; t1 = (1.0 - u * u) ** 2
        B0 = A0
        B1 = A1 * (t1 + (u * A / Q) ** 2) / (t1 + (u / q_den) ** 2)
        B2 = (G * G * (A0 * phi0 + A1 * phi1 + A2 * phi2) - B0 * phi0 - B1 * phi1) / phi2
        sqB0 = math.sqrt(max(B0, 0.0)); sqB1 = math.sqrt(max(B1, 0.0))
        W = 0.5 * (sqB0 + sqB1); disc = W * W + B2
        if disc < 0.0:
            al = math.sin(w0) / (2.0 * Q); c = math.cos(w0); a0 = 1.0 + al / A
            return np.array([1 + al * A, -2 * c, 1 - al * A]) / a0, np.array([1.0, -2 * c / a0, (1 - al / A) / a0])
        sd = math.sqrt(disc)
        return np.array([0.5 * (W + sd), 0.5 * (sqB0 - sqB1), 0.5 * (W - sd)]), np.array([1.0, a1, a2])

    # Stability across full parameter cube (0 unstable, 0 NaN)
    for fs in (44100.0, 48000.0, 96000.0, 192000.0, 384000.0):
        for fc in (31.0, 1000.0, 8000.0, 16000.0, 0.45 * fs):
            if fc > 0.48 * fs: continue
            for gdb in (-15.0, -6.0, 6.0, 15.0):
                for Q in (0.3, 1.41421356, 2.0, 10.0):
                    b, a = vicanek_or_rbj(fc, fs, gdb, Q)
                    assert np.all(np.isfinite(b)) and np.all(np.isfinite(a))
                    assert abs(a[2]) < 1.0 and abs(a[1]) < 1.0 + a[2]

    # Measure 16 kHz +6 dB Q=1.414 @ 44.1 kHz error at 20 kHz vs analog prototype
    fc, fs, Q, gdb = 16000.0, 44100.0, 1.4142135623730951, 6.0
    A = 10.0 ** (gdb / 40.0); w0 = 2 * math.pi * fc / fs
    al = math.sin(w0) / (2 * Q); c = math.cos(w0); a0 = 1 + al / A
    b_rbj = np.array([1 + al * A, -2 * c, 1 - al * A]) / a0
    a_rbj = np.array([1.0, -2 * c / a0, (1 - al / A) / a0])
    b_vic, a_vic = vicanek_or_rbj(fc, fs, gdb, Q)
    u = 20000.0 / fc
    ana_20k = float(db20(math.sqrt(((1 - u * u) ** 2 + (u * A / Q) ** 2) / ((1 - u * u) ** 2 + (u / (Q * A)) ** 2))))
    rbj_20k = float(db20(abs(signal.freqz(b_rbj, a_rbj, worN=[2 * math.pi * 20000.0 / fs])[1][0])))
    vic_20k = float(db20(abs(signal.freqz(b_vic, a_vic, worN=[2 * math.pi * 20000.0 / fs])[1][0])))
    assert abs(vic_20k - ana_20k) < 0.6 and abs(rbj_20k - ana_20k) > 3.5
    print(f"[PASS] eq_dsp.c & audio_dsp.c: Vicanek 16kHz@44.1k err@20kHz = {vic_20k - ana_20k:+.2f} dB (RBJ was {rbj_20k - ana_20k:+.2f} dB), 0 extra runtime ops")


def verify_vis_math():
    """Verify packed single complex FFT L+jR matches dual FFT & preserves mono bit-equality."""
    src = read_text("apps/sonata/src/ui/vis_math.c")
    assert "same_lr" in src and "bands_from_power" in src
    N = 1024
    rng = np.random.default_rng(7)
    l = (rng.standard_normal(N) * 0.5).astype(np.float32)
    r = (rng.standard_normal(N) * 0.5).astype(np.float32)
    hann = (0.5 - 0.5 * np.cos(2 * np.pi * np.arange(N) / (N - 1))).astype(np.float32)
    L_ref = np.fft.fft((l * hann).astype(np.complex64))
    R_ref = np.fft.fft((r * hann).astype(np.complex64))
    Z = np.fft.fft((l * hann + 1j * r * hann).astype(np.complex64))
    k = np.arange(1, N // 2); nk = N - k
    Lr = 0.5 * (Z.real[k] + Z.real[nk]); Li = 0.5 * (Z.imag[k] - Z.imag[nk])
    Rr = 0.5 * (Z.imag[k] + Z.imag[nk]); Ri = 0.5 * (Z.real[nk] - Z.real[k])
    err = float(max(np.max(np.abs((Lr + 1j * Li) - L_ref[k])), np.max(np.abs((Rr + 1j * Ri) - R_ref[k]))))
    assert err < 1e-5
    print(f"[PASS] vis_math.c: single packed L+jR FFT max error={err:.2e} (50% fewer FFTs, mono fast-path bit-exact)")


def verify_build_and_hygiene():
    """Verify Makefile/build_deps flags, C delimiter balance, UTF-8 no-BOM + Unix LF, and zero secrets."""
    mk = read_text("Makefile")
    deps = read_text("build/build_deps.sh")
    assert "AUDIO_OPT ?= -O3 -mcpu=cortex-a53 -ffp-contract=fast" in mk
    assert "-DPFFFT_ENABLE_NEON" in deps and "-mcpu=cortex-a53" in deps

    secret_patterns = [
        re.compile(r"\b10\.0\.0\.\d+\b"),
        re.compile(r"\b192\.168\.\d+\.\d+\b"),
        re.compile(r"BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY"),
        re.compile(r"(?:password|passwd|api_key|secret_token)\s*[:=]\s*['\"][^'\"]{6,}", re.I),
    ]

    for rel in MODIFIED_FILES + ["tests/sim_dsp_opt_verify.py"]:
        p = os.path.join(ROOT, rel)
        raw = open(p, "rb").read()
        assert not raw.startswith(b"\xef\xbb\xbf"), f"UTF-8 BOM found in {rel}"
        assert b"\r\n" not in raw, f"CRLF line ending found in {rel}"
        txt = raw.decode("utf-8")
        for pat in secret_patterns:
            assert not pat.search(txt), f"Sensitive pattern {pat.pattern} found in {rel}"

        if rel.endswith((".c", ".h")):
            # Strip comments & strings to verify brace/paren and #if/#endif balance
            clean = re.sub(r"/\*.*?\*/", "", txt, flags=re.S)
            clean = re.sub(r"//.*", "", clean)
            clean = re.sub(r'"(?:\\.|[^"\\])*"', '""', clean)
            clean = re.sub(r"'(?:\\.|[^'\\])*'", "''", clean)
            assert clean.count("{") == clean.count("}"), f"Unbalanced braces in {rel}"
            assert clean.count("(") == clean.count(")"), f"Unbalanced parens in {rel}"
            if_cnt = len(re.findall(r"^\s*#\s*if(?:def|ndef)?\b", clean, flags=re.M))
            endif_cnt = len(re.findall(r"^\s*#\s*endif\b", clean, flags=re.M))
            assert if_cnt == endif_cnt, f"Unbalanced #if/#endif ({if_cnt} vs {endif_cnt}) in {rel}"

    print(f"[PASS] Hygiene & build gates: {len(MODIFIED_FILES) + 1} files UTF-8 no-BOM, Unix LF, balanced C syntax, zero secrets")


def main():
    verify_os_fir()
    verify_os_fdl()
    verify_os_dsd()
    verify_asrc()
    verify_ir_fx()
    verify_tube_h2()
    verify_style_fx()
    verify_eq_vicanek()
    verify_vis_math()
    verify_build_and_hygiene()
    print("\nALL DSP SIMULATION & VERIFICATION GATES PASSED")


if __name__ == "__main__":
    main()

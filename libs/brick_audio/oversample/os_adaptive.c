/*
 * CPU clock and cores a playback setup needs for the adaptive mode: the lowest clock that keeps the
 * processing thread at or below OS_AD_MARGIN percent busy.
 *
 * Speeds are x-realtime measured on the Brick (44.1 kHz source, 2026-12-25) at 600/816/1200/2000 MHz
 * with 3/4/4/4 cores; the 408 MHz column is scaled from a 600 MHz x 2 core run (the lit screen does
 * not go lower). DSD rows are the slower of the direct and SoXR filters; 131K was faster than both.
 * Decode (2%) is an estimate at 2000 MHz, tube (4.5%) is measured. tests/test_adaptive.c pins the
 * resulting table.
 */
#include "os_engine.h"

#include <stddef.h>

#define OS_AD_MARGIN 75.0

static const int k_mhz[] = { 408, 600, 816, 1008, 1200, 1416, 1608, 1800, 2000 };
static const int k_meas[] = { 408, 600, 816, 1200, 2000 };

static const double M_SOXR[]  = { 3.23, 4.86, 6.55, 9.40, 14.30 };
static const double M_R8M[]   = { 3.18, 4.78, 6.27, 8.66, 12.55 };
static const double M_R8L[]   = { 3.21, 4.85, 6.31, 8.71, 12.69 };
static const double M_SOXI[]  = { 2.94, 4.38, 5.86, 8.32, 12.55 };
static const double M_SINC[]  = { 5.07, 7.55, 9.56, 12.54, 16.89 };
static const double M_GAUSS[] = { 4.58, 6.94, 8.93, 11.86, 16.25 };
static const double M_D64[]   = { 0.84, 1.22, 1.68, 2.40, 3.95 };
static const double M_D64E[]  = { 0.78, 1.27, 1.73, 2.55, 4.05 };
static const double M_D128[]  = { 0.62, 1.03, 1.41, 2.06, 3.30 };
static const double M_D128E[] = { 0.43, 0.72, 0.98, 1.44, 2.34 };
static const double M_D256[]  = { 0.34, 0.57, 0.78, 1.16, 1.90 };

static double speed_at(const double *m, int mhz) {
    int i = 0;
    while (i < 3 && mhz > k_meas[i + 1]) i++;
    return m[i] + (m[i + 1] - m[i]) * (mhz - k_meas[i]) / (double)(k_meas[i + 1] - k_meas[i]);
}

static const double *filter_curve(OsFilter f) {
    switch (f) {
    case OS_FLT_SOXR_LIN:  return M_SOXR;
    case OS_FLT_R8B_MIN:   return M_R8M;
    case OS_FLT_R8B_LIN:   return M_R8L;
    case OS_FLT_SOXR_INT:  return M_SOXI;
    case OS_FLT_SINC_131K: return M_SINC;
    case OS_FLT_GAUSS_XLA: return M_GAUSS;
    default:               return NULL;
    }
}

static const double *out_curve(OsOutMode o) {
    switch (o) {
    case OS_OUT_DSD64_CLANS:    return M_D64;
    case OS_OUT_DSD64_TRELLIS:  return M_D64E;
    case OS_OUT_DSD128_CLANS:   return M_D128;
    case OS_OUT_DSD128_TRELLIS: return M_D128E;
    case OS_OUT_DSD256_CLANS:   return M_D256;
    default:                    return NULL;
    }
}

/* Percent of the processing thread's time, at mhz */
static double load_at(OsOutMode out, OsFilter filter, int tube, int mhz) {
    double k = 2000.0 / mhz;
    double t = tube ? 4.5 : 0.0;
    if (out == OS_OUT_OFF) return (3.0 + t) * k;
    int pct = os_filter_meta(filter)->cpu_pct;
    if (out == OS_OUT_PCM) {
        const double *m = filter_curve(filter);
        return (m ? 100.0 / speed_at(m, mhz) : pct * k) + (2.0 + t) * k;
    }
    int extra = pct - 4;
    if (extra < 0 || filter == OS_FLT_DSD_DIRECT || filter == OS_FLT_SOXR_LIN || filter == OS_FLT_SINC_131K) extra = 0;
    const double *m = out_curve(out);
    return (m ? 100.0 / speed_at(m, mhz) : 100.0) + (extra + 2.0 + t) * k;
}

void os_adaptive_need(OsOutMode out, OsFilter filter, int tube, int src_rate, int *out_khz, int *out_cores) {
    filter = os_normalize_filter_for_out(filter, out);
    int mhz = k_mhz[sizeof(k_mhz) / sizeof(k_mhz[0]) - 1];
    for (size_t i = 0; i < sizeof(k_mhz) / sizeof(k_mhz[0]); i++) {
        if (load_at(out, filter, tube, k_mhz[i]) <= OS_AD_MARGIN) { mhz = k_mhz[i]; break; }
    }
    /* Not measured: hi-res sources, and DSD files (their rate is in the MHz range) */
    if (src_rate > 192000 && mhz < 1008) mhz = 1008;
    else if (src_rate > 96000 && mhz < 816) mhz = 816;
    int cores;
    if (out == OS_OUT_OFF || out == OS_OUT_PCM) cores = mhz >= 1200 ? 3 : 2;
    else cores = mhz < 600 ? 2 : mhz < 816 ? 3 : 4;
    if (out_khz) *out_khz = mhz * 1000;
    if (out_cores) *out_cores = cores;
}

/*
 * Screen off there is nothing to draw, and some setups need less. Figures are the lowest clock that
 * played 60 s without an underrun on the Brick (tools/devtest/screenoff.py, 44.1 kHz source; DSD through
 * a USB DAC) plus one clock step, DSD on at least 3 cores, never above the lit figure:
 *            measured   direct     SoXR
 *   DSD64               816 x 3    816 x 3
 *   DSD64-EC            816 x 3   1200 x 2
 *   DSD128             1008 x 3   1416 x 2
 *   DSD128-EC          1416 x 2   1800 x 3
 *   DSD256             1800 x 3   (SoXR underruns at any clock, lit or dark)
 *   192k original       408 x 2
 * DSD64 direct and DSD128-EC SoXR have nothing to spare at their lowest passing figure: they keep the lit one.
 * The other PCM setups already sit at 408/600 MHz. What was not measured keeps the lit figure.
 * These lowest figures predate the 2026-12-25 speed table; where the lit figure is now lower it wins.
 */
void os_adaptive_need_off(OsOutMode out, OsFilter filter, int tube, int src_rate, int *out_khz, int *out_cores) {
    int khz = 0, cores = 0, off_mhz = 0, off_cores = 3;
    os_adaptive_need(out, filter, tube, src_rate, &khz, &cores);
    filter = os_normalize_filter_for_out(filter, out);
    int direct = filter == OS_FLT_DSD_DIRECT;
    if (!tube && out == OS_OUT_OFF && src_rate > 96000 && src_rate <= 192000) {
        off_mhz = 600;
        off_cores = 2;
    } else if (!tube && src_rate > 0 && src_rate <= 48000 && (direct || filter == OS_FLT_SOXR_LIN)) {
        switch (out) {
        case OS_OUT_DSD64_CLANS:    off_mhz = direct ? 0 : 1008; break;
        case OS_OUT_DSD64_TRELLIS:  off_mhz = direct ? 1008 : 1416; break;
        case OS_OUT_DSD128_CLANS:   off_mhz = direct ? 1200 : 1608; break;
        case OS_OUT_DSD128_TRELLIS: off_mhz = direct ? 1608 : 0; break;
        default: break;
        }
    }
    if (off_mhz) {
        if (off_mhz * 1000 < khz) khz = off_mhz * 1000;
        if (off_cores < cores) cores = off_cores;
    }
    if (out_khz) *out_khz = khz;
    if (out_cores) *out_cores = cores;
}

/*
 * The receiver's own work (conversion and clock matching) grows with the input rate: 24% of one core
 * at 1200 MHz for 384 kHz pass-through (measured). Oversampled setups take the player's figure plus
 * one step for that work. Underruns reported to the daemon raise the clock further.
 */
int os_adaptive_dac_khz(OsOutMode out, OsFilter filter, int tube, int in_rate, int bt) {
    if (in_rate > 192000) return 1200000; /* 384 kHz has crackled: keep the margin until proven on the device */
    int khz = (in_rate > 96000 || tube || bt) ? 816000 : 600000;
    if (out != OS_OUT_OFF) {
        int need = 0;
        os_adaptive_need(OS_OUT_PCM, filter, tube, in_rate, &need, NULL);
        for (size_t i = 0; i < sizeof(k_mhz) / sizeof(k_mhz[0]); i++) {
            if (k_mhz[i] * 1000 > need) { need = k_mhz[i] * 1000; break; }
        }
        if (need > khz) khz = need;
    }
    return khz;
}

#ifndef SONATA_VU_LEVEL_H
#define SONATA_VU_LEVEL_H

#include <math.h>

/* Adaptive stereo meter level (on-screen meters and RGB LEDs): maps the RMS of one
 * audio block per channel to 0..1 inside a window that follows the recent loudness. */
typedef struct {
    float floor_db;
    float peak_db;
} VuLevel;

static inline void vu_level_reset(VuLevel *v) {
    v->floor_db = -38.0f;
    v->peak_db  = -14.0f;
}

static inline void vu_level_update(VuLevel *v, float rms_l, float rms_r,
                                   float *out_l, float *out_r) {
    float db_l = 20.0f * log10f(rms_l + 1e-5f);
    float db_r = 20.0f * log10f(rms_r + 1e-5f);
    float db_max = db_l > db_r ? db_l : db_r;
    /* The window follows the channel average, but never falls more than 3 dB below the
     * louder channel: a silent side must not drag a playing one under the silence gate. */
    float db_ref = 0.5f * (db_l + db_r);
    if (db_ref < db_max - 3.0f) db_ref = db_max - 3.0f;

    *out_l = 0.0f;
    *out_r = 0.0f;
    if (db_max <= -56.0f) return;                      /* both channels silent */

    if (db_ref > v->peak_db) v->peak_db += (db_ref - v->peak_db) * 0.25f;
    else v->peak_db -= 0.03f;
    if (db_ref < v->floor_db) v->floor_db += (db_ref - v->floor_db) * 0.08f;
    else v->floor_db += (db_ref - v->floor_db) * 0.008f;

    if (v->peak_db > -0.5f)  v->peak_db = -0.5f;
    if (v->peak_db < -40.0f) v->peak_db = -40.0f;
    if (v->floor_db < -60.0f) v->floor_db = -60.0f;
    if (v->floor_db > v->peak_db - 6.0f) v->floor_db = v->peak_db - 6.0f;

    float span = v->peak_db - v->floor_db;
    if (span < 7.0f)  span = 7.0f;
    if (span > 28.0f) span = 28.0f;
    float floor_use = v->peak_db - span;

    float l = (db_l - floor_use) / span;
    float r = (db_r - floor_use) / span;
    *out_l = l < 0.0f ? 0.0f : (l > 1.0f ? 1.0f : l);
    *out_r = r < 0.0f ? 0.0f : (r > 1.0f ? 1.0f : r);
}

#endif /* SONATA_VU_LEVEL_H */

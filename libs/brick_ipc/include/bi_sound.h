#ifndef BI_SOUND_H
#define BI_SOUND_H

#include <stddef.h>

/*
 * The system-wide sound settings (everything the sound panel sets apart from the EQ, which the
 * usbaudio service owns). Sonata's sound panel is the only writer; other apps read the file and
 * may layer their own overrides on top. Text file, one key=value per line, integers only.
 */

#ifdef __cplusplus
extern "C" {
#endif

#define BI_SOUND_TUBE_PARAMS 5
#define BI_SOUND_TUBE_CUSTOM 4      /* tube_preset value that selects tube_v[] */

typedef struct {
    int tube_on, tube_preset, tube_match;
    int tube_v[BI_SOUND_TUBE_PARAMS]; /* voice dB x100, even % x100, knee dB x10, soft %, output dB x10 */
    int xf_on, xf_fcut, xf_feed;      /* Hz, dB x10 */
    int os_out, os_filter, os_mult, os_avoid_352k, os_dsd, os_headroom;   /* os_engine.h enum values */
    int bt_loud;                      /* 0 off .. 3 */
    int style, style_level, style_opt1, style_opt2;   /* style_fx.h: tape, vinyl, sampler */
    int ir_on, ir_mix;                /* convolver: on, filtered share in % */
    char ir_file[112];                /* file name inside <config dir>/ir/, "" = none */
} BiSoundCfg;

void bi_sound_defaults(BiSoundCfg *c);

/* Reads the settings file: $BRICK_CONFIG_DIR/sound.cfg, or Sonata's own settings.cfg when Sonata
 * has not published one yet. Unknown keys are ignored and values are clamped.
 * Returns 0, or -1 with *c = defaults when neither exists. */
int  bi_sound_load(BiSoundCfg *c);
int  bi_sound_load_file(const char *path, BiSoundCfg *c);

/* Writes sound.cfg atomically, only when something changed (spares the SD card). */
int  bi_sound_save(const BiSoundCfg *c);

/* Full path of the convolver's IR file. -1 when the convolver is off or has no file chosen. */
int  bi_sound_ir_path(const BiSoundCfg *c, char *out, size_t sz);

/* Changes whenever the file is replaced; cheap enough to poll once a second. 0 = no file. */
long long bi_sound_stamp(void);

#ifdef __cplusplus
}
#endif
#endif /* BI_SOUND_H */

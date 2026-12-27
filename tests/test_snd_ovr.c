/* Host test: Kikoeru's sound overrides, the system-wide sound file and the per-app EQ block. */
#define _POSIX_C_SOURCE 200809L
#include "brick_ipc.h"
#include "snd_ovr.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void parse_all(SndOvr *o, char *text) {
    for (char *p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) assert(snd_ovr_parse_line(o, p) == 1);
}

static void test_overrides(void) {
    SndOvr o, back;
    BiSoundCfg sys, eff, e;
    char buf[1024];
    snd_ovr_init(&o);
    bi_sound_defaults(&sys);
    sys.xf_fcut = 650; sys.os_out = 1;

    snd_ovr_effective(&o, &sys, &eff);
    assert(memcmp(&eff, &sys, sizeof(eff)) == 0);                 /* nothing pinned = system */
    assert(snd_ovr_format(&o, buf, sizeof(buf)) == 0 && buf[0] == 0);

    e = eff; e.xf_on = 1;                                         /* only crossfeed is overridden */
    snd_ovr_pin(&o, SND_XF_ON, &e);
    sys.xf_fcut = 800; sys.os_out = 2; sys.xf_on = 0;
    snd_ovr_effective(&o, &sys, &eff);
    assert(eff.xf_on == 1 && eff.xf_fcut == 800 && eff.os_out == 2);
    assert(snd_ovr_any(&o, SND_XF_ON, SND_XF_FEED) && !snd_ovr_any(&o, SND_OS_OUT, SND_BT_LOUD));

    e = eff; e.xf_fcut = 800;                                     /* same as system, still pinned */
    snd_ovr_pin(&o, SND_XF_FCUT, &e);
    sys.xf_fcut = 500;
    snd_ovr_effective(&o, &sys, &eff);
    assert(eff.xf_fcut == 800);
    snd_ovr_clear(&o, SND_XF_FCUT);
    snd_ovr_effective(&o, &sys, &eff);
    assert(eff.xf_fcut == 500 && eff.xf_on == 1);

    e = eff; e.tube_preset = BI_SOUND_TUBE_CUSTOM; e.tube_v[2] = -75; e.tube_v[4] = 15;
    snd_ovr_pin(&o, SND_TUBE_TONE, &e);
    snd_ovr_pin_eq_on(&o, 0);
    snd_ovr_pin_eq_preset(&o, "night");
    assert(snd_ovr_format(&o, buf, sizeof(buf)) > 0);
    snd_ovr_init(&back);
    parse_all(&back, buf);
    assert(back.mask == o.mask && back.eq_on == 0 && strcmp(back.eq_preset, "night") == 0);
    snd_ovr_effective(&back, &sys, &eff);
    assert(eff.tube_preset == 4 && eff.tube_v[2] == -75 && eff.tube_v[4] == 15 && eff.tube_on == sys.tube_on);

    snd_ovr_init(&back);
    assert(snd_ovr_parse_line(&back, "sleep_action=1") == 0);
    assert(snd_ovr_parse_line(&back, "ovr_future=3") == 1 && back.mask == 0);
    assert(snd_ovr_parse_line(&back, "ovr_xfeed=") == 1 && back.mask == 0);
    assert(snd_ovr_parse_line(&back, "ovr_xfeed_fcut=99999") == 1 && back.v.xf_fcut == 2000);
    assert(snd_ovr_format(&o, buf, 12) == -1);                    /* never half a line */

    {   /* one flavour at a time, whichever side it comes from; style settings and IR round-trip */
        SndOvr s, again;
        BiSoundCfg base, set, got;
        char text[768];
        bi_sound_defaults(&base);
        base.tube_on = 1;
        set = base;
        set.style = 2;
        snd_ovr_init(&s);
        snd_ovr_pin(&s, SND_STYLE, &set);
        snd_ovr_effective(&s, &base, &got);
        assert(got.style == 2 && got.tube_on == 0);
        base.tube_on = 0;
        base.style = 1;
        set.tube_on = 1;
        snd_ovr_init(&s);
        snd_ovr_pin(&s, SND_TUBE_ON, &set);
        snd_ovr_effective(&s, &base, &got);
        assert(got.tube_on == 1 && got.style == 0);

        set.style_level = 2; set.style_opt1 = 1; set.style_opt2 = 2;
        set.ir_on = 1; set.ir_mix = 35; set.os_avoid_352k = 1;
        snprintf(set.ir_file, sizeof(set.ir_file), "%s", "Example Room 48k.wav");
        snd_ovr_init(&s);
        snd_ovr_pin(&s, SND_STYLE_SET, &set);
        snd_ovr_pin(&s, SND_IR_ON, &set);
        snd_ovr_pin(&s, SND_IR_MIX, &set);
        snd_ovr_pin(&s, SND_IR_FILE, &set);
        snd_ovr_pin(&s, SND_OS_AVOID_352K, &set);
        assert(snd_ovr_format(&s, text, sizeof(text)) > 0);
        assert(strstr(text, "ovr_os_avoid_352k=1") != NULL);
        snd_ovr_init(&again);
        parse_all(&again, text);
        bi_sound_defaults(&base);
        assert(base.os_avoid_352k == 0);
        snd_ovr_effective(&again, &base, &got);
        assert(got.style_level == 2 && got.style_opt1 == 1 && got.style_opt2 == 2);
        assert(got.ir_on == 1 && got.ir_mix == 35 && got.os_avoid_352k == 1 && !strcmp(got.ir_file, "Example Room 48k.wav"));
        snd_ovr_clear(&again, SND_OS_AVOID_352K);
        snd_ovr_effective(&again, &base, &got);
        assert(got.os_avoid_352k == 0);
        assert(snd_ovr_parse_line(&again, "ovr_ir_file=sub/x.wav\n") == 1 && !strcmp(again.v.ir_file, "Example Room 48k.wav"));
    }
}

static void test_sound_file(const char *dir) {
    BiSoundCfg a, b;
    char path[600];
    setenv("BRICK_CONFIG_DIR", dir, 1);
    snprintf(path, sizeof(path), "%s/sound.cfg", dir);
    bi_sound_defaults(&a);
    assert(bi_sound_load_file(path, &b) == -1 && memcmp(&a, &b, sizeof(a)) == 0);
    a.tube_on = 1; a.xf_feed = 60; a.tube_v[2] = -30; a.bt_loud = 2; a.os_avoid_352k = 1;
    assert(bi_sound_save(&a) == 0 && bi_sound_load(&b) == 0 && memcmp(&a, &b, sizeof(a)) == 0);
    long long s1 = bi_sound_stamp();
    assert(s1 != 0 && bi_sound_save(&a) == 0 && bi_sound_stamp() == s1);   /* unchanged = not rewritten */
    a.xf_feed = 100;
    assert(bi_sound_save(&a) == 0 && bi_sound_stamp() != s1);

    /* Sonata's own file has many other keys and long lines */
    FILE *f = fopen(path, "w");
    assert(f);
    fprintf(f, "theme=x\nvis=2\neq=0,0,0,0,0,0,0,0,0,0\nxfeed=1\nxfeed_fcut=1\nos_filter=99\nskin=follow\n");
    fclose(f);
    assert(bi_sound_load(&b) == 0 && b.xf_on == 1 && b.xf_fcut == 300 && b.os_filter == 11 && b.xf_feed == 45);
    unlink(path);
}

static void test_eq_compose(const char *dir) {
    BiEqShm s, r;
    char path[600];
    assert(bi_common_eq_compose(BI_EQ_TGT_BUILTIN, 1, "night", &s) == 0);
    assert(s.enabled == 1 && s.num_bands == BI_USBEQ_MAX_BANDS && s.sw_vol_active == 0);
    int cut = 0;
    for (int i = 0; i < BI_USBEQ_MAX_BANDS; i++) cut |= s.bands[i].gain_db != 0.0f;
    assert(cut);
    assert(bi_common_eq_compose(BI_EQ_TGT_BUILTIN, 0, NULL, &s) == 0 && s.enabled == 0);
    assert(bi_common_eq_compose(BI_EQ_TGT_BUILTIN, 1, "late_night", &s) == -1);
    assert(bi_common_eq_compose(BI_EQ_TGT_BUILTIN, 1, "retro", &s) == 0);
    snprintf(path, sizeof(path), "%s/eq.bin", dir);
    assert(bi_eq_shm_write(path, &s, 0) == 0 && bi_eq_shm_read(path, &r) == 0);
    assert(r.enabled == 1 && memcmp(r.bands, s.bands, sizeof(r.bands)) == 0);
    unlink(path);
}

int main(void) {
    char dir[] = "/tmp/snd_ovr_XXXXXX";
    assert(mkdtemp(dir));
    test_overrides();
    test_sound_file(dir);
    test_eq_compose(dir);
    rmdir(dir);
    {   /* First start: crossfeed off here even when the system has it on, and restorable */
        SndOvr d; BiSoundCfg sys, eff;
        snd_ovr_init(&d);
        bi_sound_defaults(&sys);
        sys.xf_on = 1;
        snd_ovr_app_defaults(&d);
        snd_ovr_effective(&d, &sys, &eff);
        assert(eff.xf_on == 0 && snd_ovr_has(&d, SND_XF_ON) && !snd_ovr_has(&d, SND_XF_FEED));
        snd_ovr_clear(&d, SND_XF_ON);
        snd_ovr_effective(&d, &sys, &eff);
        assert(eff.xf_on == 1);
        snd_ovr_pin(&d, SND_XF_ON, &sys);      /* an explicit choice is not replaced */
        snd_ovr_app_defaults(&d);
        snd_ovr_effective(&d, &sys, &eff);
        assert(eff.xf_on == 1);
    }
    puts("test_snd_ovr: OK");
    return 0;
}

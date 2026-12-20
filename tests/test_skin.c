#define _POSIX_C_SOURCE 200809L
#ifndef BRICK_UI_NO_SDL
#define BRICK_UI_NO_SDL
#endif

#include "brick_ui.h"
#include "brick_ipc.h"
#include "brick_platform.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void cleanup_dir(const char *dir) {
    char cmd[320];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    int rc = system(cmd);
    (void)rc;
}

static void test_skin_loading_and_inheritance(void) {
    /* Five user skins, sorted by meta.order; the hifi-dark base is hidden */
    BuSkinMeta list[BU_MAX_SKINS];
    int n = bu_theme_list_skins(list, BU_MAX_SKINS);
    assert(n == 5);
    static const char *ORDER[5] = { "turntable", "jewel-cd", "cassette", "magazine", "petal" };
    for (int i = 0; i < n; i++) {
        assert(strcmp(list[i].id, ORDER[i]) == 0);
        assert(list[i].hidden == 0);
        assert(list[i].name_en[0] != '\0');
        assert(list[i].palette_hint[0] != '\0');
    }

    BuTheme dark;
    assert(bu_theme_load_skin("hifi-dark", &dark) == 0);
    assert(strcmp(dark.meta.id, "hifi-dark") == 0);
    assert(dark.meta.hidden == 1);
    assert(dark.colors[BU_COL_ACCENT].r == 0x00 && dark.colors[BU_COL_ACCENT].g == 0xDC);
    assert(dark.layout.topbar_h == 64);
    assert(dark.layout.home_layout == BU_HOME_CARDS_ROW);
    assert(dark.layout.topbar_style == BU_TOPBAR_PILLS);
    assert(dark.popup.placement == BU_POPUP_CENTER);
    assert(dark.popup.columns == 2);

    BuTheme tt;
    assert(bu_theme_load_skin("turntable", &tt) == 0);
    assert(strcmp(tt.meta.id, "turntable") == 0);
    assert(strcmp(tt.meta.extends_id, "hifi-dark") == 0);
    assert(tt.meta.hidden == 0); /* Not inherited from the base */
    assert(tt.layout.home_layout == BU_HOME_TURNTABLE);
    assert(tt.layout.topbar_style == BU_TOPBAR_ICONS);
    assert(tt.layout.icon_radius == 30 && tt.layout.item_radius == 10);
    assert(tt.popup.placement == BU_POPUP_BOTTOM_SHEET);
    assert(tt.anims[BU_ANIM_COVER_CHANGE].duration_ms == 450);
    assert(tt.layout.topbar_h == 64);           /* Inherited */
    assert(tt.colors[BU_COL_OK].g == 0xDE);     /* Inherited until a palette applies */

    struct { const char *id; BuHomeLayout lay; BuTopbarStyle bar; BuPopupPlacement pop; BuAnimEffect fx; } X[4] = {
        { "jewel-cd", BU_HOME_JEWEL_CD, BU_TOPBAR_PILLS,   BU_POPUP_CENTER,       BU_ANIM_SCALE },
        { "cassette", BU_HOME_CASSETTE, BU_TOPBAR_COUNTER, BU_POPUP_TOP_DROP,     BU_ANIM_SLIDE_DOWN },
        { "magazine", BU_HOME_MAGAZINE, BU_TOPBAR_TEXT,    BU_POPUP_RIGHT_DRAWER, BU_ANIM_SCALE },
        { "petal",    BU_HOME_PETAL,    BU_TOPBAR_ISLAND,  BU_POPUP_CENTER,       BU_ANIM_SCALE }
    };
    for (int i = 0; i < 4; i++) {
        BuTheme t;
        assert(bu_theme_load_skin(X[i].id, &t) == 0);
        assert(t.layout.home_layout == X[i].lay);
        assert(t.layout.topbar_style == X[i].bar);
        assert(t.popup.placement == X[i].pop);
        assert(t.anims[BU_ANIM_FOCUS_MOVE].effect == X[i].fx);
    }
    printf("[PASS] test_skin_loading_and_inheritance\n");
}

static void test_palettes(void) {
    BuPaletteMeta pl[BU_MAX_PALETTES];
    int n = bu_palette_list(pl, BU_MAX_PALETTES);
    assert(n == 8);
    static const char *ORDER[8] = { "vinyl", "paper", "sakura", "obsidian", "moss", "abyss", "fog", "dusk" };
    int light = 0;
    for (int i = 0; i < n; i++) {
        assert(strcmp(pl[i].id, ORDER[i]) == 0);
        assert(pl[i].name[0] && pl[i].name_en[0]);
        light += pl[i].is_light;
    }
    assert(light == 2); /* paper + fog */

    /* A palette overrides every colour token of any skin */
    BuTheme t;
    assert(bu_theme_load_skin("petal", &t) == 0);
    assert(bu_palette_apply("paper", &t) == 0);
    assert(strcmp(t.palette_id, "paper") == 0 && t.palette_light == 1);
    assert(t.colors[BU_COL_BG].r == 0xF1 && t.colors[BU_COL_BG].g == 0xEC && t.colors[BU_COL_BG].b == 0xE3);
    assert(t.colors[BU_COL_ACCENT].r == 0xC0 && t.colors[BU_COL_ACCENT].g == 0x39);
    assert(t.colors[BU_COL_BG_ALT].a == 0xF0);
    assert(t.layout.home_layout == BU_HOME_PETAL); /* Layout untouched */
    assert(bu_palette_apply("does-not-exist", &t) == -1);
    assert(bu_palette_apply("../hifi-dark/skin", &t) == -1);

    /* Repo default: turntable skin + vinyl palette */
    const BuTheme *act = bu_theme_get_active();
    assert(strcmp(act->meta.id, "turntable") == 0);
    assert(strcmp(bu_palette_active_id(), "vinyl") == 0);
    assert(strcmp(act->palette_id, "vinyl") == 0);
    assert(act->colors[BU_COL_ACCENT].r == 0xD9 && act->colors[BU_COL_ACCENT].g == 0xA7);
    printf("[PASS] test_palettes\n");
}

static void test_elem_placement_and_props(void) {
    /* Child skins inherit the base skin's per-screen element placement */
    BuTheme th;
    assert(bu_theme_load_skin("cassette", &th) == 0);

    int found_art = 0, found_vu = 0, found_pt = 0;
    for (int i = 0; i < th.elem_count; i++) {
        if (strcmp(th.elems[i].screen_id, "sonata_nowplaying") == 0 &&
            strcmp(th.elems[i].elem_id, "album_art") == 0) {
            found_art = 1;
            assert(th.elems[i].spec.anchor == BU_ANCHOR_TL);
            assert(th.elems[i].spec.w == 360 && th.elems[i].spec.h == 360);
        }
        if (strcmp(th.elems[i].screen_id, "sonata_nowplaying") == 0 &&
            strcmp(th.elems[i].elem_id, "vu_meter") == 0) {
            found_vu = 1;
            assert(th.elems[i].spec.visible == 1);
        }
        if (strcmp(th.elems[i].screen_id, "powertuner_dashboard") == 0 &&
            strcmp(th.elems[i].elem_id, "power_graph") == 0) {
            found_pt = 1;
            assert(th.elems[i].spec.anchor == BU_ANCHOR_TR);
            assert(th.elems[i].spec.x == -28);
        }
    }
    assert(found_art && found_vu && found_pt);

    /* Test anchor rect math */
    BuElemSpec sp;
    bu_elem_spec_default(&sp);
    sp.anchor = BU_ANCHOR_TC;
    sp.x = 0; sp.y = 86; sp.w = 280; sp.h = 280;
    int rx = 0, ry = 0, rw = 0, rh = 0;
    bu_skin_elem_rect(&sp, 0, 0, 1024, 768, &rx, &ry, &rw, &rh);
    assert(rx == (1024 - 280) / 2 && ry == 86 && rw == 280 && rh == 280);

    sp.anchor = BU_ANCHOR_TR;
    sp.x = -28; sp.y = 84; sp.w = 370; sp.h = 160;
    bu_skin_elem_rect(&sp, 0, 0, 1024, 768, &rx, &ry, &rw, &rh);
    assert(rx == 1024 - 370 - 28 && ry == 84);

    /* Active theme fallback + dotted props via bu_skin_prop_int */
    const BuTheme *act = bu_theme_get_active();
    assert(act != NULL);
    assert(bu_skin_prop_int("sonata.lyrics.context_lines", -1) == 3);
    assert(bu_skin_prop_int("nonexistent.prop", 42) == 42);
    printf("[PASS] test_elem_placement_and_props\n");
}

static void test_animations_and_led(void) {
    assert(fabsf(bu_anim_ease(BU_EASE_LINEAR, 0.5f) - 0.5f) < 1e-5f);
    assert(bu_anim_ease(BU_EASE_OUT_BACK, 0.7f) > 1.0f); /* Overshoot */
    assert(fabsf(bu_anim_ease(BU_EASE_OUT_BACK, 1.0f) - 1.0f) < 1e-5f);
    assert(fabsf(bu_anim_ease(BU_EASE_SPRING, 1.0f) - 1.0f) < 0.01f);

    BuAnimSpec sp = {
        .effect = BU_ANIM_SLIDE_UP,
        .ease = BU_EASE_OUT_CUBIC,
        .duration_ms = 200,
        .distance_px = 40.0f
    };
    BuAnimEval ev0, ev_mid, ev_done, ev_red;
    bu_anim_eval(&sp, 0, 0, &ev0);
    assert(fabsf(ev0.dy - 40.0f) < 0.5f && ev0.finished == 0);

    bu_anim_eval(&sp, 100, 0, &ev_mid);
    assert(ev_mid.dy > 0.0f && ev_mid.dy < 15.0f && ev_mid.finished == 0);

    bu_anim_eval(&sp, 250, 0, &ev_done);
    assert(fabsf(ev_done.dy) < 1e-4f && ev_done.finished == 1);

    bu_anim_eval(&sp, 10, 1, &ev_red); /* reduced_motion snaps immediately */
    assert(ev_red.finished == 1 && fabsf(ev_red.progress - 1.0f) < 1e-5f);

    BuTheme th;
    assert(bu_theme_load_skin("hifi-dark", &th) == 0);
    uint8_t r[14], g[14], b[14];
    BuColor album = { 200, 100, 50, 255 };
    bu_theme_led_eval(&th, BU_LED_TRIG_PLAYING, 100, 0.9f, 0.1f, album, 50, r, g, b);
    assert(r[0] > r[12]); /* Left VU > Right VU */

    bu_theme_led_eval(&th, BU_LED_TRIG_SCREEN_OFF, 100, 0.9f, 0.9f, album, 50, r, g, b);
    for (int i = 0; i < 14; i++) assert(r[i] == 0 && g[i] == 0 && b[i] == 0);

    char frame[256];
    for (int i = 0; i < 14; i++) { r[i] = 0xAA; g[i] = 0xBB; b[i] = 0xCC; }
    bp_led_format_frame_23(r, g, b, frame, sizeof(frame));
    assert(strlen(frame) == 23u * 7u);
    assert(strncmp(frame, "AABBCC ", 7) == 0);
    printf("[PASS] test_animations_and_led\n");
}

static void test_i18n_lang(void) {
    char cfgdir[160];
    snprintf(cfgdir, sizeof(cfgdir), "/tmp/bricktodap_test_cfg_%ld", (long)getpid());
    setenv("BRICK_CONFIG_DIR", cfgdir, 1);
    (void)bu_lang_reload();
    assert(bu_lang_get() == BU_LANG_ZH);
    assert(strcmp(bu_tr("简体中文", "English"), "简体中文") == 0);
    assert(bu_lang_set(BU_LANG_EN) == 0);
    assert(bu_lang_get() == BU_LANG_EN);
    assert(strcmp(bu_tr("简体中文", "English"), "English") == 0);
    assert(bu_lang_set(BU_LANG_ZH) == 0);
    (void)bu_lang_reload();
    assert(bu_lang_get() == BU_LANG_ZH);
    cleanup_dir(cfgdir);
    printf("[PASS] test_i18n_lang\n");
}

static void test_led_config_and_effects(void) {
    BpLedConfig def_cfg;
    bp_led_config_default(&def_cfg);
    assert(def_cfg.mode == BP_RGB_STATIC);
    assert(def_cfg.bright_pct == 50);
    assert(def_cfg.color_idx == 0);

    char led_path[160];
    snprintf(led_path, sizeof(led_path), "/tmp/bricktodap_test_led_%ld.conf", (long)getpid());
    unlink(led_path);

    BpLedConfig saved = { .mode = BP_RGB_KEY_REACTIVE, .bright_pct = 75, .color_idx = 2 };
    assert(bp_led_config_save(led_path, &saved) == 0);

    BpLedConfig loaded;
    assert(bp_led_config_load(led_path, &loaded) == 0);
    assert(loaded.mode == BP_RGB_KEY_REACTIVE);
    assert(loaded.bright_pct == 75);
    assert(loaded.color_idx == 2);

    saved.mode = BP_RGB_OFF;
    saved.bright_pct = 10;
    saved.color_idx = 0;
    assert(bp_led_config_save(led_path, &saved) == 0);
    assert(bp_led_config_load(led_path, &loaded) == 0);
    assert(loaded.mode == BP_RGB_OFF && loaded.bright_pct == 10 && loaded.color_idx == 0);
    unlink(led_path);

    uint8_t r[BP_RGB_LED_COUNT], g[BP_RGB_LED_COUNT], b[BP_RGB_LED_COUNT];

    /* OFF -> all zero */
    bp_led_eval_effect(&loaded, 1000u, 990u, 80, 56, 198, 255, r, g, b);
    for (int i = 0; i < BP_RGB_LED_COUNT; i++) {
        assert(r[i] == 0 && g[i] == 0 && b[i] == 0);
    }

    /* STATIC -> uniform color independent of last_key_ms */
    BpLedConfig st_cfg = { .mode = BP_RGB_STATIC, .bright_pct = 50, .color_idx = 0 };
    bp_led_eval_effect(&st_cfg, 1000u, 0u, 80, 100, 150, 200, r, g, b);
    assert(r[0] == 50 && g[0] == 75 && b[0] == 100);
    assert(r[13] == 50 && g[13] == 75 && b[13] == 100);

    /* KEY_REACTIVE -> idle 0, peak near keypress, decays, returns to 0 after window */
    BpLedConfig kr_cfg = { .mode = BP_RGB_KEY_REACTIVE, .bright_pct = 100, .color_idx = 0 };
    bp_led_eval_effect(&kr_cfg, 1000u, 0u, 80, 200, 100, 50, r, g, b);
    assert(r[0] == 0 && r[8] == 0);

    bp_led_eval_effect(&kr_cfg, 1020u, 1000u, 80, 200, 100, 50, r, g, b);
    uint8_t r_peak = r[0];
    assert(r_peak > 150);

    bp_led_eval_effect(&kr_cfg, 1180u, 1000u, 80, 200, 100, 50, r, g, b);
    uint8_t r_mid = r[0];
    assert(r_mid > 0 && r_mid < r_peak);

    bp_led_eval_effect(&kr_cfg, 1400u, 1000u, 80, 200, 100, 50, r, g, b);
    assert(r[0] == 0 && g[0] == 0 && b[0] == 0);

    printf("[PASS] test_led_config_and_effects\n");
}

static void test_uv_tier_table(void) {
    assert(bp_cpu_uv_steps_for_tier(408000, BP_UV_OFF) == 0);
    assert(bp_cpu_uv_steps_for_tier(408000, BP_UV_CONSERVATIVE) == 5);
    assert(bp_cpu_uv_steps_for_tier(408000, BP_UV_RECOMMENDED) == 8);
    assert(bp_cpu_uv_steps_for_tier(408000, BP_UV_AGGRESSIVE) == 9);

    assert(bp_cpu_uv_steps_for_tier(600000, BP_UV_OFF) == 0);
    assert(bp_cpu_uv_steps_for_tier(600000, BP_UV_CONSERVATIVE) == 4);
    assert(bp_cpu_uv_steps_for_tier(600000, BP_UV_RECOMMENDED) == 7);
    assert(bp_cpu_uv_steps_for_tier(600000, BP_UV_AGGRESSIVE) == 9);

    assert(bp_cpu_uv_steps_for_tier(2000000, BP_UV_OFF) == 0);
    assert(bp_cpu_uv_steps_for_tier(2000000, BP_UV_CONSERVATIVE) == 2);
    assert(bp_cpu_uv_steps_for_tier(2000000, BP_UV_RECOMMENDED) == 4);
    assert(bp_cpu_uv_steps_for_tier(2000000, BP_UV_AGGRESSIVE) == 6);

    for (int t = 0; t < BP_UV_TIER_COUNT; t++) {
        char l_zh[64] = "", l_en[64] = "";
        bp_cpu_uv_tier_label((BpUvTier)t, 1344000, 1, l_zh, sizeof(l_zh));
        bp_cpu_uv_tier_label((BpUvTier)t, 1344000, 0, l_en, sizeof(l_en));
        assert(l_zh[0] != '\0');
        assert(l_en[0] != '\0');
    }

    printf("[PASS] test_uv_tier_table\n");
}

static void test_theme_reload_and_bool_parsing(void) {
    char cfgdir[160], jpath[200];
    snprintf(cfgdir, sizeof(cfgdir), "/tmp/bricktodap_test_skin_cfg_%ld", (long)getpid());
    setenv("BRICK_CONFIG_DIR", cfgdir, 1);

    (void)bu_theme_get_active();
    /* Repeated reload with no revision change must not loop (must return 0) */
    (void)bu_theme_reload_if_changed();
    assert(bu_theme_reload_if_changed() == 0);
    assert(bu_theme_reload_if_changed() == 0);

    /* Explicit boolean parsing check via JSON theme file */
    snprintf(jpath, sizeof(jpath), "/tmp/bricktodap_test_bool_%ld.json", (long)getpid());
    FILE *fp = fopen(jpath, "w");
    assert(fp != NULL);
    fprintf(fp,
            "{\"meta\":{\"id\":\"bool-test\",\"name\":\"中文测试字形\"},\"reduced_motion\":false,"
            "\"layout\":{\"home_show_wallpaper\":true,\"home_show_mini_player\":false}}\n");
    fclose(fp);
    BuTheme bt;
    assert(bu_theme_load_file(jpath, &bt) == 0);
    assert(strcmp(bt.meta.name, "中文测试字形") == 0);
    assert(bt.reduced_motion == 0);
    assert(bt.layout.home_show_wallpaper == 1);
    assert(bt.layout.home_show_mini_player == 0);
    unlink(jpath);
    cleanup_dir(cfgdir);
    printf("[PASS] test_theme_reload_and_bool_parsing\n");
}

int main(void) {
    char rt[128];
    snprintf(rt, sizeof(rt), "/tmp/bricktodap_test_skin_%ld", (long)getpid());
    cleanup_dir(rt);
    bi_set_runtime_dir(rt);
    setenv("BRICK_THEME_DIR", "shared/themes", 1);

    test_skin_loading_and_inheritance();
    test_palettes();
    test_elem_placement_and_props();
    test_animations_and_led();
    test_i18n_lang();
    test_led_config_and_effects();
    test_uv_tier_table();
    test_theme_reload_and_bool_parsing();

    cleanup_dir(rt);
    printf("ALL test_skin TESTS PASSED\n");
    return 0;
}

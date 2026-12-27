/*
 * SoC oversampling UI (moved out of the old hardware screen tab): output engine and pre-filter
 * pickers with specs and listening notes, CPU/Eco tier warning, apply helpers.
 */
#include "os_panels.h"
#include "brick_ipc.h"

#include <stdio.h>
#include <string.h>

static const SDL_Color COL_PURP = { 188, 138, 255, 255 };

/* Unified Picker Modal: kind 0 = Output Engine, kind 1 = Categorized Pre-Filter */
typedef struct {
    int is_header;
    int group;      /* OsFilterGroup (kind==1) or 0=Off/PCM, 1=DSD (kind==0) */
    int value;      /* OsOutMode (kind==0) or OsFilter (kind==1) */
} PickerRow;

#define PICKER_MAX_ROWS 32
static int       g_os_picker_open   = 0;
static int       g_os_picker_kind   = 0; /* 0 = Output Engine, 1 = Pre-Filter */
static PickerRow g_os_picker_rows[PICKER_MAX_ROWS];
static int       g_os_picker_nrows  = 0;
static int       g_os_picker_sel    = 0; /* always points to a non-header row */
static int       g_os_picker_scroll = 0;

/* Performance-tier exceeded warning modal state */
static int       g_os_warn_open     = 0;
static int       g_os_warn_sel      = 0; /* 0 = Boost & Enable, 1 = Keep Tier, 2 = Cancel */
static OsOutMode g_os_warn_out      = OS_OUT_OFF;
static OsFilter  g_os_warn_flt      = OS_FLT_SOXR_LIN;
static CpuMode   g_os_warn_want_cpu = CPU_MODE_DEFAULT;
static EcoMode   g_os_warn_want_eco = ECO_MODE_BALANCED;
static int       g_os_warn_need_cpu = 0;
static int       g_os_warn_need_eco = 0;

static void draw_card_box(int x, int y, int w, int h, int rad, int sel,
                          int br, int bg_, int bb, int ar, int ag, int ab) {
    draw_card_frame(x, y, w, h, rad, sel, br, bg_, bb, ar, ag, ab);
}

static void fmt_rate_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static int cpu_mode_effective_mhz(CpuMode m) {
    switch (m) {
    case CPU_MODE_ULTRA_LOW: return 600;
    case CPU_MODE_LOW:       return 816;
    case CPU_MODE_BALANCED:  return 1200;
    case CPU_MODE_PERF:      return 2000;
    default:                 return bi_powertuner_state_read(NULL, NULL) == 0 ? 2000 /* raised while playing */ : 1800;
    }
}

/* Returns 1 if selected (out_mode, filter) combo exceeds current CPU or screen-off Eco tier. */
int os_check_tier_deficit(OsOutMode out_mode, OsFilter filter,
                                 CpuMode *out_cpu, EcoMode *out_eco,
                                 int *need_cpu_out, int *need_eco_out) {
    int min_mhz = 0, rec_cpu = 0, max_eco = 3;
    os_combo_power_req(out_mode, filter, &min_mhz, &rec_cpu, &max_eco);

    CpuMode cur_cpu = platform_cpu_get_mode();
    EcoMode cur_eco = platform_eco_get_mode();
    CpuMode want_cpu = cur_cpu;
    EcoMode want_eco = cur_eco;
    int need_cpu = 0, need_eco = 0;

    /* The adaptive clock covers the combo by itself, screen on or off: nothing to raise */
    if (out_mode != OS_OUT_OFF && min_mhz > 0 && !platform_cpu_is_adaptive()) {
        if (cpu_mode_effective_mhz(cur_cpu) < min_mhz) {
            if (rec_cpu >= 0 && rec_cpu < CPU_MODE_COUNT) {
                want_cpu = (CpuMode)rec_cpu;
                need_cpu = 1;
            }
        }
        if ((int)cur_eco > max_eco) {
            want_eco = (EcoMode)max_eco;
            need_eco = 1;
        }
    }

    if (out_cpu) *out_cpu = want_cpu;
    if (out_eco) *out_eco = want_eco;
    if (need_cpu_out) *need_cpu_out = need_cpu;
    if (need_eco_out) *need_eco_out = need_eco;
    return (need_cpu || need_eco) ? 1 : 0;
}

static SDL_Color out_accent_color(OsOutMode mode) {
    if (mode == OS_OUT_OFF) return GRAY;
    return os_out_meta(mode)->is_dsd ? COL_PURP : ACCENT;
}

static SDL_Color filter_group_color(OsFilterGroup grp) {
    SonataStyle st;
    theme_get_style(&st);
    switch (grp) {
    case OS_FGRP_CHAR:       return st.warn;
    case OS_FGRP_REF:        return st.accent2;
    case OS_FGRP_DSD_BYPASS: return COL_PURP;
    default:                 return GRAY;
    }
}
/* ---- Unified Picker Modal Helpers ---- */

#define PICKER_VISIBLE_ROWS 8

static void picker_ensure_visible(void) {
    if (g_os_picker_nrows <= PICKER_VISIBLE_ROWS) {
        g_os_picker_scroll = 0;
        return;
    }
    int want_top = g_os_picker_sel;
    if (want_top > 0 && g_os_picker_rows[want_top - 1].is_header) {
        want_top--;
    }
    if (want_top < g_os_picker_scroll) {
        g_os_picker_scroll = want_top;
    } else if (g_os_picker_sel >= g_os_picker_scroll + PICKER_VISIBLE_ROWS) {
        g_os_picker_scroll = g_os_picker_sel - PICKER_VISIBLE_ROWS + 1;
    }
    int max_sc = g_os_picker_nrows - PICKER_VISIBLE_ROWS;
    if (g_os_picker_scroll < 0) g_os_picker_scroll = 0;
    if (g_os_picker_scroll > max_sc) g_os_picker_scroll = max_sc;
}

static void picker_open_output_engine(void) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    g_os_picker_kind = 0;
    g_os_picker_nrows = 0;
    int cur_row = -1;

    /* Group 0: Native / PCM */
    g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, 0, 0 };
    for (int m = 0; m < OS_OUT_COUNT; m++) {
        if (os_out_meta((OsOutMode)m)->is_dsd) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            if ((OsOutMode)m == g_os_out_mode) cur_row = g_os_picker_nrows;
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, 0, m };
        }
    }
    /* Group 1: 1-bit DSD Modulators */
    g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, 1, 0 };
    for (int m = 0; m < OS_OUT_COUNT; m++) {
        if (!os_out_meta((OsOutMode)m)->is_dsd) continue;
        if (!os_out_available_for_dac((OsOutMode)m, ust.dac_fmt_mask, ust.max_native_dsd_osr)) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            if ((OsOutMode)m == g_os_out_mode) cur_row = g_os_picker_nrows;
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, 1, m };
        }
    }
    if (cur_row < 0) {
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header) { cur_row = i; break; }
        }
    }
    g_os_picker_sel = cur_row;
    g_os_picker_scroll = 0;
    picker_ensure_visible();
    g_os_picker_open = 1;
}

static void picker_open_prefilter(void) {
    g_os_picker_kind = 1;
    g_os_picker_nrows = 0;
    int cur_row = -1;
    OsOutMode eff_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
    OsFilter cur_flt = os_normalize_filter_for_out(g_os_filter, eff_out);

    for (int g = 0; g < OS_FGRP_COUNT; g++) {
        int has_any = 0;
        for (int f = 0; f < OS_FLT_COUNT; f++) {
            if (os_filter_meta((OsFilter)f)->group == (OsFilterGroup)g &&
                os_filter_available_for_out((OsFilter)f, eff_out)) {
                has_any = 1;
                break;
            }
        }
        if (!has_any) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, g, 0 };
        }
        for (int f = 0; f < OS_FLT_COUNT; f++) {
            if (os_filter_meta((OsFilter)f)->group != (OsFilterGroup)g) continue;
            if (!os_filter_available_for_out((OsFilter)f, eff_out)) continue;
            if (g_os_picker_nrows < PICKER_MAX_ROWS) {
                if ((OsFilter)f == cur_flt) cur_row = g_os_picker_nrows;
                g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, g, f };
            }
        }
    }
    if (cur_row < 0) {
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header) { cur_row = i; break; }
        }
    }
    g_os_picker_sel = cur_row;
    g_os_picker_scroll = 0;
    picker_ensure_visible();
    g_os_picker_open = 1;
}

static void picker_move(int dir) {
    if (g_os_picker_nrows <= 0) return;
    int idx = g_os_picker_sel;
    for (int step = 0; step < g_os_picker_nrows; step++) {
        idx = (idx + dir + g_os_picker_nrows) % g_os_picker_nrows;
        if (!g_os_picker_rows[idx].is_header) {
            g_os_picker_sel = idx;
            picker_ensure_visible();
            return;
        }
    }
}

static void picker_jump_group(int dir) {
    if (g_os_picker_nrows <= 0) return;
    int max_grp = (g_os_picker_kind == 0) ? 2 : OS_FGRP_COUNT;
    int cur_g = g_os_picker_rows[g_os_picker_sel].group;
    for (int step = 1; step <= max_grp; step++) {
        int want_g = (cur_g + dir * step + max_grp * 2) % max_grp;
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header && g_os_picker_rows[i].group == want_g) {
                g_os_picker_sel = i;
                picker_ensure_visible();
                return;
            }
        }
    }
}

static void apply_oversample_combo_now(OsOutMode out_mode, OsFilter filter) {
    g_os_out_mode = out_mode;
    g_os_filter = os_normalize_filter_for_out(filter, out_mode);
    settings_save();
    apply_usb_audio_route(0);

    char msg[128];
    if (out_mode == OS_OUT_OFF) {
        snprintf(msg, sizeof(msg), "%s", TR("超采样: 关闭 (原生直通)", "Oversampling: Off (Bit-Exact)"));
    } else {
        char cb[48];
        os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
        snprintf(msg, sizeof(msg), TR("超采样已切换: %s", "Oversampling: %s"), cb);
    }
    const char *notice = os_mult_notice_ex(g_os_out_mode, g_os_mult, g_os_avoid_352k, g_ui_lang == LANG_ZH);
    ui_toast(notice ? notice : msg);
}

/* ---- Unified Scrollable Picker Modal (Output Engine OR Pre-Filter) ---- */

static void draw_os_picker_modal(const SonataStyle *st) {
    fill(0, 0, W, H, st->modal_scrim.r, st->modal_scrim.g, st->modal_scrim.b, 195);
    int mw = S(920), mh = S(676), mx = (W - mw) / 2, my = (H - mh) / 2;
    int cr = st->card.r, cg = st->card.g, cb = st->card.b;
    int sr_ = st->card_sel.r, sg_ = st->card_sel.g, sb_ = st->card_sel.b;
    int ar = st->focus_ring.r, ag = st->focus_ring.g, ab = st->focus_ring.b;

    fill_round(mx, my, mw, mh, S(st->panel_radius), st->modal_bg.r, st->modal_bg.g, st->modal_bg.b, 252);
    draw_round_outline(mx, my, mw, mh, S(st->panel_radius), S(2), ar, ag, ab, 240);

    /* Modal Header */
    if (g_os_picker_kind == 0) {
        draw_text(F_L, TR("选择输出引擎 (Stage 2)", "Select Output Engine (Stage 2)"),
                  mx + S(28), my + S(16), mw - S(260), 0, WHITE);
        draw_text(F_S, TR("PCM / 1-bit DSD · L1/R1 切分组", "PCM / 1-bit DSD · L1/R1 Jump"),
                  mx + mw - S(28), my + S(24), S(340), 2, GRAY);
    } else {
        draw_text(F_L, TR("选择前置滤波器 (Stage 1)", "Select Pre-Filter (Stage 1)"),
                  mx + S(28), my + S(16), mw - S(260), 0, WHITE);
        draw_text(F_S, TR("风格 / 透明分类 · L1/R1 切分组", "Styles / Reference · L1/R1 Jump"),
                  mx + mw - S(28), my + S(24), S(340), 2, GRAY);
    }

    /* Scrollable Categorized List (8 rows * 46px) */
    int list_x = mx + S(24);
    int list_y = my + S(66);
    int list_w = mw - S(58);
    int row_h  = S(46);
    int vis    = PICKER_VISIBLE_ROWS;
    int fh_m   = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(26);
    int fh_s   = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(20);
    OsOutMode eff_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
    UsbLinkState p_ust;
    usbaudio_link_get_state(&p_ust);

    for (int vi = 0; vi < vis; vi++) {
        int ri = g_os_picker_scroll + vi;
        if (ri >= g_os_picker_nrows) break;
        int ry = list_y + vi * row_h;
        const PickerRow *row = &g_os_picker_rows[ri];

        if (row->is_header) {
            SDL_Color tc;
            const char *gtitle;
            if (g_os_picker_kind == 0) {
                tc = (row->group == 1) ? COL_PURP : ACCENT;
                gtitle = (row->group == 1)
                    ? (p_ust.connected
                        ? TR("1-bit DSD 调制引擎 · 绕过 DAC 内部 PCM 滤波", "1-bit DSD Modulators · Bypasses DAC PCM Filter")
                        : TR("1-bit DSD 调制引擎 · 仅 USB DAC (内置自动回退 PCM)", "1-bit DSD Modulators · USB DAC Only (Built-in -> PCM)"))
                    : TR("直通与 PCM 高倍超采样 · 全小尾巴与内置声卡通用", "Bit-Exact Bypass & PCM Oversampling (USB & Built-in)");
            } else {
                tc = filter_group_color((OsFilterGroup)row->group);
                gtitle = os_filter_group_label((OsFilterGroup)row->group, g_ui_lang == LANG_ZH);
            }
            fill_round(list_x, ry + S(7), list_w, row_h - S(11), S(6),
                       tc.r / 7 + 14, tc.g / 7 + 16, tc.b / 7 + 20, 230);
            fill_round(list_x, ry + S(10), S(4), row_h - S(17), S(2), tc.r, tc.g, tc.b, 255);
            draw_text(F_S, gtitle, list_x + S(16), ry + S(7) + (row_h - S(11) - fh_s) / 2,
                      list_w - S(32), 0, tc);
        } else {
            int sel = (ri == g_os_picker_sel);
            char title[128], req[64];
            SDL_Color tc;
            int is_cur = 0, def = 0;

            if (g_os_picker_kind == 0) {
                OsOutMode m = (OsOutMode)row->value;
                const OsOutMeta *om = os_out_meta(m);
                OsFilter f_chk = os_normalize_filter_for_out(g_os_filter, m);
                int min_mhz = 0;
                os_combo_power_req(m, f_chk, &min_mhz, NULL, NULL);
                is_cur = (m == g_os_out_mode);
                def = os_check_tier_deficit(m, f_chk, NULL, NULL, NULL, NULL);
                tc = out_accent_color(m);
                snprintf(title, sizeof(title), "%s%s",
                         is_cur ? "\xE2\x9C\x93 " : "   ",
                         g_ui_lang == LANG_ZH ? om->name_zh : om->name_en);
                if (m == OS_OUT_OFF) snprintf(req, sizeof(req), "%s", TR("0 LSB 直通", "0 LSB Bypass"));
                else if (om->is_dsd && !p_ust.connected) { snprintf(req, sizeof(req), "%s", TR("仅USB·内置回退PCM", "USB only->PCM")); def = 1; }
                else if (min_mhz == 0) snprintf(req, sizeof(req), "%s", TR("408M 极省兼容", "408M Eco OK"));
                else snprintf(req, sizeof(req), "%s>=%dM", def ? "\xE2\x9A\xA0 " : "", min_mhz);
            } else {
                OsFilter f = (OsFilter)row->value;
                const OsFilterMeta *fm = os_filter_meta(f);
                int min_mhz = 0;
                os_combo_power_req(eff_out, f, &min_mhz, NULL, NULL);
                is_cur = (f == os_normalize_filter_for_out(g_os_filter, eff_out));
                def = os_check_tier_deficit(eff_out, f, NULL, NULL, NULL, NULL);
                tc = filter_group_color(fm->group);
                snprintf(title, sizeof(title), "%s%s",
                         is_cur ? "\xE2\x9C\x93 " : "   ",
                         g_ui_lang == LANG_ZH ? fm->name_zh : fm->name_en);
                if (fm->cpu_pct <= 4) snprintf(req, sizeof(req), "~%d%% CPU", fm->cpu_pct);
                else if (min_mhz == 0) snprintf(req, sizeof(req), "%d%% CPU", fm->cpu_pct);
                else snprintf(req, sizeof(req), "%s%d%% · >=%dM", def ? "\xE2\x9A\xA0 " : "", fm->cpu_pct, min_mhz);
            }

            draw_card_box(list_x, ry + S(2), list_w, row_h - S(4), S(8), sel,
                          sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb,
                          sel ? tc.r : ar, sel ? tc.g : ag, sel ? tc.b : ab);
            draw_text(F_M, title, list_x + S(16), ry + (row_h - fh_m) / 2, S(540), 0,
                      sel ? WHITE : (is_cur ? tc : GRAY));
            draw_text(F_S, req, list_x + list_w - S(16), ry + (row_h - fh_s) / 2, S(240), 2,
                      def ? st->warn : (sel ? WHITE : DIM));
        }
    }

    /* Scrollbar */
    if (g_os_picker_nrows > vis) {
        draw_scrollbar(mx + mw - S(16), list_y + S(4), vis * row_h - S(8), (float)g_os_picker_scroll, vis, g_os_picker_nrows);
    }

    /* Bottom Highlighted Objective Spec & Listening Impression Preview Card */
    int py = list_y + vis * row_h + S(10);
    int ph = my + mh - py - S(38);
    SDL_Color hcol;
    const char *spec_s;
    const char *desc_s;
    if (g_os_picker_kind == 0) {
        OsOutMode m = (OsOutMode)g_os_picker_rows[g_os_picker_sel].value;
        const OsOutMeta *om = os_out_meta(m);
        hcol = out_accent_color(m);
        spec_s = g_ui_lang == LANG_ZH ? om->spec_zh : om->spec_en;
        desc_s = g_ui_lang == LANG_ZH ? om->desc_zh : om->desc_en;
    } else {
        OsFilter f = (OsFilter)g_os_picker_rows[g_os_picker_sel].value;
        const OsFilterMeta *fm = os_filter_meta(f);
        hcol = filter_group_color(fm->group);
        spec_s = g_ui_lang == LANG_ZH ? fm->spec_zh : fm->spec_en;
        desc_s = g_ui_lang == LANG_ZH ? fm->desc_zh : fm->desc_en;
    }

    fill_round(mx + S(24), py, mw - S(48), ph, S(10), cr, cg, cb, 245);
    draw_round_outline(mx + S(24), py, mw - S(48), ph, S(10), 1, hcol.r, hcol.g, hcol.b, 200);
    draw_text(F_S, spec_s, mx + S(40), py + S(14), mw - S(80), 0, hcol);
    draw_text_wrap(F_S, desc_s, mx + S(40), py + S(48), mw - S(80), ph - S(56), WHITE);

    draw_text_vcenter(F_S, TR("上下 选择   L1/R1 切分组   A 确认启用   B 取消",
                              "Up/Down Select   L1/R1 Jump Group   A Apply   B Cancel"),
                      W / 2, my + mh - S(34), S(28), mw - S(48), 1, GRAY);
}

static void draw_os_warn_modal(const SonataStyle *st) {
    fill(0, 0, W, H, st->modal_scrim.r, st->modal_scrim.g, st->modal_scrim.b, 195);
    int mw = S(780), mh = S(424), mx = (W - mw) / 2, my = (H - mh) / 2;
    int cr = st->card.r, cg = st->card.g, cb = st->card.b;
    int ar = st->focus_ring.r, ag = st->focus_ring.g, ab = st->focus_ring.b;

    fill_round(mx, my, mw, mh, S(st->panel_radius), st->modal_bg.r, st->modal_bg.g, st->modal_bg.b, 252);
    draw_round_outline(mx, my, mw, mh, S(st->panel_radius), S(2), st->warn.r, st->warn.g, st->warn.b, 255);

    char cb_warn[48];
    os_combo_badge(g_os_warn_out, g_os_warn_flt, cb_warn, sizeof(cb_warn));
    draw_text_vcenter(F_L, TR("算力档位超出提示", "CPU Tier Warning"), W / 2, my + S(14), S(48), mw - S(48), 1, st->warn);

    char body[380];
    snprintf(body, sizeof(body),
             TR("组合「%s」需要更高 CPU 频率或更多核心（将增加耗电与发热）。\n"
                "当前档位: 亮屏 %s · 息屏 %s\n"
                "推荐档位: 亮屏 %s · 息屏 %s",
                "Combo \"%s\" needs higher CPU clock/cores (higher power & heat).\n"
                "Current: CPU %s · Eco %s\n"
                "Recommended: CPU %s · Eco %s"),
             cb_warn[0] ? cb_warn : "Oversample",
             platform_cpu_mode_label(platform_cpu_get_mode()),
             platform_eco_mode_label(platform_eco_get_mode()),
             platform_cpu_mode_label(g_os_warn_want_cpu),
             platform_eco_mode_label(g_os_warn_want_eco));
    draw_text_wrap(F_S, body, mx + S(36), my + S(70), mw - S(72), S(124), WHITE);

    const char *btns[3] = {
        TR("提升性能档位并启用组合", "Boost CPU/Eco Tier & Enable"),
        TR("不修改频率档位直接开启", "Enable Anyway (Keep Current Tier)"),
        TR("取消 (保持当前设置)", "Cancel (Keep Current)")
    };
    for (int i = 0; i < 3; i++) {
        int iy = my + S(208) + i * S(62);
        int sel = (i == g_os_warn_sel);
        int br = sel ? st->card_sel.r : cr;
        int bg_ = sel ? st->card_sel.g : cg;
        int bb = sel ? st->card_sel.b : cb;
        int bdr = (i == 0) ? ar : (i == 1 ? st->warn.r : st->danger.r);
        int bdg = (i == 0) ? ag : (i == 1 ? st->warn.g : st->danger.g);
        int bdb = (i == 0) ? ab : (i == 1 ? st->warn.b : st->danger.b);
        draw_card_box(mx + S(36), iy, mw - S(72), S(52), S(st->card_radius), sel, br, bg_, bb, bdr, bdg, bdb);
        SDL_Color tc = sel ? WHITE : (i == 0 ? ACCENT : (i == 1 ? st->warn : GRAY));
        draw_text_vcenter(F_M, btns[i], W / 2, iy, S(52), mw - S(108), 1, tc);
    }
}

static void trigger_combo_change(OsOutMode next_out, OsFilter next_flt) {
    next_flt = os_normalize_filter_for_out(next_flt, next_out);
    CpuMode want_cpu;
    EcoMode want_eco;
    int need_cpu = 0, need_eco = 0;
    if (os_check_tier_deficit(next_out, next_flt, &want_cpu, &want_eco, &need_cpu, &need_eco)) {
        g_os_warn_out = next_out;
        g_os_warn_flt = next_flt;
        g_os_warn_want_cpu = want_cpu;
        g_os_warn_want_eco = want_eco;
        g_os_warn_need_cpu = need_cpu;
        g_os_warn_need_eco = need_eco;
        g_os_warn_sel = 0;
        g_os_warn_open = 1;
        return;
    }
    apply_oversample_combo_now(next_out, next_flt);
}

static void apply_os_mult(OsMult next) {
    char msg[120];
    g_os_mult = next;
    settings_save();
    if (g_os_out_mode == OS_OUT_PCM) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("PCM 超采样倍率: %s", "PCM Multiplier: %s"),
             os_mult_label(g_os_mult, g_ui_lang == LANG_ZH));
    const char *notice = os_mult_notice_ex(g_os_out_mode, g_os_mult, g_os_avoid_352k, g_ui_lang == LANG_ZH);
    ui_toast(notice ? notice : msg);
}

static void apply_os_avoid_352k(int on) {
    char msg[160];
    g_os_avoid_352k = on ? 1 : 0;
    settings_save();
    if (g_os_out_mode == OS_OUT_PCM) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("避开 352.8k 破音: %s", "Avoid 352.8k Crackle: %s"),
             os_avoid_352k_label(g_os_avoid_352k, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void apply_os_headroom(OsHeadroomMode next) {
    char msg[120];
    g_os_headroom = (int)next;
    settings_save();
    if (g_os_out_mode == OS_OUT_PCM) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("ISP 防削波: %s", "ISP Headroom: %s"),
             os_headroom_label(next, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void apply_os_dsd_mode(OsDsdMode next) {
    char msg[120];
    g_os_dsd_mode = next;
    settings_save();
    if (os_out_meta(g_os_out_mode)->is_dsd) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("DSD 传输模式: %s", "DSD Mode: %s"),
             os_dsd_mode_label(next, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

void os_ui_open_engine_picker(void) { picker_open_output_engine(); }
void os_ui_open_filter_picker(void) { picker_open_prefilter(); }
int  os_ui_modal_open(void)         { return g_os_picker_open || g_os_warn_open; }
void os_ui_reset(void)              { g_os_picker_open = 0; g_os_warn_open = 0; }
void os_ui_set_mult(OsMult m)               { apply_os_mult(m); }
void os_ui_set_avoid_352k(int on)           { apply_os_avoid_352k(on); }
void os_ui_set_headroom(OsHeadroomMode m)   { apply_os_headroom(m); }
void os_ui_set_dsd_mode(OsDsdMode m)        { apply_os_dsd_mode(m); }
void os_ui_set_engine(OsOutMode mode)       { if (mode != g_os_out_mode) trigger_combo_change(mode, g_os_filter); }
void os_ui_recheck_tier(void)               { trigger_combo_change(g_os_out_mode, g_os_filter); }

void os_ui_step_engine(int dir) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    int cur = (int)g_os_out_mode;
    for (int step = 0; step < OS_OUT_COUNT; step++) {
        cur = (cur + dir + OS_OUT_COUNT) % OS_OUT_COUNT;
        if (os_out_available_for_dac((OsOutMode)cur, ust.dac_fmt_mask, ust.max_native_dsd_osr)) {
            trigger_combo_change((OsOutMode)cur, g_os_filter);
            return;
        }
    }
}

void os_ui_step_filter(int dir) {
    OsOutMode eff_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
    int cur = (int)os_normalize_filter_for_out(g_os_filter, eff_out);
    for (int step = 0; step < OS_FLT_COUNT; step++) {
        cur = (cur + dir + OS_FLT_COUNT) % OS_FLT_COUNT;
        if (os_filter_available_for_out((OsFilter)cur, eff_out)) {
            trigger_combo_change(eff_out, (OsFilter)cur);
            return;
        }
    }
}

void os_ui_modal_draw(const SonataStyle *st) {
    if (g_os_picker_open) draw_os_picker_modal(st);
    if (g_os_warn_open)   draw_os_warn_modal(st);
}

void os_ui_modal_press(int bt) {
    if (g_os_warn_open) {
        switch (bt) {
        case BT_UP: case BT_LEFT:
            g_os_warn_sel = (g_os_warn_sel + 2) % 3;
            break;
        case BT_DOWN: case BT_RIGHT:
            g_os_warn_sel = (g_os_warn_sel + 1) % 3;
            break;
        case BT_B: case BT_MENU:
            g_os_warn_open = 0;
            break;
        case BT_A:
            g_os_warn_open = 0;
            if (g_os_warn_sel == 0) {
                if (g_os_warn_need_cpu) platform_cpu_set_mode(g_os_warn_want_cpu);
                if (g_os_warn_need_eco) platform_eco_set_mode(g_os_warn_want_eco);
                apply_oversample_combo_now(g_os_warn_out, g_os_warn_flt);
                ui_toast(TR("已提升性能档位并启用超采样", "Tier boosted & oversampling enabled"));
            } else if (g_os_warn_sel == 1) {
                apply_oversample_combo_now(g_os_warn_out, g_os_warn_flt);
                ui_toast(TR("保持当前频率档位直接启用超采样", "Oversampling enabled (tier unchanged)"));
            }
            break;
        }
        return;
    }

    /* Third modal: Output Engine / Pre-Filter Categorized Picker */
    if (g_os_picker_open) {
        switch (bt) {
        case BT_UP:
            picker_move(-1);
            break;
        case BT_DOWN:
            picker_move(1);
            break;
        case BT_L1: case BT_LEFT:
            picker_jump_group(-1);
            break;
        case BT_R1: case BT_RIGHT:
            picker_jump_group(1);
            break;
        case BT_B: case BT_MENU:
            g_os_picker_open = 0;
            break;
        case BT_A: {
            int val = g_os_picker_rows[g_os_picker_sel].value;
            int kind = g_os_picker_kind;
            g_os_picker_open = 0;
            if (kind == 0) {
                OsOutMode chosen_out = (OsOutMode)val;
                if (chosen_out != g_os_out_mode) {
                    trigger_combo_change(chosen_out, g_os_filter);
                }
            } else {
                OsFilter chosen_flt = (OsFilter)val;
                OsOutMode target_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
                if (chosen_flt != g_os_filter || target_out != g_os_out_mode) {
                    trigger_combo_change(target_out, chosen_flt);
                }
            }
            break;
        }
        }
        return;
    }
}

void os_ui_describe(char *l1, size_t l1_n, char *l3, size_t l3_n, int *warn) {
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);

    OsFilter eff_flt = os_normalize_filter_for_out(g_os_filter, g_os_out_mode);
    const OsOutMeta *om = os_out_meta(g_os_out_mode);
    int min_mhz = 0, rec_cpu = 0, max_eco = 3;
    os_combo_power_req(g_os_out_mode, eff_flt, &min_mhz, &rec_cpu, &max_eco);
    int deficit = os_check_tier_deficit(g_os_out_mode, eff_flt, NULL, NULL, NULL, NULL);
    l1[0] = l3[0] = '\0';
    *warn = 0;
    if (ainfo.out_route != ENGINE_ROUTE_DMIX && ainfo.playing_valid) {
        char sr_in[24], sr_out[24], cb_live[48];
        fmt_rate_khz(ainfo.src_sample_rate, sr_in, sizeof(sr_in));
        fmt_rate_khz(ainfo.sample_rate, sr_out, sizeof(sr_out));
        os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb_live, sizeof(cb_live));
        const char *dev_tag = (ainfo.out_route == ENGINE_ROUTE_USB) ? "USB"
                            : (ainfo.out_route == ENGINE_ROUTE_BT ? (ainfo.bt_codec[0] ? ainfo.bt_codec : "BT")
                                                                  : TR("内置", "Built-in"));
        if (ainfo.os_is_native_dsd) {
            snprintf(l1, l1_n, TR("实时链路: %s %s  \xE2\x86\x92  Native %s (%s hw 直驱)",
                                        "Live Chain: %s %s  \xE2\x86\x92  Native %s (%s hw)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, cb_live, sr_out);
        } else if (ainfo.os_is_dop) {
            snprintf(l1, l1_n, TR("实时链路: %s %s  \xE2\x86\x92  DoP %s (%s %d-bit%s)",
                                        "Live Chain: %s %s  \xE2\x86\x92  DoP %s (%s %d-bit%s)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, cb_live, sr_out,
                     ainfo.hw_bit_depth, ainfo.direct_hw ? " hw" : "");
        } else if (ainfo.os_out_mode != OS_OUT_OFF && ainfo.os_factor > 1) {
            int cross_rate = (ainfo.swr_rate > 0 && ainfo.src_sample_rate > 0 &&
                              ainfo.swr_rate != ainfo.src_sample_rate && ainfo.sample_rate != ainfo.swr_rate);
            if (cross_rate) {
                char chain_sr[64], swr_s[24];
                os_format_rate_chain(ainfo.src_sample_rate, ainfo.swr_rate, ainfo.sample_rate, chain_sr, sizeof(chain_sr));
                os_format_rate_khz(ainfo.swr_rate, swr_s, sizeof(swr_s));
                snprintf(l1, l1_n, TR("实时链路 (%s): %s %s (%s\xC3\x97%d %s · %d-bit)",
                                            "Live (%s): %s %s (%s\xC3\x97%d %s · %d-bit)"),
                         dev_tag, ainfo.src_codec[0] ? ainfo.src_codec : "PCM", chain_sr,
                         swr_s, ainfo.os_factor, cb_live, ainfo.hw_bit_depth);
            } else {
                snprintf(l1, l1_n, TR("实时链路 (%s): %s %s  \xE2\x86\x92  %s (%dx %s · %d-bit)",
                                            "Live (%s): %s %s  \xE2\x86\x92  %s (%dx %s · %d-bit)"),
                         dev_tag, ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, sr_out,
                         ainfo.os_factor, cb_live, ainfo.hw_bit_depth);
            }
        } else {
            snprintf(l1, l1_n, TR("实时链路 (%s): %s %s  \xE2\x86\x92  %s 原生直通 (%d-bit)",
                                        "Live (%s): %s %s  \xE2\x86\x92  %s Native (%d-bit)"),
                     dev_tag, ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, sr_out,
                     ainfo.hw_bit_depth);
        }
    } else if (!ust.connected && ust.bt_connected) {
        char sr_bt[24];
        fmt_rate_khz(ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000, sr_bt, sizeof(sr_bt));
        snprintf(l1, l1_n, TR("实时链路: 蓝牙 %s 就绪 (%.24s · %d-bit %s · 支持 PCM 超采样)",
                                    "Live Chain: BT %s Ready (%.24s · %d-bit %s · PCM OS)"),
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP",
                 ust.bt_dev_name[0] ? ust.bt_dev_name : "Bluetooth",
                 ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16, sr_bt);
    } else if (!ust.connected) {
        snprintf(l1, l1_n, TR("实时链路: 内置声卡独占就绪 (%s · 24-bit 44.1~192k · 无 DSD)",
                                    "Live Chain: Built-in Direct Ready (%s · 24-bit 44.1-192k · PCM only)"),
                 ust.hp_plugged ? "3.5mm" : TR("扬声器", "Speaker"));
    } else {
        snprintf(l1, l1_n, TR("实时链路: USB DAC 就绪 (card %d · %s)",
                                    "Live Chain: USB DAC Ready (card %d · %s)"),
                 ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio");
    }
    if (om->is_dsd && !ust.connected && ust.bt_connected) {
        snprintf(l3, l3_n, "%s", TR("⚠ 蓝牙无 DSD，已安全回退 PCM 超采样 (DSD 偏好保留供 USB DAC)",
                                          "⚠ BT has no DSD -> PCM oversample (DSD kept for USB DAC)"));
    } else if (!ust.connected && ust.bt_connected && g_os_out_mode == OS_OUT_PCM && !deficit) {
        snprintf(l3, l3_n, TR("提示: 蓝牙 %s 目标 %d Hz/%d-bit，已启用前置滤波超采样输出",
                                    "Note: BT %s target %d Hz/%d-bit; pre-filter oversampling active"),
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP",
                 ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000,
                 ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16);
    } else if (om->is_dsd && !ust.connected) {
        snprintf(l3, l3_n, "%s", TR("⚠ 内置无 DSD，已安全回退 PCM 192k (DSD 偏好保留供 USB DAC)",
                                          "⚠ Built-in has no DSD -> PCM 192k (DSD kept for USB DAC)"));
    } else if (!ust.connected && g_os_out_mode == OS_OUT_PCM && !deficit) {
        snprintf(l3, l3_n, "%s", TR("提示: 内置 44.1k 超采样经高精度 48k 族升频 192k；关闭即 44.1k 0ppm 直通",
                                          "Note: Built-in 44.1k OS resamples via 48k->192k; Off = 44.1k native"));
    } else if (om->is_dsd && ust.sw_vol_fallback && ust.max_native_dsd_osr < om->dsd_osr) {
        snprintf(l3, l3_n, "%s", TR("⚠ 当前 DAC 为软件音量模式，已自动回退 PCM 以保护 DoP 信号",
                                          "⚠ SW volume DAC detected; DoP auto-falls back to PCM"));
    } else if (om->is_dsd && !ainfo.os_is_native_dsd && ainfo.using_usb && ainfo.hw_bit_depth > 0 && ainfo.hw_bit_depth < 24) {
        snprintf(l3, l3_n, "%s", TR("⚠ DAC 实际硬件位深不足 24-bit，已安全拦截 DoP 输出",
                                          "⚠ DAC hardware <24-bit; DoP safely blocked"));
    } else if (deficit) {
        snprintf(l3, l3_n, TR("⚠ 当前组合建议 >= %d MHz / 息屏 <= %s，按下方提升防爆音",
                                    "⚠ Combo recommends >= %d MHz / Eco <= %s to avoid dropouts"),
                 min_mhz, platform_eco_mode_label((EcoMode)max_eco));
    } else if (min_mhz > 0 && platform_cpu_is_adaptive()) {
        snprintf(l3, l3_n, "%s", TR("档位状态: 自适应降频按当前组合自动调节",
                                          "Compute: set automatically by the adaptive clock"));
    } else if (min_mhz > 0) {
        snprintf(l3, l3_n, TR("档位状态: 满足当前组合算力要求 (>= %d MHz · 息屏 <= %s)",
                                    "Compute Margin: OK (>= %d MHz · Eco <= %s)"),
                 min_mhz, platform_eco_mode_label((EcoMode)max_eco));
    } else if (g_os_out_mode != OS_OUT_OFF) {
        snprintf(l3, l3_n, "%s", TR("档位状态: 轻载高精组合，408M·2C 极省全兼容零爆音",
                                          "Compute Margin: Low-load combo — 408M·2C Eco OK"));
    } else {
        snprintf(l3, l3_n, "%s", TR("档位状态: 100% 绕过 DSP 原生直通，零额外算力开销",
                                          "Compute Margin: 100% DSP Bypass — zero CPU overhead"));
    }
    *warn = deficit || (om->is_dsd && (!ust.connected || ust.sw_vol_fallback));
}

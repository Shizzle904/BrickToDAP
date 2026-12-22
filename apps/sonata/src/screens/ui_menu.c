#include "../app_state.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"
#include "../ui/skin.h"
#include "crossfeed.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

extern void cleanup(void);

static void draw_card_box(int x, int y, int w, int h, int rad, int sel,
                          int br, int bg_, int bb, int ar, int ag, int ab) {
    draw_card_frame(x, y, w, h, rad, sel, br, bg_, bb, ar, ag, ab);
}

/* ============================ ScreenOps Dispatch Table ============================ */
static const ScreenOps OPS_GRID   = { draw_browse,         browse_press };
static const ScreenOps OPS_NOW    = { draw_now,            now_press };
static const ScreenOps OPS_SEARCH = { draw_search,         search_press };
static const ScreenOps OPS_EQ     = { draw_eq,             eq_press };
static const ScreenOps OPS_TAGS   = { draw_tags,           tags_press };
static const ScreenOps OPS_PLNAME = { draw_plname,         plname_press };
static const ScreenOps OPS_USB    = { draw_usb_audio,      usb_audio_press };
static const ScreenOps OPS_DAC    = { draw_usb_dac_detail, usb_dac_detail_press };
static const ScreenOps OPS_HW     = { draw_hw_screen,      hw_screen_press };

const ScreenOps *const g_screens[SCR_COUNT] = {
    &OPS_GRID, &OPS_NOW, &OPS_SEARCH, &OPS_EQ,
    &OPS_TAGS, &OPS_PLNAME, &OPS_USB, &OPS_DAC, &OPS_HW
};

/* ============================ Poweroff Modal ============================ */
void draw_poweroff_modal(void) {
    SonataStyle st;
    theme_get_style(&st);
    fill(0, 0, W, H, st.modal_scrim.r, st.modal_scrim.g, st.modal_scrim.b, 190);
    int mw = S(640), mh = S(340), mx = (W - mw) / 2, my = (H - mh) / 2;
    fill_round(mx, my, mw, mh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
    draw_round_outline(mx, my, mw, mh, S(st.panel_radius), S(2), st.danger.r, st.danger.g, st.danger.b, 255);

    draw_text_vcenter(F_L, TR("电源选项", "Power Options"), W / 2, my + S(12), S(54), mw - S(48), 1, WHITE);
    draw_text_wrap(F_S, TR("长按电源键。选择深度休眠（关闭后台与无线并挂起）或安全关机。",
                           "Long-press power button. Choose Deep Sleep or Power Off."),
                   mx + S(36), my + S(74), mw - S(72), S(60), GRAY);

    const char *btns[3] = {
        TR("取消", "Cancel"),
        TR("深度休眠", "Deep Sleep"),
        TR("保存进度并关机", "Save & Power Off")
    };
    for (int i = 0; i < 3; i++) {
        int iy = my + S(146) + i * S(58);
        int sel = (i == g_poweroff_sel);
        int accent_opt = (i == 1);
        int danger = (i == 2);
        SDL_Color bgc = sel
            ? (danger ? (SDL_Color){ (uint8_t)(st.danger.r * 45 / 100), (uint8_t)(st.danger.g * 32 / 100), (uint8_t)(st.danger.b * 36 / 100), 255 }
                      : st.card_sel)
            : st.card;
        SDL_Color bdc = danger ? st.danger : (accent_opt ? ACCENT : st.focus_ring);
        draw_card_box(mx + S(32), iy, mw - S(64), S(48), S(st.card_radius), sel,
                      bgc.r, bgc.g, bgc.b, bdc.r, bdc.g, bdc.b);
        SDL_Color tcol = danger ? (sel ? WHITE : st.danger)
                                : (accent_opt ? (sel ? WHITE : ACCENT) : (sel ? WHITE : GRAY));
        draw_text_vcenter(F_M, btns[i], W / 2, iy, S(48), mw - S(96), 1, tcol);
    }
}

void poweroff_modal_press(int bt) {
    switch (bt) {
    case BT_UP: case BT_LEFT:
        g_poweroff_sel = (g_poweroff_sel + 2) % 3;
        break;
    case BT_DOWN: case BT_RIGHT:
        g_poweroff_sel = (g_poweroff_sel + 1) % 3;
        break;
    case BT_B: case BT_MENU:
        g_poweroff_modal = 0;
        break;
    case BT_A:
        if (g_poweroff_sel == 0) {
            g_poweroff_modal = 0;
        } else if (g_poweroff_sel == 1) {
            g_poweroff_modal = 0;
            resume_save();
            settings_save();
            engine_suspend_audio();
            bi_player_preempt_others(BI_PLAYER_SONATA);
            if (ren) {
                SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
                SDL_RenderClear(ren);
                SDL_RenderPresent(ren);
            }
            (void)bp_system_deep_sleep();
            SDL_PumpEvents();
            SDL_FlushEvents(SDL_KEYDOWN, SDL_KEYUP);
            SDL_FlushEvents(SDL_JOYAXISMOTION, SDL_JOYDEVICEREMOVED);
            input_reset_state();
            (void)bp_led_claim_owner("sonata", 40);
            usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
            apply_usb_audio_route(1);
            ui_toast(TR("已从深度休眠唤醒", "Woke from Deep Sleep"));
        } else {
            g_poweroff_modal = 0;
            resume_save();
            settings_save();
            cleanup();
            platform_poweroff();
            want_quit = 1;
        }
        break;
    }
}

/* ============================ Menu & Submenu Helpers ============================ */
static void sub_build_items(int which) {
    sub_n = 0;
    if (which == 1) {
        /* Global EQ, Audio & Track submenu */
        sub_ids[sub_n++] = M_EQ;
        if (bi_settings_ui_available()) sub_ids[sub_n++] = M_EQ_SETTINGS;
        sub_ids[sub_n++] = M_RG;
        sub_ids[sub_n++] = M_OS_ENGINE;
        sub_ids[sub_n++] = M_XFEED;             /* opens the crossfeed panel */
        sub_ids[sub_n++] = M_TUBE;
        if (engine_get_tube()) {
            sub_ids[sub_n++] = M_TUBE_PRESET;   /* opens the preset & parameter panel */
        }
        sub_ids[sub_n++] = M_LRC_OFFSET;
        if (menu_target_song >= 0 && scr != SCR_NOW) {
            sub_ids[sub_n++] = M_FAV;
            sub_ids[sub_n++] = M_ADDPL;
        }
        if (menu_target_song >= 0) sub_ids[sub_n++] = M_TAGS;
    } else if (which == 2) {
        /* Hardware & Power submenu */
        sub_ids[sub_n++] = M_DIM;
        sub_ids[sub_n++] = M_LED;
        sub_ids[sub_n++] = M_KEEP_AWAKE;
        sub_ids[sub_n++] = M_ECO;
        sub_ids[sub_n++] = M_CPU;
        sub_ids[sub_n++] = M_CPU_UV;
        sub_ids[sub_n++] = M_USB_MTP;
        sub_ids[sub_n++] = M_HW_CENTER;
        if (bi_settings_ui_available()) sub_ids[sub_n++] = M_POWER_SETTINGS;
    } else if (which == 3) {
        /* Bluetooth Quick Submenu */
        sub_ids[sub_n++] = M_BT_CONN;
        sub_ids[sub_n++] = M_BT_DEV;
        sub_ids[sub_n++] = M_BT_CODEC;
        sub_ids[sub_n++] = M_BT_GAIN;
        if (bi_settings_ui_available()) sub_ids[sub_n++] = M_BT_SETTINGS;
    } else if (which == 4) {
        /* DAC / Audio Route Quick Submenu */
        sub_ids[sub_n++] = M_ROUTE_MODE;
        sub_ids[sub_n++] = M_ROUTE_DAC_INFO;
        if (usbaudio_link_app_installed()) sub_ids[sub_n++] = M_USB_AUDIO;
        sub_ids[sub_n++] = M_EQ;
    }
    if (sub_sel >= sub_n) sub_sel = sub_n > 0 ? sub_n - 1 : 0;
    if (sub_sel < 0) sub_sel = 0;
}

static const char *bt_gain_label_menu(int m) {
    switch (m) {
    case 1:  return TR("+3 dB (轻度)", "+3 dB (Mild)");
    case 2:  return TR("+6 dB (推荐)", "+6 dB (Boost)");
    case 3:  return TR("+9 dB (强力)", "+9 dB (Strong)");
    default: return TR("关闭 (1.0x)", "Off (1.0x)");
    }
}

static const char *tube_preset_label(int k) {
    switch (k) {
    case 0:  return TR("初始", "Initial");
    case 1:  return TR("极致透明", "Transparent");
    case 3:  return TR("浓郁胆味", "Rich");
    case ENGINE_TUBE_CUSTOM: return TR("自定义", "Custom");
    default: return TR("温润胆味", "Warm");
    }
}

/* ============================ Tube H2 preset & parameter panel ============================ */
#define TUBE_ROW_PRESET 0
#define TUBE_ROW_MATCH  (1 + ENGINE_TUBE_NPARAM)
#define TUBE_ROWS       (2 + ENGINE_TUBE_NPARAM)
#define TUBE_POP_PRESET 9000
#define TUBE_POP_PARAM  9001          /* + parameter index */

static int tube_dirty = 0;            /* stepped values not yet in settings.cfg */

static const char *tube_param_name(int i) {
    switch (i) {
    case 0:  return TR("人声厚度", "Vocal Body");
    case 1:  return TR("二次谐波", "2nd Harmonic");
    case 2:  return TR("过载起点", "Overload Knee");
    case 3:  return TR("软过载", "Soft Overload");
    default: return TR("输出增益", "Output Gain");
    }
}

static void tube_param_fmt(int i, double v, char *out, size_t n) {
    if (fabs(v) < 1e-9) v = 0.0;
    switch (i) {
    case 0:  snprintf(out, n, "+%.1f dB", v); break;
    case 1:  snprintf(out, n, "%.2f %%", v); break;
    case 2:  snprintf(out, n, "%.1f dB", v); break;
    case 3:  snprintf(out, n, "%.0f %%", v); break;
    default: snprintf(out, n, "%+.1f dB", v); break;
    }
}

/* Step of the value list popup: at most 25 entries (OPT_POPUP_MAX 32). */
static double tube_pop_step(int i) {
    switch (i) {
    case 1:  return 0.1;
    case 4:  return 1.0;
    default: { double s; engine_tube_param_range(i, NULL, NULL, &s); return s; }
    }
}

/* Set one parameter: switches to the custom set, seeded from the values in effect. */
static void tube_param_set(int i, double val) {
    double v[ENGINE_TUBE_NPARAM], lo, hi, step;
    engine_tube_param_range(i, &lo, &hi, &step);
    engine_get_tube_params(v);
    val = round(val / step) * step;   /* stay on the step grid */
    if (val < lo) val = lo;
    if (val > hi) val = hi;
    v[i] = val;
    engine_set_tube_custom(v);
    engine_set_tube_preset(ENGINE_TUBE_CUSTOM);
}

/* ============================ Crossfeed panel ============================ */
enum { XF_ROW_ON, XF_ROW_FCUT, XF_ROW_FEED, XF_ROWS };
static int xf_open = 0, xf_sel = 0, xf_dirty = 0;

/* Closes whichever audio tuning panel is open (tube or crossfeed), saving pending changes. */
void tube_panel_close(void) {
    if (tube_dirty || xf_dirty) {
        tube_dirty = 0;
        xf_dirty = 0;
        settings_save();
    }
    tube_open = 0;
    xf_open = 0;
}

/* dir = -1 / +1; coarse = L2 / R2 (10x step) */
static void xf_panel_step(int dir, int coarse) {
    int fcut, feed;
    engine_get_crossfeed_params(&fcut, &feed);
    if (xf_sel == XF_ROW_ON) engine_set_crossfeed(!engine_get_crossfeed());
    else if (xf_sel == XF_ROW_FCUT) engine_set_crossfeed_params(fcut + dir * (coarse ? 100 : 10), feed);
    else engine_set_crossfeed_params(fcut, feed + dir * (coarse ? 10 : 1));
    xf_dirty = 1;
}

static void xf_panel_press(int bt) {
    switch (bt) {
    case BT_UP:    xf_sel = (xf_sel + XF_ROWS - 1) % XF_ROWS; break;
    case BT_DOWN:  xf_sel = (xf_sel + 1) % XF_ROWS; break;
    case BT_LEFT:  xf_panel_step(-1, 0); break;
    case BT_RIGHT: xf_panel_step(1, 0); break;
    case BT_L2:    xf_panel_step(-1, 1); break;
    case BT_R2:    xf_panel_step(1, 1); break;
    case BT_A:     engine_set_crossfeed(!engine_get_crossfeed()); xf_dirty = 1; break;
    case BT_X:     engine_set_crossfeed_params(XF_FCUT_DEF, XF_FEED_DEF); xf_dirty = 1; break;
    case BT_B:     tube_panel_close(); break;
    case BT_MENU:
        tube_panel_close();
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

static void draw_xf_panel(const SonataStyle *st) {
    int rowp = S(56), card_h = S(48);
    int bw = S(720), bh = S(190) + XF_ROWS * rowp, bx = (W - bw) / 2, by = (H - bh) / 2;
    fill_round(bx, by, bw, bh, S(st->panel_radius), st->modal_bg.r, st->modal_bg.g, st->modal_bg.b, 250);
    draw_round_outline(bx, by, bw, bh, S(st->panel_radius), S(2), st->focus_ring.r, st->focus_ring.g, st->focus_ring.b, 240);
    draw_text_vcenter(F_L, TR("耳机串扰馈送 (Crossfeed)", "Headphone Crossfeed"), bx + S(28), by + S(8), S(54),
                      bw - S(56), 0, WHITE);
    draw_text_vcenter(F_S, TR("仅耳机使用；双耳录音 / ASMR 和外放时请关闭",
                              "Headphones only; turn off for binaural audio and speakers"),
                      bx + S(28), by + S(58), S(30), bw - S(56), 0, DIM);
    int list_y = by + S(96);
    int card_w = bw - S(56), cx = bx + S(28);
    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int on = engine_get_crossfeed(), fcut, feed;
    engine_get_crossfeed_params(&fcut, &feed);
    for (int r = 0; r < XF_ROWS; r++) {
        int iy = list_y + r * rowp;
        int sel = (r == xf_sel);
        const char *name;
        char val[64];
        if (r == XF_ROW_ON) {
            name = TR("开关", "Crossfeed");
            snprintf(val, sizeof val, "%s", on ? TR("开", "On") : TR("关", "Off"));
        } else if (r == XF_ROW_FCUT) {
            name = TR("截止频率", "Cut Frequency");
            snprintf(val, sizeof val, "%d Hz", fcut);
        } else {
            name = TR("声道衰减 (越小越强)", "Feed Level (lower = stronger)");
            snprintf(val, sizeof val, "%d.%d dB", feed / 10, feed % 10);
        }
        SDL_Color bgc = sel ? st->card_sel : st->card;
        draw_card_box(cx, iy, card_w, card_h, S(st->card_radius), sel,
                      bgc.r, bgc.g, bgc.b, st->focus_ring.r, st->focus_ring.g, st->focus_ring.b);
        int ty = iy + (card_h - fh_s) / 2;
        draw_text(F_S, name, cx + S(40), ty, card_w / 2 + S(40), 0, sel ? WHITE : GRAY);
        draw_text(F_S, val, cx + card_w - S(40), ty, card_w / 2 - S(80), 2, sel ? WHITE : ACCENT);
        if (sel) {
            draw_text(F_S, "\xE2\x97\x82", cx + S(18), ty, 0, 0, ACCENT);
            draw_text(F_S, "\xE2\x96\xB8", cx + card_w - S(18), ty, 0, 2, ACCENT);
        }
    }
    draw_text_vcenter(F_S, TR("左右 微调   L2/R2 大步   改动约 1.5 秒后听到",
                              "Left/Right Fine   L2/R2 Coarse   Heard in ~1.5 s"),
                      W / 2, by + bh - S(74), S(34), bw - S(40), 1, DIM);
    draw_text_vcenter(F_S, TR("A 开/关   X 恢复 700 Hz · 4.5 dB   B 返回",
                              "A On/Off   X Reset 700 Hz / 4.5 dB   B Back"),
                      W / 2, by + bh - S(40), S(34), bw - S(40), 1, DIM);
}

static void tube_panel_step(int d) {
    if (tube_sel == TUBE_ROW_PRESET) {
        int n = ENGINE_TUBE_CUSTOM + 1;
        engine_set_tube_preset((engine_get_tube_preset() + (d > 0 ? 1 : n - 1)) % n);
    } else if (tube_sel == TUBE_ROW_MATCH) {
        engine_set_tube_match(!engine_get_tube_match());
    } else {
        int i = tube_sel - 1;
        double v[ENGINE_TUBE_NPARAM], step;
        engine_get_tube_params(v);
        engine_tube_param_range(i, NULL, NULL, &step);
        tube_param_set(i, v[i] + (d > 0 ? step : -step));
    }
    tube_dirty = 1;
}

static void tube_panel_press(int bt) {
    switch (bt) {
    case BT_UP:   tube_sel = tube_sel > 0 ? tube_sel - 1 : TUBE_ROWS - 1; break;
    case BT_DOWN: tube_sel = tube_sel < TUBE_ROWS - 1 ? tube_sel + 1 : 0; break;
    case BT_LEFT: case BT_RIGHT: case BT_L2: case BT_R2:
        tube_panel_step((bt == BT_RIGHT || bt == BT_R2) ? 1 : -1);
        break;
    case BT_A:
        if (tube_sel == TUBE_ROW_PRESET) {
            const char *opts[ENGINE_TUBE_CUSTOM + 1];
            for (int k = 0; k <= ENGINE_TUBE_CUSTOM; k++) opts[k] = tube_preset_label(k);
            opt_popup_open(TUBE_POP_PRESET, TR("胆味预设", "Tube Preset"), opts, ENGINE_TUBE_CUSTOM + 1,
                           engine_get_tube_preset());
        } else if (tube_sel == TUBE_ROW_MATCH) {
            tube_panel_step(1);
        } else {
            int i = tube_sel - 1;
            double lo, hi, v[ENGINE_TUBE_NPARAM];
            engine_tube_param_range(i, &lo, &hi, NULL);
            engine_get_tube_params(v);
            double ps = tube_pop_step(i);
            int cnt = (int)floor((hi - lo) / ps + 0.5) + 1;
            if (cnt > OPT_POPUP_MAX) cnt = OPT_POPUP_MAX;
            static char lb[OPT_POPUP_MAX][32];
            const char *opts[OPT_POPUP_MAX];
            int cur = 0;
            double best = 1e9;
            for (int k = 0; k < cnt; k++) {
                double x = lo + ps * k;
                tube_param_fmt(i, x, lb[k], sizeof lb[k]);
                opts[k] = lb[k];
                if (fabs(x - v[i]) < best) { best = fabs(x - v[i]); cur = k; }
            }
            opt_popup_open(TUBE_POP_PARAM + i, tube_param_name(i), opts, cnt, cur);
        }
        break;
    case BT_B:
        tube_panel_close();
        break;
    case BT_MENU:
        tube_panel_close();
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

static void tube_pop_apply(int tag, int idx) {
    if (tag == TUBE_POP_PRESET) {
        engine_set_tube_preset(idx);
    } else {
        int i = tag - TUBE_POP_PARAM;
        if (i < 0 || i >= ENGINE_TUBE_NPARAM) return;
        double lo;
        engine_tube_param_range(i, &lo, NULL, NULL);
        tube_param_set(i, lo + tube_pop_step(i) * idx);
    }
    tube_dirty = 1;
}

static void draw_tube_panel(const SonataStyle *st) {
    int rowp = S(56), card_h = S(48);
    int bw = S(720), bh = S(160) + TUBE_ROWS * rowp, bx = (W - bw) / 2, by = (H - bh) / 2;
    fill_round(bx, by, bw, bh, S(st->panel_radius), st->modal_bg.r, st->modal_bg.g, st->modal_bg.b, 250);
    draw_round_outline(bx, by, bw, bh, S(st->panel_radius), S(2), st->focus_ring.r, st->focus_ring.g, st->focus_ring.b, 240);
    draw_text_vcenter(F_L, TR("胆味预设与参数 (电子管 H2)", "Tube H2 Preset & Tuning"), bx + S(28), by + S(8), S(54),
                      bw - S(56), 0, WHITE);
    draw_text_vcenter(F_S, TR("调整任一参数即切换为「自定义」，改动实时生效 (约 1 秒后听到)",
                              "Changing a parameter switches to Custom; applies live (~1 s)"),
                      bx + S(28), by + S(58), S(30), bw - S(56), 0, DIM);
    int list_y = by + S(96);
    int card_w = bw - S(56), cx = bx + S(28);
    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    double v[ENGINE_TUBE_NPARAM];
    engine_get_tube_params(v);
    int match = engine_get_tube_match();
    for (int r = 0; r < TUBE_ROWS; r++) {
        int iy = list_y + r * rowp;
        int sel = (r == tube_sel);
        char name[64], val[64];
        int muted = 0;
        if (r == TUBE_ROW_PRESET) {
            snprintf(name, sizeof name, "%s", TR("预设", "Preset"));
            snprintf(val, sizeof val, "%s", tube_preset_label(engine_get_tube_preset()));
        } else if (r == TUBE_ROW_MATCH) {
            snprintf(name, sizeof name, "%s", TR("响度补偿", "Loudness Match"));
            snprintf(val, sizeof val, "%s", match ? TR("自动 (±3 dB)", "Auto (+/-3 dB)") : TR("关 (用输出增益)", "Off (Output Gain)"));
        } else {
            int i = r - 1;
            snprintf(name, sizeof name, "%s", tube_param_name(i));
            tube_param_fmt(i, v[i], val, sizeof val);
            if (i == 4 && match) {
                muted = 1;
                snprintf(name, sizeof name, "%s", TR("输出增益 (补偿开启时不生效)", "Output Gain (unused with Match)"));
            }
        }
        SDL_Color bgc = sel ? st->card_sel : st->card;
        draw_card_box(cx, iy, card_w, card_h, S(st->card_radius), sel,
                      bgc.r, bgc.g, bgc.b, st->focus_ring.r, st->focus_ring.g, st->focus_ring.b);
        SDL_Color tc = sel ? WHITE : (muted ? DIM : GRAY);
        int ty = iy + (card_h - fh_s) / 2;
        draw_text(F_S, name, cx + S(40), ty, card_w / 2 + S(40), 0, tc);
        draw_text(F_S, val, cx + card_w - S(40), ty, card_w / 2 - S(80), 2, sel ? WHITE : (muted ? DIM : ACCENT));
        if (sel) {
            draw_text(F_S, "\xE2\x97\x82", cx + S(18), ty, 0, 0, ACCENT);
            draw_text(F_S, "\xE2\x96\xB8", cx + card_w - S(18), ty, 0, 2, ACCENT);
        }
    }
    draw_text_vcenter(F_S, TR("上下 选择   左右 微调   A 数值列表   B 返回",
                              "Up/Down Select   Left/Right Adjust   A Value List   B Back"),
                      W / 2, by + bh - S(40), S(34), bw - S(40), 1, DIM);
}

static const char *route_short_label(BiAudioRoute r) {
    switch (r) {
    case BI_ROUTE_USB: return "USB DAC";
    case BI_ROUTE_BT:  return TR("蓝牙", "BT");
    default:           return TR("内置", "Built-in");
    }
}

static void fmt_mv_x10(int mv_x10, char *out, size_t n) {
    if ((mv_x10 % 10) == 0) snprintf(out, n, "%d", mv_x10 / 10);
    else                    snprintf(out, n, "%d.%d", mv_x10 / 10, mv_x10 % 10);
}

/* ---------- Sonata theme: follow the desktop, or override layout skin / palette per app ---------- */
#define TP_MAX_PAL 24
static BuPaletteMeta tp_pal[TP_MAX_PAL];
static int  tp_npal = -1, tp_row = 0;
static char tp_orig_skin[48], tp_orig_pal[48];
static Uint32 menu_open_ms;
static const int TP_SKINS[] = { -1, SK_TURNTABLE, SK_CD, SK_CASSETTE, SK_MAGAZINE, SK_PETAL, SK_CLASSIC };
#define TP_NSKIN ((int)(sizeof(TP_SKINS) / sizeof(TP_SKINS[0])))

static void tp_load_pals(void) {
    if (tp_npal >= 0) return;
    tp_npal = bu_palette_list(tp_pal, TP_MAX_PAL);
    if (tp_npal < 0) tp_npal = 0;
}

static const char *tp_pal_name(const char *id) {
    tp_load_pals();
    for (int k = 0; k < tp_npal; k++) if (strcmp(tp_pal[k].id, id) == 0) return bu_palette_display_name(&tp_pal[k]);
    return id;
}

static int tp_skin_idx(void) {
    if (!g_skin_ovr[0]) return 0;
    for (int k = 1; k < TP_NSKIN; k++) if (strcmp(skin_id_of(TP_SKINS[k]), g_skin_ovr) == 0) return k;
    return 0;
}

static int tp_pal_idx(void) {
    tp_load_pals();
    if (!g_pal_ovr[0]) return 0;
    for (int k = 0; k < tp_npal; k++) if (strcmp(tp_pal[k].id, g_pal_ovr) == 0) return k + 1;
    return 0;
}

static void tp_set_skin(int k) {
    if (k <= 0) g_skin_ovr[0] = '\0';
    else snprintf(g_skin_ovr, sizeof(g_skin_ovr), "%s", skin_id_of(TP_SKINS[k]));
    sonata_theme_apply();
}

static void tp_set_pal(int k) {
    if (k <= 0) g_pal_ovr[0] = '\0';
    else snprintf(g_pal_ovr, sizeof(g_pal_ovr), "%s", tp_pal[k - 1].id);
    sonata_theme_apply();
}

/* "跟随桌面 (唱机 · 黑胶)" / "磁带机 · 樱夜" */
static void theme_describe(char *out, size_t n) {
    const BuTheme *g = bu_theme_get_active();
    const char *dsk = skin_name_of(skin_from_id(g->meta.id));
    const char *dpl = tp_pal_name(g->palette_id);
    if (!g_skin_ovr[0] && !g_pal_ovr[0]) {
        snprintf(out, n, TR("跟随桌面 (%s \xC2\xB7 %s)", "Desktop (%s \xC2\xB7 %s)"), dsk, dpl);
        return;
    }
    const char *sk = g_skin_ovr[0] ? skin_name_of(skin_from_id(g_skin_ovr)) : dsk;
    const char *pl = g_pal_ovr[0] ? tp_pal_name(g_pal_ovr) : dpl;
    snprintf(out, n, "%s \xC2\xB7 %s", sk, pl);
}

static void theme_modal_open(void) {
    tp_load_pals();
    snprintf(tp_orig_skin, sizeof(tp_orig_skin), "%s", g_skin_ovr);
    snprintf(tp_orig_pal, sizeof(tp_orig_pal), "%s", g_pal_ovr);
    tp_row = 0;
    theme_open = 1;
}

static void draw_theme_modal(const SonataStyle *st0) {
    SonataStyle st;
    theme_get_style(&st);                 /* live preview: re-read after every step */
    (void)st0;
    tp_load_pals();
    int bw = S(800), bh = S(420), bx = (W - bw) / 2, by = (H - bh) / 2;
    sk_fill_round(bx, by, bw, bh, S(st.panel_radius), sk_a(st.modal_bg, 250));
    sk_outline(bx, by, bw, bh, S(st.panel_radius), S(2), st.focus_ring);
    sk_text_vc(F_L, TR("Sonata 主题", "Sonata Theme"), bx + S(28), by + S(8), S(54), S(360), 0, st.text);
    sk_text_vc(F_S, TR("覆盖只影响 Sonata，不改桌面", "Overrides apply to Sonata only"), bx + bw - S(28), by + S(8), S(54), S(380), 2, st.text_muted);
    {
        const BuTheme *g = bu_theme_get_active();
        char dl[160];
        snprintf(dl, sizeof(dl), TR("桌面当前：%s \xC2\xB7 %s", "Desktop now: %s \xC2\xB7 %s"),
                 skin_name_of(skin_from_id(g->meta.id)), tp_pal_name(g->palette_id));
        sk_text(F_S, dl, bx + S(28), by + S(62), bw - S(56), 0, st.text_sub);
    }
    int si = tp_skin_idx(), pi = tp_pal_idx();
    for (int row = 0; row < 2; row++) {
        int y = by + S(104) + row * S(132), sel = (row == tp_row);
        int cx = bx + S(24), cw = bw - S(48), ch = S(118);
        sk_fill_round(cx, y, cw, ch, S(st.card_radius), sel ? st.card_sel : st.card);
        if (sel) sk_outline(cx, y, cw, ch, S(st.card_radius), S(2), st.focus_ring);
        sk_text_vc(F_M, row ? TR("配色", "Palette") : TR("布局", "Layout"), cx + S(22), y + S(6), S(48), S(120), 0, sel ? st.accent : st.text_sub);
        char val[120];
        if (row == 0) snprintf(val, sizeof(val), "%s", si == 0 ? TR("跟随桌面", "Follow desktop") : skin_name_of(TP_SKINS[si]));
        else snprintf(val, sizeof(val), "%s", pi == 0 ? TR("跟随桌面", "Follow desktop") : bu_palette_display_name(&tp_pal[pi - 1]));
        int vx = cx + cw / 2 + S(40);
        sk_text_vc(F_L, val, vx, y + S(6), S(48), S(380), 1, sel ? st.text : st.text_sub);
        if (sel) {
            sk_text_vc(F_L, "\xE2\x97\x82", vx - S(200), y + S(6), S(48), S(30), 1, st.accent);
            sk_text_vc(F_L, "\xE2\x96\xB8", vx + S(200), y + S(6), S(48), S(30), 1, st.accent);
        }
        int n = row ? tp_npal + 1 : TP_NSKIN, cur = row ? pi : si;
        int gap = S(8), iw = (cw - S(44) - gap * (n - 1)) / (n > 0 ? n : 1);
        if (iw > S(96)) iw = S(96);
        int tot = n * iw + (n - 1) * gap, x0 = cx + (cw - tot) / 2, iy = y + S(64);
        for (int k = 0; k < n; k++) {
            int ix = x0 + k * (iw + gap), on = (k == cur);
            if (row == 0) {
                SDL_Color c = on ? st.accent : st.pill_bg;
                sk_fill_round(ix, iy, iw, S(36), S(8), c);
                const char *nm = k == 0 ? TR("跟随", "Auto") : skin_name_of(TP_SKINS[k]);
                sk_text_vc(F_S, nm, ix + iw / 2, iy, S(36), iw - S(4), 1, on ? st.bg : st.text_sub);
            } else {
                if (k == 0) {
                    sk_fill_round(ix, iy, iw, S(36), S(8), st.pill_bg);
                    sk_text_vc(F_S, TR("跟随", "Auto"), ix + iw / 2, iy, S(36), iw - S(4), 1, on ? st.accent : st.text_sub);
                } else {
                    const BuColor *sw = tp_pal[k - 1].swatch;
                    int sw3 = iw / 3;
                    for (int q = 0; q < 3; q++) {
                        SDL_Color c = { sw[q].r, sw[q].g, sw[q].b, 255 };
                        sk_fill(ix + q * sw3, iy, q == 2 ? iw - 2 * sw3 : sw3, S(36), c);
                    }
                }
                if (on) sk_outline(ix - S(3), iy - S(3), iw + S(6), S(42), S(6), S(2), st.accent);
            }
        }
    }
    sk_text_vc(F_S, TR("上下 选择项   左右 切换并实时预览   A 保存   B 取消",
                       "Up/Down Row   Left/Right Preview   A Save   B Cancel"),
               bx + bw / 2, by + bh - S(46), S(36), bw - S(40), 1, st.text_muted);
}

static void menu_format_item(int id, char *label, size_t n, int *accent_out, int *danger_out, const UsbLinkState *ust) {
    int accent = 0, danger = 0;
    label[0] = '\0';
    switch (id) {
    case M_RESUME:      snprintf(label, n, "%s", TR("继续浏览", "Resume")); break;
    case M_RESUME_LAST: snprintf(label, n, "%s", TR("继续上次播放", "Resume Last Played")); accent = 1; break;
    case M_BG:
        snprintf(label, n, "%s",
                 (sn.valid && !sn.ended) ? TR("后台继续播放", "Play in Background")
                                         : TR("返回桌面", "Return to Desktop"));
        accent = (sn.valid && !sn.ended);
        break;
    case M_QUEUE:       snprintf(label, n, "%s", TR("当前播放队列  \xE2\x80\xBA", "Play Queue  \xE2\x80\xBA")); break;
    case M_SLEEP:
        snprintf(label, n, TR("睡眠定时: %s  \xE2\x80\xBA", "Sleep Timer: %s  \xE2\x80\xBA"), sleep_mode_label(g_sleep_mode));
        accent = (g_sleep_mode != SLEEP_OFF);
        break;
    case M_FAV:
        snprintf(label, n, "%s",
                 (menu_target_song >= 0 && fav_is_song(menu_target_song))
                     ? TR("取消收藏 \xE2\x99\xA5", "Unfavorite \xE2\x99\xA5")
                     : TR("收藏此曲 \xE2\x99\xA5", "Favorite Song \xE2\x99\xA5"));
        accent = (menu_target_song >= 0 && fav_is_song(menu_target_song));
        break;
    case M_LYRICS:
        snprintf(label, n, "%s",
                 g_lrc_view ? TR("歌词显示: 开", "Lyrics View: On") : TR("歌词显示: 关", "Lyrics View: Off"));
        accent = g_lrc_view;
        break;
    case M_LRC_OFFSET:
        snprintf(label, n, TR("歌词时间偏移: %+.1fs", "Lyrics Offset: %+.1fs"), g_lrc_offset);
        accent = (fabsf(g_lrc_offset) >= 0.05f);
        break;
    case M_RG: {
        ReplayGainMode rgm = engine_get_replaygain_mode();
        const char *rgl = (rgm == RG_TRACK) ? TR("单曲", "Track") : (rgm == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
        snprintf(label, n, TR("响度均衡: %s  \xE2\x80\xBA", "ReplayGain: %s  \xE2\x80\xBA"), rgl);
        accent = (rgm != RG_OFF);
        break;
    }
    case M_SORT:
        snprintf(label, n, TR("曲库排序: %s  \xE2\x80\xBA", "Sort By: %s  \xE2\x80\xBA"), browse_sort_label(browse_get_sort()));
        accent = (browse_get_sort() != SORT_NAME);
        break;
    case M_EQ: {
        int eq_on = 0;
        char pnm[64] = "";
        BiEqTarget tgt = bi_common_eq_active_target();
        (void)bi_common_eq_get_summary(tgt, &eq_on, NULL, 0, pnm, sizeof(pnm), g_ui_lang == LANG_ZH);
        if (eq_on) {
            snprintf(label, n, TR("全局均衡器 (EQ): 开 · %.16s  \xE2\x80\xBA",
                                  "Global EQ: ON · %.16s  \xE2\x80\xBA"),
                     pnm[0] ? pnm : "EQ");
        } else {
            snprintf(label, n, "%s", TR("全局均衡器 (EQ): 直通  \xE2\x80\xBA",
                                        "Global EQ: Bypass  \xE2\x80\xBA"));
        }
        accent = eq_on;
        break;
    }
    case M_EQ_SETTINGS:
        snprintf(label, n, "%s", TR("打开完整 10 段均衡器 (SettingsUI)  \xE2\x80\xBA",
                                    "Open Full 10-Band EQ (SettingsUI)  \xE2\x80\xBA"));
        accent = 1;
        break;
    case M_ADDPL:  snprintf(label, n, "%s", TR("添加到歌单  \xE2\x80\xBA", "Add to Playlist  \xE2\x80\xBA")); break;
    case M_TAGS:   snprintf(label, n, "%s", TR("编辑歌曲标签  \xE2\x80\xBA", "Edit Song Tags  \xE2\x80\xBA")); break;
    case M_SEARCH: snprintf(label, n, "%s", TR("搜索本地歌曲  \xE2\x80\xBA", "Search Songs  \xE2\x80\xBA")); break;
    case M_RESCAN: snprintf(label, n, "%s", TR("重新扫描曲库", "Rescan Library")); accent = usb_dirty; break;
    case M_THEME: {
        char tbuf[96];
        theme_describe(tbuf, sizeof(tbuf));
        snprintf(label, n, TR("主题: %s  \xE2\x80\xBA", "Theme: %s  \xE2\x80\xBA"), tbuf);
        accent = (g_skin_ovr[0] || g_pal_ovr[0]);
        break;
    }
    case M_USB_MTP:
        if (g_usb_toggling) {
            snprintf(label, n, "%s", TR("USB 传歌 (MTP): 正在切换...", "USB MTP: Switching..."));
            accent = 1;
        } else if (usb_on) {
            snprintf(label, n, "%s", TR("\xE2\x97\x8F USB 传歌 (MTP): 已开启 · 连接电脑 (A关闭)",
                                        "\xE2\x97\x8F USB MTP: ON · Connect PC (A Stop)"));
            accent = 1;
        } else {
            snprintf(label, n, "%s", TR("USB 传歌模式 (MTP): 关闭 (A开启)", "USB Transfer (MTP): Off (A Start)"));
            accent = 0;
        }
        break;
    case M_LANG:
        snprintf(label, n, TR("界面语言: %s", "Language: %s"),
                 g_ui_lang == LANG_ZH ? "简体中文" : "English");
        break;
    case M_KEEP_AWAKE:
        snprintf(label, n, "%s",
                 g_keep_awake_cfg ? TR("防休眠接管: 开", "Keep-Awake: On")
                                  : TR("防休眠接管: 关", "Keep-Awake: Off"));
        accent = g_keep_awake_cfg;
        break;
    case M_ECO:
        snprintf(label, n, TR("息屏省电: %s  \xE2\x80\xBA", "Screen-Off Eco: %s  \xE2\x80\xBA"),
                 platform_eco_mode_label(platform_eco_get_mode()));
        accent = (platform_eco_get_mode() != ECO_MODE_OFF);
        break;
    case M_CPU:
        snprintf(label, n, TR("亮屏 CPU: %s  \xE2\x80\xBA", "CPU Mode: %s  \xE2\x80\xBA"),
                 platform_cpu_mode_label(platform_cpu_get_mode()));
        accent = (platform_cpu_get_mode() != CPU_MODE_DEFAULT);
        break;
    case M_CPU_UV:
        if (!platform_cpu_uv_available()) {
            snprintf(label, n, "%s", TR("CPU 降压: 不可用", "CPU Undervolt: N/A"));
            accent = 0;
        } else {
            CpuUvMode uvm = platform_cpu_uv_get_mode();
            int uv_mv = platform_cpu_uv_applied_mv_x10();
            int vcpu  = platform_cpu_vcpu_mv_x10();
            if (uvm == CPU_UV_OFF) {
                snprintf(label, n, "%s", TR("CPU 降压: 关闭 (0mV)", "CPU Undervolt: Off (0mV)"));
                accent = 0;
            } else if (uv_mv > 0 && vcpu > 0) {
                char uvs[16], vcs[16];
                fmt_mv_x10(uv_mv, uvs, sizeof(uvs));
                fmt_mv_x10(vcpu, vcs, sizeof(vcs));
                const char *lvl = (uvm == CPU_UV_CONSERVATIVE) ? TR("保守", "Safe")
                                : (uvm == CPU_UV_AGGRESSIVE)   ? TR("激进", "Aggr")
                                                               : TR("推荐", "Rec");
                snprintf(label, n, TR("CPU 降压: %s (-%smV·%smV)", "CPU UV: %s (-%smV·%smV)"),
                         lvl, uvs, vcs);
                accent = 1;
            } else {
                const char *lvl = (uvm == CPU_UV_CONSERVATIVE) ? TR("保守", "Safe")
                                : (uvm == CPU_UV_AGGRESSIVE)   ? TR("激进", "Aggr")
                                                               : TR("推荐", "Rec");
                snprintf(label, n, TR("CPU 降压: %s (锁频/息屏生效)", "CPU UV: %s (Locked/Eco)"), lvl);
                accent = 1;
            }
        }
        break;
    case M_LED:
        snprintf(label, n, TR("氛围灯光: %s  \xE2\x80\xBA", "LED Mode: %s  \xE2\x80\xBA"),
                 platform_led_mode_label(platform_led_get_mode()));
        accent = (platform_led_get_mode() != LED_MODE_OFF);
        break;
    case M_DIM:
        snprintf(label, n, "%s",
                 platform_is_dim_mode() ? TR("暗夜模式: 开", "Dim Mode: On")
                                        : TR("暗夜模式: 关", "Dim Mode: Off"));
        accent = platform_is_dim_mode();
        break;
    case M_USB_AUDIO:
        if (ust && ust->daemon_alive) {
            if (ust->connected && ust->card_name[0]) {
                snprintf(label, n, TR("输出直通: %.18s  \xE2\x80\xBA", "Output: %.18s  \xE2\x80\xBA"), ust->card_name);
            } else {
                snprintf(label, n, "%s", TR("音频输出与直通  \xE2\x80\xBA", "Audio Output & Direct  \xE2\x80\xBA"));
            }
        } else {
            snprintf(label, n, "%s", TR("音频输出: 未启动 (A启动)", "Audio Output: Stopped (A Start)"));
        }
        accent = (ust && ust->daemon_alive && ust->connected && g_usb_cfg.enabled);
        break;
    case M_OS_ENGINE: {
        if (g_os_out_mode != OS_OUT_OFF) {
            char cb[48];
            os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
            snprintf(label, n, TR("SoC 超采样: %s  \xE2\x80\xBA", "SoC Oversample: %s  \xE2\x80\xBA"), cb);
            accent = 1;
        } else {
            snprintf(label, n, "%s", TR("SoC 超采样引擎 (关闭)  \xE2\x80\xBA", "SoC Oversampling (Off)  \xE2\x80\xBA"));
        }
        break;
    }
    case M_XFEED:
        if (engine_get_crossfeed()) {
            int fcut, feed;
            engine_get_crossfeed_params(&fcut, &feed);
            snprintf(label, n, TR("串扰馈送: %d Hz \xC2\xB7 %d.%d dB  \xE2\x80\xBA",
                                  "Crossfeed: %d Hz \xC2\xB7 %d.%d dB  \xE2\x80\xBA"), fcut, feed / 10, feed % 10);
            accent = 1;
        } else {
            snprintf(label, n, "%s", TR("串扰馈送 (Crossfeed): 关  \xE2\x80\xBA", "Crossfeed: Off  \xE2\x80\xBA"));
        }
        break;
    case M_TUBE:
        snprintf(label, n, "%s", engine_get_tube() ? TR("胆味模拟 (电子管 H2): 开", "Tube Glow (H2): On")
                                                   : TR("胆味模拟 (电子管 H2): 关", "Tube Glow (H2): Off"));
        accent = engine_get_tube();
        break;
    case M_TUBE_PRESET:
        snprintf(label, n, TR("胆味预设与参数: %s  \xE2\x80\xBA", "Tube Preset & Tuning: %s  \xE2\x80\xBA"),
                 tube_preset_label(engine_get_tube_preset()));
        accent = 1;
        break;
    case M_TUBE_MATCH:
        snprintf(label, n, "%s", engine_get_tube_match() ? TR("胆味响度补偿: 自动", "Tube Loudness Match: Auto")
                                                         : TR("胆味响度补偿: 关 (预设输出增益)", "Tube Loudness Match: Off (Preset Gain)"));
        accent = engine_get_tube_match();
        break;
    case M_SUB_AUDIO: {
        int eq_on = 0;
        (void)bi_common_eq_get_summary(bi_common_eq_active_target(), &eq_on, NULL, 0, NULL, 0, g_ui_lang == LANG_ZH);
        int a_on = eq_on || (engine_get_replaygain_mode() != RG_OFF) || (g_os_out_mode != OS_OUT_OFF) || engine_get_tube() || engine_get_crossfeed();
        snprintf(label, n, "%s", TR("全局均衡器与音效  \xE2\x80\xBA", "Global EQ & Audio  \xE2\x80\xBA"));
        accent = a_on;
        break;
    }
    case M_SUB_BT: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) == 0 && bt.daemon_running && bt.connected) {
            snprintf(label, n, TR("蓝牙音频 [%.14s]  \xE2\x80\xBA", "Bluetooth [%.14s]  \xE2\x80\xBA"),
                     bt.active_codec[0] ? bt.active_codec : "Connected");
            accent = 1;
        } else if (bi_bt_state_read(&bt, NULL) == 0 && bt.daemon_running) {
            snprintf(label, n, "%s", TR("蓝牙音频 (未连接)  \xE2\x80\xBA", "Bluetooth (Idle)  \xE2\x80\xBA"));
        } else {
            snprintf(label, n, "%s", TR("蓝牙音频 (未运行)  \xE2\x80\xBA", "Bluetooth (Stopped)  \xE2\x80\xBA"));
        }
        break;
    }
    case M_SUB_ROUTE: {
        BiAudioRouteState rst;
        if (bi_audio_route_read(&rst, NULL) == 0) {
            snprintf(label, n, TR("音频路由 [%s]  \xE2\x80\xBA", "Audio Route [%s]  \xE2\x80\xBA"),
                     route_short_label(rst.effective));
            accent = (rst.effective != BI_ROUTE_BUILTIN);
        } else {
            snprintf(label, n, "%s", TR("音频路由与 DAC  \xE2\x80\xBA", "Audio Route & DAC  \xE2\x80\xBA"));
        }
        break;
    }
    case M_SUB_HW: {
        int hw_on = platform_is_dim_mode() || usb_on || g_usb_toggling ||
                    platform_eco_get_mode() != ECO_MODE_OFF || g_os_out_mode != OS_OUT_OFF;
        if (usb_on) {
            snprintf(label, n, "%s", TR("硬件与电源 [\xE2\x97\x8F MTP 已开]  \xE2\x80\xBA", "Hardware [\xE2\x97\x8F MTP ON]  \xE2\x80\xBA"));
        } else if (g_os_out_mode != OS_OUT_OFF) {
            char cb[48];
            os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
            snprintf(label, n, TR("硬件与电源 [%s]  \xE2\x80\xBA", "Hardware [%s]  \xE2\x80\xBA"), cb);
        } else {
            snprintf(label, n, "%s", TR("硬件与电源设置  \xE2\x80\xBA", "Hardware & Power  \xE2\x80\xBA"));
        }
        accent = hw_on;
        break;
    }
    case M_BT_CONN: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) != 0 || !bt.daemon_running) {
            snprintf(label, n, "%s", TR("蓝牙连接: btaudio 未运行", "BT Link: Daemon Stopped"));
        } else if (bt.connected) {
            snprintf(label, n, TR("断开耳机: %.22s", "Disconnect: %.22s"),
                     bt.dev_name[0] ? bt.dev_name : bt.dev_mac);
            accent = 1;
        } else {
            snprintf(label, n, "%s", TR("连接默认蓝牙耳机 (A连接)", "Connect Default BT (Press A)"));
        }
        break;
    }
    case M_BT_DEV: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) == 0 && bt.paired_count > 0) {
            const char *cur_nm = bt.dev_name[0] ? bt.dev_name : bt.paired[0].name;
            snprintf(label, n, TR("切换已配对耳机: %.16s  \xE2\x80\xBA", "Switch Headset: %.16s  \xE2\x80\xBA"),
                     cur_nm[0] ? cur_nm : bt.paired[0].mac);
            accent = bt.connected;
        } else {
            snprintf(label, n, "%s", TR("切换已配对耳机: 暂无设备", "Switch Headset: None"));
        }
        break;
    }
    case M_BT_CODEC: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) == 0 && bt.daemon_running && bt.active_codec[0]) {
            snprintf(label, n, TR("蓝牙编码预设 [%.20s]  \xE2\x80\xBA", "BT Codec [%.20s]  \xE2\x80\xBA"), bt.active_codec);
            accent = bt.connected;
        } else {
            snprintf(label, n, "%s", TR("蓝牙编码预设  \xE2\x80\xBA", "BT Codec Preset  \xE2\x80\xBA"));
        }
        break;
    }
    case M_BT_GAIN:
        snprintf(label, n, TR("蓝牙动态响度: %s  \xE2\x80\xBA", "BT Dyn Loudness: %s  \xE2\x80\xBA"),
                 bt_gain_label_menu(g_bt_gain_mode));
        accent = (g_bt_gain_mode > 0);
        break;
    case M_BT_SETTINGS:
        snprintf(label, n, "%s", TR("打开完整蓝牙设置 (SettingsUI)  \xE2\x80\xBA",
                                    "Open Full BT Settings (SettingsUI)  \xE2\x80\xBA"));
        break;
    case M_ROUTE_MODE: {
        BiAudioRouteState rst;
        if (bi_audio_route_read(&rst, NULL) == 0) {
            if (rst.manual_override) {
                snprintf(label, n, TR("输出路由: 手动 %s  \xE2\x80\xBA", "Route: Manual %s  \xE2\x80\xBA"),
                         route_short_label(rst.manual_route));
                accent = 1;
            } else {
                snprintf(label, n, TR("输出路由: 自动 (%s)  \xE2\x80\xBA", "Route: Auto (%s)  \xE2\x80\xBA"),
                         route_short_label(rst.effective));
            }
        } else {
            snprintf(label, n, "%s", TR("输出路由: 自动  \xE2\x80\xBA", "Route: Auto  \xE2\x80\xBA"));
        }
        break;
    }
    case M_ROUTE_DAC_INFO:
        if (ust && ust->daemon_alive && ust->connected) {
            snprintf(label, n, TR("DAC 详情: %.20s  \xE2\x80\xBA", "DAC Detail: %.20s  \xE2\x80\xBA"),
                     ust->card_name[0] ? ust->card_name : "USB DAC");
            accent = 1;
        } else if (ust && ust->bt_connected) {
            snprintf(label, n, TR("当前链路: 蓝牙 %s (%dHz)", "Active: BT %s (%dHz)"),
                     ust->bt_codec[0] ? ust->bt_codec : "A2DP", ust->bt_sample_rate);
        } else {
            snprintf(label, n, "%s", TR("当前链路: 内置声卡直通", "Active: Built-in Direct"));
        }
        break;
    case M_HW_CENTER:
        snprintf(label, n, "%s", TR("打开硬件与超采样中心  \xE2\x80\xBA", "Open Hardware & OS Center  \xE2\x80\xBA"));
        break;
    case M_POWER_SETTINGS:
        snprintf(label, n, "%s", TR("打开 PowerTuner 设置 (SettingsUI)  \xE2\x80\xBA",
                                    "Open PowerTuner (SettingsUI)  \xE2\x80\xBA"));
        break;
    case M_CONTROLS:
        snprintf(label, n, "%s", TR("按键操作说明  \xE2\x80\xBA", "Controls Guide  \xE2\x80\xBA"));
        break;
    case M_QUIT:
        snprintf(label, n, "%s", TR("退出 Sonata", "Quit Sonata"));
        danger = 1;
        break;
    default: break;
    }
    if (accent_out) *accent_out = accent;
    if (danger_out) *danger_out = danger;
}

typedef struct {
    int is_hdr;
    const char *key_zh;
    const char *key_en;
    const char *desc_zh;
    const char *desc_en;
} CtrlGuideRow;

static const CtrlGuideRow *controls_guide_rows(int *out_n) {
    static CtrlGuideRow rows[20];
    int n = 0;
    rows[n++] = (CtrlGuideRow){ 1, "播放界面操作", "Now Playing Controls", "", "" };
    rows[n++] = (CtrlGuideRow){ 0, "A", "A", "播放 / 暂停", "Play / Pause" };
    rows[n++] = (CtrlGuideRow){ 0, "B", "B", "返回曲库浏览界面", "Back to Library" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x91 (上)", "Up", "切换 歌词视图 / 封面信息视图", "Toggle Lyrics / Cover Info View" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x93 (下)", "Down", "收藏/取消收藏 (非同步歌词时向下翻行)", "Favorite / Scroll Unsynced Lyrics" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x90 / \xE2\x86\x92", "Left / Right", "快退 / 快进 10 秒 (连续按叠加预览)", "Seek -10s / +10s (Accumulative)" };
    rows[n++] = (CtrlGuideRow){ 0, "L1 / R1", "L1 / R1", "上一曲 / 下一曲", "Previous / Next Track" };
    rows[n++] = (CtrlGuideRow){ 0, "L2 / R2", "L2 / R2", "频谱动效切换 (歌词视图中为歌词翻页)", "Visualizer Mode (Lyrics Page in Lyrics View)" };
    rows[n++] = (CtrlGuideRow){ 0, "X / Y", "X / Y", "循环模式 (关/列表/单曲) / 切换随机播放", "Cycle Repeat / Toggle Shuffle" };
    rows[n++] = (CtrlGuideRow){ 0, "START", "START", "从任意界面快速回到播放器界面 / 续播", "Return to Now Playing Screen / Resume" };
    rows[n++] = (CtrlGuideRow){ 0, "SELECT", "SELECT", "进入 / 退出暗屏模式 (双击 A 暂停)", "Toggle Dim Mode (2xA Pause)" };
    rows[n++] = (CtrlGuideRow){ 0, "MENU", "MENU", "打开功能设置与分类子菜单", "Open Settings & Submenus" };
    rows[n++] = (CtrlGuideRow){ 0, "5 秒静默", "5s Idle", "播放中无操作自动精简 UI，按任意键恢复", "Auto-minimal UI while playing; any key restores" };
    rows[n++] = (CtrlGuideRow){ 1, "曲库浏览与全局按键", "Library & Global Controls", "", "" };
    rows[n++] = (CtrlGuideRow){ 0, "B (主界面)", "B (Root)", "自动后台播放并回到 BrickToDAP 桌面", "Background play & return to desktop" };
    rows[n++] = (CtrlGuideRow){ 0, "L1 / R1", "L1 / R1", "顶层切换分类标签 / 列表内整页翻动", "Switch Top Tab / Page Up & Down" };
    rows[n++] = (CtrlGuideRow){ 0, "L2 / R2", "L2 / R2", "按首字母 / 汉字分组快速跳转", "Quick Letter / Bucket Jump" };
    rows[n++] = (CtrlGuideRow){ 0, "X (浏览)", "X (Browse)", "随机播放当前歌单 / 目录 / 曲库", "Shuffle Current Playlist / Folder / Library" };
    rows[n++] = (CtrlGuideRow){ 0, "电源键", "POWER", "短按息屏唤醒 / 长按弹出保存关机菜单", "Short: Screen Off/On / Long: Poweroff Modal" };
    if (out_n) *out_n = n;
    return rows;
}

static int menu_item_is_adjustable(int id) {
    return id == M_THEME || id == M_LANG || id == M_KEEP_AWAKE || id == M_ECO || id == M_CPU || id == M_CPU_UV || id == M_LED || id == M_DIM ||
           id == M_SLEEP || id == M_LYRICS || id == M_LRC_OFFSET || id == M_RG || id == M_SORT ||
           id == M_EQ || id == M_BT_CONN || id == M_BT_DEV || id == M_BT_CODEC || id == M_BT_GAIN || id == M_ROUTE_MODE ||
           id == M_TUBE || id == M_TUBE_PRESET || id == M_TUBE_MATCH ||
           id == M_XFEED;
}

/* ============================ Menu Rendering ============================ */
void draw_menu(void) {
    SonataStyle st;
    theme_get_style(&st);
    int m_sk = sonata_skin();
    /* Sub-panels render statically centred: keep the scrim at full alpha immediately
     * instead of inheriting the main menu's in-progress slide-in fade. */
    int in_subpanel = (theme_open || pick_open || queue_open || controls_open || sub_open || opt_popup_is_open());
    float m_e = 1.0f, m_a = 1.0f;
    if (!in_subpanel) {
        /* Open animation: the main panel enters from the skin's popup placement */
        Uint32 m_el = SDL_GetTicks() - menu_open_ms;
        float m_t = m_el >= 260u ? 1.0f : (float)m_el / 260.0f;
        if (m_t < 1.0f) anim = 1;
        m_e = (m_sk == SK_PETAL) ? sk_ease_back(m_t) : sk_ease_oc(m_t);
        m_a = sk_ease_oc(m_t);
    }
    fill(0, 0, W, H, st.modal_scrim.r, st.modal_scrim.g, st.modal_scrim.b, (int)(st.scrim_alpha * m_a));
    if (theme_open) { draw_theme_modal(&st); return; }
    if (pick_open) {
        int n = npl + 1, rows = n < 8 ? n : 8;
        int bw = S(640), bh = S(116) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        fill_round(bx, by, bw, bh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
        draw_round_outline(bx, by, bw, bh, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 240);
        draw_text_vcenter(F_L, TR("添加到歌单", "Add to playlist"), bx + S(28), by + S(8), S(52), bw - S(56), 0, WHITE);
        for (int k = 0; k < rows; k++) {
            int i = pick_top + k, y = by + S(66) + k * S(52);
            int sel = (i == pick_sel);
            SDL_Color bgc = sel ? st.card_sel : st.card;
            draw_card_box(bx + S(20), y + S(2), bw - S(46), S(46), S(9), sel,
                          bgc.r, bgc.g, bgc.b, st.focus_ring.r, st.focus_ring.g, st.focus_ring.b);
            if (i == 0) {
                draw_text_vcenter(F_M, TR("+  新建歌单", "+  New Playlist"), bx + S(36), y + S(2), S(46), bw - S(74), 0, ACCENT);
            } else {
                char lb[120];
                snprintf(lb, sizeof lb, "%s  (%d)", pls[i - 1].name, pls[i - 1].n);
                draw_text_vcenter(F_M, lb, bx + S(36), y + S(2), S(46), bw - S(74), 0, sel ? WHITE : GRAY);
            }
        }
        draw_scrollbar(bx + bw - S(14), by + S(68), rows * S(52) - S(6), (float)pick_top, rows, n);
        draw_text_vcenter(F_S, TR("A 添加   B 取消", "A Add   B Cancel"), W / 2, by + bh - S(42), S(34), bw - S(40), 1, DIM);
        return;
    }

    if (queue_open) {
        int vis = 9;
        int rows = g_qbuf_n > 0 ? (g_qbuf_n < vis ? g_qbuf_n : vis) : 1;
        int bw = S(780), bh = S(116) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        fill_round(bx, by, bw, bh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
        draw_round_outline(bx, by, bw, bh, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 240);
        char qhdr[96];
        snprintf(qhdr, sizeof(qhdr), TR("当前播放队列 (%d / %d)", "Play Queue (%d / %d)"),
                 g_qbuf_cur >= 0 ? g_qbuf_cur + 1 : 0, g_qbuf_n);
        draw_text_vcenter(F_L, qhdr, bx + S(28), by + S(8), S(52), bw - S(56), 0, WHITE);
        if (g_qbuf_n <= 0) {
            draw_text_vcenter(F_M, TR("当前队列为空", "Queue is empty"), W / 2, by + S(66), S(52), bw - S(40), 1, GRAY);
        } else {
            for (int k = 0; k < rows; k++) {
                int i = queue_top + k;
                if (i >= g_qbuf_n) break;
                int y = by + S(66) + k * S(52);
                int sg_idx = g_qbuf[i];
                int is_cur = (i == g_qbuf_cur);
                int sel = (i == queue_sel);
                SDL_Color bgc = sel ? st.card_sel : st.card;
                draw_card_box(bx + S(20), y + S(2), bw - S(46), S(46), S(9), sel,
                              bgc.r, bgc.g, bgc.b, st.focus_ring.r, st.focus_ring.g, st.focus_ring.b);
                char lb[220];
                if (sg_idx >= 0 && sg_idx < g_nsongs) {
                    snprintf(lb, sizeof(lb), "%s%d. %s%s%s",
                             is_cur ? "\xE2\x96\xB6 " : "", i + 1, g_songs[sg_idx].title,
                             g_songs[sg_idx].artist[0] ? "  \xC2\xB7  " : "", g_songs[sg_idx].artist);
                } else {
                    snprintf(lb, sizeof(lb), "%d. ---", i + 1);
                }
                draw_text_vcenter(F_S, lb, bx + S(36), y + S(2), S(46), bw - S(76), 0, is_cur ? ACCENT : (sel ? WHITE : GRAY));
            }
            draw_scrollbar(bx + bw - S(14), by + S(68), rows * S(52) - S(6), (float)queue_top, vis, g_qbuf_n);
        }
        draw_text_vcenter(F_S, TR("上下/L1R1 浏览   A 立即跳播   B 关闭", "Up/Down/L1R1 Scroll   A Jump   B Close"),
                          W / 2, by + bh - S(42), S(34), bw - S(40), 1, DIM);
        return;
    }

    if (controls_open) {
        int total_rows = 0;
        const CtrlGuideRow *rows = controls_guide_rows(&total_rows);
        int vis = 10;
        int max_sc = total_rows > vis ? total_rows - vis : 0;
        if (controls_scroll > max_sc) controls_scroll = max_sc;
        if (controls_scroll < 0) controls_scroll = 0;
        int rowh = S(46);
        int bw = S(840), bh = S(116) + vis * rowh, bx = (W - bw) / 2, by = (H - bh) / 2;
        fill_round(bx, by, bw, bh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
        draw_round_outline(bx, by, bw, bh, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 240);
        draw_text_vcenter(F_L, TR("按键操作说明", "Controls Guide"), bx + S(28), by + S(8), S(52), bw - S(56), 0, WHITE);
        int list_y = by + S(64);
        int key_w = S(150);
        for (int k = 0; k < vis; k++) {
            int i = controls_scroll + k;
            if (i >= total_rows) break;
            int y = list_y + k * rowh;
            const CtrlGuideRow *r = &rows[i];
            if (r->is_hdr) {
                const char *ht = (g_ui_lang == LANG_ZH) ? r->key_zh : r->key_en;
                draw_text_vcenter(F_S, ht, bx + S(28), y + S(4), rowh - S(8), bw - S(64), 0, ACCENT);
                fill(bx + S(28), y + rowh - S(4), bw - S(64), 1, st.card_border.r, st.card_border.g, st.card_border.b, 200);
            } else {
                const char *kt = (g_ui_lang == LANG_ZH) ? r->key_zh : r->key_en;
                const char *dt = (g_ui_lang == LANG_ZH) ? r->desc_zh : r->desc_en;
                fill_round(bx + S(28), y + S(5), key_w, rowh - S(10), S(8), st.pill_bg.r, st.pill_bg.g, st.pill_bg.b, 245);
                draw_round_outline(bx + S(28), y + S(5), key_w, rowh - S(10), S(8), 1, st.card_border.r, st.card_border.g, st.card_border.b, 220);
                draw_text_vcenter(F_S, kt, bx + S(28) + key_w / 2, y + S(5), rowh - S(10), key_w - S(10), 1, ACCENT);
                draw_text_vcenter(F_S, dt, bx + S(28) + key_w + S(18), y, rowh, bw - key_w - S(84), 0, GRAY);
            }
        }
        draw_scrollbar(bx + bw - S(14), list_y, vis * rowh - S(6), (float)controls_scroll, vis, total_rows);
        draw_text_vcenter(F_S, TR("上下 / L1 R1 滚动   A / B 返回菜单   MENU 关闭",
                                  "Up/Down/L1R1 Scroll   A / B Back   MENU Close"),
                          W / 2, by + bh - S(42), S(34), bw - S(40), 1, DIM);
        return;
    }

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);

    if (sub_open && xf_open) {
        draw_xf_panel(&st);
        return;
    }
    if (sub_open && tube_open) {
        draw_tube_panel(&st);
        if (opt_popup_is_open()) opt_popup_draw();
        return;
    }
    if (sub_open) {
        sub_build_items(sub_open);
        int rows = sub_n > 0 ? sub_n : 1;
        int rowp = (rows > 7) ? S(50) : S(56), card_h = (rows > 7) ? S(44) : S(48);
        int bw = S(680), bh = S(124) + rows * rowp, bx = (W - bw) / 2, by = (H - bh) / 2;
        fill_round(bx, by, bw, bh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
        draw_round_outline(bx, by, bw, bh, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 240);
        const char *stitle = (sub_open == 1) ? TR("全局均衡器与音效", "Global EQ & Audio")
                           : (sub_open == 3) ? TR("蓝牙音频与编码", "Bluetooth Audio")
                           : (sub_open == 4) ? TR("音频路由与 DAC", "Audio Route & DAC")
                                             : TR("硬件与电源设置", "Hardware & Power");
        draw_text_vcenter(F_L, stitle, bx + S(28), by + S(8), S(54), bw - S(56), 0, WHITE);
        int list_y = by + S(70);
        int card_w = bw - S(56), cx = bx + S(28);
        int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
        for (int i = 0; i < sub_n; i++) {
            int iy = list_y + i * rowp;
            int id = sub_ids[i];
            int sel = (i == sub_sel);
            int accent = 0, danger = 0;
            char label[112];
            menu_format_item(id, label, sizeof(label), &accent, &danger, &ust);
            int mtp_active = (id == M_USB_MTP && (usb_on || g_usb_toggling));
            SDL_Color bgc = mtp_active ? (SDL_Color){ (uint8_t)(st.ok.r * 25 / 100), (uint8_t)(st.ok.g * 38 / 100), (uint8_t)(st.ok.b * 32 / 100), 255 }
                                       : (sel ? st.card_sel : st.card);
            SDL_Color bdc = mtp_active ? st.ok : st.focus_ring;
            draw_card_box(cx, iy, card_w, card_h, S(st.card_radius), sel || mtp_active,
                          bgc.r, bgc.g, bgc.b, bdc.r, bdc.g, bdc.b);
            SDL_Color tc = sel ? WHITE : (accent ? ACCENT : GRAY);
            draw_text(F_S, label, cx + card_w / 2, iy + (card_h - fh_s) / 2, card_w - S(56), 1, tc);
            if (sel && menu_item_is_adjustable(id)) {
                draw_text(F_S, "\xE2\x97\x82", cx + S(18), iy + (card_h - fh_s) / 2, 0, 0, ACCENT);
                draw_text(F_S, "\xE2\x96\xB8", cx + card_w - S(18), iy + (card_h - fh_s) / 2, 0, 2, ACCENT);
            }
        }
        draw_text_vcenter(F_S, TR("上下 选择   A 弹出选择/执行   左右 快捷微调   B 返回",
                                  "Up/Down Select   A Open/Apply   Left/Right Step   B Back"),
                          W / 2, by + bh - S(40), S(34), bw - S(40), 1, DIM);
        if (opt_popup_is_open()) opt_popup_draw();
        return;
    }

    /* Streamlined two-column main menu panel (BrickToDAP BuMenu aesthetic) */
    int max_rows = (menu_l_n > menu_r_n) ? menu_l_n : menu_r_n;
    int mw = S(920);
    int rowp = (max_rows > 7) ? S(50) : S(56);
    int card_h = (max_rows > 7) ? S(44) : S(48);
    int extra = (usb_dirty || usb_on) ? S(26) : 0;
    int mh = S(146) + max_rows * rowp + extra;
    int mx = (W - mw) / 2, my = (H - mh) / 2;
    {
        int pl = (m_sk == SK_CLASSIC) ? BU_POPUP_CENTER : st.placement;
        float k = 1.0f - m_e;
        switch (pl) {
        case BU_POPUP_BOTTOM_SHEET: my = H - mh - S(12) + (int)(k * (mh + S(24))); break;
        case BU_POPUP_TOP_DROP:     my = S(12) - (int)(k * (mh + S(24))); break;
        case BU_POPUP_RIGHT_DRAWER: mx = W - mw - S(12) + (int)(k * (mw + S(24))); break;
        case BU_POPUP_LEFT_DRAWER:  mx = S(12) - (int)(k * (mw + S(24))); break;
        default:                    my += (int)(k * S(36)); break;
        }
    }

    fill_round(mx, my, mw, mh, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 250);
    draw_round_outline(mx, my, mw, mh, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 240);
    draw_text_vcenter(F_L, TR("快捷菜单与设置", "Menu & Settings"), mx + mw / 2, my + S(6), S(54), S(420), 1, WHITE);

    int col_w = S(408), lx = mx + S(28), rx = mx + mw - S(28) - col_w;
    int hdr_y = my + S(64), list_y = my + S(100);
    draw_text(F_S, TR("常用功能", "Quick Actions"), lx + col_w / 2, hdr_y, col_w, 1,
              menu_col == 0 ? st.accent : DIM);
    draw_text(F_S, TR("设置与说明", "Settings & Help"), rx + col_w / 2, hdr_y, col_w, 1,
              menu_col == 1 ? st.accent2 : DIM);
    fill(mx + mw / 2, hdr_y + S(2), 1, max_rows * rowp + S(24), st.card_border.r, st.card_border.g, st.card_border.b, 220);

    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    for (int col = 0; col < 2; col++) {
        const int *ids = (col == 0) ? menu_l_ids : menu_r_ids;
        int cnt = (col == 0) ? menu_l_n : menu_r_n;
        int cx = (col == 0) ? lx : rx;
        for (int i = 0; i < cnt; i++) {
            int iy = list_y + i * rowp;
            int id = ids[i];
            int sel = (menu_col == col && i == menu_sel);
            int accent = 0, danger = 0;
            char label[112];
            menu_format_item(id, label, sizeof(label), &accent, &danger, &ust);
            SDL_Color bgc = sel ? (danger ? (SDL_Color){ (uint8_t)(st.danger.r * 45 / 100), (uint8_t)(st.danger.g * 28 / 100), (uint8_t)(st.danger.b * 32 / 100), 255 } : st.card_sel) : st.card;
            SDL_Color bdc = danger ? st.danger : st.focus_ring;
            draw_card_box(cx, iy, col_w, card_h, S(st.card_radius), sel, bgc.r, bgc.g, bgc.b, bdc.r, bdc.g, bdc.b);
            SDL_Color tc = danger ? (sel ? WHITE : st.danger) : (sel ? WHITE : (accent ? ACCENT : GRAY));
            draw_text(F_S, label, cx + col_w / 2, iy + (card_h - fh_s) / 2, col_w - S(48), 1, tc);
            if (sel && menu_item_is_adjustable(id)) {
                draw_text(F_S, "\xE2\x97\x82", cx + S(14), iy + (card_h - fh_s) / 2, 0, 0, ACCENT);
                draw_text(F_S, "\xE2\x96\xB8", cx + col_w - S(14), iy + (card_h - fh_s) / 2, 0, 2, ACCENT);
            }
        }
    }

    if (usb_on) {
        draw_text(F_S, TR("\xE2\x97\x8F USB 传歌模式 (MTP) 已开启：连接电脑即可向 /Music 传歌",
                          "\xE2\x97\x8F USB MTP Active: Connect PC to transfer music to /Music"),
                  mx + mw / 2, my + mh - S(62), mw - S(48), 1, ACCENT);
    } else if (usb_dirty) {
        draw_text(F_S, TR("检测到新音乐文件，请执行「重新扫描曲库」", "New files detected — run Rescan Library"),
                  mx + mw / 2, my + mh - S(62), mw - S(48), 1, ACCENT);
    }
    draw_text(F_S, TR("方向键 导航   A 弹窗/执行   L2/R2 快切选项   B 关闭",
                      "D-Pad Navigate   A Open/Select   L2/R2 Step Option   B Close"),
              mx + mw / 2, my + mh - S(36), mw - S(48), 1, DIM);
    if (opt_popup_is_open()) opt_popup_draw();
}

/* ============================ Open Menu & Modal Input ============================ */
void open_menu(void) {
    /* Determine context song for quick Favorite / Add to Playlist / Edit Tags */
    menu_target_song = -1;
    if (scr == SCR_NOW && sn.valid) {
        menu_target_song = sn.song;
    } else if (scr == SCR_GRID) {
        View *v = &vs[vd];
        int n = view_n(v);
        if (n > 0 && v->sel >= 0 && v->sel < n) {
            if (v->kind == VK_SONGS || v->kind == VK_ALBUM_SONGS || v->kind == VK_PL_SONGS || v->kind == VK_FOLDERS) {
                menu_target_song = song_of(v, v->sel);
            }
        }
    } else if (scr == SCR_SEARCH) {
        menu_target_song = search_selected_song();
    }

    menu_l_n = 0;
    menu_l_ids[menu_l_n++] = M_BG;
    if (scr == SCR_NOW) {
        if (sn.valid) menu_l_ids[menu_l_n++] = M_QUEUE;
        menu_l_ids[menu_l_n++] = M_SLEEP;
        menu_l_ids[menu_l_n++] = M_LYRICS;
        if (sn.valid) {
            menu_l_ids[menu_l_n++] = M_FAV;
            menu_l_ids[menu_l_n++] = M_ADDPL;
        }
    } else {
        if (sn.valid && !sn.ended) {
            menu_l_ids[menu_l_n++] = M_QUEUE;
        } else if (rs_valid && g_nsongs > 0) {
            menu_l_ids[menu_l_n++] = M_RESUME_LAST;
        } else {
            menu_l_ids[menu_l_n++] = M_RESUME;
        }
        menu_l_ids[menu_l_n++] = M_SLEEP;
        menu_l_ids[menu_l_n++] = M_SORT;
        menu_l_ids[menu_l_n++] = M_SEARCH;
        menu_l_ids[menu_l_n++] = M_RESCAN;
    }
    menu_l_ids[menu_l_n++] = M_QUIT;

    menu_r_n = 0;
    menu_r_ids[menu_r_n++] = M_SUB_AUDIO;
    menu_r_ids[menu_r_n++] = M_SUB_BT;
    menu_r_ids[menu_r_n++] = M_SUB_ROUTE;
    menu_r_ids[menu_r_n++] = M_SUB_HW;
    menu_r_ids[menu_r_n++] = M_THEME;
    menu_r_ids[menu_r_n++] = M_LANG;
    menu_r_ids[menu_r_n++] = M_CONTROLS;

    menu_col = 0;
    menu_sel = 0;
    menu_open = 1;
    menu_open_ms = SDL_GetTicks();
    theme_open = 0;
    pick_open = 0;
    queue_open = 0;
    sub_open = 0;
    sub_sel = 0;
    controls_open = 0;
    controls_scroll = 0;
    tube_panel_close();
    opt_popup_close();
}

static void theme_press(int bt) {
    switch (bt) {
    case BT_UP: case BT_DOWN: tp_row ^= 1; break;
    case BT_LEFT: case BT_RIGHT: case BT_L2: case BT_R2: {
        int d = (bt == BT_RIGHT || bt == BT_R2) ? 1 : -1;
        if (tp_row == 0) tp_set_skin((tp_skin_idx() + d + TP_NSKIN) % TP_NSKIN);
        else { int n = tp_npal + 1; tp_set_pal((tp_pal_idx() + d + n) % n); }
        break;
    }
    case BT_A: {
        char tb[96], msg[140];
        settings_save();
        theme_open = 0;
        theme_describe(tb, sizeof(tb));
        snprintf(msg, sizeof(msg), TR("主题: %s", "Theme: %s"), tb);
        ui_toast(msg);
        break;
    }
    case BT_B: case BT_MENU:
        if (strcmp(tp_orig_skin, g_skin_ovr) != 0 || strcmp(tp_orig_pal, g_pal_ovr) != 0) {
            snprintf(g_skin_ovr, sizeof(g_skin_ovr), "%s", tp_orig_skin);
            snprintf(g_pal_ovr, sizeof(g_pal_ovr), "%s", tp_orig_pal);
            sonata_theme_apply();
        }
        theme_open = 0;
        break;
    }
}

static void pick_press(int bt) {
    int n = npl + 1;
    switch (bt) {
    case BT_UP:   pick_sel = pick_sel > 0 ? pick_sel - 1 : n - 1; break;
    case BT_DOWN: pick_sel = pick_sel < n - 1 ? pick_sel + 1 : 0; break;
    case BT_B: case BT_MENU: pick_open = 0; break;
    case BT_A: {
        int tgt = (menu_target_song >= 0 && menu_target_song < g_nsongs) ? menu_target_song : (sn.valid ? sn.song : -1);
        pick_open = 0;
        sub_open = 0;
        menu_open = 0;
        if (tgt < 0) break;
        if (pick_sel == 0) {
            plname_open(tgt, scr);
        } else {
            int r = pl_add_path(pick_sel - 1, g_songs[tgt].path);
            char m[160];
            if (r > 0) {
                pl_save();
                snprintf(m, sizeof m, TR("已添加到「%s」", "Added to \"%s\""), pls[pick_sel - 1].name);
            } else if (r == 0) {
                snprintf(m, sizeof m, TR("已在「%s」中", "Already in \"%s\""), pls[pick_sel - 1].name);
            } else {
                snprintf(m, sizeof m, "%s", TR("添加歌曲失败", "Couldn't add the song"));
            }
            ui_toast(m);
        }
        break;
    }
    }
    if (pick_sel < pick_top) pick_top = pick_sel;
    if (pick_sel >= pick_top + 8) pick_top = pick_sel - 7;
}

static void queue_open_modal(void) {
    int total = engine_get_queue(NULL, 0, &g_qbuf_cur);
    free(g_qbuf);
    g_qbuf = NULL;
    g_qbuf_n = 0;
    if (total > 0) {
        int cap = total > 2000 ? 2000 : total;
        g_qbuf = malloc((size_t)cap * sizeof(int));
        if (g_qbuf) {
            int got = engine_get_queue(g_qbuf, cap, &g_qbuf_cur);
            g_qbuf_n = got < cap ? got : cap;
        }
    }
    queue_sel = (g_qbuf_cur >= 0 && g_qbuf_cur < g_qbuf_n) ? g_qbuf_cur : 0;
    queue_top = queue_sel > 4 ? queue_sel - 4 : 0;
    if (g_qbuf_n > 9 && queue_top > g_qbuf_n - 9) queue_top = g_qbuf_n - 9;
    if (queue_top < 0) queue_top = 0;
    queue_open = 1;
}

static void queue_press(int bt) {
    int vis = 9;
    switch (bt) {
    case BT_UP:   if (g_qbuf_n > 0) queue_sel = queue_sel > 0 ? queue_sel - 1 : g_qbuf_n - 1; break;
    case BT_DOWN: if (g_qbuf_n > 0) queue_sel = queue_sel < g_qbuf_n - 1 ? queue_sel + 1 : 0; break;
    case BT_L1:   queue_sel -= vis; if (queue_sel < 0) queue_sel = 0; break;
    case BT_R1:   queue_sel += vis; if (queue_sel >= g_qbuf_n) queue_sel = g_qbuf_n > 0 ? g_qbuf_n - 1 : 0; break;
    case BT_B: case BT_MENU: queue_open = 0; break;
    case BT_A:
        if (g_qbuf_n > 0 && queue_sel >= 0 && queue_sel < g_qbuf_n) {
            pending_song = g_qbuf[queue_sel];
            sonata_jump_queue(queue_sel);
            queue_open = 0;
            sub_open = 0;
            menu_open = 0;
            scr = SCR_NOW;
        }
        break;
    }
    if (queue_sel < queue_top) queue_top = queue_sel;
    if (queue_sel >= queue_top + vis) queue_top = queue_sel - vis + 1;
}

static void menu_apply_choice(int id, int val) {
    char msg[128];
    switch (id) {
    case M_SLEEP:
        sleep_set_mode(val);
        snprintf(msg, sizeof(msg), TR("睡眠定时: %s", "Sleep Timer: %s"), sleep_mode_label(val));
        ui_toast(msg);
        break;
    case M_RG: {
        engine_set_replaygain_mode((ReplayGainMode)val);
        settings_save();
        const char *rgl = (val == RG_TRACK) ? TR("单曲", "Track") : (val == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
        snprintf(msg, sizeof(msg), TR("响度均衡 (ReplayGain): %s", "ReplayGain: %s"), rgl);
        ui_toast(msg);
        break;
    }
    case M_TUBE_PRESET:
        engine_set_tube_preset(val);
        settings_save();
        snprintf(msg, sizeof(msg), TR("胆味预设: %s", "Tube Preset: %s"), tube_preset_label(engine_get_tube_preset()));
        ui_toast(msg);
        break;
    case M_SORT:
        browse_set_sort((BrowseSortMode)val);
        browse_apply_sort();
        vd = 0;
        reset_roots();
        vs[0] = saved_root[tab];
        settings_save();
        snprintf(msg, sizeof(msg), TR("曲库排序: %s", "Sort By: %s"), browse_sort_label((BrowseSortMode)val));
        ui_toast(msg);
        break;
    case M_ECO: {
        platform_eco_set_mode((EcoMode)val);
        settings_save();
        int eco_khz = (val == ECO_MODE_LIGHT) ? 816000 : ((val == ECO_MODE_BALANCED) ? 600000 : ((val == ECO_MODE_EXTREME) ? 408000 : 0));
        int steps = (platform_cpu_uv_available() && eco_khz > 0)
                    ? platform_cpu_uv_steps_for_khz(eco_khz, platform_cpu_uv_get_mode()) : 0;
        if (steps > 0) {
            char uvs[16];
            fmt_mv_x10(steps * 125, uvs, sizeof(uvs));
            snprintf(msg, sizeof(msg), TR("息屏省电: %s (降压 -%smV)", "Screen-Off Eco: %s (UV -%smV)"),
                     platform_eco_mode_label((EcoMode)val), uvs);
        } else {
            snprintf(msg, sizeof(msg), TR("息屏省电: %s", "Screen-Off Eco: %s"), platform_eco_mode_label((EcoMode)val));
        }
        ui_toast(msg);
        break;
    }
    case M_CPU: {
        platform_cpu_set_mode((CpuMode)val);
        settings_save();
        int mhz = platform_cpu_applied_mhz();
        int uv_mv = platform_cpu_uv_applied_mv_x10();
        int vcpu  = platform_cpu_vcpu_mv_x10();
        if (mhz > 0 && uv_mv > 0 && vcpu > 0) {
            char uvs[16], vcs[16];
            fmt_mv_x10(uv_mv, uvs, sizeof(uvs));
            fmt_mv_x10(vcpu, vcs, sizeof(vcs));
            snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s (%dMHz · -%smV → %smV)", "CPU: %s (%dMHz · -%smV -> %smV)"),
                     platform_cpu_mode_label((CpuMode)val), mhz, uvs, vcs);
        } else if (mhz > 0) {
            snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s (%dMHz)", "CPU Mode: %s (%dMHz)"), platform_cpu_mode_label((CpuMode)val), mhz);
        } else {
            snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s", "CPU Mode: %s"), platform_cpu_mode_label((CpuMode)val));
        }
        ui_toast(msg);
        break;
    }
    case M_CPU_UV: {
        platform_cpu_uv_set_mode((CpuUvMode)val);
        settings_save();
        int uv_mv = platform_cpu_uv_applied_mv_x10();
        int vcpu  = platform_cpu_vcpu_mv_x10();
        if (val == CPU_UV_OFF) {
            snprintf(msg, sizeof(msg), TR("CPU 降压: %s", "CPU UV: %s"), platform_cpu_uv_mode_label((CpuUvMode)val));
        } else if (uv_mv > 0 && vcpu > 0) {
            char uvs[16], vcs[16];
            fmt_mv_x10(uv_mv, uvs, sizeof(uvs));
            fmt_mv_x10(vcpu, vcs, sizeof(vcs));
            snprintf(msg, sizeof(msg), TR("CPU 降压: %s (-%smV → %smV)", "CPU UV: %s (-%smV -> %smV)"),
                     platform_cpu_uv_mode_label((CpuUvMode)val), uvs, vcs);
        } else {
            snprintf(msg, sizeof(msg), TR("CPU 降压: %s (锁频/息屏时生效)", "CPU UV: %s (Active on Locked/Eco)"),
                     platform_cpu_uv_mode_label((CpuUvMode)val));
        }
        ui_toast(msg);
        break;
    }
    case M_LED:
        platform_led_set_mode((LedMode)val);
        settings_save();
        snprintf(msg, sizeof(msg), TR("氛围灯光: %s", "LED Mode: %s"), platform_led_mode_label((LedMode)val));
        ui_toast(msg);
        break;
    case M_BT_DEV: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) == 0 && val >= 0 && val < bt.paired_count) {
            if (bi_common_bt_switch_mac(bt.paired[val].mac) == 0) {
                snprintf(msg, sizeof(msg), TR("正在切换蓝牙设备: %.48s", "Switching BT: %.48s"),
                         bt.paired[val].name[0] ? bt.paired[val].name : bt.paired[val].mac);
                ui_toast(msg);
            } else {
                ui_toast(TR("btaudio_daemon 未运行", "btaudio_daemon not running"));
            }
        }
        break;
    }
    case M_BT_CODEC: {
        BiBtCodecPreset cp[BI_BT_CODEC_PRESET_COUNT];
        int cn = bi_common_bt_codec_presets(cp, BI_BT_CODEC_PRESET_COUNT);
        if (val >= 0 && val < cn) {
            if (bi_common_bt_set_codec(val) == 0) {
                snprintf(msg, sizeof(msg), TR("蓝牙编码: %.48s", "BT Codec: %.48s"),
                         (g_ui_lang == LANG_ZH) ? cp[val].label_zh : cp[val].label_en);
                ui_toast(msg);
            } else {
                ui_toast(TR("btaudio_daemon 未运行", "btaudio_daemon not running"));
            }
        }
        break;
    }
    case M_BT_GAIN:
        if (val < 0) val = 0;
        if (val > 3) val = 3;
        g_bt_gain_mode = val;
        settings_save();
        sync_bt_master_gain();
        snprintf(msg, sizeof(msg), TR("蓝牙动态响度: %s", "BT Dyn Loudness: %s"), bt_gain_label_menu(val));
        ui_toast(msg);
        break;
    case M_ROUTE_MODE: {
        int ok = 0;
        if (val == 0) ok = (bi_common_route_set(0, BI_ROUTE_BUILTIN) == 0);
        else          ok = (bi_common_route_set(1, (BiAudioRoute)(val - 1)) == 0);
        if (ok) {
            usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
            apply_usb_audio_route(0);
            ui_toast(val == 0 ? TR("输出路由: 自动优先", "Route: Auto Priority")
                              : (val == 3 ? TR("输出路由: 手动 USB DAC", "Route: Manual USB")
                                          : (val == 2 ? TR("输出路由: 手动蓝牙", "Route: Manual BT")
                                                      : TR("输出路由: 手动内置", "Route: Manual Built-in"))));
        }
        break;
    }
    }
}

static void menu_step_item(int id, int d, int is_a) {
    char msg[128];
    switch (id) {
    case M_RESUME: if (is_a) menu_open = 0; break;
    case M_RESUME_LAST: if (is_a) { menu_open = 0; resume_playback(); } break;
    case M_BG:     if (is_a) return_to_desktop_or_bg(); break;
    case M_QUEUE:  if (is_a) queue_open_modal(); break;
    case M_SLEEP:
        if (is_a) {
            const char *opts[SLEEP_COUNT];
            for (int i = 0; i < SLEEP_COUNT; i++) opts[i] = sleep_mode_label(i);
            opt_popup_open(M_SLEEP, TR("睡眠定时", "Sleep Timer"), opts, SLEEP_COUNT, g_sleep_mode);
        } else {
            menu_apply_choice(M_SLEEP, (g_sleep_mode + (d >= 0 ? 1 : SLEEP_COUNT - 1)) % SLEEP_COUNT);
        }
        break;
    case M_FAV:
        if (is_a && menu_target_song >= 0) {
            fav_toggle_song(menu_target_song);
        }
        break;
    case M_LYRICS:
        g_lrc_view = !g_lrc_view;
        settings_save();
        ui_toast(g_lrc_view ? TR("已开启歌词显示", "Lyrics View On") : TR("已关闭歌词显示", "Lyrics View Off"));
        break;
    case M_LRC_OFFSET: {
        g_lrc_offset += (d >= 0) ? 0.5f : -0.5f;
        if (g_lrc_offset < -15.0f) g_lrc_offset = -15.0f;
        if (g_lrc_offset > 15.0f) g_lrc_offset = 15.0f;
        snprintf(msg, sizeof(msg), TR("歌词偏移: %+.1f 秒", "Lyrics Offset: %+.1fs"), g_lrc_offset);
        ui_toast(msg);
        break;
    }
    case M_RG:
        if (is_a) {
            const char *opts[RG_COUNT] = { TR("关闭", "Off"), TR("单曲 (Track)", "Track"), TR("专辑 (Album)", "Album") };
            opt_popup_open(M_RG, TR("响度均衡 (ReplayGain)", "ReplayGain"), opts, RG_COUNT, (int)engine_get_replaygain_mode());
        } else {
            menu_apply_choice(M_RG, ((int)engine_get_replaygain_mode() + (d >= 0 ? 1 : RG_COUNT - 1)) % RG_COUNT);
        }
        break;
    case M_SORT:
        if (is_a) {
            const char *opts[SORT_MODE_COUNT];
            for (int i = 0; i < SORT_MODE_COUNT; i++) opts[i] = browse_sort_label((BrowseSortMode)i);
            opt_popup_open(M_SORT, TR("曲库排序方式", "Library Sort By"), opts, SORT_MODE_COUNT, (int)browse_get_sort());
        } else {
            menu_apply_choice(M_SORT, ((int)browse_get_sort() + (d >= 0 ? 1 : SORT_MODE_COUNT - 1)) % SORT_MODE_COUNT);
        }
        break;
    case M_EQ:
        if (is_a) {
            eq_ret_scr = scr;
            menu_open = 0;
            sub_open = 0;
            scr = SCR_EQ;
        } else {
            BiEqTarget tgt = bi_common_eq_active_target();
            int cur_en = 0;
            (void)bi_common_eq_get_summary(tgt, &cur_en, NULL, 0, NULL, 0, g_ui_lang == LANG_ZH);
            if (bi_common_eq_set_enabled(tgt, !cur_en) == 0) {
                sync_builtin_eq_bypass();
                ui_toast(!cur_en ? TR("全局 EQ 已开启", "Global EQ ON") : TR("全局 EQ 已直通", "Global EQ Bypass"));
            }
        }
        break;
    case M_EQ_SETTINGS:
        if (is_a) sonata_launch_settings_ui("equalizer");
        break;
    case M_XFEED:
        if (is_a) {
            xf_open = 1;
            xf_sel = XF_ROW_ON;
        } else {
            engine_set_crossfeed(!engine_get_crossfeed());
            settings_save();
            ui_toast(engine_get_crossfeed() ? TR("串扰馈送已开启", "Crossfeed On")
                                            : TR("串扰馈送已关闭", "Crossfeed Off"));
        }
        break;
    case M_TUBE:
        engine_set_tube(!engine_get_tube());
        settings_save();
        ui_toast(engine_get_tube() ? TR("胆味模拟已开启 (电子管 H2)", "Tube Glow On (H2)")
                                   : TR("胆味模拟已关闭 · 恢复直通", "Tube Glow Off · Bypass"));
        break;
    case M_TUBE_PRESET:
        if (is_a) {
            tube_open = 1;
            tube_sel = TUBE_ROW_PRESET;
        } else {
            menu_apply_choice(M_TUBE_PRESET, (engine_get_tube_preset() + (d >= 0 ? 1 : ENGINE_TUBE_CUSTOM)) %
                                                 (ENGINE_TUBE_CUSTOM + 1));
        }
        break;
    case M_TUBE_MATCH:
        engine_set_tube_match(!engine_get_tube_match());
        settings_save();
        ui_toast(engine_get_tube_match() ? TR("胆味响度补偿: 自动 (±3 dB)", "Tube Loudness Match: Auto (+/-3 dB)")
                                         : TR("胆味响度补偿: 关 · 按预设输出增益", "Tube Loudness Match: Off · Preset Gain"));
        break;
    case M_TAGS:
        if (is_a && menu_target_song >= 0) { menu_open = 0; sub_open = 0; tags_open_song(menu_target_song); }
        break;
    case M_ADDPL:  if (is_a && menu_target_song >= 0) { pick_open = 1; pick_sel = 0; pick_top = 0; } break;
    case M_SEARCH: if (is_a) { menu_open = 0; sub_open = 0; search_open(); } break;
    case M_RESCAN: if (is_a) { menu_open = 0; sub_open = 0; rescan_library(); } break;
    case M_SUB_AUDIO:
        if (is_a) { sub_open = 1; sub_sel = 0; sub_build_items(1); }
        break;
    case M_SUB_HW:
        if (is_a) { sub_open = 2; sub_sel = 0; sub_build_items(2); }
        break;
    case M_SUB_BT:
        if (is_a) { sub_open = 3; sub_sel = 0; sub_build_items(3); }
        break;
    case M_SUB_ROUTE:
        if (is_a) { sub_open = 4; sub_sel = 0; sub_build_items(4); }
        break;
    case M_HW_CENTER:
        if (is_a) { menu_open = 0; sub_open = 0; hw_screen_open(0); }
        break;
    case M_POWER_SETTINGS:
        if (is_a) sonata_launch_settings_ui("power");
        break;
    case M_BT_CONN: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) != 0 || !bt.daemon_running) {
            ui_toast(TR("btaudio_daemon 未运行", "btaudio_daemon not running"));
        } else if (bi_common_bt_toggle_connect() == 0) {
            ui_toast(bt.connected ? TR("正在断开蓝牙耳机...", "Disconnecting BT...")
                                  : TR("正在连接默认蓝牙耳机...", "Connecting BT..."));
        }
        break;
    }
    case M_BT_DEV: {
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) != 0 || bt.paired_count <= 0) {
            ui_toast(TR("暂无已配对蓝牙设备", "No paired BT devices"));
            break;
        }
        int cur = 0;
        for (int i = 0; i < bt.paired_count; i++) {
            if (bt.paired[i].connected ||
                (bt.dev_mac[0] && strcasecmp(bt.paired[i].mac, bt.dev_mac) == 0)) {
                cur = i;
                break;
            }
        }
        if (is_a) {
            const char *opts[BI_BT_MAX_PAIRED];
            for (int i = 0; i < bt.paired_count && i < BI_BT_MAX_PAIRED; i++) {
                opts[i] = bt.paired[i].name[0] ? bt.paired[i].name : bt.paired[i].mac;
            }
            opt_popup_open(M_BT_DEV, TR("切换已配对蓝牙耳机", "Switch Paired BT Headset"),
                           opts, bt.paired_count, cur);
        } else {
            menu_apply_choice(M_BT_DEV, (cur + (d >= 0 ? 1 : bt.paired_count - 1)) % bt.paired_count);
        }
        break;
    }
    case M_BT_CODEC: {
        BiBtCodecPreset cp[BI_BT_CODEC_PRESET_COUNT];
        int cn = bi_common_bt_codec_presets(cp, BI_BT_CODEC_PRESET_COUNT);
        int cur = 0;
        BiBtState bt;
        if (bi_bt_state_read(&bt, NULL) == 0 && bt.active_codec[0]) {
            if (strcasecmp(bt.active_codec, "LDAC") == 0) cur = 1;
            else if (strncasecmp(bt.active_codec, "aptX", 4) == 0) cur = 3;
            else if (strcasecmp(bt.active_codec, "AAC") == 0) cur = 4;
            else if (strncasecmp(bt.active_codec, "SBC", 3) == 0) cur = 5;
        }
        if (is_a) {
            const char *opts[BI_BT_CODEC_PRESET_COUNT];
            for (int i = 0; i < cn; i++) opts[i] = (g_ui_lang == LANG_ZH) ? cp[i].label_zh : cp[i].label_en;
            opt_popup_open(M_BT_CODEC, TR("蓝牙编码预设", "BT Codec Preset"), opts, cn, cur);
        } else if (cn > 0) {
            menu_apply_choice(M_BT_CODEC, (cur + (d >= 0 ? 1 : cn - 1)) % cn);
        }
        break;
    }
    case M_BT_GAIN:
        if (is_a) {
            const char *opts[4];
            for (int i = 0; i < 4; i++) opts[i] = bt_gain_label_menu(i);
            opt_popup_open(M_BT_GAIN, TR("蓝牙动态响度补偿", "BT Dynamic Loudness"), opts, 4, g_bt_gain_mode);
        } else {
            menu_apply_choice(M_BT_GAIN, (g_bt_gain_mode + (d >= 0 ? 1 : 3)) % 4);
        }
        break;
    case M_BT_SETTINGS:
        if (is_a) sonata_launch_settings_ui("bluetooth");
        break;
    case M_ROUTE_MODE: {
        BiAudioRouteState rst;
        memset(&rst, 0, sizeof(rst));
        (void)bi_audio_route_read(&rst, NULL);
        int cur = rst.manual_override ? (1 + (int)rst.manual_route) : 0;
        if (cur < 0 || cur > 3) cur = 0;
        if (is_a) {
            const char *opts[4] = {
                TR("自动优先 (USB > 蓝牙 > 内置)", "Auto (USB > BT > Built-in)"),
                TR("手动: 内置声卡直通", "Manual: Built-in Direct"),
                TR("手动: 蓝牙音频", "Manual: Bluetooth"),
                TR("手动: USB DAC", "Manual: USB DAC")
            };
            opt_popup_open(M_ROUTE_MODE, TR("选择音频输出路由", "Select Audio Output Route"), opts, 4, cur);
        } else {
            menu_apply_choice(M_ROUTE_MODE, (cur + (d >= 0 ? 1 : 3)) % 4);
        }
        break;
    }
    case M_ROUTE_DAC_INFO:
        if (is_a) {
            UsbLinkState ust;
            usbaudio_link_get_state(&ust);
            if (ust.daemon_alive && ust.connected) {
                menu_open = 0;
                sub_open = 0;
                g_usb_prev_scr = scr;
                open_usb_dac_detail();
            } else {
                ui_toast(TR("当前未接入 USB DAC", "No USB DAC connected"));
            }
        }
        break;
    case M_OS_ENGINE:
        if (is_a) { menu_open = 0; sub_open = 0; hw_screen_open(1); }
        break;
    case M_CONTROLS:
        if (is_a) { controls_open = 1; controls_scroll = 0; }
        break;
    case M_USB_MTP: if (is_a) usb_toggle(); break;
    case M_THEME:
        if (is_a) {
            theme_modal_open();
        } else {
            /* Quick step cycles the layout override; the palette lives in the modal */
            tp_set_skin((tp_skin_idx() + d + TP_NSKIN) % TP_NSKIN);
            settings_save();
            {
                char tbuf[96];
                theme_describe(tbuf, sizeof(tbuf));
                snprintf(msg, sizeof(msg), TR("主题: %s", "Theme: %s"), tbuf);
                ui_toast(msg);
            }
        }
        break;
    case M_LANG:
        g_ui_lang = (UiLang)((g_ui_lang + (d >= 0 ? 1 : LANG_COUNT - 1)) % LANG_COUNT);
        (void)bu_lang_set(g_ui_lang == LANG_EN ? BU_LANG_EN : BU_LANG_ZH);
        settings_save();
        ui_toast(g_ui_lang == LANG_ZH ? "已切换为简体中文" : "Switched to English");
        break;
    case M_KEEP_AWAKE:
        g_keep_awake_cfg = !g_keep_awake_cfg;
        platform_keep_awake_set(g_keep_awake_cfg);
        settings_save();
        ui_toast(g_keep_awake_cfg
                 ? TR("防休眠接管已开启 (短按电源黑屏 / 长按关机)", "Keep-Awake On (Power: Short=ScreenOff, Long=PowerOff)")
                 : TR("防休眠接管已关闭 (恢复原厂电源键休眠)", "Keep-Awake Off (Stock sleep restored)"));
        break;
    case M_ECO:
        if (is_a) {
            const char *opts[ECO_MODE_COUNT];
            for (int i = 0; i < ECO_MODE_COUNT; i++) opts[i] = platform_eco_mode_label((EcoMode)i);
            opt_popup_open(M_ECO, TR("息屏省电策略", "Screen-Off Eco Mode"), opts, ECO_MODE_COUNT, (int)platform_eco_get_mode());
        } else {
            menu_apply_choice(M_ECO, ((int)platform_eco_get_mode() + d + ECO_MODE_COUNT) % ECO_MODE_COUNT);
        }
        break;
    case M_CPU:
        if (is_a) {
            const char *opts[CPU_MODE_COUNT];
            for (int i = 0; i < CPU_MODE_COUNT; i++) opts[i] = platform_cpu_mode_label((CpuMode)i);
            opt_popup_open(M_CPU, TR("亮屏 CPU 性能档位", "Bright-Screen CPU Mode"), opts, CPU_MODE_COUNT, (int)platform_cpu_get_mode());
        } else {
            menu_apply_choice(M_CPU, ((int)platform_cpu_get_mode() + d + CPU_MODE_COUNT) % CPU_MODE_COUNT);
        }
        break;
    case M_CPU_UV:
        if (!platform_cpu_uv_available()) {
            ui_toast(TR("未检测到 tcs4838 降压芯片", "tcs4838 regulator not detected"));
            break;
        }
        if (is_a) {
            const char *opts[CPU_UV_COUNT];
            for (int i = 0; i < CPU_UV_COUNT; i++) opts[i] = platform_cpu_uv_mode_label((CpuUvMode)i);
            opt_popup_open(M_CPU_UV, TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"), opts, CPU_UV_COUNT, (int)platform_cpu_uv_get_mode());
        } else {
            menu_apply_choice(M_CPU_UV, ((int)platform_cpu_uv_get_mode() + d + CPU_UV_COUNT) % CPU_UV_COUNT);
        }
        break;
    case M_LED:
        if (is_a) {
            const char *opts[LED_MODE_COUNT];
            for (int i = 0; i < LED_MODE_COUNT; i++) opts[i] = platform_led_mode_label((LedMode)i);
            opt_popup_open(M_LED, TR("氛围灯光效果", "RGB LED Mode"), opts, LED_MODE_COUNT, (int)platform_led_get_mode());
        } else {
            menu_apply_choice(M_LED, ((int)platform_led_get_mode() + d + LED_MODE_COUNT) % LED_MODE_COUNT);
        }
        break;
    case M_DIM: {
        int next = !platform_is_dim_mode();
        set_dim_mode_with_eq(next);
        if (next) { menu_open = 0; sub_open = 0; }
        ui_toast(next ? TR("暗夜模式已开启 (双击 A 暂停 / SELECT 或 B 退出)", "Dim Mode On (2xA Pause / SELECT or B Exit)")
                      : TR("暗夜模式已关闭", "Dim Mode Off"));
        break;
    }
    case M_USB_AUDIO:
        if (is_a) {
            if (!usbaudio_link_daemon_alive()) {
                if (!g_usb_launching) {
                    g_usb_launching = 1;
                    g_usb_launch_enter_scr = 1;
                    g_usb_prev_scr = scr;
                    usbaudio_link_launch_daemon_async();
                    ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
                }
                menu_open = 0;
                sub_open = 0;
                break;
            }
            menu_open = 0;
            sub_open = 0;
            g_usb_prev_scr = scr;
            g_usb_sel = 0;
            scr = SCR_USB_AUDIO;
        }
        break;
    case M_QUIT:
        if (is_a) want_quit = 1;
        break;
    }
}

static void controls_press(int bt) {
    int total_rows = 0;
    controls_guide_rows(&total_rows);
    int vis = 10;
    int max_sc = total_rows > vis ? total_rows - vis : 0;
    switch (bt) {
    case BT_UP:   if (controls_scroll > 0) controls_scroll--; break;
    case BT_DOWN: if (controls_scroll < max_sc) controls_scroll++; break;
    case BT_L1: case BT_LEFT:
        controls_scroll -= 5;
        if (controls_scroll < 0) controls_scroll = 0;
        break;
    case BT_R1: case BT_RIGHT:
        controls_scroll += 5;
        if (controls_scroll > max_sc) controls_scroll = max_sc;
        break;
    case BT_A: case BT_B:
        controls_open = 0;
        break;
    case BT_MENU:
        controls_open = 0;
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

static void sub_press(int bt) {
    sub_build_items(sub_open);
    if (sub_n <= 0) { sub_open = 0; return; }
    if (sub_sel >= sub_n) sub_sel = sub_n - 1;
    int id = sub_ids[sub_sel];
    switch (bt) {
    case BT_UP:   sub_sel = sub_sel > 0 ? sub_sel - 1 : sub_n - 1; break;
    case BT_DOWN: sub_sel = sub_sel < sub_n - 1 ? sub_sel + 1 : 0; break;
    case BT_LEFT: case BT_RIGHT:
    case BT_L2:   case BT_R2:
        if (menu_item_is_adjustable(id)) {
            menu_step_item(id, (bt == BT_RIGHT || bt == BT_R2) ? 1 : -1, 0);
        }
        break;
    case BT_A:
        menu_step_item(id, 1, 1);
        break;
    case BT_B:
        sub_open = 0;
        break;
    case BT_MENU:
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

void menu_press(int bt) {
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) {
            if (tag >= TUBE_POP_PRESET && tag < TUBE_POP_PARAM + ENGINE_TUBE_NPARAM) tube_pop_apply(tag, chosen);
            else menu_apply_choice(tag, chosen);
        }
        return;
    }
    if (sub_open && xf_open) { xf_panel_press(bt); return; }
    if (sub_open && tube_open) { tube_panel_press(bt); return; }
    if (theme_open)    { theme_press(bt);    return; }
    if (pick_open)     { pick_press(bt);     return; }
    if (queue_open)    { queue_press(bt);    return; }
    if (controls_open) { controls_press(bt); return; }
    if (sub_open)      { sub_press(bt);      return; }

    int cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
    const int *ids = (menu_col == 0) ? menu_l_ids : menu_r_ids;
    if (menu_sel >= cnt) menu_sel = cnt - 1;
    switch (bt) {
    case BT_UP:   menu_sel = menu_sel > 0 ? menu_sel - 1 : cnt - 1; break;
    case BT_DOWN: menu_sel = menu_sel < cnt - 1 ? menu_sel + 1 : 0; break;
    case BT_LEFT: case BT_RIGHT:
        /* Pure D-pad navigation: Left/Right switches columns cleanly */
        menu_col = 1 - menu_col;
        cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
        if (menu_sel >= cnt) menu_sel = cnt - 1;
        break;
    case BT_L2: case BT_R2: {
        /* Quick-step focused adjustable option without leaving navigation mode */
        int id = ids[menu_sel];
        if (menu_item_is_adjustable(id)) {
            menu_step_item(id, bt == BT_R2 ? 1 : -1, 0);
        }
        break;
    }
    case BT_B: case BT_MENU: menu_open = 0; sub_open = 0; controls_open = 0; break;
    case BT_A:
        menu_step_item(ids[menu_sel], 1, 1);
        break;
    }
}

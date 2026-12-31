/*
 * Power & performance page (dim night, LED, keep-awake, eco, bright CPU, undervolt), plus the
 * oversampling choices the sound panel opens on top of whatever is on screen:
 *   - output engine picker (Off / PCM / DSD64~256 & Trellis EC)
 *   - categorized pre-filter picker with spec + listening impression
 *   - 3-option confirmation when the CPU / eco tier is too low (Boost / Keep Tier / Cancel)
 */
#include "scr_hw.h"
#include "ui_bridge.h"
#include "ui_opt_popup.h"
#include "engine.h"
#include "sound.h"
#include "brick_ipc.h"

#include <stdio.h>
#include <string.h>

static KikoeruStyle g_hw_st;
#define HW_BAR      (g_hw_st.bar)
#define HW_CARD     (g_hw_st.card)
#define HW_CARD_SEL (g_hw_st.card_sel)
#define HW_WHITE    (g_hw_st.text)
#define HW_GRAY     (g_hw_st.text_dim)
#define HW_DIM      (g_hw_st.text_muted)
#define HW_ACCENT   (g_hw_st.accent)
#define HW_BLUE     (g_hw_st.accent2)
#define HW_WARN     (g_hw_st.warn)
#define HW_PURP     (g_hw_st.accent2)

static HwHostCallbacks g_cb;
#define HW_POWER_ROWS 7
static int g_hw_sel = 0;

/* Unified picker modal: kind 0 = Output Engine, kind 1 = Categorized Pre-Filter */
typedef struct {
    int is_header;
    int group;      /* 0=Off/PCM, 1=DSD (kind==0) or OsFilterGroup (kind==1) */
    int value;      /* OsOutMode (kind==0) or OsFilter (kind==1) */
} PickerRow;

#define PICKER_MAX_ROWS     32
#define PICKER_VISIBLE_ROWS 8

static int       g_picker_open   = 0;
static int       g_picker_kind   = 0; /* 0 = Output Engine, 1 = Pre-Filter */
static PickerRow g_picker_rows[PICKER_MAX_ROWS];
static int       g_picker_nrows  = 0;
static int       g_picker_sel    = 0;
static int       g_picker_scroll = 0;

/* 3-option CPU/Eco tier-exceeded warning modal state */
static int       g_warn_open     = 0;
static int       g_warn_sel      = 0; /* 0 = Boost & Enable, 1 = Keep Tier, 2 = Cancel */
static OsOutMode g_warn_out      = OS_OUT_OFF;
static OsFilter  g_warn_flt      = OS_FLT_SOXR_LIN;
static CpuMode   g_warn_want_cpu = CPU_MODE_DEFAULT;
static EcoMode   g_warn_want_eco = ECO_MODE_BALANCED;
static int       g_warn_need_cpu = 0;
static int       g_warn_need_eco = 0;

/* OptPopup tags owned by SCR_HW */
enum {
    HWPOP_ECO  = 201,
    HWPOP_CPU  = 202,
    HWPOP_UV   = 203
};

static void fmt_mv_x10(int mv_x10, char *out, size_t n) {
    if ((mv_x10 % 10) == 0) snprintf(out, n, "%d", mv_x10 / 10);
    else snprintf(out, n, "%d.%d", mv_x10 / 10, mv_x10 % 10);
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

static int os_check_tier_deficit(OsOutMode out_mode, OsFilter filter,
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
    int adaptive = cur_cpu == CPU_MODE_DEFAULT && bi_powertuner_adaptive_read() == 1;
    if (out_mode != OS_OUT_OFF && min_mhz > 0 && !adaptive) {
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
    if (mode == OS_OUT_OFF) return HW_GRAY;
    return os_out_meta(mode)->is_dsd ? HW_PURP : HW_ACCENT;
}

static SDL_Color filter_group_color(OsFilterGroup grp) {
    switch (grp) {
    case OS_FGRP_CHAR:       return HW_WARN;
    case OS_FGRP_REF:        return HW_BLUE;
    case OS_FGRP_DSD_BYPASS: return HW_PURP;
    default:                 return HW_GRAY;
    }
}

static void draw_card_frame(int x, int y, int w, int h, int r, int sel,
                            SDL_Color bg, SDL_Color border_col) {
    if (sel) {
        SDL_Color glow = { border_col.r, border_col.g, border_col.b, 34 };
        ui_fill_round(x - 2, y - 2, w + 4, h + 4, r + 2, glow);
    }
    ui_fill_round(x, y, w, h, r, bg);
    if (sel) {
        ui_round_outline(x, y, w, h, r, 2, border_col);
        int pill_h = h - 18;
        if (pill_h >= 14) {
            ui_fill_round(x + 3, y + 9, 4, pill_h, 2, border_col);
        }
    }
}

static void apply_oversample_combo_now(OsOutMode out_mode, OsFilter filter) {
    OsOutMode cur_out = OS_OUT_OFF;
    OsFilter cur_flt = OS_FLT_SOXR_LIN;
    OsMult cur_mult = OS_MULT_MAX;
    int cur_hr = OS_HR_TRUE_PEAK;
    if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, &cur_flt, &cur_mult, &cur_hr);
    filter = os_normalize_filter_for_out(filter, out_mode);
    if (g_cb.set_os_cfg) g_cb.set_os_cfg(out_mode, filter, cur_mult, cur_hr);
    if (g_cb.settings_save) g_cb.settings_save();
    if (g_cb.apply_usb_audio_route) g_cb.apply_usb_audio_route(0);

    char msg[120];
    if (out_mode == OS_OUT_OFF) {
        snprintf(msg, sizeof(msg), "超采样: 关闭 (原生直通)");
    } else {
        char cb[48];
        os_combo_badge(out_mode, filter, cb, sizeof(cb));
        snprintf(msg, sizeof(msg), "超采样已切换: %s", cb);
    }
    const char *notice = os_mult_notice_ex(out_mode, cur_mult, sound_effective()->os_avoid_352k, ui_lang_is_zh());
    if (g_cb.show_toast) g_cb.show_toast(notice ? notice : msg);
}

static void try_select_os_combo(OsOutMode next_out, OsFilter next_flt) {
    next_flt = os_normalize_filter_for_out(next_flt, next_out);
    CpuMode want_cpu = CPU_MODE_DEFAULT;
    EcoMode want_eco = ECO_MODE_BALANCED;
    int need_cpu = 0, need_eco = 0;
    if (os_check_tier_deficit(next_out, next_flt, &want_cpu, &want_eco, &need_cpu, &need_eco)) {
        g_warn_out = next_out;
        g_warn_flt = next_flt;
        g_warn_want_cpu = want_cpu;
        g_warn_want_eco = want_eco;
        g_warn_need_cpu = need_cpu;
        g_warn_need_eco = need_eco;
        g_warn_sel = 0;
        g_warn_open = 1;
    } else {
        apply_oversample_combo_now(next_out, next_flt);
    }
}

/* ---- Unified Picker Modal Helpers ---- */

static void picker_ensure_visible(void) {
    if (g_picker_nrows <= PICKER_VISIBLE_ROWS) {
        g_picker_scroll = 0;
        return;
    }
    int want_top = g_picker_sel;
    if (want_top > 0 && g_picker_rows[want_top - 1].is_header) {
        want_top--;
    }
    if (want_top < g_picker_scroll) {
        g_picker_scroll = want_top;
    } else if (g_picker_sel >= g_picker_scroll + PICKER_VISIBLE_ROWS) {
        g_picker_scroll = g_picker_sel - PICKER_VISIBLE_ROWS + 1;
    }
    int max_sc = g_picker_nrows - PICKER_VISIBLE_ROWS;
    if (g_picker_scroll < 0) g_picker_scroll = 0;
    if (g_picker_scroll > max_sc) g_picker_scroll = max_sc;
}

static void picker_open_output_engine(void) {
    OsOutMode cur_out = OS_OUT_OFF;
    if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, NULL, NULL, NULL);
    AudioLinkState ust;
    audio_ipc_get_state(&ust);

    g_picker_kind = 0;
    g_picker_nrows = 0;
    int cur_row = -1;

    g_picker_rows[g_picker_nrows++] = (PickerRow){ 1, 0, 0 };
    for (int m = 0; m < OS_OUT_COUNT; m++) {
        if (os_out_meta((OsOutMode)m)->is_dsd) continue;
        if (g_picker_nrows < PICKER_MAX_ROWS) {
            if ((OsOutMode)m == cur_out) cur_row = g_picker_nrows;
            g_picker_rows[g_picker_nrows++] = (PickerRow){ 0, 0, m };
        }
    }
    g_picker_rows[g_picker_nrows++] = (PickerRow){ 1, 1, 0 };
    for (int m = 0; m < OS_OUT_COUNT; m++) {
        if (!os_out_meta((OsOutMode)m)->is_dsd) continue;
        if (!os_out_available_for_dac((OsOutMode)m, ust.usb_dac_fmt_mask, ust.usb_max_native_dsd_osr)) continue;
        if (g_picker_nrows < PICKER_MAX_ROWS) {
            if ((OsOutMode)m == cur_out) cur_row = g_picker_nrows;
            g_picker_rows[g_picker_nrows++] = (PickerRow){ 0, 1, m };
        }
    }
    if (cur_row < 0) {
        for (int i = 0; i < g_picker_nrows; i++) {
            if (!g_picker_rows[i].is_header) { cur_row = i; break; }
        }
    }
    g_picker_sel = cur_row;
    g_picker_scroll = 0;
    picker_ensure_visible();
    g_picker_open = 1;
}

static void picker_open_prefilter(void) {
    OsOutMode cur_out = OS_OUT_OFF;
    OsFilter cur_flt = OS_FLT_SOXR_LIN;
    if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, &cur_flt, NULL, NULL);
    OsOutMode eff_out = (cur_out == OS_OUT_OFF) ? OS_OUT_PCM : cur_out;
    cur_flt = os_normalize_filter_for_out(cur_flt, eff_out);

    g_picker_kind = 1;
    g_picker_nrows = 0;
    int cur_row = -1;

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
        if (g_picker_nrows < PICKER_MAX_ROWS) {
            g_picker_rows[g_picker_nrows++] = (PickerRow){ 1, g, 0 };
        }
        for (int f = 0; f < OS_FLT_COUNT; f++) {
            if (os_filter_meta((OsFilter)f)->group != (OsFilterGroup)g) continue;
            if (!os_filter_available_for_out((OsFilter)f, eff_out)) continue;
            if (g_picker_nrows < PICKER_MAX_ROWS) {
                if ((OsFilter)f == cur_flt) cur_row = g_picker_nrows;
                g_picker_rows[g_picker_nrows++] = (PickerRow){ 0, g, f };
            }
        }
    }
    if (cur_row < 0) {
        for (int i = 0; i < g_picker_nrows; i++) {
            if (!g_picker_rows[i].is_header) { cur_row = i; break; }
        }
    }
    g_picker_sel = cur_row;
    g_picker_scroll = 0;
    picker_ensure_visible();
    g_picker_open = 1;
}

static void picker_move(int dir) {
    if (g_picker_nrows <= 0) return;
    int idx = g_picker_sel;
    for (int step = 0; step < g_picker_nrows; step++) {
        idx = (idx + dir + g_picker_nrows) % g_picker_nrows;
        if (!g_picker_rows[idx].is_header) {
            g_picker_sel = idx;
            picker_ensure_visible();
            return;
        }
    }
}

static void picker_jump_group(int dir) {
    if (g_picker_nrows <= 0) return;
    int max_g = (g_picker_kind == 0) ? 2 : OS_FGRP_COUNT;
    int cur_g = g_picker_rows[g_picker_sel].group;
    for (int step = 1; step <= max_g; step++) {
        int want_g = (cur_g + dir * step + max_g * 2) % max_g;
        for (int i = 0; i < g_picker_nrows; i++) {
            if (!g_picker_rows[i].is_header && g_picker_rows[i].group == want_g) {
                g_picker_sel = i;
                picker_ensure_visible();
                return;
            }
        }
    }
}

/* ---- Public Lifecycle ---- */

void scr_hw_init(const HwHostCallbacks *cb) {
    if (cb) g_cb = *cb;
}

void scr_hw_open(void) {
    g_picker_open = 0;
    g_warn_open = 0;
    opt_popup_close();
}

int scr_hw_has_modal(void) {
    return (g_picker_open || g_warn_open) ? 1 : 0;
}

/* ---- Rendering ---- */

static void draw_power(void) {
    OsOutMode cur_out = OS_OUT_OFF;
    OsFilter cur_flt = OS_FLT_SOXR_LIN;
    if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, &cur_flt, NULL, NULL);

    ui_fill_round(28, 80, WIN_W - 56, 76, 12, HW_CARD);
    int mhz = platform_cpu_applied_mhz();
    int vcpu = platform_cpu_vcpu_mv_x10();
    int uvmv = platform_cpu_uv_applied_mv_x10();
    char st1[180], st2[180];
    if (vcpu > 0) {
        char vs[16], us[16];
        fmt_mv_x10(vcpu, vs, sizeof(vs));
        fmt_mv_x10(uvmv, us, sizeof(us));
        if (mhz > 0) {
            snprintf(st1, sizeof(st1), "SoC 状态: %s (%d MHz) · 核压 %smV (-%smV)",
                     platform_cpu_mode_label(platform_cpu_get_mode()), mhz, vs, us);
        } else {
            snprintf(st1, sizeof(st1), "SoC 状态: %s · 核压 %smV (-%smV)",
                     platform_cpu_mode_label(platform_cpu_get_mode()), vs, us);
        }
    } else if (mhz > 0) {
        snprintf(st1, sizeof(st1), "SoC 状态: %s (%d MHz)",
                 platform_cpu_mode_label(platform_cpu_get_mode()), mhz);
    } else {
        snprintf(st1, sizeof(st1), "SoC 状态: %s (动态调频)",
                 platform_cpu_mode_label(platform_cpu_get_mode()));
    }

    char cb[48];
    os_combo_badge(cur_out, cur_flt, cb, sizeof(cb));
    int def = os_check_tier_deficit(cur_out, cur_flt, NULL, NULL, NULL, NULL);
    snprintf(st2, sizeof(st2), "当前超采样: %s · 息屏: %s%s",
             cb[0] ? cb : "关闭 (原生直通)",
             platform_eco_mode_label(platform_eco_get_mode()),
             def ? "  [⚠ 低于推荐档位]" : "");
    ui_draw_text(F_XS, st1, 48, 90, WIN_W - 96, ALIGN_LEFT, HW_WHITE);
    ui_draw_text(F_XS, st2, 48, 120, WIN_W - 96, ALIGN_LEFT,
                 def ? HW_WARN : (cur_out != OS_OUT_OFF ? HW_ACCENT : HW_GRAY));

    const char *names[7] = {
        TR("暗夜护眼模式", "Night Dim Mode"),
        TR("氛围灯光", "Ambient RGB LED"),
        TR("防休眠电源键接管", "Keep-Awake Power Key"),
        TR("息屏省电策略", "Screen-Off Eco Mode"),
        TR("亮屏 CPU 性能档位", "Active CPU Tier"),
        TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"),
        TR("系统电源管理 (SettingsUI)", "Full Power Manager (SettingsUI)")
    };
    char vals[7][96];
    int ka = g_cb.get_keep_awake ? g_cb.get_keep_awake() : 1;
    snprintf(vals[0], sizeof(vals[0]), "%s", platform_is_dim_mode() ? TR("开启", "ON") : TR("关闭", "OFF"));
    if (platform_led_get_override() == 2) {
        snprintf(vals[1], sizeof(vals[1]), "%s", TR("律动·全部灯区（忽略分区）", "VU, all (ignore zones)"));
    } else if (platform_led_get_override()) {
        snprintf(vals[1], sizeof(vals[1]), "%s", TR("律动·保留分区（随音量）", "VU, keep zones (by level)"));
    } else {
        snprintf(vals[1], sizeof(vals[1]), TR("跟随桌面（%s）", "Desktop (%s)"),
                 bp_led_mode_short(bp_led_desktop_mode(), bu_lang_get() == BU_LANG_ZH));
    }
    snprintf(vals[2], sizeof(vals[2]), "%s", ka ? TR("开启", "ON") : TR("关闭", "OFF"));
    snprintf(vals[3], sizeof(vals[3]), "%s  \xE2\x80\xBA", platform_eco_mode_label(platform_eco_get_mode()));
    snprintf(vals[4], sizeof(vals[4]), "%s  \xE2\x80\xBA", platform_cpu_mode_label(platform_cpu_get_mode()));
    if (!platform_cpu_uv_available()) {
        snprintf(vals[5], sizeof(vals[5]), "%s", TR("硬件不支持", "Unsupported"));
    } else {
        snprintf(vals[5], sizeof(vals[5]), "%s  \xE2\x80\xBA", platform_cpu_uv_mode_label(platform_cpu_uv_get_mode()));
    }
    snprintf(vals[6], sizeof(vals[6]), "%s", TR("按 A 跳转设置  \xE2\x80\xBA", "Press A to Open  \xE2\x80\xBA"));

    int accent[7] = {
        platform_is_dim_mode(),
        platform_led_get_override(),
        ka,
        platform_eco_get_mode() != ECO_MODE_OFF,
        platform_cpu_get_mode() != CPU_MODE_DEFAULT,
        platform_cpu_uv_available() && platform_cpu_uv_get_mode() != CPU_UV_OFF,
        0
    };
    int fh = ui_font_height(F_S);
    for (int i = 0; i < HW_POWER_ROWS; i++) {
        int ry = 172 + i * 68;
        int sel = (i == g_hw_sel);
        draw_card_frame(28, ry, WIN_W - 56, 56, 11, sel, sel ? HW_CARD_SEL : HW_CARD, HW_ACCENT);
        ui_draw_text(F_S, names[i], 52, ry + (56 - fh) / 2, 420, ALIGN_LEFT, sel ? HW_WHITE : HW_GRAY);
        ui_draw_text(F_S, vals[i], WIN_W - 52, ry + (56 - fh) / 2, 460, ALIGN_RIGHT,
                     sel ? HW_WHITE : (accent[i] ? HW_ACCENT : HW_DIM));
    }
}

static void draw_picker_modal(void) {
    ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ 0, 0, 0, 185 });

    OsOutMode cur_out = OS_OUT_OFF;
    OsFilter cur_flt = OS_FLT_SOXR_LIN;
    if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, &cur_flt, NULL, NULL);
    OsOutMode eff_out = (cur_out == OS_OUT_OFF) ? OS_OUT_PCM : cur_out;

    int mw = 920, mh = 676;
    int mx = (WIN_W - mw) / 2, my = (WIN_H - mh) / 2;
    ui_fill_round(mx, my, mw, mh, 16, HW_BAR);
    ui_round_outline(mx, my, mw, mh, 16, 2, HW_ACCENT);

    ui_draw_text(F_M, g_picker_kind == 0 ? "选择输出引擎 (Stage 2 · PCM / DSD)"
                                         : "选择前置滤波器 (Stage 1 · 风格 / 透明)",
                 mx + 26, my + 16, 640, ALIGN_LEFT, HW_WHITE);
    int n_avail = 0;
    for (int i = 0; i < g_picker_nrows; i++) if (!g_picker_rows[i].is_header) n_avail++;
    char cnt_s[48];
    snprintf(cnt_s, sizeof(cnt_s), "共 %d 项 · L1/R1 切组", n_avail);
    ui_draw_text(F_XS, cnt_s, mx + mw - 26, my + 22, 240, ALIGN_RIGHT, HW_GRAY);
    ui_fill(mx + 22, my + 58, mw - 44, 1, (SDL_Color){ 48, 56, 78, 255 });

    int list_x = mx + 24;
    int list_y = my + 66;
    int list_w = mw - 64;
    int row_step = 46;
    int fh_s = ui_font_height(F_S);
    int fh_xs = ui_font_height(F_XS);
    AudioLinkState p_ust;
    audio_ipc_get_state(&p_ust);

    for (int vi = 0; vi < PICKER_VISIBLE_ROWS; vi++) {
        int ridx = g_picker_scroll + vi;
        if (ridx >= g_picker_nrows) break;
        const PickerRow *row = &g_picker_rows[ridx];
        int ry = list_y + vi * row_step;

        if (row->is_header) {
            SDL_Color tc;
            const char *gtitle;
            if (g_picker_kind == 0) {
                tc = (row->group == 1) ? HW_PURP : HW_ACCENT;
                gtitle = (row->group == 1)
                    ? (p_ust.usb_connected
                        ? TR("1-bit DSD 调制引擎 · 绕过 DAC 内部 PCM 滤波", "1-bit DSD Modulators · Bypasses DAC PCM Filter")
                        : TR("1-bit DSD 调制引擎 · 仅 USB DAC (内置自动回退 PCM)", "1-bit DSD Modulators · USB DAC Only"))
                    : TR("直通与 PCM 高倍超采样 · 全小尾巴与内置声卡通用", "Bit-Exact Bypass & PCM Oversampling");
            } else {
                tc = filter_group_color((OsFilterGroup)row->group);
                gtitle = os_filter_group_label((OsFilterGroup)row->group, 1);
            }
            ui_fill_round(list_x, ry + 7, 5, 28, 2, tc);
            ui_draw_text(F_XS, gtitle, list_x + 14, ry + 9, list_w - 20, ALIGN_LEFT, tc);
            ui_fill(list_x + 14, ry + 38, list_w - 20, 1, (SDL_Color){ tc.r, tc.g, tc.b, 65 });
        } else {
            int sel = (ridx == g_picker_sel);
            int is_cur = 0, def = 0;
            SDL_Color tc;
            char left[128], right[128];

            if (g_picker_kind == 0) {
                OsOutMode m = (OsOutMode)row->value;
                const OsOutMeta *om = os_out_meta(m);
                OsFilter f_chk = os_normalize_filter_for_out(cur_flt, m);
                int min_mhz = 0;
                os_combo_power_req(m, f_chk, &min_mhz, NULL, NULL);
                is_cur = (m == cur_out);
                def = os_check_tier_deficit(m, f_chk, NULL, NULL, NULL, NULL);
                tc = out_accent_color(m);
                snprintf(left, sizeof(left), "%s%s", is_cur ? "\xE2\x9C\x93 " : "", om->name_zh);
                if (m == OS_OUT_OFF) snprintf(right, sizeof(right), "0 LSB 直通 · 零算力");
                else if (om->is_dsd && !p_ust.usb_connected) { snprintf(right, sizeof(right), "仅USB·内置回退PCM"); def = 1; }
                else if (min_mhz == 0) snprintf(right, sizeof(right), "408M 极省兼容");
                else snprintf(right, sizeof(right), "%s实测 >=%dM", def ? "⚠ " : "", min_mhz);
            } else {
                OsFilter f = (OsFilter)row->value;
                const OsFilterMeta *fm = os_filter_meta(f);
                int min_mhz = 0;
                os_combo_power_req(eff_out, f, &min_mhz, NULL, NULL);
                is_cur = (f == os_normalize_filter_for_out(cur_flt, eff_out));
                def = os_check_tier_deficit(eff_out, f, NULL, NULL, NULL, NULL);
                tc = filter_group_color(fm->group);
                snprintf(left, sizeof(left), "%s%s", is_cur ? "\xE2\x9C\x93 " : "", fm->name_zh);
                if (min_mhz == 0) snprintf(right, sizeof(right), "~%d%% CPU · 408M 兼容", fm->cpu_pct);
                else snprintf(right, sizeof(right), "%s~%d%% CPU · >=%dM", def ? "⚠ " : "", fm->cpu_pct, min_mhz);
            }

            draw_card_frame(list_x, ry + 2, list_w, 40, 9, sel,
                            sel ? HW_CARD_SEL : HW_CARD, sel ? tc : HW_ACCENT);
            ui_draw_text(F_S, left, list_x + 18, ry + 2 + (40 - fh_s) / 2, 480, ALIGN_LEFT,
                         sel ? HW_WHITE : (is_cur ? tc : HW_GRAY));
            ui_draw_text(F_XS, right, list_x + list_w - 16, ry + 2 + (40 - fh_xs) / 2, 340, ALIGN_RIGHT,
                         def ? HW_WARN : (sel ? HW_WHITE : HW_DIM));
        }
    }

    if (g_picker_nrows > PICKER_VISIBLE_ROWS) {
        int sb_x = mx + mw - 24;
        int sb_h = PICKER_VISIBLE_ROWS * row_step - 6;
        ui_fill_round(sb_x, list_y + 2, 8, sb_h, 4, (SDL_Color){ 36, 42, 60, 255 });
        int th = sb_h * PICKER_VISIBLE_ROWS / g_picker_nrows;
        if (th < 32) th = 32;
        int max_sc = g_picker_nrows - PICKER_VISIBLE_ROWS;
        int ty = list_y + 2 + (max_sc > 0 ? ((sb_h - th) * g_picker_scroll / max_sc) : 0);
        ui_fill_round(sb_x, ty, 8, th, 4, HW_ACCENT);
    }

    /* Bottom live Objective Spec + Listening Impression preview card */
    int py = list_y + PICKER_VISIBLE_ROWS * row_step + 10;
    int ph = 160;
    SDL_Color hcol;
    const char *title_s, *tag_s, *spec_s, *desc_s;
    if (g_picker_kind == 0) {
        OsOutMode m = (OsOutMode)g_picker_rows[g_picker_sel].value;
        const OsOutMeta *om = os_out_meta(m);
        hcol = out_accent_color(m);
        title_s = om->name_zh;
        tag_s = om->is_dsd ? "1-bit DSD" : "PCM / 直通";
        spec_s = om->spec_zh;
        desc_s = om->desc_zh;
    } else {
        OsFilter f = (OsFilter)g_picker_rows[g_picker_sel].value;
        const OsFilterMeta *fm = os_filter_meta(f);
        hcol = filter_group_color(fm->group);
        title_s = fm->name_zh;
        tag_s = (fm->group == OS_FGRP_CHAR) ? "鲜明风格"
              : (fm->group == OS_FGRP_DSD_BYPASS) ? "DSD 直连" : "高精透明";
        spec_s = fm->spec_zh;
        desc_s = fm->desc_zh;
    }

    ui_fill_round(mx + 24, py, mw - 48, ph, 11, (SDL_Color){ 18, 22, 34, 255 });
    ui_round_outline(mx + 24, py, mw - 48, ph, 11, 1, hcol);
    ui_draw_text(F_S,  title_s, mx + 40, py + 10, 520, ALIGN_LEFT, hcol);
    ui_draw_text(F_XS, tag_s,   mx + mw - 40, py + 14, 200, ALIGN_RIGHT, HW_DIM);
    ui_draw_text(F_XS, spec_s,  mx + 40, py + 46, mw - 80, ALIGN_LEFT, HW_WHITE);
    ui_draw_text_wrap(F_XS, desc_s, mx + 40, py + 76, mw - 80, 76, HW_GRAY);

    ui_draw_text(F_XS, "上下 选择   L1/R1 切换分组   A 确认启用   B 取消",
                 WIN_W / 2, my + mh - 32, mw - 48, ALIGN_CENTER, HW_DIM);
}

static void draw_warn_modal(void) {
    ui_fill(0, 0, WIN_W, WIN_H, (SDL_Color){ 0, 0, 0, 190 });

    int min_mhz = 0, rec_cpu = 0, max_eco = 3;
    os_combo_power_req(g_warn_out, g_warn_flt, &min_mhz, &rec_cpu, &max_eco);
    char cb[48];
    os_combo_badge(g_warn_out, g_warn_flt, cb, sizeof(cb));

    int mw = 740, mh = 426;
    int mx = (WIN_W - mw) / 2, my = (WIN_H - mh) / 2;
    ui_fill_round(mx, my, mw, mh, 16, HW_BAR);
    ui_round_outline(mx, my, mw, mh, 16, 2, HW_WARN);

    ui_draw_text(F_M, "⚠ 超出当前性能 / 省电档位推荐", WIN_W / 2, my + 22, mw - 48, ALIGN_CENTER, HW_WARN);

    char msg[360];
    snprintf(msg, sizeof(msg),
             "所选超采样组合「%s」推荐至少 %d MHz（息屏 <= %s）。\n"
             "在当前频率 / 省电设置下运行可能导致实时超采样掉帧或爆音。\n"
             "你可以提升至推荐档位、直接启用，或取消。",
             cb[0] ? cb : "超采样", min_mhz,
             platform_eco_mode_label((EcoMode)max_eco));
    ui_draw_text_wrap(F_XS, msg, mx + 36, my + 74, mw - 72, 112, HW_WHITE);

    char b1[128] = "";
    if (g_warn_need_cpu && g_warn_need_eco) {
        snprintf(b1, sizeof(b1), "提升 CPU -> %s & 息屏 -> %s 并启用",
                 platform_cpu_mode_label(g_warn_want_cpu),
                 platform_eco_mode_label(g_warn_want_eco));
    } else if (g_warn_need_cpu) {
        snprintf(b1, sizeof(b1), "提升亮屏 CPU -> %s 并启用组合",
                 platform_cpu_mode_label(g_warn_want_cpu));
    } else {
        snprintf(b1, sizeof(b1), "调整息屏省电 -> %s 并启用组合",
                 platform_eco_mode_label(g_warn_want_eco));
    }

    const char *btns[3] = {
        b1,
        "不修改频率档位直接开启",
        "取消 (保持当前设置)"
    };
    int fh_s = ui_font_height(F_S);
    for (int i = 0; i < 3; i++) {
        int by = my + 206 + i * 62;
        int sel = (g_warn_sel == i);
        SDL_Color bd = (i == 0) ? HW_ACCENT : ((i == 1) ? HW_WARN : HW_DIM);
        draw_card_frame(mx + 34, by, mw - 68, 50, 10, sel,
                        sel ? HW_CARD_SEL : HW_CARD, bd);
        ui_draw_text(F_S, btns[i], WIN_W / 2, by + (50 - fh_s) / 2, mw - 96, ALIGN_CENTER,
                     sel ? HW_WHITE : ((i == 0) ? HW_ACCENT : ((i == 1) ? HW_WARN : HW_GRAY)));
    }
}

void scr_hw_draw(const PlatformStatus *st) {
    ui_get_style(&g_hw_st);
    ui_fill(0, 0, WIN_W, 64, HW_BAR);
    ui_draw_text(F_S, TR("电源与性能", "Power & Performance"), 24, 32 - ui_font_height(F_S) / 2, 420, ALIGN_LEFT, HW_WHITE);
    if (g_cb.draw_status_right) g_cb.draw_status_right(st, NULL);

    draw_power();
    if (g_cb.draw_footer) g_cb.draw_footer("上下 选择  A 弹出菜单/确认  左右 快切  B 返回");
}

/* ---- Input Handling ---- */

static void step_power_row(int row, int d) {
    char msg[128];
    if (row == 0) {
        int next = !platform_is_dim_mode();
        if (g_cb.set_dim_mode) g_cb.set_dim_mode(next);
        if (g_cb.show_toast) g_cb.show_toast(next ? "暗夜护眼模式已开启" : "暗夜护眼模式已关闭");
    } else if (row == 1) {
        int next = (platform_led_get_override() + (d < 0 ? 2 : 1)) % 3;
        platform_led_set_override(next);
        if (g_cb.settings_save) g_cb.settings_save();
        if (g_cb.show_toast) g_cb.show_toast(next == 2 ? TR("所有灯区都跟随音乐，忽略分区设置", "All zones follow the music") :
                                         next ? TR("单独设过效果的灯区不变，其余跟随音乐", "Zones with their own effect keep it") :
                                                TR("灯光和桌面的设置一样", "Lights follow the desktop settings"));
    } else if (row == 2) {
        if (g_cb.toggle_keep_awake) g_cb.toggle_keep_awake();
    } else if (row == 3) {
        int next = ((int)platform_eco_get_mode() + d + ECO_MODE_COUNT) % ECO_MODE_COUNT;
        platform_eco_set_mode((EcoMode)next);
        if (g_cb.settings_save) g_cb.settings_save();
        snprintf(msg, sizeof(msg), "息屏省电: %s", platform_eco_mode_label((EcoMode)next));
        if (g_cb.show_toast) g_cb.show_toast(msg);
    } else if (row == 4) {
        int next = ((int)platform_cpu_get_mode() + d + CPU_MODE_COUNT) % CPU_MODE_COUNT;
        platform_cpu_set_mode((CpuMode)next);
        if (g_cb.settings_save) g_cb.settings_save();
        snprintf(msg, sizeof(msg), "亮屏 CPU: %s", platform_cpu_mode_label((CpuMode)next));
        if (g_cb.show_toast) g_cb.show_toast(msg);
    } else if (row == 5) {
        if (!platform_cpu_uv_available()) {
            if (g_cb.show_toast) g_cb.show_toast("未检测到 tcs4838 降压芯片");
            return;
        }
        int next = ((int)platform_cpu_uv_get_mode() + d + CPU_UV_COUNT) % CPU_UV_COUNT;
        platform_cpu_uv_set_mode((CpuUvMode)next);
        if (g_cb.settings_save) g_cb.settings_save();
        snprintf(msg, sizeof(msg), "CPU 降压: %s", platform_cpu_uv_mode_label((CpuUvMode)next));
        if (g_cb.show_toast) g_cb.show_toast(msg);
    }
}

static void open_power_row_popup(int row) {
    if (row == 3) {
        const char *opts[ECO_MODE_COUNT];
        for (int i = 0; i < ECO_MODE_COUNT; i++) opts[i] = platform_eco_mode_label((EcoMode)i);
        opt_popup_open(HWPOP_ECO, "息屏省电策略", opts, ECO_MODE_COUNT, (int)platform_eco_get_mode());
    } else if (row == 4) {
        const char *opts[CPU_MODE_COUNT];
        for (int i = 0; i < CPU_MODE_COUNT; i++) opts[i] = platform_cpu_mode_label((CpuMode)i);
        opt_popup_open(HWPOP_CPU, "亮屏 CPU 性能档位", opts, CPU_MODE_COUNT, (int)platform_cpu_get_mode());
    } else if (row == 5) {
        if (!platform_cpu_uv_available()) {
            if (g_cb.show_toast) g_cb.show_toast("未检测到 tcs4838 降压芯片");
            return;
        }
        const char *opts[CPU_UV_COUNT];
        for (int i = 0; i < CPU_UV_COUNT; i++) opts[i] = platform_cpu_uv_mode_label((CpuUvMode)i);
        opt_popup_open(HWPOP_UV, "CPU 独立降压 (tcs4838)", opts, CPU_UV_COUNT, (int)platform_cpu_uv_get_mode());
    } else if (row == 6) {
        if (g_cb.open_settings_power) g_cb.open_settings_power();
    } else {
        step_power_row(row, 1);
    }
}

void scr_hw_handle_dir(int bt) {
    if (g_warn_open) {
        if (bt == BT_UP || bt == BT_LEFT) g_warn_sel = (g_warn_sel + 2) % 3;
        else if (bt == BT_DOWN || bt == BT_RIGHT) g_warn_sel = (g_warn_sel + 1) % 3;
        return;
    }
    if (g_picker_open) {
        if (bt == BT_UP) picker_move(-1);
        else if (bt == BT_DOWN) picker_move(1);
        else if (bt == BT_LEFT) picker_jump_group(-1);
        else if (bt == BT_RIGHT) picker_jump_group(1);
        return;
    }

    if (bt == BT_UP) g_hw_sel = (g_hw_sel + HW_POWER_ROWS - 1) % HW_POWER_ROWS;
    else if (bt == BT_DOWN) g_hw_sel = (g_hw_sel + 1) % HW_POWER_ROWS;
    else if (bt == BT_LEFT || bt == BT_RIGHT) step_power_row(g_hw_sel, bt == BT_RIGHT ? 1 : -1);
}

/* ---- Oversampling choices, used by the sound panel ---- */

void scr_hw_os_pick(int prefilter) {
    if (prefilter) picker_open_prefilter();
    else picker_open_output_engine();
}

void scr_hw_os_step(int prefilter, int d) {
    OsOutMode cur_out = OS_OUT_OFF;
    OsFilter cur_flt = OS_FLT_SOXR_LIN;
    if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, &cur_flt, NULL, NULL);
    if (!prefilter) {
        AudioLinkState ust;
        audio_ipc_get_state(&ust);
        int nxt = (int)cur_out;
        for (int step = 0; step < OS_OUT_COUNT; step++) {
            nxt = (nxt + d + OS_OUT_COUNT) % OS_OUT_COUNT;
            if (os_out_available_for_dac((OsOutMode)nxt, ust.usb_dac_fmt_mask, ust.usb_max_native_dsd_osr)) {
                try_select_os_combo((OsOutMode)nxt, cur_flt);
                return;
            }
        }
        return;
    }
    OsOutMode eff_out = (cur_out == OS_OUT_OFF) ? OS_OUT_PCM : cur_out;
    int nxt = (int)os_normalize_filter_for_out(cur_flt, eff_out);
    for (int step = 0; step < OS_FLT_COUNT; step++) {
        nxt = (nxt + d + OS_FLT_COUNT) % OS_FLT_COUNT;
        if (os_filter_available_for_out((OsFilter)nxt, eff_out)) {
            try_select_os_combo(eff_out, (OsFilter)nxt);
            return;
        }
    }
}

/* 1 when the current CPU / screen-off tier is below what this combination needs. */
int scr_hw_os_underpowered(OsOutMode out, OsFilter flt) {
    return os_check_tier_deficit(out, flt, NULL, NULL, NULL, NULL);
}

void scr_hw_draw_modal(void) {
    if (!scr_hw_has_modal()) return;
    ui_get_style(&g_hw_st);
    if (g_picker_open) draw_picker_modal();
    if (g_warn_open)   draw_warn_modal();
}

void scr_hw_handle_press(int bt) {
    if (g_warn_open) {
        if (bt == BT_B || bt == BT_MENU) {
            g_warn_open = 0;
        } else if (bt == BT_A) {
            g_warn_open = 0;
            if (g_warn_sel == 0) {
                if (g_warn_need_cpu) platform_cpu_set_mode(g_warn_want_cpu);
                if (g_warn_need_eco) platform_eco_set_mode(g_warn_want_eco);
                apply_oversample_combo_now(g_warn_out, g_warn_flt);
            } else if (g_warn_sel == 1) {
                apply_oversample_combo_now(g_warn_out, g_warn_flt);
                if (g_cb.show_toast) g_cb.show_toast("已按当前频率直接开启超采样");
            }
        }
        return;
    }

    if (g_picker_open) {
        if (bt == BT_B || bt == BT_MENU) {
            g_picker_open = 0;
        } else if (bt == BT_L1) {
            picker_jump_group(-1);
        } else if (bt == BT_R1) {
            picker_jump_group(1);
        } else if (bt == BT_A) {
            int val = g_picker_rows[g_picker_sel].value;
            int kind = g_picker_kind;
            g_picker_open = 0;
            OsOutMode cur_out = OS_OUT_OFF;
            OsFilter cur_flt = OS_FLT_SOXR_LIN;
            if (g_cb.get_os_cfg) g_cb.get_os_cfg(&cur_out, &cur_flt, NULL, NULL);
            if (kind == 0) {
                try_select_os_combo((OsOutMode)val, cur_flt);
            } else {
                OsOutMode target_out = (cur_out == OS_OUT_OFF) ? OS_OUT_PCM : cur_out;
                try_select_os_combo(target_out, (OsFilter)val);
            }
        }
        return;
    }

    if (bt == BT_B) {
        if (g_cb.exit_hw_screen) g_cb.exit_hw_screen();
    } else if (bt == BT_A) {
        open_power_row_popup(g_hw_sel);
    }
}

int scr_hw_handle_popup_result(int tag, int picked) {
    char msg[128];
    if (tag == HWPOP_ECO) {
        if (picked >= 0 && picked < ECO_MODE_COUNT) {
            platform_eco_set_mode((EcoMode)picked);
            if (g_cb.settings_save) g_cb.settings_save();
            snprintf(msg, sizeof(msg), "息屏省电: %s", platform_eco_mode_label((EcoMode)picked));
            if (g_cb.show_toast) g_cb.show_toast(msg);
        }
        return 1;
    }
    if (tag == HWPOP_CPU) {
        if (picked >= 0 && picked < CPU_MODE_COUNT) {
            platform_cpu_set_mode((CpuMode)picked);
            if (g_cb.settings_save) g_cb.settings_save();
            snprintf(msg, sizeof(msg), "亮屏 CPU: %s", platform_cpu_mode_label((CpuMode)picked));
            if (g_cb.show_toast) g_cb.show_toast(msg);
        }
        return 1;
    }
    if (tag == HWPOP_UV) {
        if (picked >= 0 && picked < CPU_UV_COUNT) {
            platform_cpu_uv_set_mode((CpuUvMode)picked);
            if (g_cb.settings_save) g_cb.settings_save();
            snprintf(msg, sizeof(msg), "CPU 降压: %s", platform_cpu_uv_mode_label((CpuUvMode)picked));
            if (g_cb.show_toast) g_cb.show_toast(msg);
        }
        return 1;
    }
    return 0;
}

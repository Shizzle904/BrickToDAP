/*
 * SCR_SOUND: every audio setting on one floating signal-chain popup (libbrick_ui bu_chain),
 * drawn over the dimmed page it was opened from.
 * The stages are laid out in the order the audio really passes through them:
 * Tube H2 and crossfeed (decoder) -> oversampling -> loudness gain (output callback)
 * -> global ALSA EQ -> output route.
 */
#include "../app_state.h"
#include "os_panels.h"
#include "brick_ipc.h"
#include "bu_chain.h"
#include "crossfeed.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ST_TUBE, ST_XFEED, ST_OS, ST_LOUD, ST_EQ, ST_OUT, ST_COUNT };

enum {
    R_TUBE_ON = 1, R_TUBE_PRESET, R_TUBE_PARAM, /* .. R_TUBE_PARAM + ENGINE_TUBE_NPARAM - 1 */
    R_TUBE_MATCH = R_TUBE_PARAM + ENGINE_TUBE_NPARAM,
    R_XF_ON, R_XF_FCUT, R_XF_FEED,
    R_OS_ENGINE, R_OS_FILTER, R_OS_MULT, R_OS_HEADROOM, R_OS_TIER,
    R_RG, R_BT_LOUD,
    R_EQ_TARGET, R_EQ_ON, R_EQ_PRESET, R_EQ_EDITOR,
    R_ROUTE, R_DAC_INFO, R_USB_SETUP, R_RELOAD
};

enum {
    SPOP_TUBE_PRESET = 201, SPOP_MULT, SPOP_HEADROOM, SPOP_DSD, SPOP_RG, SPOP_BT_LOUD,
    SPOP_EQ_TARGET, SPOP_EQ_PRESET, SPOP_ROUTE, SPOP_XF_FCUT, SPOP_XF_FEED,
    SPOP_TUBE_PARAM = 220 /* + parameter index */
};

static BuChain        s_chain;
static int            s_prev_scr = SCR_GRID;
static int            s_dirty;                 /* stepped values not yet in settings.cfg */
static int            s_eq_target;             /* 0 = follow route, 1 USB, 2 BT, 3 built-in */
static OsOutMode      s_os_last = OS_OUT_PCM;  /* engine restored by Y on the oversampling stage */
static ReplayGainMode s_rg_last = RG_TRACK;    /* restored by Y on the loudness stage */
static int            s_bt_last = 0;

static int underneath_is_usb(void) {
    return s_prev_scr == SCR_USB_AUDIO || s_prev_scr == SCR_USB_DAC_DETAIL;
}

static void flush_settings(void) {
    if (s_dirty) {
        s_dirty = 0;
        settings_save();
    }
}

/* Closes the panel's modals and saves pending changes; the screen itself stays. */
void sound_panel_close(void) {
    os_ui_reset();
    flush_settings();
}

void sound_open(void) {
    close_all_modals_safe();   /* also closes the menu when the panel is already underneath */
    if (scr != SCR_SOUND) s_prev_scr = scr;
    scr = SCR_SOUND;
    dirty = 1;
}

static void sound_leave(void) {
    opt_popup_close();
    sound_panel_close();
    scr = (s_prev_scr == SCR_SOUND) ? SCR_GRID : s_prev_scr;
    dirty = 1;
}

/* MENU+START */
void sound_toggle(void) {
    if (scr == SCR_SOUND && !menu_open) sound_leave();
    else sound_open();
    dirty = 1;
}

/* ============================ labels ============================ */
static const char *on_off(int on) { return on ? TR("开", "On") : TR("关", "Off"); }

static const char *tube_preset_name(int k) {
    switch (k) {
    case 0:  return TR("初始", "Initial");
    case 1:  return TR("极致透明", "Transparent");
    case 3:  return TR("浓郁胆味", "Rich");
    case ENGINE_TUBE_CUSTOM: return TR("自定义", "Custom");
    default: return TR("温润胆味", "Warm");
    }
}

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

static const char *rg_name(int m) {
    return m == RG_TRACK ? TR("单曲", "Track") : (m == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
}

static const char *bt_loud_name(int m) {
    switch (m) {
    case 1:  return TR("+3 dB (轻度)", "+3 dB (Mild)");
    case 2:  return TR("+6 dB (推荐)", "+6 dB (Boost)");
    case 3:  return TR("+9 dB (强力)", "+9 dB (Strong)");
    default: return TR("关闭 (1.0x)", "Off (1.0x)");
    }
}

static const char *eq_target_name(BiEqTarget tgt) {
    switch (tgt) {
    case BI_EQ_TGT_USB: return "USB DAC";
    case BI_EQ_TGT_BT:  return TR("蓝牙音频", "Bluetooth");
    default:            return TR("内置声卡", "Built-in");
    }
}

static BiEqTarget eq_target(void) {
    if (s_eq_target == 1) return BI_EQ_TGT_USB;
    if (s_eq_target == 2) return BI_EQ_TGT_BT;
    if (s_eq_target == 3) return BI_EQ_TGT_BUILTIN;
    return bi_common_eq_active_target();
}

static const char *route_name(BiAudioRoute r) {
    switch (r) {
    case BI_ROUTE_USB: return "USB DAC";
    case BI_ROUTE_BT:  return TR("蓝牙", "Bluetooth");
    default:           return TR("内置声卡", "Built-in");
    }
}

static int route_choice(void) {
    BiAudioRouteState rst;
    memset(&rst, 0, sizeof(rst));
    (void)bi_audio_route_read(&rst, NULL);
    int cur = rst.manual_override ? 1 + (int)rst.manual_route : 0;
    return (cur < 0 || cur > 3) ? 0 : cur;
}

static const char *route_choice_name(int i) {
    switch (i) {
    case 1:  return TR("手动: 内置声卡直通", "Manual: Built-in Direct");
    case 2:  return TR("手动: 蓝牙音频", "Manual: Bluetooth");
    case 3:  return TR("手动: USB DAC", "Manual: USB DAC");
    default: return TR("自动优先 (USB > 蓝牙 > 内置)", "Auto (USB > BT > Built-in)");
    }
}

/* ============================ view ============================ */
static BuChainRow *add_row(BuChainView *v, int id, const char *label) {
    BuChainRow *r = &v->rows[v->row_count++];
    r->id = id;
    snprintf(r->label, sizeof(r->label), "%s", label);
    return r;
}

#define SET(r, ...) snprintf((r)->value, sizeof((r)->value), __VA_ARGS__)

static void build_tube(BuChainView *v) {
    int on = engine_get_tube(), match = engine_get_tube_match();
    double p[ENGINE_TUBE_NPARAM];
    engine_get_tube_params(p);
    BuChainRow *r = add_row(v, R_TUBE_ON, TR("开关", "Tube Glow"));
    SET(r, "%s", on_off(on));
    r = add_row(v, R_TUBE_PRESET, TR("预设", "Preset"));
    SET(r, "%s", tube_preset_name(engine_get_tube_preset()));
    r->dim = !on;
    for (int i = 0; i < ENGINE_TUBE_NPARAM && i < 5; i++) {
        r = add_row(v, R_TUBE_PARAM + i, tube_param_name(i));
        tube_param_fmt(i, p[i], r->value, sizeof(r->value));
        r->dim = !on || (i == 4 && match);
    }
    r = add_row(v, R_TUBE_MATCH, TR("响度补偿 (开启时忽略输出增益)", "Loudness Match (overrides Gain)"));
    SET(r, "%s", match ? TR("自动 (±3 dB)", "Auto (+/-3 dB)") : TR("关", "Off"));
    r->dim = !on;
    snprintf(v->help_title, sizeof(v->help_title), "%s", TR("胆味模拟 (电子管 H2)", "Tube Glow (H2)"));
    snprintf(v->help, sizeof(v->help), "%s",
             TR("调整任一参数即切换为「自定义」。", "Changing a parameter switches to Custom."));
}

static void build_xfeed(BuChainView *v) {
    int on = engine_get_crossfeed(), fcut, feed;
    engine_get_crossfeed_params(&fcut, &feed);
    BuChainRow *r = add_row(v, R_XF_ON, TR("开关", "Crossfeed"));
    SET(r, "%s", on_off(on));
    r = add_row(v, R_XF_FCUT, TR("截止频率", "Cut Frequency"));
    SET(r, "%d Hz", fcut);
    r->dim = !on;
    r = add_row(v, R_XF_FEED, TR("声道衰减 (越小越强)", "Feed Level (lower = stronger)"));
    SET(r, "%d.%d dB", feed / 10, feed % 10);
    r->dim = !on;
    v->can_reset = 1;
    snprintf(v->help_title, sizeof(v->help_title), "%s", TR("耳机串扰馈送 (Crossfeed)", "Headphone Crossfeed"));
    snprintf(v->help, sizeof(v->help), "%s",
             TR("仅耳机使用；双耳录音 / ASMR 和外放时请关闭。听不出变化按 START 重载。X 恢复 700 Hz · 4.5 dB。",
                "Headphones only; turn off for binaural audio and speakers. No change heard? START reloads. X resets 700 Hz / 4.5 dB."));
}

static void build_os(BuChainView *v, int row) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    int zh = (g_ui_lang == LANG_ZH);
    OsFilter flt = os_normalize_filter_for_out(g_os_filter, g_os_out_mode);
    const OsOutMeta *om = os_out_meta(g_os_out_mode);
    const OsFilterMeta *fm = os_filter_meta(flt);
    int off = (g_os_out_mode == OS_OUT_OFF);

    BuChainRow *r = add_row(v, R_OS_ENGINE, TR("输出引擎", "Output Engine"));
    if (om->is_dsd && !ust.connected)
        SET(r, "%s [%s]", zh ? om->name_zh : om->name_en, TR("内置→PCM", "Built-in->PCM"));
    else
        SET(r, "%s", zh ? om->name_zh : om->name_en);

    r = add_row(v, R_OS_FILTER, TR("前置滤波器", "Pre-Filter"));
    SET(r, "%s", off ? TR("已绕过", "Bypassed") : (zh ? fm->name_zh : fm->name_en));
    r->dim = off;

    if (om->is_dsd) {
        r = add_row(v, R_OS_MULT, TR("DSD 传输模式", "DSD Transport"));
        if (!ust.connected) SET(r, "%s", TR("内置无 DSD · 回退 PCM 192k", "Built-in: PCM 192k fallback"));
        else if (om->requires_native) SET(r, TR("原生 DSD%d (必选)", "Native DSD%d (required)"), om->dsd_osr);
        else if (ust.max_native_dsd_osr < om->dsd_osr) SET(r, "%s", TR("DoP (DAC 无原生 DSD)", "DoP (no native DSD)"));
        else SET(r, "%s", os_dsd_mode_label(g_os_dsd_mode, zh));
        r = add_row(v, R_OS_HEADROOM, TR("ISP 防削波裕量", "ISP Headroom"));
        SET(r, "%s", TR("固定 SACD -6 dB", "Fixed SACD -6 dB"));
        r->dim = 1;
    } else {
        r = add_row(v, R_OS_MULT, TR("目标倍率", "PCM Multiplier"));
        SET(r, "%s", off ? TR("原生 1x", "Native 1x") : os_mult_label(g_os_mult, zh));
        r->dim = off;
        r = add_row(v, R_OS_HEADROOM, TR("ISP 防削波裕量", "ISP Headroom"));
        SET(r, "%s", os_headroom_label((OsHeadroomMode)g_os_headroom, zh));
        r->dim = off;
    }

    int min_mhz = 0, rec_cpu = 0, max_eco = 3;
    os_combo_power_req(g_os_out_mode, flt, &min_mhz, &rec_cpu, &max_eco);
    int deficit = os_check_tier_deficit(g_os_out_mode, flt, NULL, NULL, NULL, NULL);
    r = add_row(v, R_OS_TIER, TR("算力档位", "CPU Tier"));
    r->kind = BU_CHAIN_ROW_ACTION;
    SET(r, "%s", deficit ? TR("⚠ 偏低，按 A 提升", "⚠ Too low, A to boost")
              : platform_cpu_is_adaptive() ? TR("自适应调节，按 A 打开电源设置", "Adaptive, A for power settings")
                                           : TR("够用，按 A 打开电源设置", "OK, A for power settings"));

    char live[200], note[200];
    int warn = 0;
    os_ui_describe(live, sizeof(live), note, sizeof(note), &warn);
    const char *spec, *desc;
    if (row == 0 || off) {
        spec = zh ? om->spec_zh : om->spec_en;
        desc = zh ? om->desc_zh : om->desc_en;
    } else {
        spec = zh ? fm->spec_zh : fm->spec_en;
        desc = zh ? fm->desc_zh : fm->desc_en;
    }
    snprintf(v->help_title, sizeof(v->help_title), "%s", spec);
    /* Caveats come first so a long description can never push them out of the box. */
    const char *notice = os_mult_notice(g_os_out_mode, g_os_mult, zh);
    if (notice)    snprintf(v->help, sizeof(v->help), "%s\n%s\n%s", notice, live, desc);
    else if (warn) snprintf(v->help, sizeof(v->help), "%s\n%s\n%s", note, live, desc);
    else           snprintf(v->help, sizeof(v->help), "%s\n%s\n%s", desc, live, note);
}

static void build_loud(BuChainView *v) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    BuChainRow *r = add_row(v, R_RG, TR("响度均衡 (ReplayGain)", "ReplayGain"));
    SET(r, "%s", rg_name((int)engine_get_replaygain_mode()));
    r = add_row(v, R_BT_LOUD, TR("蓝牙动态响度 (无削波)", "BT Dynamic Loudness (No-Clip)"));
    SET(r, "%s", bt_loud_name(g_bt_gain_mode));
    r->dim = !ust.bt_connected;
    snprintf(v->help_title, sizeof(v->help_title), "%s", TR("响度", "Loudness"));
    snprintf(v->help, sizeof(v->help), "%s",
             TR("ReplayGain 按曲目标签拉齐音量。蓝牙动态响度只在蓝牙输出时生效。",
                "ReplayGain levels tracks by their tags. BT loudness only applies on Bluetooth output."));
}

static void build_eq(BuChainView *v) {
    int zh = (g_ui_lang == LANG_ZH), on = 0;
    char nm[64] = "Flat";
    BiEqTarget tgt = eq_target();
    (void)bi_common_eq_get_summary(tgt, &on, NULL, 0, nm, sizeof(nm), zh);
    BuChainRow *r = add_row(v, R_EQ_TARGET, TR("作用对象", "Target"));
    if (s_eq_target == 0) SET(r, TR("自动 (%s)", "Auto (%s)"), eq_target_name(tgt));
    else SET(r, "%s", eq_target_name(tgt));
    r = add_row(v, R_EQ_ON, TR("开关", "EQ"));
    SET(r, "%s", on ? TR("开", "On") : TR("直通", "Bypass"));
    r = add_row(v, R_EQ_PRESET, TR("预设", "Preset"));
    SET(r, "%s", nm);
    r->dim = !on;
    r = add_row(v, R_EQ_EDITOR, TR("10 段细调 (SettingsUI)", "10-Band Editor (SettingsUI)"));
    r->kind = BU_CHAIN_ROW_ACTION;
    SET(r, "%s", bi_settings_ui_available() ? TR("按 A 打开  \xE2\x80\xBA", "Press A  \xE2\x80\xBA")
                                            : TR("未安装", "Not Installed"));
    v->can_reset = 1;
    snprintf(v->help_title, sizeof(v->help_title), "%s", TR("全局 10 段均衡器", "Global 10-Band EQ"));
    snprintf(v->help, sizeof(v->help), "%s",
             os_out_meta(g_os_out_mode)->is_dsd
                 ? TR("USB DAC 走 DSD 时 EQ 会自动旁路。X 重置为平直。", "EQ is bypassed for DSD on a USB DAC. X resets to flat.")
                 : TR("全系统生效，每个输出设备各自保存。X 重置为平直。", "System-wide, saved per output device. X resets to flat."));
}

static void build_out(BuChainView *v) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    BuChainRow *r = add_row(v, R_ROUTE, TR("输出路由", "Output Route"));
    SET(r, "%s", route_choice_name(route_choice()));
    r = add_row(v, R_DAC_INFO, TR("USB DAC 硬件详情", "USB DAC Details"));
    r->kind = BU_CHAIN_ROW_ACTION;
    r->dim = !(ust.daemon_alive && ust.connected);
    if (r->dim) SET(r, "%s", TR("未接入 DAC", "No DAC"));
    else SET(r, "%.40s  \xE2\x80\xBA", ust.card_name[0] ? ust.card_name : "USB DAC");
    if (usbaudio_link_app_installed()) {
        r = add_row(v, R_USB_SETUP, TR("输出与直通设置", "Output & Direct Settings"));
        r->kind = BU_CHAIN_ROW_ACTION;
        SET(r, "%s", ust.daemon_alive ? TR("按 A 打开  \xE2\x80\xBA", "Press A  \xE2\x80\xBA")
                                      : TR("未启动，按 A 启动", "Stopped, A to start"));
    }
    r = add_row(v, R_RELOAD, TR("强制重载音效", "Reload Effects Now"));
    r->kind = BU_CHAIN_ROW_ACTION;
    SET(r, "%s", TR("按 A 或 START", "A or START"));
    char live[200], note[200];
    int warn = 0;
    os_ui_describe(live, sizeof(live), note, sizeof(note), &warn);
    snprintf(v->help_title, sizeof(v->help_title), "%s", TR("实时链路", "Live Chain"));
    snprintf(v->help, sizeof(v->help), "%s", live);
}

static void sound_build(void *user, int stage, int row, BuChainView *v) {
    (void)user;
    int eq_on = 0;
    (void)bi_common_eq_get_summary(eq_target(), &eq_on, NULL, 0, NULL, 0, g_ui_lang == LANG_ZH);
    BiAudioRouteState rst;
    int have_route = (bi_audio_route_read(&rst, NULL) == 0);

    static const char *const zh_names[ST_COUNT] = { "胆味", "串扰馈送", "超采样", "响度", "均衡器", "输出" };
    static const char *const en_names[ST_COUNT] = { "Tube", "Crossfeed", "Oversample", "Loudness", "EQ", "Output" };
    const int states[ST_COUNT] = {
        engine_get_tube() != 0,
        engine_get_crossfeed() != 0,
        g_os_out_mode != OS_OUT_OFF,
        engine_get_replaygain_mode() != RG_OFF || g_bt_gain_mode > 0,
        eq_on != 0,
        -1
    };
    v->stage_count = ST_COUNT;
    for (int i = 0; i < ST_COUNT; i++) {
        snprintf(v->stages[i].name, sizeof(v->stages[i].name), "%s", TR(zh_names[i], en_names[i]));
        v->stages[i].state = states[i];
    }

    switch (stage) {
    case ST_TUBE:  build_tube(v); break;
    case ST_XFEED: build_xfeed(v); break;
    case ST_OS:    build_os(v, row); break;
    case ST_LOUD:  build_loud(v); break;
    case ST_EQ:    build_eq(v); break;
    default:       build_out(v); break;
    }

    snprintf(v->title, sizeof(v->title), "%s", TR("音效面板", "Sound Panel"));
    if (have_route)
        snprintf(v->status, sizeof(v->status), TR("当前输出: %s", "Output: %s"), route_name(rst.effective));
    snprintf(v->footer, sizeof(v->footer), "%s%s%s",
             TR("L1/R1 切页  L2/R2 快切  A 子菜单",
                "L1/R1 Page  L2/R2 Quick  A Submenu"),
             states[stage < ST_COUNT ? stage : 0] >= 0 ? TR("  Y 旁路", "  Y Bypass") : "",
             TR("  START 重载  B 关闭", "  START Reload  B Close"));
}

/* ============================ edits ============================ */
/* Reopens the output and decodes again from the play position, so the current combination is
 * heard from here on. This also covers what cannot change mid-track, such as DSD output, where
 * the decoder otherwise picks a switch up only at the next song. */
static void reload_effects(void) {
    Snap sn;
    engine_snapshot(&sn);
    flush_settings();
    if (!sn.valid || sn.ended) {
        ui_toast(TR("当前没有正在播放的曲目", "Nothing is playing"));
        return;
    }
    usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
    apply_usb_audio_route(0);
    ui_toast(sn.paused ? TR("已重载，继续播放即可听到", "Reloaded, press play to hear it")
                       : TR("已从当前位置重载音效", "Effects reloaded from here"));
}
static void tube_param_set(int i, double val) {
    double p[ENGINE_TUBE_NPARAM], lo, hi, step;
    engine_tube_param_range(i, &lo, &hi, &step);
    engine_get_tube_params(p);
    val = round(val / step) * step;   /* stay on the step grid */
    if (val < lo) val = lo;
    if (val > hi) val = hi;
    p[i] = val;
    engine_set_tube_custom(p);
    engine_set_tube_preset(ENGINE_TUBE_CUSTOM);
}

/* Value lists for the two crossfeed numbers: whole range in coarse steps, Left/Right fine-tunes. */
#define XF_FCUT_LO 300
#define XF_FCUT_HI 2000
#define XF_FCUT_POP 100
#define XF_FEED_LO 10    /* tenths of a dB */
#define XF_FEED_HI 150
#define XF_FEED_POP 5

static void open_xfeed_list(int id) {
    static char lb[OPT_POPUP_MAX][32];
    const char *opts[OPT_POPUP_MAX];
    int is_cut = (id == R_XF_FCUT), fcut, feed, n = 0, cur = 0, best = 1 << 30;
    engine_get_crossfeed_params(&fcut, &feed);
    int lo = is_cut ? XF_FCUT_LO : XF_FEED_LO, hi = is_cut ? XF_FCUT_HI : XF_FEED_HI;
    int step = is_cut ? XF_FCUT_POP : XF_FEED_POP, now = is_cut ? fcut : feed;
    for (int x = lo; x <= hi && n < OPT_POPUP_MAX; x += step, n++) {
        if (is_cut) snprintf(lb[n], sizeof lb[n], "%d Hz", x);
        else        snprintf(lb[n], sizeof lb[n], "%d.%d dB", x / 10, x % 10);
        opts[n] = lb[n];
        if (abs(x - now) < best) { best = abs(x - now); cur = n; }
    }
    opt_popup_open(is_cut ? SPOP_XF_FCUT : SPOP_XF_FEED,
                   is_cut ? TR("截止频率", "Cut Frequency") : TR("声道衰减", "Feed Level"), opts, n, cur);
}

/* Step of the value list popup: at most 25 entries (OPT_POPUP_MAX 32). */
static double tube_pop_step(int i) {
    double s;
    if (i == 1) return 0.1;
    if (i == 4) return 1.0;
    engine_tube_param_range(i, NULL, NULL, &s);
    return s;
}

static void set_rg(int m) {
    char msg[96];
    engine_set_replaygain_mode((ReplayGainMode)m);
    settings_save();
    snprintf(msg, sizeof(msg), TR("响度均衡: %s", "ReplayGain: %s"), rg_name(m));
    ui_toast(msg);
}

static void set_bt_loud(int m) {
    char msg[96];
    g_bt_gain_mode = m < 0 ? 0 : (m > 3 ? 3 : m);
    settings_save();
    sync_bt_master_gain();
    snprintf(msg, sizeof(msg), TR("蓝牙动态响度: %s", "BT Dynamic Loudness: %s"), bt_loud_name(g_bt_gain_mode));
    ui_toast(msg);
}

static void set_eq_enabled(int en) {
    BiEqTarget tgt = eq_target();
    char msg[96];
    if (bi_common_eq_set_enabled(tgt, en) == 0) {
        sync_builtin_eq_bypass();
        snprintf(msg, sizeof(msg), "%s EQ: %s", eq_target_name(tgt), en ? TR("已开启", "ON") : TR("直通", "Bypass"));
        ui_toast(msg);
    } else {
        ui_toast(TR("更新全局 EQ 状态失败", "Failed to update Global EQ"));
    }
}

static void set_eq_preset(const char *id) {
    if (bi_common_eq_set_preset(eq_target(), id) == 0) sync_builtin_eq_bypass();
    else ui_toast(TR("应用 EQ 预设失败", "Failed to apply EQ preset"));
}

/* Presets of the EQ library; *cur = index of the active one. */
static int eq_presets(BiEqPresetSummary *list, int *cur) {
    int zh = (g_ui_lang == LANG_ZH);
    int n = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, zh);
    char id[32] = "flat";
    (void)bi_common_eq_get_summary(eq_target(), NULL, id, sizeof(id), NULL, 0, zh);
    *cur = 0;
    for (int i = 0; i < n; i++)
        if (strcmp(list[i].id, id) == 0) { *cur = i; break; }
    return n;
}

static void set_route(int val) {
    int ok = (val == 0) ? (bi_common_route_set(0, BI_ROUTE_BUILTIN) == 0)
                        : (bi_common_route_set(1, (BiAudioRoute)(val - 1)) == 0);
    if (!ok) { ui_toast(TR("切换输出路由失败", "Failed to set route")); return; }
    usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
    apply_usb_audio_route(0);
    ui_toast(route_choice_name(val));
}

static void toggle_tube(void) {
    engine_set_tube(!engine_get_tube());
    settings_save();
}

static void sound_step(void *user, int id, int dir, int big) {
    (void)user;
    if (id >= R_TUBE_PARAM && id < R_TUBE_MATCH) {
        int i = id - R_TUBE_PARAM;
        double p[ENGINE_TUBE_NPARAM], step;
        engine_get_tube_params(p);
        engine_tube_param_range(i, NULL, NULL, &step);
        tube_param_set(i, p[i] + dir * step * (big ? 5 : 1));
        s_dirty = 1;
        return;
    }
    switch (id) {
    case R_TUBE_ON:    toggle_tube(); break;
    case R_TUBE_PRESET: {
        int n = ENGINE_TUBE_CUSTOM + 1;
        engine_set_tube_preset((engine_get_tube_preset() + dir + n) % n);
        s_dirty = 1;
        break;
    }
    case R_TUBE_MATCH: engine_set_tube_match(!engine_get_tube_match()); s_dirty = 1; break;
    case R_XF_ON:      engine_set_crossfeed(!engine_get_crossfeed()); s_dirty = 1; break;
    case R_XF_FCUT:
    case R_XF_FEED: {
        int fcut, feed;
        engine_get_crossfeed_params(&fcut, &feed);
        if (id == R_XF_FCUT) fcut += dir * (big ? 100 : 10);
        else                 feed += dir * (big ? 10 : 1);
        engine_set_crossfeed_params(fcut, feed);   /* the engine clamps to the valid range */
        s_dirty = 1;
        break;
    }
    case R_OS_ENGINE: os_ui_step_engine(dir); break;
    case R_OS_FILTER: os_ui_step_filter(dir); break;
    case R_OS_MULT: {
        const OsOutMeta *om = os_out_meta(g_os_out_mode);
        if (om->is_dsd) {
            if (om->requires_native) ui_toast(TR("此模式仅支持原生 DSD 直通", "Native DSD only in this mode"));
            else os_ui_set_dsd_mode((OsDsdMode)(((int)g_os_dsd_mode + dir + OS_DSD_MODE_COUNT) % OS_DSD_MODE_COUNT));
        } else {
            os_ui_set_mult((OsMult)(((int)g_os_mult + dir + OS_MULT_COUNT) % OS_MULT_COUNT));
        }
        break;
    }
    case R_OS_HEADROOM:
        if (os_out_meta(g_os_out_mode)->is_dsd)
            ui_toast(TR("DSD 模式固定使用 SACD -6 dB 调制裕量", "DSD uses fixed SACD -6 dB headroom"));
        else
            os_ui_set_headroom((OsHeadroomMode)((g_os_headroom + dir + OS_HR_COUNT) % OS_HR_COUNT));
        break;
    case R_RG:      set_rg(((int)engine_get_replaygain_mode() + dir + RG_COUNT) % RG_COUNT); break;
    case R_BT_LOUD: set_bt_loud((g_bt_gain_mode + dir + 4) % 4); break;
    case R_EQ_TARGET: s_eq_target = (s_eq_target + dir + 4) % 4; break;
    case R_EQ_ON: {
        int on = 0;
        (void)bi_common_eq_get_summary(eq_target(), &on, NULL, 0, NULL, 0, g_ui_lang == LANG_ZH);
        set_eq_enabled(!on);
        break;
    }
    case R_EQ_PRESET: {
        BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        int cur, n = eq_presets(list, &cur);
        if (n > 0) set_eq_preset(list[(cur + dir + n) % n].id);
        break;
    }
    case R_ROUTE:   set_route((route_choice() + dir + 4) % 4); break;
    }
}

static void open_tube_param_list(int i) {
    static char lb[OPT_POPUP_MAX][32];
    const char *opts[OPT_POPUP_MAX];
    double lo, hi, p[ENGINE_TUBE_NPARAM];
    engine_tube_param_range(i, &lo, &hi, NULL);
    engine_get_tube_params(p);
    double ps = tube_pop_step(i), best = 1e9;
    int cnt = (int)floor((hi - lo) / ps + 0.5) + 1, cur = 0;
    if (cnt > OPT_POPUP_MAX) cnt = OPT_POPUP_MAX;
    for (int k = 0; k < cnt; k++) {
        double x = lo + ps * k;
        tube_param_fmt(i, x, lb[k], sizeof lb[k]);
        opts[k] = lb[k];
        if (fabs(x - p[i]) < best) { best = fabs(x - p[i]); cur = k; }
    }
    opt_popup_open(SPOP_TUBE_PARAM + i, tube_param_name(i), opts, cnt, cur);
}

static void sound_activate(void *user, int id) {
    (void)user;
    if (id >= R_TUBE_PARAM && id < R_TUBE_MATCH) { open_tube_param_list(id - R_TUBE_PARAM); return; }
    int zh = (g_ui_lang == LANG_ZH);
    switch (id) {
    case R_TUBE_PRESET: {
        const char *opts[ENGINE_TUBE_CUSTOM + 1];
        for (int k = 0; k <= ENGINE_TUBE_CUSTOM; k++) opts[k] = tube_preset_name(k);
        opt_popup_open(SPOP_TUBE_PRESET, TR("胆味预设", "Tube Preset"), opts, ENGINE_TUBE_CUSTOM + 1,
                       engine_get_tube_preset());
        break;
    }
    case R_XF_FCUT:
    case R_XF_FEED: open_xfeed_list(id); break;
    case R_OS_ENGINE: os_ui_open_engine_picker(); break;
    case R_OS_FILTER: os_ui_open_filter_picker(); break;
    case R_OS_MULT: {
        const OsOutMeta *om = os_out_meta(g_os_out_mode);
        if (om->is_dsd) {
            if (om->requires_native) {
                ui_toast(TR("此模式仅支持原生 DSD 直通", "Native DSD only in this mode"));
                break;
            }
            const char *opts[OS_DSD_MODE_COUNT];
            for (int i = 0; i < OS_DSD_MODE_COUNT; i++) opts[i] = os_dsd_mode_label((OsDsdMode)i, zh);
            opt_popup_open(SPOP_DSD, TR("DSD 传输模式", "DSD Transport Mode"), opts, OS_DSD_MODE_COUNT, (int)g_os_dsd_mode);
        } else {
            const char *opts[OS_MULT_COUNT];
            for (int i = 0; i < OS_MULT_COUNT; i++) opts[i] = os_mult_label((OsMult)i, zh);
            opt_popup_open(SPOP_MULT, TR("PCM 目标超采样倍率", "PCM Target Multiplier"), opts, OS_MULT_COUNT, (int)g_os_mult);
        }
        break;
    }
    case R_OS_HEADROOM: {
        if (os_out_meta(g_os_out_mode)->is_dsd) { sound_step(NULL, id, 1, 0); break; }
        const char *opts[OS_HR_COUNT];
        for (int i = 0; i < OS_HR_COUNT; i++) opts[i] = os_headroom_label((OsHeadroomMode)i, zh);
        opt_popup_open(SPOP_HEADROOM, TR("ISP 样本间防削波模式", "ISP Clipping Protection"), opts, OS_HR_COUNT, g_os_headroom);
        break;
    }
    case R_OS_TIER:
        if (os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL)) {
            os_ui_recheck_tier();
        } else {
            sound_leave();   /* close the popup first, so Back from there does not reopen it */
            hw_screen_open(0);
        }
        break;
    case R_RG: {
        const char *opts[RG_COUNT];
        for (int i = 0; i < RG_COUNT; i++) opts[i] = rg_name(i);
        opt_popup_open(SPOP_RG, TR("响度均衡 (ReplayGain)", "ReplayGain"), opts, RG_COUNT, (int)engine_get_replaygain_mode());
        break;
    }
    case R_BT_LOUD: {
        const char *opts[4];
        for (int i = 0; i < 4; i++) opts[i] = bt_loud_name(i);
        opt_popup_open(SPOP_BT_LOUD, TR("蓝牙动态响度补偿", "BT Dynamic Loudness"), opts, 4, g_bt_gain_mode);
        break;
    }
    case R_EQ_TARGET: {
        const char *opts[4] = { TR("自动 (跟随输出)", "Auto (follow output)"), "USB DAC",
                                TR("蓝牙音频", "Bluetooth"), TR("内置声卡", "Built-in") };
        opt_popup_open(SPOP_EQ_TARGET, TR("选择 EQ 作用对象", "EQ Target"), opts, 4, s_eq_target);
        break;
    }
    case R_EQ_PRESET: {
        static BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        const char *opts[BI_EQ_MAX_PRESETS];
        int cur, n = eq_presets(list, &cur);
        if (n <= 0) break;
        if (n > OPT_POPUP_MAX) n = OPT_POPUP_MAX;
        for (int i = 0; i < n; i++) opts[i] = zh ? list[i].name_zh : list[i].name_en;
        opt_popup_open(SPOP_EQ_PRESET, TR("选择 EQ 预设", "EQ Preset"), opts, n, cur);
        break;
    }
    case R_EQ_EDITOR:
        if (bi_settings_ui_available()) sonata_launch_settings_ui("equalizer");
        else ui_toast(TR("SettingsUI 未安装，仅支持快捷预设", "SettingsUI not installed"));
        break;
    case R_ROUTE: {
        const char *opts[4];
        for (int i = 0; i < 4; i++) opts[i] = route_choice_name(i);
        opt_popup_open(SPOP_ROUTE, TR("选择音频输出路由", "Select Audio Output Route"), opts, 4, route_choice());
        break;
    }
    case R_DAC_INFO: {
        UsbLinkState ust;
        usbaudio_link_get_state(&ust);
        if (ust.daemon_alive && ust.connected) {
            flush_settings();
            /* Over a USB page, close the popup instead: returning to it would loop. */
            if (underneath_is_usb()) sound_leave();
            else g_usb_prev_scr = SCR_SOUND;
            open_usb_dac_detail();
        } else {
            ui_toast(TR("当前未接入 USB DAC", "No USB DAC connected"));
        }
        break;
    }
    case R_RELOAD:
        reload_effects();
        break;
    case R_USB_SETUP:
        if (underneath_is_usb()) {
            sound_leave();
            scr = SCR_USB_AUDIO;
        } else if (usbaudio_link_daemon_alive()) {
            flush_settings();
            g_usb_prev_scr = SCR_SOUND;
            g_usb_sel = 0;
            scr = SCR_USB_AUDIO;
        } else if (!g_usb_launching) {
            g_usb_launching = 1;
            g_usb_launch_enter_scr = 1;
            g_usb_prev_scr = SCR_SOUND;
            usbaudio_link_launch_daemon_async();
            ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
        }
        break;
    case R_TUBE_ON: case R_TUBE_MATCH: case R_XF_ON: case R_EQ_ON:
        sound_step(NULL, id, 1, 0);
        break;
    }
}

static void sound_popup_apply(int tag, int idx) {
    if (tag >= SPOP_TUBE_PARAM && tag < SPOP_TUBE_PARAM + ENGINE_TUBE_NPARAM) {
        int i = tag - SPOP_TUBE_PARAM;
        double lo;
        engine_tube_param_range(i, &lo, NULL, NULL);
        tube_param_set(i, lo + tube_pop_step(i) * idx);
        s_dirty = 1;
        return;
    }
    switch (tag) {
    case SPOP_TUBE_PRESET: engine_set_tube_preset(idx); s_dirty = 1; break;
    case SPOP_MULT:      os_ui_set_mult((OsMult)idx); break;
    case SPOP_HEADROOM:  os_ui_set_headroom((OsHeadroomMode)idx); break;
    case SPOP_DSD:       os_ui_set_dsd_mode((OsDsdMode)idx); break;
    case SPOP_RG:        set_rg(idx); break;
    case SPOP_BT_LOUD:   set_bt_loud(idx); break;
    case SPOP_EQ_TARGET: s_eq_target = idx % 4; break;
    case SPOP_EQ_PRESET: {
        BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        int cur, n = eq_presets(list, &cur);
        if (idx >= 0 && idx < n) set_eq_preset(list[idx].id);
        break;
    }
    case SPOP_ROUTE:     set_route(idx); break;
    case SPOP_XF_FCUT:
    case SPOP_XF_FEED: {
        int fcut, feed;
        engine_get_crossfeed_params(&fcut, &feed);
        if (tag == SPOP_XF_FCUT) fcut = XF_FCUT_LO + XF_FCUT_POP * idx;
        else                     feed = XF_FEED_LO + XF_FEED_POP * idx;
        engine_set_crossfeed_params(fcut, feed);
        s_dirty = 1;
        break;
    }
    }
}

/* Y: turn the whole stage off, or bring back what was running before. */
static void sound_bypass(void *user, int stage) {
    (void)user;
    switch (stage) {
    case ST_TUBE:  toggle_tube(); break;
    case ST_XFEED: engine_set_crossfeed(!engine_get_crossfeed()); settings_save(); break;
    case ST_OS:
        if (g_os_out_mode != OS_OUT_OFF) {
            s_os_last = g_os_out_mode;
            os_ui_set_engine(OS_OUT_OFF);
        } else {
            os_ui_set_engine(s_os_last);
        }
        break;
    case ST_LOUD: {
        int rg = (int)engine_get_replaygain_mode(), bt = g_bt_gain_mode;
        if (rg != RG_OFF || bt > 0) {
            s_rg_last = (ReplayGainMode)rg;
            s_bt_last = bt;
            engine_set_replaygain_mode(RG_OFF);
            g_bt_gain_mode = 0;
        } else {
            engine_set_replaygain_mode(s_rg_last);
            g_bt_gain_mode = s_bt_last;
        }
        settings_save();
        sync_bt_master_gain();
        ui_toast(engine_get_replaygain_mode() != RG_OFF || g_bt_gain_mode > 0
                     ? TR("响度处理已恢复", "Loudness restored") : TR("响度处理已旁路", "Loudness bypassed"));
        break;
    }
    case ST_EQ: sound_step(NULL, R_EQ_ON, 1, 0); break;
    }
}

static void sound_reset(void *user, int stage) {
    (void)user;
    if (stage == ST_XFEED) {
        engine_set_crossfeed_params(XF_FCUT_DEF, XF_FEED_DEF);
        s_dirty = 1;
    } else if (stage == ST_EQ) {
        set_eq_preset("flat");
        ui_toast(TR("已重置为平直原声 (Flat)", "Reset EQ to Flat"));
    }
}

static const BuChainOps s_ops = { NULL, sound_build, sound_step, sound_activate, sound_bypass, sound_reset };

/* ============================ painter (Sonata theme) ============================ */
static SDL_Color chain_color(const SonataStyle *st, BuChainColor c) {
    switch (c) {
    case BU_CHAIN_C_CARD:     return st->card;
    case BU_CHAIN_C_CARD_SEL: return st->card_sel;
    case BU_CHAIN_C_PANEL:    return st->bg_alt;
    case BU_CHAIN_C_BORDER:   return st->card_border;
    case BU_CHAIN_C_FOCUS:    return st->focus_ring;
    case BU_CHAIN_C_ACCENT:   return ACCENT;
    case BU_CHAIN_C_MODAL:    return st->modal_bg;
    case BU_CHAIN_C_TEXT:     return WHITE;
    case BU_CHAIN_C_SUB:      return GRAY;
    default:                  return DIM;
    }
}

static void paint_box(void *ctx, int x, int y, int w, int h, BuChainColor f, BuChainColor b, int px) {
    const SonataStyle *st = ctx;
    int rad = S(st->card_radius), pw = S(w), ph = S(h);
    if (rad > ph / 2) rad = ph / 2;
    if (f != BU_CHAIN_C_NONE) {
        SDL_Color c = chain_color(st, f);
        fill_round(S(x), S(y), pw, ph, rad, c.r, c.g, c.b, 255);
    }
    if (b != BU_CHAIN_C_NONE && px > 0) {
        SDL_Color c = chain_color(st, b);
        draw_round_outline(S(x), S(y), pw, ph, rad, px > 1 ? S(px) : 1, c.r, c.g, c.b, 235);
    }
}

static void paint_text(void *ctx, BuChainFont font, const char *s, int x, int y, int w, int h,
                       BuChainAlign align, BuChainColor color, int wrap) {
    const SonataStyle *st = ctx;
    if (!s || !s[0]) return;
    int f = (font == BU_CHAIN_F_BODY) ? F_M : F_S;
    SDL_Color c = chain_color(st, color);
    if (wrap) { draw_text_wrap(f, s, S(x), S(y), S(w), S(h), c); return; }
    int ax = (align == BU_CHAIN_CENTER_ALIGN) ? x + w / 2 : (align == BU_CHAIN_RIGHT_ALIGN ? x + w : x);
    draw_text_vcenter(f, s, S(ax), S(y), S(h), S(w), (int)align, c);
}

/* The page the popup was opened from, frozen under a scrim. */
static void draw_underneath(const SonataStyle *st) {
    if (s_prev_scr >= 0 && s_prev_scr < SCR_COUNT && s_prev_scr != SCR_SOUND && g_screens[s_prev_scr]) {
        opt_popup_mute(1);          /* our own list popup must not be drawn by that page */
        g_screens[s_prev_scr]->draw();
        opt_popup_mute(0);
    } else {
        fill(0, 0, W, H, st->bg.r, st->bg.g, st->bg.b, 255);
    }
    anim = 0;                       /* nothing underneath keeps animating or scrolling */
    anim_slow = 0;
    g_marquee_next_ms = 0;
    fill(0, 0, W, H, st->modal_scrim.r, st->modal_scrim.g, st->modal_scrim.b, st->scrim_alpha);
}

void draw_sound(void) {
    SonataStyle st;
    theme_get_style(&st);
    draw_underneath(&st);

    BuChainPainter p = { &st, paint_box, paint_text };
    bu_chain_draw(&s_chain, &s_ops, &p);

    if (menu_open) return;   /* the menu owns the popup layer then */
    os_ui_modal_draw(&st);
    if (opt_popup_is_open()) opt_popup_draw();
}
void sound_press(int bt) {
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag(), chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) sound_popup_apply(tag, chosen);
        return;
    }
    if (os_ui_modal_open()) { os_ui_modal_press(bt); return; }

    BuChainKey key;
    switch (bt) {
    case BT_UP:    key = BU_CHAIN_UP; break;
    case BT_DOWN:  key = BU_CHAIN_DOWN; break;
    case BT_LEFT:  key = BU_CHAIN_LEFT; break;
    case BT_RIGHT: key = BU_CHAIN_RIGHT; break;
    case BT_L2:    key = BU_CHAIN_BIG_LEFT; break;
    case BT_R2:    key = BU_CHAIN_BIG_RIGHT; break;
    case BT_L1:    key = BU_CHAIN_PREV_STAGE; break;
    case BT_R1:    key = BU_CHAIN_NEXT_STAGE; break;
    case BT_A:     key = BU_CHAIN_ACTIVATE; break;
    case BT_Y:     key = BU_CHAIN_BYPASS; break;
    case BT_X:     key = BU_CHAIN_RESET; break;
    case BT_MENU:
    case BT_B:     key = BU_CHAIN_BACK; break;
    case BT_START:
        reload_effects();
        return;
    default: return;
    }
    if (bu_chain_key(&s_chain, &s_ops, key)) sound_leave();
}

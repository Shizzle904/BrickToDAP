/*
 * SCR_SOUND: every audio setting on one floating signal-chain popup (libbrick_ui bu_chain),
 * drawn over the dimmed page it was opened from.
 * Pages: style (everything that colours the sound), oversampling, loudness, output.
 * The style page holds one "flavour" (tube, tape, vinyl or sampler) with its settings, then EQ,
 * convolver and crossfeed, each of which A opens in place. Audio order: flavour -> crossfeed ->
 * convolver (decoder) -> oversampling -> loudness gain -> global ALSA EQ.
 */
#include "../app_state.h"
#include "os_panels.h"
#include "brick_ipc.h"
#include "bu_chain.h"
#include "bi_sound.h"
#include "crossfeed.h"
#include "ir_list.h"
#include "style_fx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { ST_STYLE, ST_OS, ST_LOUD, ST_OUT, ST_COUNT };

/* the "flavour": one of these at a time */
enum { FL_NONE, FL_TUBE, FL_TAPE, FL_VINYL, FL_SAMPLER, FL_COUNT };

enum {
    R_FLAVOR = 1, R_TUBE_PRESET, R_TUBE_PARAM, /* .. R_TUBE_PARAM + ENGINE_TUBE_NPARAM - 1 */
    R_TUBE_MATCH = R_TUBE_PARAM + ENGINE_TUBE_NPARAM,
    R_XF_HEAD, R_XF_FCUT, R_XF_FEED,
    R_ST_LEVEL, R_ST_OPT1, R_ST_OPT2,
    R_EQ_HEAD, R_IR_HEAD, R_IR_FILE, R_IR_MIX,
    R_OS_ENGINE, R_OS_FILTER, R_OS_MULT, R_OS_AVOID_352K, R_OS_HEADROOM, R_OS_TIER,
    R_RG, R_BT_LOUD,
    R_EQ_TARGET, R_EQ_ON, R_EQ_PRESET, R_EQ_EDITOR,
    R_ROUTE, R_DAC_INFO, R_USB_SETUP, R_RELOAD
};

enum {
    SPOP_TUBE_PRESET = 201, SPOP_MULT, SPOP_HEADROOM, SPOP_DSD, SPOP_RG, SPOP_BT_LOUD,
    SPOP_EQ_TARGET, SPOP_EQ_PRESET, SPOP_ROUTE, SPOP_XF_FCUT, SPOP_XF_FEED,
    SPOP_TUBE_PARAM = 220, /* + parameter index */
    SPOP_FLAVOR = 230, SPOP_IR_FILE
};

static BuChain        s_chain;
static int            s_prev_scr = SCR_GRID;
static int            s_dirty;                 /* stepped values not yet in settings.cfg */
static int            s_eq_target;             /* 0 = follow route, 1 USB, 2 BT, 3 built-in */
static OsOutMode      s_os_last = OS_OUT_PCM;  /* engine restored by Y on the oversampling stage */
static ReplayGainMode s_rg_last = RG_TRACK;    /* restored by Y on the loudness stage */
static int            s_bt_last = 0;
static int            s_open;                  /* head row (R_*_HEAD) that is expanded, 0 = none */
static int            s_focus;                 /* row id under the cursor on the style page */
static int            s_flavor_last = FL_TUBE; /* restored by Y */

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

static void set_open(int head);
static void sound_step(void *user, int id, int dir, int big);

static int flavor(void) {
    int kind;
    if (engine_get_tube()) return FL_TUBE;
    engine_get_style(&kind, NULL, NULL, NULL);
    return kind == STYLE_OFF ? FL_NONE : FL_TAPE + (kind - STYLE_TAPE);
}

static void set_flavor(int f) {
    if (f == FL_TUBE) {
        engine_set_tube(1);                  /* the engine switches the other styles off */
    } else {
        engine_set_tube(0);
        engine_set_style(f == FL_NONE ? STYLE_OFF : STYLE_TAPE + (f - FL_TAPE));
    }
    if (f != FL_NONE) s_flavor_last = f;
    settings_save();
}

static const char *flavor_name(int f) {
    if (f == FL_TUBE) return TR("胆味", "Tube");
    return style_name(f == FL_NONE ? STYLE_OFF : STYLE_TAPE + (f - FL_TAPE), g_ui_lang == LANG_ZH);
}
static void style_step(int which, int dir) {
    int v[3];
    engine_get_style(NULL, &v[0], &v[1], &v[2]);
    v[which] = (v[which] + dir + STYLE_LEVELS) % STYLE_LEVELS;
    engine_set_style_params(v[0], v[1], v[2]);
    s_dirty = 1;
}

/* DSD output takes no decoder effects except crossfeed (audio_decoder.c). */
static int dsd_output(void) {
    EngineAudioInfo ai;
    memset(&ai, 0, sizeof(ai));
    engine_get_audio_info(&ai);
    return ai.os_is_dop || ai.os_is_native_dsd;
}

/* The USB EQ sits in ALSA, behind a DSD stream. Before the first track the mode alone decides: it
 * has already switched that EQ off (apply_usb_audio_route). */
static int eq_dsd_locked(BiEqTarget tgt) {
    if (tgt != BI_EQ_TGT_USB) return 0;
    EngineAudioInfo ai;
    memset(&ai, 0, sizeof(ai));
    engine_get_audio_info(&ai);
    if (ai.os_is_dop || ai.os_is_native_dsd) return 1;
    if (ai.playing_valid) return 0;
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    return os_out_meta(g_os_out_mode)->is_dsd && ust.connected && !ust.sw_vol_fallback;
}

#define DSD_OFF TR("DSD 下不生效", "Off in DSD")

/* ---- impulse responses: <config dir>/ir/ (ir_fx.h) ---- */
#define IR_LIST_MAX OPT_POPUP_MAX
static char s_ir_list[IR_LIST_MAX][IRFX_NAME_MAX];
static int  s_ir_count;
static char s_ir_stat_name[IRFX_NAME_MAX], s_ir_stat[160];

static void ir_scan(void) {
    char dir[600];
    s_ir_count = 0;
    s_ir_stat_name[0] = 0;
    if (bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, NULL, dir, sizeof(dir) - 4) != 0) return;
    strcat(dir, "/" IRFX_SUBDIR);
    s_ir_count = irlist_scan(dir, s_ir_list, IR_LIST_MAX);
}

static int ir_index(const char *name) { return irlist_find(s_ir_list, s_ir_count, name); }
static void ir_choose(int i) {
    if (i < 0 || i >= s_ir_count) return;
    engine_set_ir_file(s_ir_list[i]);
    s_dirty = 1;
}

static void ir_toggle(void) {
    char name[IRFX_NAME_MAX];
    int on = !engine_get_ir();
    engine_get_ir_file(name, sizeof(name));
    if (on && ir_index(name) < 0) {
        ir_scan();
        if (!s_ir_count) ui_toast(TR("请先把 .wav 放进 ir 文件夹", "Put a .wav in the ir folder first"));
        else if (ir_index(name) < 0) ir_choose(0);
    }
    engine_set_ir(on);
    settings_save();
}

/* Length and channels of the chosen file, or why it cannot be used. Opened once per file. */
static const char *ir_status(void) {
    char name[IRFX_NAME_MAX], path[600 + IRFX_NAME_MAX], err[96] = "";
    EngineAudioInfo ai;
    memset(&ai, 0, sizeof(ai));
    engine_get_audio_info(&ai);
    if (!s_ir_count) return TR("把 .wav 放进配置目录的 ir 文件夹", "Put .wav files in the ir folder of the config dir");
    if (ai.playing_valid && ai.src_sample_rate > IRFX_MAX_RATE)
        return TR("当前采样率高于 192k，卷积不生效", "Above 192 kHz: convolver not applied");
    engine_get_ir_file(name, sizeof(name));
    if (!name[0]) return TR("还没有选择文件", "No file chosen");
    if (strcmp(name, s_ir_stat_name)) {
        BiSoundCfg c;
        memset(&c, 0, sizeof(c));
        c.ir_on = 1;
        snprintf(c.ir_file, sizeof(c.ir_file), "%s", name);
        snprintf(s_ir_stat_name, sizeof(s_ir_stat_name), "%s", name);
        IrFx *fx = bi_sound_ir_path(&c, path, sizeof(path)) == 0 ? irfx_open(path, 44100, 1.0f, err, sizeof(err)) : NULL;
        if (fx) {
            double sec;
            int ch;
            irfx_info(fx, &sec, &ch);
            snprintf(s_ir_stat, sizeof(s_ir_stat), TR("%.2f 秒 · %s", "%.2f s · %s"), sec,
                     ch == 1 ? TR("单声道", "mono") : ch == 2 ? TR("立体声", "stereo") : TR("四声道", "4 ch"));
            irfx_close(fx);
        } else {
            snprintf(s_ir_stat, sizeof(s_ir_stat), TR("无法使用: %s", "Cannot use: %s"), err);
        }
    }
    return s_ir_stat;
}

static BuChainRow *add_detail(BuChainView *v, int id, const char *label) {
    BuChainRow *r = add_row(v, id, label);
    r->indent = 1;
    return r;
}

static void head_value(BuChainRow *r, int id, const char *value) {
    SET(r, "%s   %s", value, s_open == id ? TR("收起", "Close") : "\xE2\x80\xBA");
}

static void build_tube_rows(BuChainView *v, int dsd) {
    int match = engine_get_tube_match();
    double p[ENGINE_TUBE_NPARAM];
    engine_get_tube_params(p);
    BuChainRow *r = add_row(v, R_TUBE_PRESET, TR("预设", "Preset"));
    SET(r, "%s", tube_preset_name(engine_get_tube_preset()));
    r->dim = dsd;
    for (int i = 0; i < ENGINE_TUBE_NPARAM && i < 5; i++) {
        r = add_row(v, R_TUBE_PARAM + i, tube_param_name(i));
        tube_param_fmt(i, p[i], r->value, sizeof(r->value));
        r->dim = dsd || (i == 4 && match);
    }
    r = add_row(v, R_TUBE_MATCH, TR("响度补偿 (开启时忽略输出增益)", "Loudness Match (overrides Gain)"));
    SET(r, "%s", match ? TR("自动 (±3 dB)", "Auto (+/-3 dB)") : on_off(0));
    r->dim = dsd;
}

static void build_style(BuChainView *v, int row) {
    int zh = (g_ui_lang == LANG_ZH), f = flavor(), dsd = dsd_output(), eq_on = 0, kind, val[3];
    int ir_on = engine_get_ir(), xf_on = engine_get_crossfeed(), fcut, feed;
    char eq_name[64] = "Flat", ir_name[IRFX_NAME_MAX];
    BiEqTarget tgt = eq_target();
    (void)bi_common_eq_get_summary(tgt, &eq_on, NULL, 0, eq_name, sizeof(eq_name), zh);
    engine_get_crossfeed_params(&fcut, &feed);
    engine_get_ir_file(ir_name, sizeof(ir_name));
    engine_get_style(&kind, &val[0], &val[1], &val[2]);

    int eq_lock = eq_dsd_locked(tgt);
    BuChainRow *r = add_row(v, R_FLAVOR, TR("味道", "Flavour"));
    if (dsd && f != FL_NONE) SET(r, "%s · %s", flavor_name(f), DSD_OFF);
    else                     SET(r, "%s", flavor_name(f));
    r->dim = dsd;
    if (f == FL_TUBE) {
        build_tube_rows(v, dsd);
    } else if (f != FL_NONE) {
        for (int w = 0; w < style_rows(kind); w++) {
            r = add_row(v, R_ST_LEVEL + w, style_label(kind, w, zh));
            SET(r, "%s", style_value(kind, w, val[w], zh));
            r->dim = dsd;
        }
    }

    r = add_row(v, R_EQ_HEAD, TR("均衡器", "Equalizer"));
    head_value(r, R_EQ_HEAD, eq_lock ? DSD_OFF : eq_on ? eq_name : TR("直通", "Bypass"));
    r->dim = eq_lock;
    if (s_open == R_EQ_HEAD) {
        r = add_detail(v, R_EQ_PRESET, TR("预设", "Preset"));
        SET(r, "%s", eq_name);
        r->dim = !eq_on || eq_lock;
        r = add_detail(v, R_EQ_TARGET, TR("作用对象", "Target"));
        if (s_eq_target == 0) SET(r, TR("自动 (%s)", "Auto (%s)"), eq_target_name(tgt));
        else SET(r, "%s", eq_target_name(tgt));
        r = add_detail(v, R_EQ_EDITOR, TR("10 段细调 (SettingsUI)", "10-Band Editor (SettingsUI)"));
        r->kind = BU_CHAIN_ROW_ACTION;
        SET(r, "%s", bi_settings_ui_available() ? TR("按 A 打开  \xE2\x80\xBA", "Press A  \xE2\x80\xBA")
                                                : TR("未安装", "Not Installed"));
    }

    r = add_row(v, R_IR_HEAD, TR("卷积 (IR)", "Convolver (IR)"));
    head_value(r, R_IR_HEAD, dsd && ir_on ? DSD_OFF : on_off(ir_on));
    r->dim = dsd;
    if (s_open == R_IR_HEAD) {
        r = add_detail(v, R_IR_FILE, TR("IR 文件", "IR File"));
        SET(r, "%.70s", ir_name[0] ? ir_name : TR("（没有 .wav）", "(no .wav)"));
        r->dim = dsd || !ir_on;
        r = add_detail(v, R_IR_MIX, TR("混合比例", "Mix"));
        SET(r, "%d %%", engine_get_ir_mix());
        r->dim = dsd || !ir_on;
    }

    r = add_row(v, R_XF_HEAD, TR("串扰馈送", "Crossfeed"));
    head_value(r, R_XF_HEAD, on_off(xf_on));
    if (s_open == R_XF_HEAD) {
        r = add_detail(v, R_XF_FCUT, TR("截止频率", "Cut Frequency"));
        SET(r, "%d Hz", fcut);
        r->dim = !xf_on;
        r = add_detail(v, R_XF_FEED, TR("声道衰减 (越小越强)", "Feed Level (lower = stronger)"));
        SET(r, "%d.%d dB", feed / 10, feed % 10);
        r->dim = !xf_on;
    }

    v->can_reset = 1;
    s_focus = row >= 0 && row < v->row_count ? v->rows[row].id : R_FLAVOR;

    const char *title, *help;
    if (s_focus == R_EQ_HEAD || s_focus == R_EQ_PRESET || s_focus == R_EQ_TARGET || s_focus == R_EQ_EDITOR) {
        title = TR("全局 10 段均衡器", "Global 10-Band EQ");
        help = eq_lock ? TR("切换作用对象可以调整其他输出设备的均衡。", "Change Target to adjust another output's EQ.")
               : os_out_meta(g_os_out_mode)->is_dsd
                   ? TR("USB DAC 走 DSD 时 EQ 会自动旁路。X 重置为平直。", "EQ is bypassed for DSD on a USB DAC. X resets to flat.")
                   : TR("全系统生效，每个输出设备各自保存。X 重置为平直。", "System-wide, saved per output device. X resets to flat.");
    } else if (s_focus == R_IR_HEAD || s_focus == R_IR_FILE || s_focus == R_IR_MIX) {
        title = ir_status();
        help = TR("耳机校正用 100%，空间或染色类用 10–40%。关闭时完全绕过，不加延迟。",
                  "Headphone correction: 100%. Rooms and colour: 10-40%. Off adds nothing, not even delay.");
    } else if (s_focus == R_XF_HEAD || s_focus == R_XF_FCUT || s_focus == R_XF_FEED) {
        title = TR("耳机串扰馈送 (Crossfeed)", "Headphone Crossfeed");
        help = TR("仅耳机使用；双耳录音 / ASMR 和外放时请关闭。听不出变化按 START 重载。",
                  "Headphones only; turn off for binaural audio and speakers. No change heard? START reloads.");
    } else {
        title = flavor_name(f);
        help = f == FL_TUBE    ? TR("电子管味道。调整任一参数即切换为「自定义」。", "Valve colour. Changing a value switches to Custom.")
             : f == FL_TAPE    ? TR("软饱和、低频隆起、高频变柔、轻微抖晃。", "Soft saturation, fuller bass, softer treble, slight wow.")
             : f == FL_VINYL   ? TR("低频合为单声道、高频收敛、转速起伏、底噪和爆豆。", "Mono bass, rounder treble, speed wobble, noise and pops.")
             : f == FL_SAMPLER ? TR("老采样机的颗粒感和高频毛边。", "Grain and images of an early sampler.")
                               : TR("左右键选一种味道；胆味、磁带、黑胶、采样机一次只开一个。", "Left/Right picks one flavour at a time.");
    }
    snprintf(v->help_title, sizeof(v->help_title), "%s", title);
    if (dsd || eq_lock)
        snprintf(v->help, sizeof(v->help), "%s\n%s",
                 eq_lock ? TR("DSD 输出：均衡器、味道、卷积不生效，串扰仍生效。", "DSD output: EQ, flavour and convolver are off; crossfeed works.")
                         : TR("DSD 输出：味道和卷积不生效，串扰仍生效。", "DSD output: flavour and convolver are off; crossfeed works."),
                 help);
    else snprintf(v->help, sizeof(v->help), "%s", help);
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
        r = add_row(v, R_OS_AVOID_352K, TR("避开 352.8k 破音", "Avoid 352.8k Crackle"));
        SET(r, "%s", off ? TR("关 (原生)", "Off (Native)") : os_avoid_352k_label(g_os_avoid_352k, zh));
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
    int cur_id = (row >= 0 && row < v->row_count) ? v->rows[row].id : -1;
    if (row == 0 || off) {
        spec = zh ? om->spec_zh : om->spec_en;
        desc = zh ? om->desc_zh : om->desc_en;
    } else if (cur_id == R_OS_AVOID_352K) {
        spec = TR("策略：仅拦截 352.8k · 其余配置 100% 原版精度", "Policy: Only intercepts 352.8k; all other setups stay bit-original");
        desc = TR("开启后：参考组 44.1k/88.2k/176.4k 改走 48k/96k/192k→384k，风格组锁整数 4x(176.4k)；关闭恢复原版整数倍。",
                  "When on: reference filters go via 48k/96k/192k->384k; character filters cap at integer 4x (176.4k).");
    } else {
        spec = zh ? fm->spec_zh : fm->spec_en;
        desc = zh ? fm->desc_zh : fm->desc_en;
    }
    snprintf(v->help_title, sizeof(v->help_title), "%s", spec);
    /* Caveats come first so a long description can never push them out of the box. */
    const char *notice = os_mult_notice_ex(g_os_out_mode, g_os_mult, g_os_avoid_352k, zh);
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

    static const char *const zh_names[ST_COUNT] = { "风格", "超采样", "响度", "输出" };
    static const char *const en_names[ST_COUNT] = { "Style", "Oversample", "Loudness", "Output" };
    const int states[ST_COUNT] = {
        flavor() != FL_NONE || engine_get_crossfeed() || engine_get_ir() || eq_on,
        g_os_out_mode != OS_OUT_OFF,
        engine_get_replaygain_mode() != RG_OFF || g_bt_gain_mode > 0,
        -1
    };
    v->stage_count = ST_COUNT;
    for (int i = 0; i < ST_COUNT; i++) {
        snprintf(v->stages[i].name, sizeof(v->stages[i].name), "%s", TR(zh_names[i], en_names[i]));
        v->stages[i].state = states[i];
    }

    switch (stage) {
    case ST_STYLE: build_style(v, row); break;
    case ST_OS:    build_os(v, row); break;
    case ST_LOUD:  build_loud(v); break;
    default:       build_out(v); break;
    }

    snprintf(v->title, sizeof(v->title), "%s", TR("音效面板", "Sound Panel"));
    if (have_route)
        snprintf(v->status, sizeof(v->status), TR("当前输出: %s", "Output: %s"), route_name(rst.effective));
    if (stage == ST_STYLE)
        snprintf(v->footer, sizeof(v->footer), "%s",
                 s_open ? TR("L1/R1 切页  A 子菜单  Y 旁路  X 复位  START 重载  B 收起",
                             "L1/R1 Page  A Submenu  Y Bypass  X Reset  START Reload  B Fold")
                        : TR("L1/R1 切页  A 展开/子菜单  Y 旁路  X 复位  START 重载  B 关闭",
                             "L1/R1 Page  A Open  Y Bypass  X Reset  START Reload  B Close"));
    else
        snprintf(v->footer, sizeof(v->footer), "%s%s%s",
                 TR("L1/R1 切页  L2/R2 快切  A 子菜单", "L1/R1 Page  L2/R2 Quick  A Submenu"),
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
    if (en && eq_dsd_locked(tgt)) { ui_toast(TR("DSD 输出中，均衡器锁定直通", "DSD output: EQ stays bypassed")); return; }
    if (bi_common_eq_set_enabled(tgt, en) == 0) {
        sync_builtin_eq_bypass();
        snprintf(msg, sizeof(msg), "%s EQ: %s", eq_target_name(tgt), en ? TR("已开启", "ON") : TR("直通", "Bypass"));
        ui_toast(msg);
    } else {
        ui_toast(TR("更新全局 EQ 状态失败", "Failed to update Global EQ"));
    }
}

static void set_eq_preset(const char *id) {
    if (eq_dsd_locked(eq_target())) { ui_toast(TR("DSD 输出中，均衡器锁定直通", "DSD output: EQ stays bypassed")); return; }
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
    case R_FLAVOR:     set_flavor((flavor() + dir + FL_COUNT) % FL_COUNT); break;
    case R_ST_LEVEL:
    case R_ST_OPT1:
    case R_ST_OPT2:    style_step(id - R_ST_LEVEL, dir); break;
    case R_EQ_HEAD:    sound_step(NULL, R_EQ_ON, dir, big); break;
    case R_IR_HEAD:    ir_toggle(); break;
    case R_IR_FILE: {
        char name[IRFX_NAME_MAX];
        if (!s_ir_count) { ir_scan(); if (!s_ir_count) break; }
        engine_get_ir_file(name, sizeof(name));
        ir_choose((ir_index(name) + dir + s_ir_count) % s_ir_count);
        break;
    }
    case R_IR_MIX:     engine_set_ir_mix(engine_get_ir_mix() + dir * (big ? 20 : 5)); s_dirty = 1; break;
    case R_TUBE_PRESET: {
        int n = ENGINE_TUBE_CUSTOM + 1;
        engine_set_tube_preset((engine_get_tube_preset() + dir + n) % n);
        s_dirty = 1;
        break;
    }
    case R_TUBE_MATCH: engine_set_tube_match(!engine_get_tube_match()); s_dirty = 1; break;
    case R_XF_HEAD:    engine_set_crossfeed(!engine_get_crossfeed()); s_dirty = 1; break;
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
    case R_OS_AVOID_352K:
        if (!os_out_meta(g_os_out_mode)->is_dsd && g_os_out_mode != OS_OUT_OFF)
            os_ui_set_avoid_352k(!g_os_avoid_352k);
        break;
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

/* Expands one group (or none) and keeps the cursor on the head row it belongs to. */
static void set_open(int head) {
    int keep = head ? head : s_open;
    BuChainView v;
    s_open = head;
    if (head == R_IR_HEAD) ir_scan();
    memset(&v, 0, sizeof(v));
    build_style(&v, 0);
    for (int i = 0; i < v.row_count; i++)
        if (v.rows[i].id == keep) s_chain.row[ST_STYLE] = i;
}

static void sound_activate(void *user, int id) {
    (void)user;
    if (id >= R_TUBE_PARAM && id < R_TUBE_MATCH) { open_tube_param_list(id - R_TUBE_PARAM); return; }
    int zh = (g_ui_lang == LANG_ZH);
    switch (id) {
    case R_FLAVOR: {
        const char *opts[FL_COUNT];
        for (int i = 0; i < FL_COUNT; i++) opts[i] = flavor_name(i);
        opt_popup_open(SPOP_FLAVOR, TR("味道", "Flavour"), opts, FL_COUNT, flavor());
        break;
    }
    case R_EQ_HEAD:
    case R_IR_HEAD:
    case R_XF_HEAD: set_open(s_open == id ? 0 : id); break;
    case R_ST_LEVEL:
    case R_ST_OPT1:
    case R_ST_OPT2:
    case R_IR_MIX:  sound_step(NULL, id, 1, 0); break;
    case R_IR_FILE: {
        const char *opts[IR_LIST_MAX];
        char name[IRFX_NAME_MAX];
        ir_scan();
        if (!s_ir_count) { ui_toast(TR("请先把 .wav 放进 ir 文件夹", "Put a .wav in the ir folder first")); break; }
        for (int i = 0; i < s_ir_count; i++) opts[i] = s_ir_list[i];
        engine_get_ir_file(name, sizeof(name));
        int cur = ir_index(name);
        opt_popup_open(SPOP_IR_FILE, TR("选择脉冲响应", "Impulse Response"), opts, s_ir_count, cur < 0 ? 0 : cur);
        break;
    }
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
    case R_OS_AVOID_352K:
        if (!os_out_meta(g_os_out_mode)->is_dsd && g_os_out_mode != OS_OUT_OFF)
            os_ui_set_avoid_352k(!g_os_avoid_352k);
        break;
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
    case R_TUBE_MATCH:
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
    case SPOP_FLAVOR:    set_flavor(idx); break;
    case SPOP_IR_FILE:   ir_choose(idx); break;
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
    case ST_STYLE:                           /* the effect under the cursor */
        if (s_focus == R_EQ_HEAD || s_focus == R_EQ_PRESET || s_focus == R_EQ_TARGET || s_focus == R_EQ_EDITOR) {
            sound_step(NULL, R_EQ_ON, 1, 0);
        } else if (s_focus == R_IR_HEAD || s_focus == R_IR_FILE || s_focus == R_IR_MIX) {
            ir_toggle();
        } else if (s_focus == R_XF_HEAD || s_focus == R_XF_FCUT || s_focus == R_XF_FEED) {
            engine_set_crossfeed(!engine_get_crossfeed());
            settings_save();
        } else {
            int f = flavor();
            if (f != FL_NONE) s_flavor_last = f;
            set_flavor(f != FL_NONE ? FL_NONE : s_flavor_last);
        }
        break;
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
    }
}

/* X: back to the defaults of the group under the cursor. */
static void sound_reset_row(void *user, int stage, int id) {
    (void)user;
    if (stage != ST_STYLE) return;
    if (id == R_EQ_HEAD || id == R_EQ_PRESET || id == R_EQ_TARGET || id == R_EQ_EDITOR) {
        set_eq_preset("flat");
        ui_toast(TR("已重置为平直原声 (Flat)", "Reset EQ to Flat"));
        return;
    }
    if (id == R_IR_HEAD || id == R_IR_FILE || id == R_IR_MIX) {
        engine_set_ir_mix(100);
    } else if (id == R_XF_HEAD || id == R_XF_FCUT || id == R_XF_FEED) {
        engine_set_crossfeed_params(XF_FCUT_DEF, XF_FEED_DEF);
    } else if (flavor() == FL_TUBE) {
        engine_set_tube_preset(2);
        engine_set_tube_match(1);
    } else {
        engine_set_style_params(1, 0, 0);
    }
    s_dirty = 1;
}

static const BuChainOps s_ops = { NULL, sound_build, sound_step, sound_activate, sound_bypass, NULL, sound_reset_row };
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
    if (key == BU_CHAIN_BACK && s_chain.stage == ST_STYLE && s_open) {
        set_open(0);                         /* fold first, the next B closes */
        return;
    }
    if (bu_chain_key(&s_chain, &s_ops, key)) sound_leave();
}

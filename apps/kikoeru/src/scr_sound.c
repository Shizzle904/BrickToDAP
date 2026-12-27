#define _GNU_SOURCE
#include "scr_sound.h"
#include "audio_ipc.h"
#include "bu_chain.h"
#include "crossfeed.h"
#include "engine.h"
#include "ir_list.h"
#include "style_fx.h"
#include "os_engine.h"
#include "platform_brick.h"
#include "scr_hw.h"
#include "sound.h"
#include "tube_h2.h"
#include "ui_bridge.h"
#include "ui_opt_popup.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

enum { ST_STYLE, ST_OS, ST_OUT, ST_COUNT };

/* the "flavour": one of these at a time */
enum { FL_NONE, FL_TUBE, FL_TAPE, FL_VINYL, FL_SAMPLER, FL_COUNT };

enum {
    R_FLAVOR, R_TUBE_PRESET, R_TUBE_PARAM, R_TUBE_PARAM_LAST = R_TUBE_PARAM + BI_SOUND_TUBE_PARAMS - 1, R_TUBE_MATCH,
    R_XF_HEAD, R_XF_FCUT, R_XF_FEED,
    R_ST_LEVEL, R_ST_OPT1, R_ST_OPT2,
    R_EQ_HEAD, R_IR_HEAD, R_IR_FILE, R_IR_MIX,
    R_OS_OUT, R_OS_FILTER, R_OS_MULT, R_OS_AVOID_352K, R_OS_DSD, R_OS_HEADROOM,
    R_EQ_ON, R_EQ_PRESET, R_EQ_NIGHT, R_EQ_EDITOR,
    R_ROUTE, R_BT_LOUD, R_HIRES, R_NATIVE, R_HOTPLUG, R_DAC, R_RELOAD, R_RESTORE
};

#define POP_BASE  300                 /* list popup tag = POP_BASE + row id */
#define SAVE_DELAY_MS 1500

static SoundPanelHost g_h;
static BuChain        g_chain;
static int            g_open;
static int            g_dirty;
static unsigned int   g_save_at, g_now;
static int            g_last_os_out = OS_OUT_PCM;   /* what Y switches back on */
static int            g_last_flavor = FL_TUBE;
static int            g_open_head = -1;             /* R_*_HEAD that is expanded */
static int            g_focus;                      /* row id under the cursor on the style page */
static char           g_ir_list[OPT_POPUP_MAX][IRFX_NAME_MAX];
static int            g_ir_count;

static const int k_scale[BI_SOUND_TUBE_PARAMS] = { 100, 100, 10, 1, 10 };

/* ---------------- items ---------------- */

/* The layered item behind a row, or -1. */
static int row_item(int id) {
    if (id >= R_TUBE_PRESET && id <= R_TUBE_PARAM_LAST) return SND_TUBE_TONE;
    switch (id) {
    case R_FLAVOR:      return SND_STYLE;
    case R_ST_LEVEL:
    case R_ST_OPT1:
    case R_ST_OPT2:     return SND_STYLE_SET;
    case R_IR_HEAD:     return SND_IR_ON;
    case R_IR_FILE:     return SND_IR_FILE;
    case R_IR_MIX:      return SND_IR_MIX;
    case R_EQ_HEAD:     return SND_EQ_ON;
    case R_TUBE_MATCH:  return SND_TUBE_MATCH;
    case R_XF_HEAD:     return SND_XF_ON;
    case R_XF_FCUT:     return SND_XF_FCUT;
    case R_XF_FEED:     return SND_XF_FEED;
    case R_OS_OUT:      return SND_OS_OUT;
    case R_OS_FILTER:   return SND_OS_FILTER;
    case R_OS_MULT:       return SND_OS_MULT;
    case R_OS_AVOID_352K: return SND_OS_AVOID_352K;
    case R_OS_DSD:      return SND_OS_DSD;
    case R_OS_HEADROOM: return SND_OS_HEADROOM;
    case R_BT_LOUD:     return SND_BT_LOUD;
    case R_EQ_ON:       return SND_EQ_ON;
    case R_EQ_PRESET:   return SND_EQ_PRESET;
    default:            return -1;
    }
}

static int pinned_count(void) {
    int n = 0;
    for (int i = 0; i < SND_ITEM_COUNT; i++) n += snd_ovr_has(sound_ovr(), (SndItem)i);
    return n;
}

static const char *on_off(int v) { return v ? TR("开", "On") : TR("关", "Off"); }

static const char *tube_preset_name(int k) {
    switch (k) {
    case 0:  return TR("初始", "Initial");
    case 1:  return TR("极致透明", "Transparent");
    case 2:  return TR("温润胆味", "Warm");
    case 3:  return TR("浓郁胆味", "Rich");
    default: return TR("自定义", "Custom");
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

static void tube_param_text(int i, int v, char *out, size_t n) {
    switch (i) {
    case 0:  snprintf(out, n, "+%.1f dB", v / 100.0); break;
    case 1:  snprintf(out, n, "%.2f %%", v / 100.0); break;
    case 2:  snprintf(out, n, "%.1f dB", v / 10.0); break;
    case 3:  snprintf(out, n, "%d %%", v); break;
    default: snprintf(out, n, "%+.1f dB", v / 10.0); break;
    }
}

/* Parameters in use, whether they come from a preset or are custom. */
static void tube_values(const BiSoundCfg *c, int v[BI_SOUND_TUBE_PARAMS]) {
    if (c->tube_preset == BI_SOUND_TUBE_CUSTOM) { memcpy(v, c->tube_v, sizeof(c->tube_v)); return; }
    TubeParams p;
    tube_preset(c->tube_preset, &p);
    const double d[BI_SOUND_TUBE_PARAMS] = { p.voice_db, p.even_pct, p.knee_db, p.soft_pct, p.output_db };
    for (int i = 0; i < BI_SOUND_TUBE_PARAMS; i++) v[i] = (int)lround(d[i] * k_scale[i]);
}

static const char *bt_loud_name(int m) {
    switch (m) {
    case 1:  return TR("+3 dB (轻度)", "+3 dB (Mild)");
    case 2:  return TR("+6 dB (推荐)", "+6 dB (Boost)");
    case 3:  return TR("+9 dB (强力)", "+9 dB (Strong)");
    default: return TR("关闭", "Off");
    }
}

static const char *eq_name(const char *id) {
    static char nm[64];
    BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
    int zh = ui_lang_is_zh(), n = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, zh);
    snprintf(nm, sizeof(nm), "%s", id[0] ? id : "--");
    for (int i = 0; i < n; i++)
        if (strcmp(list[i].id, id) == 0) snprintf(nm, sizeof(nm), "%s", zh ? list[i].name_zh : list[i].name_en);
    return nm;
}

static int flavor_of(const BiSoundCfg *c) {
    return c->tube_on ? FL_TUBE : c->style ? FL_TAPE + (c->style - STYLE_TAPE) : FL_NONE;
}

static const char *flavor_name(int f) {
    if (f == FL_TUBE) return TR("胆味", "Tube");
    return style_name(f == FL_NONE ? STYLE_OFF : STYLE_TAPE + (f - FL_TAPE), ui_lang_is_zh());
}

static void set_flavor_fields(BiSoundCfg *c, int f) {
    c->tube_on = f == FL_TUBE;
    c->style = f >= FL_TAPE ? STYLE_TAPE + (f - FL_TAPE) : STYLE_OFF;
}

static int *style_field(BiSoundCfg *c, int which) {
    return which == 0 ? &c->style_level : which == 1 ? &c->style_opt1 : &c->style_opt2;
}

/* A layered row's value under some configuration: used for the row and for "system: ..." in the help. */
static void row_text(int id, const BiSoundCfg *c, int eq_on, const char *eq_id, char *out, size_t n) {
    int zh = ui_lang_is_zh();
    if (id >= R_TUBE_PARAM && id <= R_TUBE_PARAM_LAST) {
        int v[BI_SOUND_TUBE_PARAMS];
        tube_values(c, v);
        tube_param_text(id - R_TUBE_PARAM, v[id - R_TUBE_PARAM], out, n);
        return;
    }
    const OsOutMeta *om = os_out_meta((OsOutMode)c->os_out);
    switch (id) {
    case R_FLAVOR:      snprintf(out, n, "%s", flavor_name(flavor_of(c))); break;
    case R_ST_LEVEL:
    case R_ST_OPT1:
    case R_ST_OPT2: {
        BiSoundCfg t = *c;
        int w = id - R_ST_LEVEL;
        snprintf(out, n, "%s", style_value(c->style, w, *style_field(&t, w), zh));
        break;
    }
    case R_IR_HEAD:     snprintf(out, n, "%s", on_off(c->ir_on)); break;
    case R_IR_FILE:     snprintf(out, n, "%.70s", c->ir_file[0] ? c->ir_file : TR("（没有 .wav）", "(no .wav)")); break;
    case R_IR_MIX:      snprintf(out, n, "%d %%", c->ir_mix); break;
    case R_TUBE_PRESET: snprintf(out, n, "%s", tube_preset_name(c->tube_preset)); break;
    case R_TUBE_MATCH:  snprintf(out, n, "%s", c->tube_match ? TR("自动 (±3 dB)", "Auto (+/-3 dB)") : TR("关", "Off")); break;
    case R_XF_HEAD:     snprintf(out, n, "%s", on_off(c->xf_on)); break;
    case R_XF_FCUT:     snprintf(out, n, "%d Hz", c->xf_fcut); break;
    case R_XF_FEED:     snprintf(out, n, "%d.%d dB", c->xf_feed / 10, c->xf_feed % 10); break;
    case R_OS_OUT:      snprintf(out, n, "%s", zh ? om->name_zh : om->name_en); break;
    case R_OS_FILTER: {
        const OsFilterMeta *fm = os_filter_meta(os_normalize_filter_for_out((OsFilter)c->os_filter, (OsOutMode)c->os_out));
        snprintf(out, n, "%s", zh ? fm->name_zh : fm->name_en);
        break;
    }
    case R_OS_MULT:       snprintf(out, n, "%s", os_mult_label((OsMult)c->os_mult, zh)); break;
    case R_OS_AVOID_352K: snprintf(out, n, "%s", os_avoid_352k_label(c->os_avoid_352k, zh)); break;
    case R_OS_DSD:      snprintf(out, n, "%s", os_dsd_mode_label((OsDsdMode)c->os_dsd, zh)); break;
    case R_OS_HEADROOM: snprintf(out, n, "%s", os_headroom_label((OsHeadroomMode)c->os_headroom, zh)); break;
    case R_BT_LOUD:     snprintf(out, n, "%s", bt_loud_name(c->bt_loud)); break;
    case R_EQ_HEAD:     snprintf(out, n, "%s", eq_on ? eq_name(eq_id) : TR("直通", "Bypass")); break;
    case R_EQ_ON:       snprintf(out, n, "%s", eq_on ? TR("开", "On") : TR("直通", "Bypass")); break;
    case R_EQ_PRESET:   snprintf(out, n, "%s", eq_name(eq_id)); break;
    default:            snprintf(out, n, "--"); break;
    }
}

/* ---------------- view ---------------- */

static BuChainRow *add_row(BuChainView *v, int id, const char *label) {
    BuChainRow *r = &v->rows[v->row_count++];
    r->id = id;
    snprintf(r->label, sizeof(r->label), "%s", label);
    return r;
}

static BuChainRow *add_item(BuChainView *v, int id, const char *label, int dim) {
    BuChainRow *r = add_row(v, id, label);
    int on;
    char eq[32];
    sound_eq_state(&on, eq, sizeof(eq), NULL, NULL, 0);
    row_text(id, sound_effective(), on, eq, r->value, sizeof(r->value));
    r->changed = snd_ovr_has(sound_ovr(), (SndItem)row_item(id));
    r->dim = dim;
    return r;
}

static void add_out(BuChainView *v, int id, SoundOutOpt o, const char *label) {
    BuChainRow *r = add_row(v, id, label);
    g_h.out_value(o, r->value, (int)sizeof(r->value));
}

static void help(BuChainView *v, const char *title, const char *text) {
    snprintf(v->help_title, sizeof(v->help_title), "%s", title);
    snprintf(v->help, sizeof(v->help), "%s", text);
}

/* ---------------- impulse responses ---------------- */

static void ir_scan(void) {
    char dir[600];
    g_ir_count = 0;
    if (bi_resolve_asset_path(BI_ASSET_CONFIG_DIR, NULL, dir, sizeof(dir) - 4) != 0) return;
    strcat(dir, "/" IRFX_SUBDIR);
    g_ir_count = irlist_scan(dir, g_ir_list, OPT_POPUP_MAX);
}

/* Length and channels of the chosen file, or why it cannot be used. Opened once per file. */
static const char *ir_status(void) {
    static char seen[IRFX_NAME_MAX], text[160];
    const BiSoundCfg *e = sound_effective();
    if (!g_ir_count) return TR("把 .wav 放进配置目录的 ir 文件夹", "Put .wav files in the ir folder of the config dir");
    if (!e->ir_file[0]) return TR("还没有选择文件", "No file chosen");
    if (strcmp(seen, e->ir_file) != 0) {
        BiSoundCfg c = *e;
        char path[700], err[96] = "";
        c.ir_on = 1;
        snprintf(seen, sizeof(seen), "%s", e->ir_file);
        IrFx *fx = bi_sound_ir_path(&c, path, sizeof(path)) == 0 ? irfx_open(path, 44100, 1.0f, err, sizeof(err)) : NULL;
        if (fx) {
            double sec;
            int ch;
            irfx_info(fx, &sec, &ch);
            snprintf(text, sizeof(text), TR("%.2f 秒 · %s", "%.2f s · %s"), sec,
                     ch == 1 ? TR("单声道", "mono") : ch == 2 ? TR("立体声", "stereo") : TR("四声道", "4 ch"));
            irfx_close(fx);
        } else {
            snprintf(text, sizeof(text), TR("无法使用: %s", "Cannot use: %s"), err);
        }
    }
    return text;
}

static int pinned_range(SndItem a, SndItem b) { return snd_ovr_any(sound_ovr(), a, b); }

/* A group's first row: A opens its details in place, Left/Right switches it on and off. */
static void add_head(BuChainView *v, int id, const char *label, int changed) {
    BuChainRow *r = add_item(v, id, label, 0);
    size_t n = strlen(r->value);
    snprintf(r->value + n, sizeof(r->value) - n, "   %s", g_open_head == id ? TR("收起", "Close") : "\xE2\x80\xBA");
    r->changed = changed;
}

static BuChainRow *add_detail(BuChainView *v, int id, const char *label, int dim) {
    BuChainRow *r = add_item(v, id, label, dim);
    r->indent = 1;
    return r;
}

static int in_eq(int id) { return id == R_EQ_HEAD || id == R_EQ_PRESET || id == R_EQ_NIGHT || id == R_EQ_EDITOR; }
static int in_ir(int id) { return id == R_IR_HEAD || id == R_IR_FILE || id == R_IR_MIX; }
static int in_xf(int id) { return id == R_XF_HEAD || id == R_XF_FCUT || id == R_XF_FEED; }

static void build_style(BuChainView *v, int row) {
    const BiSoundCfg *e = sound_effective();
    int zh = ui_lang_is_zh(), f = flavor_of(e), on, ok = sound_eq_supported();
    sound_eq_state(&on, NULL, 0, NULL, NULL, 0);

    add_item(v, R_FLAVOR, TR("味道", "Flavour"), 0);
    v->rows[0].changed = pinned_range(SND_TUBE_ON, SND_TUBE_ON) || pinned_range(SND_STYLE, SND_STYLE);
    if (f == FL_TUBE) {
        add_item(v, R_TUBE_PRESET, TR("预设", "Preset"), 0);
        for (int i = 0; i < BI_SOUND_TUBE_PARAMS; i++)
            add_item(v, R_TUBE_PARAM + i, tube_param_name(i), i == 4 && e->tube_match);
        add_item(v, R_TUBE_MATCH, TR("响度补偿 (开启时忽略输出增益)", "Loudness Match (overrides Gain)"), 0);
    } else if (f != FL_NONE) {
        for (int w = 0; w < style_rows(e->style); w++)
            add_item(v, R_ST_LEVEL + w, style_label(e->style, w, zh), 0);
    }

    add_head(v, R_EQ_HEAD, TR("均衡器", "Equalizer"), pinned_range(SND_EQ_ON, SND_EQ_PRESET));
    if (sound_eq_dsd()) {   /* the flavour, crossfeed and convolver run before the modulator; the EQ cannot */
        BuChainRow *h = &v->rows[v->row_count - 1];
        snprintf(h->value, sizeof(h->value), "%s   %s", TR("DSD 下不生效", "Off in DSD"),
                 g_open_head == R_EQ_HEAD ? TR("收起", "Close") : "\xE2\x80\xBA");
        h->dim = 1;
    }
    if (g_open_head == R_EQ_HEAD) {
        add_detail(v, R_EQ_PRESET, TR("预设", "Preset"), !ok || !on || sound_eq_dsd());
        BuChainRow *r = add_row(v, R_EQ_NIGHT, TR("暗屏时自动换 EQ", "EQ in Dim Mode"));
        g_h.out_value(SP_OUT_NIGHT_EQ, r->value, (int)sizeof(r->value));
        r->indent = 1;
        r = add_row(v, R_EQ_EDITOR, TR("编辑全局 10 段 EQ (影响所有应用)", "System 10-Band Editor (all apps)"));
        r->kind = BU_CHAIN_ROW_ACTION;
        r->indent = 1;
        snprintf(r->value, sizeof(r->value), "%s", TR("按 A 打开  \xE2\x80\xBA", "Press A  \xE2\x80\xBA"));
    }

    add_head(v, R_IR_HEAD, TR("卷积 (IR)", "Convolver (IR)"), pinned_range(SND_IR_ON, SND_IR_FILE));
    if (g_open_head == R_IR_HEAD) {
        add_detail(v, R_IR_FILE, TR("IR 文件", "IR File"), !e->ir_on);
        add_detail(v, R_IR_MIX, TR("混合比例", "Mix"), !e->ir_on);
    }

    add_head(v, R_XF_HEAD, TR("串扰馈送", "Crossfeed"), pinned_range(SND_XF_ON, SND_XF_FEED));
    if (g_open_head == R_XF_HEAD) {
        add_detail(v, R_XF_FCUT, TR("截止频率", "Cut Frequency"), !e->xf_on);
        add_detail(v, R_XF_FEED, TR("声道衰减 (越小越强)", "Feed Level (lower = stronger)"), !e->xf_on);
    }

    g_focus = row >= 0 && row < v->row_count ? v->rows[row].id : R_FLAVOR;
    if (in_eq(g_focus)) {
        help(v, TR("均衡器", "Equalizer"),
             sound_eq_dsd() ? TR("DSD 输出中：均衡器不生效；味道、串扰和卷积仍然生效。",
                                 "DSD output: EQ is off; flavour, crossfeed and convolver still work.")
             : !ok ? TR("系统里的 EQ 组件还是旧版，暂时不能单独设置。更新 USB 音频组件后即可使用。",
                      "The installed EQ component is too old for per-app settings; update the USB audio service.")
             : os_out_meta((OsOutMode)e->os_out)->is_dsd
                 ? TR("USB DAC 走 DSD 时 EQ 会自动旁路。", "EQ is bypassed for DSD on a USB DAC.")
                 : TR("这里选的预设只影响 Kikoeru，约一秒内生效。", "A preset chosen here only affects Kikoeru, within about a second."));
    } else if (in_ir(g_focus)) {
        help(v, ir_status(), TR("耳机校正用 100%，空间或染色类用 10–40%。关闭时完全绕过，不加延迟。",
                                "Headphone correction: 100%. Rooms and colour: 10-40%. Off adds nothing, not even delay."));
    } else if (in_xf(g_focus)) {
        help(v, TR("耳机串扰馈送 (Crossfeed)", "Headphone Crossfeed"),
             TR("双耳录音 / ASMR 自带空间感，再加串扰会变糊，这类作品建议关闭。外放时也请关闭。",
                "Binaural / ASMR recordings already carry their own space: turn this off for them, and for speakers."));
    } else {
        help(v, flavor_name(f),
             f == FL_TUBE    ? TR("预设和五个参数算同一项，一起独立、一起还原。", "The preset and its five parameters are pinned together.")
             : f == FL_TAPE  ? TR("软饱和、低频隆起、高频变柔、轻微抖晃。", "Soft saturation, fuller bass, softer treble, slight wow.")
             : f == FL_VINYL ? TR("低频合为单声道、高频收敛、转速起伏、底噪和爆豆。", "Mono bass, rounder treble, speed wobble, noise and pops.")
             : f == FL_SAMPLER ? TR("老采样机的颗粒感和高频毛边。", "Grain and images of an early sampler.")
                             : TR("左右键选一种味道；一次只开一个。", "Left/Right picks one flavour at a time."));
    }
}

static void build_stage(int stage, int row, BuChainView *v) {
    const BiSoundCfg *e = sound_effective();
    int zh = ui_lang_is_zh();
    switch (stage) {
    case ST_STYLE:
        build_style(v, row);
        break;
    case ST_OS: {
        AudioLinkState ust;
        audio_ipc_get_state(&ust);
        OsOutMode out = (OsOutMode)e->os_out;
        const OsOutMeta *om = os_out_meta(out);
        const OsFilterMeta *fm = os_filter_meta((OsFilter)e->os_filter);
        int off = out == OS_OUT_OFF, bt = ust.active_route == BI_ROUTE_BT;
        add_item(v, R_OS_OUT, TR("输出引擎", "Output Engine"), bt);
        add_item(v, R_OS_FILTER, TR("前置滤波器", "Pre-Filter"), off || bt);
        if (om->is_dsd) {
            BuChainRow *r = add_item(v, R_OS_DSD, TR("DSD 传输模式", "DSD Transport"), bt);
            if (om->requires_native)
                snprintf(r->value, sizeof(r->value), TR("原生 DSD%d (必选)", "Native DSD%d (required)"), om->dsd_osr);
        } else {
            add_item(v, R_OS_MULT, TR("目标倍率", "PCM Multiplier"), off || bt);
            add_item(v, R_OS_AVOID_352K, TR("避开 352.8k 破音", "Avoid 352.8k Crackle"), off || bt);
            add_item(v, R_OS_HEADROOM, TR("ISP 防削波裕量", "ISP Headroom"), off || bt);
        }
        int by_out = row == 0 || off;
        int cur_id = (row >= 0 && row < v->row_count) ? v->rows[row].id : -1;
        const char *notice = bt ? NULL : os_mult_notice_ex(out, (OsMult)e->os_mult, e->os_avoid_352k, zh);
        help(v, by_out ? (zh ? om->spec_zh : om->spec_en) : (zh ? fm->spec_zh : fm->spec_en), "");
        const char *body = (cur_id == R_OS_AVOID_352K)
                         ? TR("开启后仅在命中 352.8k 时介入：参考组改走 48k/96k/192k→384k，风格组锁整数 4x(176.4k)，其余配置保持原版高精度。",
                              "Only acts when 352.8k would be chosen: reference filters move to 48k/96k/192k->384k; character filters cap at integer 4x (176.4k).")
                         : (by_out ? (zh ? om->desc_zh : om->desc_en) : (zh ? fm->desc_zh : fm->desc_en));
        snprintf(v->help, sizeof(v->help), "%s%s%s%s", notice ? notice : "", notice ? "\n" : "",
                 bt ? TR("蓝牙输出时不做超采样。\n", "Not used on Bluetooth output.\n")
                    : scr_hw_os_underpowered(out, (OsFilter)e->os_filter)
                          ? TR("⚠ 当前 CPU 或息屏省电档位偏低，可能掉帧，可在菜单的电源页调整。\n",
                               "Warning: the CPU or screen-off tier is low for this; see Power in the menu.\n")
                          : "",
                 body);
        break;
    }
    default: {
        AudioLinkState ust;
        audio_ipc_get_state(&ust);
        add_out(v, R_ROUTE, SP_OUT_ROUTE, TR("输出路由 (系统共用)", "Output Route (system)"));
        add_item(v, R_BT_LOUD, TR("蓝牙动态响度", "BT Dynamic Loudness"), !ust.bt_connected);
        add_out(v, R_HIRES, SP_OUT_HIRES, TR("高位深直通", "Hi-Res Bit Depth"));
        add_out(v, R_NATIVE, SP_OUT_NATIVE, TR("采样率策略", "Sample Rate"));
        add_out(v, R_HOTPLUG, SP_OUT_HOTPLUG, TR("热插拔响应", "Hotplug"));
        add_out(v, R_DAC, SP_OUT_DAC, TR("声卡硬件详情", "DAC Details"));
        v->rows[v->row_count - 1].kind = BU_CHAIN_ROW_ACTION;
        BuChainRow *r = add_row(v, R_RELOAD, TR("重载音效", "Reload Effects"));
        r->kind = BU_CHAIN_ROW_ACTION;
        snprintf(r->value, sizeof(r->value), "START");
        r = add_row(v, R_RESTORE, TR("全部还原为全局设置", "Restore All to System"));
        r->kind = BU_CHAIN_ROW_ACTION;
        int n = pinned_count();
        r->dim = n == 0;
        if (n) snprintf(r->value, sizeof(r->value), TR("%d 项独立  \xE2\x80\xBA", "%d pinned  \xE2\x80\xBA"), n);
        else   snprintf(r->value, sizeof(r->value), "%s", TR("已全部跟随", "All follow"));
        help(v, TR("输出", "Output"),
             TR("高位深、采样率和热插拔本来就是 Kikoeru 自己的设置，不受全局影响。",
                "Bit depth, sample rate and hotplug have always been Kikoeru's own settings."));
        break;
    }
    }
}

/* Drops a character that a size limit cut in half. */
static void trim_utf8(char *s) {
    size_t n = strlen(s), k = n;
    while (k > 0 && ((unsigned char)s[k - 1] & 0xC0) == 0x80) k--;
    if (k == 0) return;
    unsigned char c = (unsigned char)s[k - 1];
    size_t need = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : c >= 0xC0 ? 2 : 1;
    if (n - (k - 1) < need) s[k - 1] = 0;
}

static void panel_build(void *u, int stage, int row, BuChainView *v) {
    (void)u;
    const BiSoundCfg *e = sound_effective();
    const SndOvr *o = sound_ovr();
    int eq_on;
    sound_eq_state(&eq_on, NULL, 0, NULL, NULL, 0);
    const struct { const char *name; int state, changed; } st[ST_COUNT] = {
        { TR("风格", "Style"), flavor_of(e) != FL_NONE || e->xf_on || e->ir_on || eq_on,
          snd_ovr_any(o, SND_TUBE_ON, SND_XF_FEED) || snd_ovr_any(o, SND_STYLE, SND_EQ_PRESET) },
        { TR("超采样", "OS"),      e->os_out != OS_OUT_OFF, snd_ovr_any(o, SND_OS_OUT, SND_OS_HEADROOM) },
        { TR("输出", "Output"),    -1,         snd_ovr_has(o, SND_BT_LOUD) },
    };
    v->stage_count = ST_COUNT;
    for (int i = 0; i < ST_COUNT; i++) {
        snprintf(v->stages[i].name, sizeof(v->stages[i].name), "%s", st[i].name);
        v->stages[i].state = st[i].state;
        v->stages[i].changed = st[i].changed;
    }
    snprintf(v->title, sizeof(v->title), "%s", TR("Kikoeru 音效", "Kikoeru Sound"));
    int n = pinned_count();
    if (n) snprintf(v->status, sizeof(v->status), TR("%d 项独立设置，其余跟随全局", "%d pinned, the rest follow the system"), n);
    else   snprintf(v->status, sizeof(v->status), "%s", TR("全部跟随全局设置", "Everything follows the system"));

    build_stage(stage, row, v);
    v->can_reset = 1;

    /* A focused layered row says where its value comes from. */
    if (row >= 0 && row < v->row_count && row_item(v->rows[row].id) >= 0) {
        int id = v->rows[row].id, sys_on;
        char sys_id[32], val[80], body[sizeof(v->help)];
        sound_eq_state(NULL, NULL, 0, &sys_on, sys_id, sizeof(sys_id));
        BiSoundCfg sys = *sound_system();
        if (id >= R_ST_LEVEL && id <= R_ST_OPT2) sys.style = sound_effective()->style;   /* same wording */
        row_text(id, &sys, sys_on, sys_id, val, sizeof(val));
        if (id == R_EQ_HEAD) snprintf(val, sizeof(val), "%s", sys_on ? eq_name(sys_id) : TR("直通", "Bypass"));
        snprintf(body, sizeof(body), "%s", v->help);
        snprintf(v->help, sizeof(v->help),
                 v->rows[row].changed ? TR("仅 Kikoeru 使用此值；全局为「%s」，按 X 还原。\n%.380s",
                                           "Kikoeru only; system value: %s. X restores it.\n%.380s")
                                      : TR("正在跟随全局「%s」，改动后只对 Kikoeru 生效。\n%.380s",
                                           "Following the system (%s). Changes apply to Kikoeru only.\n%.380s"),
                 val, body);
    }
    trim_utf8(v->help);
    snprintf(v->footer, sizeof(v->footer), "%s",
             g_open_head >= 0 && stage == ST_STYLE
                 ? TR("L1/R1 切页   左右 调整   A 列表   X 还原此项   Y 开关   B 收起",
                      "L1/R1 Page   L/R Adjust   A List   X Restore   Y On/Off   B Fold")
                 : TR("L1/R1 切页   左右 调整   A 展开/列表   X 还原此项   Y 开关   B 关闭",
                      "L1/R1 Page   L/R Adjust   A Open/List   X Restore   Y On/Off   B Close"));
}

/* ---------------- edits ---------------- */

static void edited(void) {
    g_dirty = 1;
    g_save_at = g_now + SAVE_DELAY_MS;
    g_h.apply();
}

static void pin(SndItem it, const BiSoundCfg *c) {
    snd_ovr_pin(sound_ovr(), it, c);
    edited();
}

static int wrap(int v, int d, int n) { return (v + d + n) % n; }
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int eq_ready(void) {
    if (sound_eq_supported()) return 1;
    g_h.toast(TR("EQ 组件需要更新后才能单独设置", "Update the EQ component first"));
    return 0;
}

static void set_eq_preset(const char *id) {
    int on;
    sound_eq_state(&on, NULL, 0, NULL, NULL, 0);
    snd_ovr_pin_eq_preset(sound_ovr(), id);
    if (!on) snd_ovr_pin_eq_on(sound_ovr(), 1);      /* choosing a preset means wanting to hear it */
    edited();
}

static void tube_param_bounds(int i, int *lo, int *hi, int *step) {
    double l, h, s;
    tube_param_range(i, &l, &h, &s);
    *lo = (int)lround(l * k_scale[i]);
    *hi = (int)lround(h * k_scale[i]);
    *step = (int)lround(s * k_scale[i]);
}

static void set_tube_param(int i, int val) {
    BiSoundCfg c = *sound_effective();
    int v[BI_SOUND_TUBE_PARAMS], lo, hi, st;
    tube_values(&c, v);
    tube_param_bounds(i, &lo, &hi, &st);
    v[i] = clampi(val, lo, hi);
    memcpy(c.tube_v, v, sizeof(v));
    c.tube_preset = BI_SOUND_TUBE_CUSTOM;
    pin(SND_TUBE_TONE, &c);
}

/* What an "on/off, list or number" row becomes; 0 = the row needs its own handling. */
static int set_simple(int id, int val) {
    BiSoundCfg c = *sound_effective();
    switch (id) {
    case R_FLAVOR:
        if (flavor_of(&c) != FL_NONE) g_last_flavor = flavor_of(&c);
        set_flavor_fields(&c, val);
        snd_ovr_pin(sound_ovr(), SND_TUBE_ON, &c);   /* both sides, so neither follows into a clash */
        break;
    case R_ST_LEVEL:    c.style_level = val; break;
    case R_ST_OPT1:     c.style_opt1 = val; break;
    case R_ST_OPT2:     c.style_opt2 = val; break;
    case R_IR_HEAD:     c.ir_on = val; break;
    case R_IR_MIX:      c.ir_mix = clampi(val, 0, 100); break;
    case R_TUBE_PRESET: c.tube_preset = val; break;
    case R_TUBE_MATCH:  c.tube_match = val; break;
    case R_XF_HEAD:     c.xf_on = val; break;
    case R_XF_FCUT:     c.xf_fcut = xf_clamp_fcut(val); break;
    case R_XF_FEED:     c.xf_feed = xf_clamp_feed(val); break;
    case R_OS_MULT:       c.os_mult = val; break;
    case R_OS_AVOID_352K: c.os_avoid_352k = val; break;
    case R_OS_DSD:        c.os_dsd = val; break;
    case R_OS_HEADROOM:   c.os_headroom = val; break;
    case R_BT_LOUD:       c.bt_loud = val; break;
    default:              return 0;
    }
    pin((SndItem)row_item(id), &c);
    const char *notice = id == R_OS_MULT ? os_mult_notice_ex((OsOutMode)c.os_out, (OsMult)val, c.os_avoid_352k, ui_lang_is_zh()) : NULL;
    if (notice) g_h.toast(notice);
    return 1;
}

static int row_choices(int id, int *cur) {
    const BiSoundCfg *e = sound_effective();
    switch (id) {
    case R_FLAVOR:      *cur = flavor_of(e);   return FL_COUNT;
    case R_ST_LEVEL:    *cur = e->style_level; return STYLE_LEVELS;
    case R_ST_OPT1:     *cur = e->style_opt1;  return STYLE_LEVELS;
    case R_ST_OPT2:     *cur = e->style_opt2;  return STYLE_LEVELS;
    case R_IR_HEAD:     *cur = e->ir_on;       return 2;
    case R_TUBE_PRESET: *cur = e->tube_preset; return BI_SOUND_TUBE_CUSTOM + 1;
    case R_TUBE_MATCH:  *cur = e->tube_match;  return 2;
    case R_XF_HEAD:     *cur = e->xf_on;       return 2;
    case R_OS_MULT:       *cur = e->os_mult;       return OS_MULT_COUNT;
    case R_OS_AVOID_352K: *cur = e->os_avoid_352k; return 2;
    case R_OS_DSD:      *cur = e->os_dsd;      return OS_DSD_MODE_COUNT;
    case R_OS_HEADROOM: *cur = e->os_headroom; return OS_HR_COUNT;
    case R_BT_LOUD:     *cur = e->bt_loud;     return 4;
    default:            return 0;
    }
}

static int dsd_mode_fixed(void) {
    if (!os_out_meta((OsOutMode)sound_effective()->os_out)->requires_native) return 0;
    g_h.toast(TR("DSD256 只能走原生直通", "DSD256 needs native transport"));
    return 1;
}

static void choose_ir(int i) {
    BiSoundCfg c = *sound_effective();
    if (i < 0 || i >= g_ir_count) return;
    snprintf(c.ir_file, sizeof(c.ir_file), "%s", g_ir_list[i]);
    pin(SND_IR_FILE, &c);
}

/* Switching on without a usable choice takes the first file in the folder. */
static void toggle_ir(void) {
    const BiSoundCfg *e = sound_effective();
    int on = !e->ir_on;
    if (on) {
        ir_scan();
        if (!g_ir_count) g_h.toast(TR("请先把 .wav 放进 ir 文件夹", "Put a .wav in the ir folder first"));
        else if (irlist_find(g_ir_list, g_ir_count, sound_effective()->ir_file) < 0) choose_ir(0);
    }
    set_simple(R_IR_HEAD, on);
}

static int out_opt(int id) {
    switch (id) {
    case R_ROUTE:    return SP_OUT_ROUTE;
    case R_HIRES:    return SP_OUT_HIRES;
    case R_NATIVE:   return SP_OUT_NATIVE;
    case R_HOTPLUG:  return SP_OUT_HOTPLUG;
    case R_DAC:      return SP_OUT_DAC;
    case R_EQ_NIGHT: return SP_OUT_NIGHT_EQ;
    default:         return -1;
    }
}

static void panel_step(void *u, int id, int dir, int big);

static void panel_step(void *u, int id, int dir, int big) {
    (void)u;
    const BiSoundCfg *e = sound_effective();
    int cur, n = row_choices(id, &cur), oo = out_opt(id);
    if (id == R_OS_DSD && dsd_mode_fixed()) return;
    if (id == R_IR_HEAD) { toggle_ir(); return; }
    if (id == R_EQ_HEAD) { panel_step(NULL, R_EQ_ON, dir, big); return; }
    if (id == R_IR_FILE) {
        ir_scan();
        if (g_ir_count) choose_ir(wrap(irlist_find(g_ir_list, g_ir_count, e->ir_file), dir, g_ir_count));
        return;
    }
    if (id == R_IR_MIX) { set_simple(id, e->ir_mix + dir * (big ? 20 : 5)); return; }
    if (n) { set_simple(id, wrap(cur, dir, n)); return; }
    if (oo >= 0) { g_h.out_step((SoundOutOpt)oo, dir); return; }
    if (id >= R_TUBE_PARAM && id <= R_TUBE_PARAM_LAST) {
        int v[BI_SOUND_TUBE_PARAMS], lo, hi, st, i = id - R_TUBE_PARAM;
        tube_values(e, v);
        tube_param_bounds(i, &lo, &hi, &st);
        set_tube_param(i, v[i] + dir * st * (big ? 5 : 1));
    } else if (id == R_XF_FCUT) {
        set_simple(id, e->xf_fcut + dir * (big ? 100 : 10));
    } else if (id == R_XF_FEED) {
        set_simple(id, e->xf_feed + dir * (big ? 10 : 1));
    } else if (id == R_OS_OUT || id == R_OS_FILTER) {
        scr_hw_os_step(id == R_OS_FILTER, dir);
    } else if (id == R_EQ_ON) {
        if (!eq_ready()) return;
        int on;
        sound_eq_state(&on, NULL, 0, NULL, NULL, 0);
        snd_ovr_pin_eq_on(sound_ovr(), !on);
        edited();
    } else if (id == R_EQ_PRESET) {
        if (!eq_ready()) return;
        BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        char id_now[32];
        int cnt = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, ui_lang_is_zh()), k = 0;
        sound_eq_state(NULL, id_now, sizeof(id_now), NULL, NULL, 0);
        while (k < cnt && strcmp(list[k].id, id_now) != 0) k++;
        if (cnt > 0) set_eq_preset(list[k < cnt ? wrap(k, dir, cnt) : 0].id);
    }
}

/* Evenly spaced values for the list popup of a numeric row. */
static int number_list(int id, int *lo, int *step, int *cur) {
    const BiSoundCfg *e = sound_effective();
    static const int st[BI_SOUND_TUBE_PARAMS] = { 10, 10, 5, 5, 10 };
    int hi;
    if (id == R_XF_FCUT)      { *lo = XF_FCUT_MIN; hi = XF_FCUT_MAX; *step = 100; *cur = e->xf_fcut; }
    else if (id == R_XF_FEED) { *lo = XF_FEED_MIN; hi = XF_FEED_MAX; *step = 5;   *cur = e->xf_feed; }
    else if (id >= R_TUBE_PARAM && id <= R_TUBE_PARAM_LAST) {
        int v[BI_SOUND_TUBE_PARAMS], i = id - R_TUBE_PARAM, s;
        tube_values(e, v);
        tube_param_bounds(i, lo, &hi, &s);
        *step = st[i];
        *cur = v[i];
    } else return 0;
    int n = (hi - *lo) / *step + 1;
    return n > OPT_POPUP_MAX ? OPT_POPUP_MAX : n;
}

static const char *row_label(int id) {
    static BuChainView v;
    memset(&v, 0, sizeof(v));
    build_stage(g_chain.stage, 0, &v);
    for (int i = 0; i < v.row_count; i++)
        if (v.rows[i].id == id) return v.rows[i].label;
    return "";
}

static void open_list(int id) {
    static char text[OPT_POPUP_MAX][80];
    const char *opts[OPT_POPUP_MAX];
    BiSoundCfg c = *sound_effective();
    int cur = 0, n = row_choices(id, &cur), lo, step, val;
    for (int i = 0; i < OPT_POPUP_MAX; i++) opts[i] = text[i];
    if (id == R_FLAVOR) {
        for (int i = 0; i < n; i++) snprintf(text[i], sizeof(text[i]), "%s", flavor_name(i));
    } else if (n && id >= R_ST_LEVEL && id <= R_ST_OPT2) {
        for (int i = 0; i < n; i++)
            snprintf(text[i], sizeof(text[i]), "%s", style_value(c.style, id - R_ST_LEVEL, i, ui_lang_is_zh()));
    } else if (id == R_IR_FILE) {
        ir_scan();
        n = g_ir_count;
        if (!n) g_h.toast(TR("请先把 .wav 放进 ir 文件夹", "Put a .wav in the ir folder first"));
        for (int i = 0; i < n; i++) opts[i] = g_ir_list[i];
        cur = irlist_find(g_ir_list, g_ir_count, c.ir_file);
        if (cur < 0) cur = 0;
    } else if (n) {
        for (int i = 0; i < n; i++) {
            c.tube_preset = c.tube_match = c.xf_on = c.os_mult = c.os_avoid_352k = c.os_dsd = c.os_headroom = c.bt_loud = i;
            row_text(id, &c, 0, "", text[i], sizeof(text[i]));
        }
    } else if (id == R_EQ_PRESET) {
        BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        char now[32];
        int zh = ui_lang_is_zh();
        n = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, zh);
        sound_eq_state(NULL, now, sizeof(now), NULL, NULL, 0);
        for (int i = 0; i < n; i++) {
            snprintf(text[i], sizeof(text[i]), "%s", zh ? list[i].name_zh : list[i].name_en);
            if (strcmp(list[i].id, now) == 0) cur = i;
        }
    } else if ((n = number_list(id, &lo, &step, &val)) > 0) {
        for (int i = 0; i < n; i++) {
            c.xf_fcut = c.xf_feed = lo + i * step;
            if (id >= R_TUBE_PARAM && id <= R_TUBE_PARAM_LAST) {
                c.tube_preset = BI_SOUND_TUBE_CUSTOM;
                c.tube_v[id - R_TUBE_PARAM] = lo + i * step;
            }
            row_text(id, &c, 0, "", text[i], sizeof(text[i]));
        }
        cur = clampi((val - lo + step / 2) / step, 0, n - 1);
    }
    if (n > 0) opt_popup_open(POP_BASE + id, row_label(id), opts, n, cur);
}

static void restore_all(void) {
    if (!pinned_count()) return;
    for (int i = 0; i < SND_ITEM_COUNT; i++) snd_ovr_clear(sound_ovr(), (SndItem)i);
    edited();
    g_h.toast(TR("已全部还原为全局设置", "Everything follows the system again"));
}

/* Expands one group (or none) and keeps the cursor on the head row it belongs to. */
static void set_open(int head) {
    static BuChainView v;
    int keep = head >= 0 ? head : g_open_head;
    g_open_head = head;
    if (head == R_IR_HEAD) ir_scan();
    memset(&v, 0, sizeof(v));
    build_style(&v, 0);
    for (int i = 0; i < v.row_count; i++)
        if (v.rows[i].id == keep) g_chain.row[ST_STYLE] = i;
}

static void panel_activate(void *u, int id) {
    (void)u;
    int cur, oo = out_opt(id);
    if (oo >= 0) { g_h.out_activate((SoundOutOpt)oo); return; }
    if (id == R_OS_DSD && dsd_mode_fixed()) return;
    switch (id) {
    case R_OS_OUT:    scr_hw_os_pick(0); return;
    case R_OS_FILTER: scr_hw_os_pick(1); return;
    case R_EQ_HEAD:
    case R_IR_HEAD:
    case R_XF_HEAD:   set_open(g_open_head == id ? -1 : id); return;
    case R_EQ_ON:     panel_step(NULL, id, 1, 0); return;
    case R_EQ_EDITOR: g_h.open_eq_editor(); return;
    case R_RELOAD:    g_h.reload(); return;
    case R_RESTORE: {
        const char *opts[2] = { TR("取消", "Cancel"), TR("全部还原", "Restore all") };
        if (pinned_count()) opt_popup_open(POP_BASE + id, TR("清除 Kikoeru 的全部独立音效？", "Drop all Kikoeru overrides?"), opts, 2, 0);
        return;
    }
    default: break;
    }
    if (id == R_EQ_PRESET && !eq_ready()) return;
    if (id == R_IR_MIX) { panel_step(NULL, id, 1, 0); return; }
    if (row_choices(id, &cur) == 2) panel_step(NULL, id, 1, 0);     /* on/off: just flip it */
    else open_list(id);
}

int scr_sound_popup_result(int tag, int picked) {
    int id = tag - POP_BASE, cur, lo, step, val;
    if (id < 0 || id > R_RESTORE) return 0;
    if (picked < 0) return 1;
    if (id == R_RESTORE) {
        if (picked == 1) restore_all();
    } else if (id == R_EQ_PRESET) {
        BiEqPresetSummary list[BI_EQ_MAX_PRESETS];
        int n = bi_common_eq_list_presets(list, BI_EQ_MAX_PRESETS, ui_lang_is_zh());
        if (picked < n) set_eq_preset(list[picked].id);
    } else if (id == R_IR_FILE) {
        choose_ir(picked);
    } else if (row_choices(id, &cur)) {
        set_simple(id, picked);
    } else if (number_list(id, &lo, &step, &val)) {
        if (id == R_XF_FCUT || id == R_XF_FEED) set_simple(id, lo + picked * step);
        else set_tube_param(id - R_TUBE_PARAM, lo + picked * step);
    }
    return 1;
}

static void panel_bypass(void *u, int stage) {
    (void)u;
    const BiSoundCfg *e = sound_effective();
    if (stage == ST_STYLE) {                     /* the effect under the cursor */
        if (in_eq(g_focus)) panel_step(NULL, R_EQ_ON, 1, 0);
        else if (in_ir(g_focus)) toggle_ir();
        else if (in_xf(g_focus)) set_simple(R_XF_HEAD, !e->xf_on);
        else {
            int f = flavor_of(e);
            set_simple(R_FLAVOR, f != FL_NONE ? FL_NONE : g_last_flavor);
        }
    }
    else if (stage == ST_OS) {
        BiSoundCfg c = *e;
        if (e->os_out != OS_OUT_OFF) g_last_os_out = e->os_out;
        c.os_out = e->os_out != OS_OUT_OFF ? OS_OUT_OFF : g_last_os_out;
        pin(SND_OS_OUT, &c);
    }
}

static void panel_reset_row(void *u, int stage, int id) {
    (void)u; (void)stage;
    int it = row_item(id);
    if (id == R_RESTORE) { panel_activate(NULL, id); return; }
    if (it < 0) {
        g_h.toast(TR("这一项没有全局值", "This row has no system value"));
        return;
    }
    /* a head row or the flavour stands for two items */
    int other = id == R_FLAVOR ? SND_TUBE_ON : id == R_EQ_HEAD ? SND_EQ_PRESET : it;
    if (!snd_ovr_has(sound_ovr(), (SndItem)it) && !snd_ovr_has(sound_ovr(), (SndItem)other)) {
        g_h.toast(TR("这一项已在跟随全局", "Already following the system"));
        return;
    }
    snd_ovr_clear(sound_ovr(), (SndItem)it);
    snd_ovr_clear(sound_ovr(), (SndItem)other);
    edited();
    g_h.toast(TR("已还原为全局设置", "Restored to the system value"));
}

static const BuChainOps k_ops = { NULL, panel_build, panel_step, panel_activate, panel_bypass, NULL, panel_reset_row };

/* ---------------- screen ---------------- */

void scr_sound_init(const SoundPanelHost *host) { g_h = *host; }

void scr_sound_open(void) {
    g_open = 1;
    ir_scan();
    sound_eq_recheck();
    audio_ipc_poll(1);
    engine_set_tuning(1);
}

void scr_sound_close(void) {
    if (g_open) engine_set_tuning(0);
    g_open = 0;
    if (g_dirty) g_h.save();
    g_dirty = 0;
}

int scr_sound_is_open(void) { return g_open; }

void scr_sound_tick(unsigned int now_ms) {
    g_now = now_ms;
    if (g_dirty && (int)(now_ms - g_save_at) >= 0) {
        g_dirty = 0;
        g_h.save();
    }
}

void scr_sound_key(int bt) {
    BuChainKey k;
    if (scr_hw_has_modal()) {
        if (bt >= BT_UP && bt <= BT_RIGHT) scr_hw_handle_dir(bt);
        else scr_hw_handle_press(bt);
        return;
    }
    switch (bt) {
    case BT_UP:    k = BU_CHAIN_UP; break;
    case BT_DOWN:  k = BU_CHAIN_DOWN; break;
    case BT_LEFT:  k = BU_CHAIN_LEFT; break;
    case BT_RIGHT: k = BU_CHAIN_RIGHT; break;
    case BT_L2:    k = BU_CHAIN_BIG_LEFT; break;
    case BT_R2:    k = BU_CHAIN_BIG_RIGHT; break;
    case BT_L1:    k = BU_CHAIN_PREV_STAGE; break;
    case BT_R1:    k = BU_CHAIN_NEXT_STAGE; break;
    case BT_A:     k = BU_CHAIN_ACTIVATE; break;
    case BT_X:     k = BU_CHAIN_RESET; break;
    case BT_Y:     k = BU_CHAIN_BYPASS; break;
    case BT_START: g_h.reload(); return;
    case BT_B: case BT_MENU: case BT_SOUND: k = BU_CHAIN_BACK; break;
    default: return;
    }
    if (k == BU_CHAIN_BACK && g_chain.stage == ST_STYLE && g_open_head >= 0) {
        set_open(-1);                            /* fold first, the next B closes */
        return;
    }
    if (bu_chain_key(&g_chain, &k_ops, k)) scr_sound_close();
}

static KikoeruStyle g_style;

static SDL_Color color(BuChainColor c) {
    switch (c) {
    case BU_CHAIN_C_CARD:     return g_style.card;
    case BU_CHAIN_C_CARD_SEL: return g_style.card_sel;
    case BU_CHAIN_C_PANEL:    return g_style.bg_alt;
    case BU_CHAIN_C_BORDER:   return g_style.card_border;
    case BU_CHAIN_C_FOCUS:    return g_style.focus_ring;
    case BU_CHAIN_C_ACCENT:   return g_style.accent;
    case BU_CHAIN_C_TEXT:     return g_style.text;
    case BU_CHAIN_C_SUB:      return g_style.text_dim;
    case BU_CHAIN_C_MODAL:    return g_style.modal_bg;
    default:                  return g_style.text_muted;
    }
}

static void paint_box(void *ctx, int x, int y, int w, int h, BuChainColor fill, BuChainColor border, int px) {
    (void)ctx;
    int r = fill == BU_CHAIN_C_MODAL ? g_style.panel_radius : (h < 24 ? 3 : 10);
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (fill != BU_CHAIN_C_NONE) ui_fill_round(x, y, w, h, r, color(fill));
    if (border != BU_CHAIN_C_NONE && px > 0) ui_round_outline(x, y, w, h, r, px, color(border));
}

static void paint_text(void *ctx, BuChainFont font, const char *s, int x, int y, int w, int h,
                       BuChainAlign align, BuChainColor col, int wrap_text) {
    (void)ctx;
    if (!s || !s[0]) return;
    int f = font == BU_CHAIN_F_BODY ? F_S : F_XS;
    if (wrap_text) { ui_draw_text_wrap(f, s, x, y, w, h, color(col)); return; }
    int ax = align == BU_CHAIN_LEFT_ALIGN ? x : align == BU_CHAIN_CENTER_ALIGN ? x + w / 2 : x + w;
    int al = align == BU_CHAIN_LEFT_ALIGN ? ALIGN_LEFT : align == BU_CHAIN_CENTER_ALIGN ? ALIGN_CENTER : ALIGN_RIGHT;
    ui_draw_text(f, s, ax, y + (h - ui_font_height(f)) / 2, w, al, color(col));
}

void scr_sound_draw(void) {
    static const BuChainPainter p = { NULL, paint_box, paint_text };
    if (!g_open) return;
    ui_get_style(&g_style);
    SDL_Color scrim = g_style.modal_scrim;
    scrim.a = 165;
    ui_fill(0, 0, 1024, 768, scrim);
    bu_chain_draw(&g_chain, &k_ops, &p);
    scr_hw_draw_modal();
}

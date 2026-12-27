#define _GNU_SOURCE
#include "panel.h"
#include "bu_chain.h"
#include "brick_ipc.h"
#include "brick_ui.h"
#include "crossfeed.h"
#include "engine.h"
#include "os_engine.h"
#include "snd_ovr.h"
#include "tube_h2.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CFG_FILE "dac.cfg"
#define EQ_FILE  "/tmp/usbeq_app_dac.bin"

enum { ST_TUBE, ST_XF, ST_OS, ST_EQ, ST_OUT, ST_COUNT };
enum { R_ROUTE = SND_ITEM_COUNT, R_RESTORE };        /* other row ids are SndItem values */

static SndOvr     s_ovr;
static BiSoundCfg s_sys, s_eff;
static long long  s_stamp;
static BuChain    s_chain;
static int        s_open, s_dirty, s_eq_live;
static BiEqShm    s_eq_last;
static DacCfg    *s_cfg;

/* ---------------- settings ---------------- */

static void eq_apply(void) {
    int force = snd_ovr_has(&s_ovr, SND_EQ_ON) ? s_ovr.eq_on : -1;
    const char *preset = snd_ovr_has(&s_ovr, SND_EQ_PRESET) ? s_ovr.eq_preset : "";
    BiEqShm b;
    if ((force < 0 && !preset[0]) || bi_common_eq_compose(bi_common_eq_active_target(), force, preset, &b) != 0) {
        if (s_eq_live) unlink(EQ_FILE);
        s_eq_live = 0;
        return;
    }
    b.version = 0;
    if (s_eq_live && memcmp(&b, &s_eq_last, sizeof(b)) == 0) return;
    if (bi_eq_shm_write(EQ_FILE, &b, 0) == 0) { s_eq_last = b; s_eq_live = 1; }
}

static void apply(void) {
    BiSoundCfg e;
    snd_ovr_effective(&s_ovr, &s_sys, &e);
    /* DSD output is not available here: such a setting plays as PCM oversampling. */
    if (e.os_out != OS_OUT_OFF) e.os_out = OS_OUT_PCM;
    e.os_filter = (int)os_normalize_filter_for_out((OsFilter)e.os_filter, OS_OUT_PCM);
    if (memcmp(&e, &s_eff, sizeof(e)) != 0) { s_eff = e; engine_set_sound(&e); }
    eq_apply();
}

void panel_init(DacCfg *cfg) {
    s_cfg = cfg;
    snd_ovr_init(&s_ovr);
    FILE *f = fopen(CFG_FILE, "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            if (snd_ovr_parse_line(&s_ovr, line)) continue;
            sscanf(line, "mode=%d", &cfg->mode);
            sscanf(line, "rate=%d", &cfg->rate);
            sscanf(line, "bits=%d", &cfg->bits);
            sscanf(line, "keys=%d", &cfg->keys);
            sscanf(line, "f1=%d", &cfg->f1);
            sscanf(line, "f2=%d", &cfg->f2);
        }
        fclose(f);
    }
    unlink(EQ_FILE);
    setenv("BRICK_EQ_OVERRIDE", EQ_FILE, 1);         /* read by the EQ plugin when the output opens */
    bi_sound_load(&s_sys);
    s_stamp = bi_sound_stamp();
    memset(&s_eff, 0xff, sizeof(s_eff));
    apply();
}

void panel_save(const DacCfg *c) {
    char b[1200], o[1024];
    if (snd_ovr_format(&s_ovr, o, sizeof(o)) < 0) o[0] = 0;
    int n = snprintf(b, sizeof(b), "mode=%d\nrate=%d\nbits=%d\nkeys=%d\nf1=%d\nf2=%d\n%s",
                     c->mode, c->rate, c->bits, c->keys, c->f1, c->f2, o);
    bi_write_file_atomic(CFG_FILE, b, (size_t)n);
    s_dirty = 0;
}

void panel_shutdown(void) { unlink(EQ_FILE); }

void panel_poll(void) {
    long long st = bi_sound_stamp();
    if (st != s_stamp) { s_stamp = st; bi_sound_load(&s_sys); }
    apply();
}

const BiSoundCfg *panel_sound(void) { return &s_eff; }

static void eq_state(int *on, char id[32]) {
    bi_common_eq_get_summary(bi_common_eq_active_target(), on, id, 32, NULL, 0, 1);
    if (snd_ovr_has(&s_ovr, SND_EQ_ON)) *on = s_ovr.eq_on;
    if (snd_ovr_has(&s_ovr, SND_EQ_PRESET)) snprintf(id, 32, "%s", s_ovr.eq_preset);
}

static int zh(void) { return bu_lang_get() == BU_LANG_ZH; }
static int bt(void) { return s_cfg->mode == DAC_MODE_BT; }      /* the Bluetooth receiver app */

static void eq_name(const char *id, char *out, int size) {
    BiEqPresetSummary l[BI_EQ_MAX_PRESETS];
    int n = bi_common_eq_list_presets(l, BI_EQ_MAX_PRESETS, zh());
    snprintf(out, (size_t)size, "%s", id);
    for (int i = 0; i < n; i++)
        if (!strcmp(l[i].id, id)) snprintf(out, (size_t)size, "%s", zh() ? l[i].name_zh : l[i].name_en);
}

void panel_eq_text(char *out, int size) {
    int on = 0;
    char id[32] = "";
    eq_state(&on, id);
    out[0] = 0;
    if (on) eq_name(id, out, size);
}

const char *panel_tube_name(int k) {
    switch (k) {
    case 0:  return bu_tr("初始", "Initial");
    case 1:  return bu_tr("极致透明", "Transparent");
    case 2:  return bu_tr("温润胆味", "Warm");
    case 3:  return bu_tr("浓郁胆味", "Rich");
    default: return bu_tr("自定义", "Custom");
    }
}

void panel_next_route(void) {
    BiUsbAudioState u;
    BiAudioRouteState r;
    memset(&u, 0, sizeof(u));
    memset(&r, 0, sizeof(r));
    (void)bi_usbaudio_state_read(&u, NULL);
    (void)bi_audio_route_read(&r, NULL);
    if (r.effective == BI_ROUTE_USB) {
        bi_common_route_set(1, BI_ROUTE_BUILTIN);
    } else if (u.connected) {
        bi_common_route_set(1, BI_ROUTE_USB);
    } else {
        bu_toast_show(bu_tr("没有接小尾巴；插拔耳机会自动切换", "No USB DAC; headphones switch by themselves"), BU_TOAST_INFO, 2200);
    }
}

/* ---------------- view ---------------- */

static int *field(BiSoundCfg *c, int id) {
    switch (id) {
    case SND_TUBE_ON:     return &c->tube_on;
    case SND_TUBE_TONE:   return &c->tube_preset;
    case SND_TUBE_MATCH:  return &c->tube_match;
    case SND_XF_ON:       return &c->xf_on;
    case SND_XF_FCUT:     return &c->xf_fcut;
    case SND_XF_FEED:     return &c->xf_feed;
    case SND_OS_OUT:        return &c->os_out;
    case SND_OS_FILTER:     return &c->os_filter;
    case SND_OS_MULT:       return &c->os_mult;
    case SND_OS_AVOID_352K: return &c->os_avoid_352k;
    case SND_OS_HEADROOM:   return &c->os_headroom;
    default:              return NULL;
    }
}

static void add(BuChainView *v, int id, const char *label, int dim) {
    BuChainRow *r = &v->rows[v->row_count++];
    int val = field(&s_eff, id) ? *field(&s_eff, id) : 0, on = 0;
    char eq[32] = "";
    r->id = id;
    r->dim = dim;
    r->changed = id < SND_ITEM_COUNT && snd_ovr_has(&s_ovr, (SndItem)id);
    snprintf(r->label, sizeof(r->label), "%s", label);
    const char *t = "";
    switch (id) {
    case SND_TUBE_ON:
    case SND_XF_ON:       t = val ? bu_tr("开", "On") : bu_tr("关", "Off"); break;
    case SND_TUBE_MATCH:  t = val ? bu_tr("自动", "Auto") : bu_tr("关", "Off"); break;
    case SND_TUBE_TONE:   t = panel_tube_name(val); break;
    case SND_XF_FCUT:     snprintf(r->value, sizeof(r->value), "%d Hz", val); return;
    case SND_XF_FEED:     snprintf(r->value, sizeof(r->value), "%d.%d dB", val / 10, val % 10); return;
    case SND_OS_OUT:      t = val ? bu_tr("PCM 超采样", "PCM oversampling") : bu_tr("关", "Off"); break;
    case SND_OS_FILTER:   t = zh() ? os_filter_meta((OsFilter)val)->name_zh : os_filter_meta((OsFilter)val)->name_en; break;
    case SND_OS_MULT:       t = os_mult_label((OsMult)val, zh()); break;
    case SND_OS_AVOID_352K: t = os_avoid_352k_label(val, zh()); break;
    case SND_OS_HEADROOM:   t = os_headroom_label((OsHeadroomMode)val, zh()); break;
    case SND_EQ_ON:       eq_state(&on, eq); t = on ? bu_tr("开", "On") : bu_tr("关", "Off"); break;
    case SND_EQ_PRESET:   eq_state(&on, eq); eq_name(eq, r->value, sizeof(r->value)); return;
    case R_ROUTE: {
        DacStatus s;
        engine_status(&s);
        t = s.route == BI_ROUTE_USB ? bu_tr("小尾巴", "USB DAC") : bu_tr("扬声器 / 耳机", "Speaker / headphones");
        break;
    }
    default:              r->kind = BU_CHAIN_ROW_ACTION; t = "\xE2\x80\xBA"; break;
    }
    snprintf(r->value, sizeof(r->value), "%s", t);
}

static void build(void *u, int stage, int row, BuChainView *v) {
    (void)u;
    int eq_on = 0;
    char id[32] = "";
    eq_state(&eq_on, id);
    const struct { const char *n; int on; SndItem a, b; } st[ST_COUNT] = {
        { bu_tr("胆味", "Tube"), s_eff.tube_on, SND_TUBE_ON, SND_TUBE_MATCH },
        { bu_tr("串扰馈送", "XFeed"), s_eff.xf_on, SND_XF_ON, SND_XF_FEED },
        { bu_tr("超采样", "OS"), s_eff.os_out != 0, SND_OS_OUT, SND_OS_HEADROOM },
        { bu_tr("均衡器", "EQ"), eq_on, SND_EQ_ON, SND_EQ_PRESET },
        { bu_tr("输出", "Output"), -1, SND_ITEM_COUNT, SND_ITEM_COUNT },
    };
    v->stage_count = ST_COUNT;
    for (int i = 0; i < ST_COUNT; i++) {
        snprintf(v->stages[i].name, sizeof(v->stages[i].name), "%s", st[i].n);
        v->stages[i].state = st[i].on;
        v->stages[i].changed = i != ST_OUT && snd_ovr_any(&s_ovr, st[i].a, st[i].b);
    }
    const char *title = st[stage].n, *help = "";
    char os_help[420] = "";
    switch (stage) {
    case ST_TUBE:
        add(v, SND_TUBE_ON, bu_tr("开关", "Tube Glow"), 0);
        add(v, SND_TUBE_TONE, bu_tr("预设", "Preset"), !s_eff.tube_on);
        add(v, SND_TUBE_MATCH, bu_tr("响度补偿", "Loudness Match"), !s_eff.tube_on);
        help = bu_tr("「自定义」使用 Sonata 音效面板里调好的参数。", "Custom uses the parameters set in Sonata's sound panel.");
        break;
    case ST_XF:
        add(v, SND_XF_ON, bu_tr("开关", "Crossfeed"), 0);
        add(v, SND_XF_FCUT, bu_tr("截止频率", "Cut Frequency"), !s_eff.xf_on);
        add(v, SND_XF_FEED, bu_tr("声道衰减 (越小越强)", "Feed Level (lower = stronger)"), !s_eff.xf_on);
        help = bu_tr("只适合耳机。用扬声器，或电脑已经开了耳机环绕声时，请关闭。",
                     "For headphones only. Turn it off for speakers or when the computer already adds surround.");
        break;
    case ST_OS:
        add(v, SND_OS_OUT, bu_tr("超采样", "Oversampling"), 0);
        add(v, SND_OS_FILTER, bu_tr("滤波器", "Filter"), !s_eff.os_out);
        add(v, SND_OS_MULT, bu_tr("目标倍率", "Multiplier"), !s_eff.os_out);
        add(v, SND_OS_AVOID_352K, bu_tr("避开 352.8k 破音", "Avoid 352.8k Crackle"), !s_eff.os_out);
        add(v, SND_OS_HEADROOM, bu_tr("ISP 防削波裕量", "ISP Headroom"), !s_eff.os_out);
        {
            DacStatus ds;
            char chain[64] = "";
            const char *base_help;
            engine_status(&ds);
            if (row == 1) {
                const OsFilterMeta *m = os_filter_meta((OsFilter)s_eff.os_filter);
                title = zh() ? m->spec_zh : m->spec_en;
                base_help = zh() ? m->desc_zh : m->desc_en;
            } else if (row == 3) {
                base_help = bu_tr("开启后仅在命中 352.8k 时介入：参考组改走 48k/96k/192k→384k，风格组锁整数 4x(176.4k)，其余配置保持原版高精度。",
                                  "Only acts when 352.8k would be chosen: reference filters move to 48k/96k/192k->384k; character filters cap at integer 4x (176.4k).");
            } else {
                base_help = bu_tr("这里只用 PCM 超采样；全局设成 DSD 时按 PCM 处理。长滤波器会增加延迟，看视频时建议关闭。",
                                  "Only PCM oversampling is used here. Long filters add delay: turn this off for video.");
            }
            if (ds.out_ok) {
                os_format_rate_chain(ds.in_rate, ds.swr_rate, ds.out_rate, chain, sizeof(chain));
                if (ds.in_rate >= 384000) {
                    snprintf(os_help, sizeof(os_help), bu_tr("当前链路：%s（输入已达 384k 上限，无法再倍频）\n%s",
                                                             "Current: %s (input is at 384k ceiling)\n%s"), chain, base_help);
                } else if (ds.in_rate >= 192000) {
                    snprintf(os_help, sizeof(os_help), bu_tr("当前链路：%s（输入 192k 最高仅可 2x 至 384k）\n%s",
                                                             "Current: %s (192k caps at 2x / 384k)\n%s"), chain, base_help);
                } else {
                    snprintf(os_help, sizeof(os_help), bu_tr("当前链路：%s\n%s", "Current: %s\n%s"), chain, base_help);
                }
                help = os_help;
            } else {
                help = base_help;
            }
        }
        break;
    case ST_EQ:
        add(v, SND_EQ_ON, bu_tr("开关", "EQ"), 0);
        add(v, SND_EQ_PRESET, bu_tr("预设", "Preset"), !eq_on);
        help = bu_tr("约一秒内生效。10 段细调在系统设置里。", "Takes effect within a second. The 10-band editor is in System Settings.");
        break;
    default:
        add(v, R_ROUTE, bu_tr("输出到 (系统共用)", "Output (system-wide)"), 0);
        add(v, R_RESTORE, bu_tr("全部还原为全局设置", "Restore All to System"), s_ovr.mask == 0);
        help = bu_tr("插上耳机会自动从扬声器切到耳机。暂不支持从蓝牙输出。",
                     "Headphones take over from the speaker by themselves. Bluetooth output is not supported here.");
        break;
    }
    int own = row >= 0 && row < v->row_count && v->rows[row].changed;
    snprintf(v->title, sizeof(v->title), "%s", bt() ? bu_tr("蓝牙接收音效", "Bluetooth In Sound") : bu_tr("DAC 音效", "DAC Sound"));
    snprintf(v->status, sizeof(v->status), "%s", s_ovr.mask ? bu_tr("高亮项只在本应用生效", "Highlighted: this app only")
                                                            : bu_tr("全部跟随全局设置", "Everything follows the system"));
    snprintf(v->help_title, sizeof(v->help_title), "%s", title);
    snprintf(v->help, sizeof(v->help), "%s%.400s", own ? bu_tr("此项只在本应用生效，按 X 还原。\n", "This app only; X restores it.\n") : "", help);
    snprintf(v->footer, sizeof(v->footer), "%s", bu_tr("L1/R1 切页   左右 调整   L2/R2 快调   X 还原   Y 开关   B 关闭",
                                                       "L1/R1 Page   L/R Adjust   L2/R2 Fast   X Restore   Y On/Off   B Close"));
    v->can_reset = 1;
}

/* ---------------- high sample rates ---------------- */

static BuModal s_high;
static void  (*s_high_answer)(int yes);

void high_ask(int what, void (*answer)(int yes)) {
    s_high_answer = answer;
    bu_modal_open(&s_high, BU_MODAL_CONFIRM, what == HIGH_AUTO ? bu_tr("采样率跟随电脑？", "Let the computer pick the rate?")
                                                            : bu_tr("使用高采样率？", "Use a high sample rate?"),
                  what == HIGH_AUTO ? bu_tr("电脑切到 192 kHz 以上时，电平表会换成提醒文字，画面静止，以免干扰声音。声音照常播放，会更耗电。",
                                            "Above 192 kHz a note replaces the meters and the picture stands still, so that it cannot disturb the sound.")
                  : what == HIGH_OUT ? bu_tr("小尾巴支持时会升到 352.8 / 384 kHz。播放时画面静止，以免干扰声音。按键时仍可能有轻微杂音，息屏最稳。",
                                 "Up to 384 kHz if the USB DAC can. The picture stands still meanwhile; buttons may cause faint clicks.")
                         : bu_tr("会更耗电。小尾巴支持时会同速输出，播放时画面静止，以免干扰声音。按键时仍可能有轻微杂音，息屏最稳。",
                                 "Takes more power. If the USB DAC runs as fast, the picture stands still; buttons may cause faint clicks."),
                  bu_tr("使用", "Use"), bu_tr("取消", "Cancel"));
}

int high_asking(void) { return s_high.open; }

void high_input(const BpInputEvent *ev) {
    BuModalResult r = bu_modal_handle_input(&s_high, ev);
    if (r != BU_MODAL_RES_PENDING) s_high_answer(r == BU_MODAL_RES_PRIMARY);
}

void high_draw(uint32_t now_ms) { if (s_high.open) bu_modal_render(&s_high, now_ms); }

/* ---------------- edits ---------------- */

static void edited(void) { s_dirty = 1; apply(); }

static void use_max_mult(int yes) {
    BiSoundCfg c = s_eff;
    if (!yes) return;
    c.os_mult = OS_MULT_MAX;
    snd_ovr_pin(&s_ovr, SND_OS_MULT, &c);
    edited();
    panel_save(s_cfg);
}

static void step(void *u, int id, int dir, int big) {
    (void)u;
    BiSoundCfg c = s_eff;
    int *f = field(&c, id), n = 0, on = 0;
    char eq[32] = "";
    if (id == R_ROUTE) { panel_next_route(); return; }
    if (id == SND_EQ_ON) {
        eq_state(&on, eq);
        snd_ovr_pin_eq_on(&s_ovr, !on);
        edited();
        return;
    }
    if (id == SND_EQ_PRESET) {
        BiEqPresetSummary l[BI_EQ_MAX_PRESETS];
        n = bi_common_eq_list_presets(l, BI_EQ_MAX_PRESETS, zh());
        if (n <= 0) return;
        int k = 0;
        eq_state(&on, eq);
        while (k < n && strcmp(l[k].id, eq)) k++;
        snd_ovr_pin_eq_preset(&s_ovr, l[k < n ? (k + dir + n) % n : 0].id);
        if (!on) snd_ovr_pin_eq_on(&s_ovr, 1);       /* choosing a preset means wanting to hear it */
        edited();
        return;
    }
    if (!f) return;
    switch (id) {
    case SND_XF_FCUT:     *f = xf_clamp_fcut(*f + dir * (big ? 100 : 10)); break;
    case SND_XF_FEED:     *f = xf_clamp_feed(*f + dir * (big ? 10 : 1)); break;
    case SND_OS_FILTER:
        do *f = (*f + dir + OS_FLT_COUNT) % OS_FLT_COUNT; while (!os_filter_available_for_out((OsFilter)*f, OS_OUT_PCM));
        break;
    case SND_TUBE_TONE:   n = BI_SOUND_TUBE_CUSTOM + 1; break;
    case SND_OS_MULT:     n = OS_MULT_COUNT; break;
    case SND_OS_HEADROOM: n = OS_HR_COUNT; break;
    default:              n = 2; break;              /* on/off; for the engine: off, PCM */
    }
    if (n) *f = (*f + dir + n) % n;
    if (id == SND_OS_MULT && *f == OS_MULT_MAX && !c.os_avoid_352k) { high_ask(HIGH_OUT, use_max_mult); return; }
    if (id == SND_TUBE_TONE) memcpy(c.tube_v, s_sys.tube_v, sizeof(c.tube_v));
    snd_ovr_pin(&s_ovr, (SndItem)id, &c);
    edited();
}

static void activate(void *u, int id) {
    if (id != R_RESTORE) { step(u, id, 1, 0); return; }
    if (!s_ovr.mask) return;
    s_ovr.mask = 0;
    edited();
    bu_toast_show(bu_tr("已全部还原为全局设置", "Everything follows the system again"), BU_TOAST_OK, 1800);
}

static void bypass(void *u, int stage) {
    static const int id[ST_COUNT] = { SND_TUBE_ON, SND_XF_ON, SND_OS_OUT, SND_EQ_ON, -1 };
    if (id[stage] >= 0) step(u, id[stage], 1, 0);
}

static void reset_row(void *u, int stage, int id) {
    (void)stage;
    if (id == R_RESTORE) { activate(u, id); return; }
    if (id >= SND_ITEM_COUNT || !snd_ovr_has(&s_ovr, (SndItem)id)) return;
    snd_ovr_clear(&s_ovr, (SndItem)id);
    edited();
}

static const BuChainOps k_ops = { NULL, build, step, activate, bypass, NULL, reset_row };

/* ---------------- screen ---------------- */

void panel_open(void) { s_open = 1; }
int  panel_is_open(void) { return s_open; }

void panel_input(const BpInputEvent *ev) {
    BuChainKey k;
    if (ev->kind == BP_EV_MENU_START) k = BU_CHAIN_BACK;
    else if (ev->kind != BP_EV_PRESS && ev->kind != BP_EV_DIR_PRESS) return;
    else switch (ev->btn) {
    case BP_BTN_UP:    k = BU_CHAIN_UP; break;
    case BP_BTN_DOWN:  k = BU_CHAIN_DOWN; break;
    case BP_BTN_LEFT:  k = BU_CHAIN_LEFT; break;
    case BP_BTN_RIGHT: k = BU_CHAIN_RIGHT; break;
    case BP_BTN_L2:    k = BU_CHAIN_BIG_LEFT; break;
    case BP_BTN_R2:    k = BU_CHAIN_BIG_RIGHT; break;
    case BP_BTN_L1:    k = BU_CHAIN_PREV_STAGE; break;
    case BP_BTN_R1:    k = BU_CHAIN_NEXT_STAGE; break;
    case BP_BTN_A:     k = BU_CHAIN_ACTIVATE; break;
    case BP_BTN_X:     k = BU_CHAIN_RESET; break;
    case BP_BTN_Y:     k = BU_CHAIN_BYPASS; break;
    case BP_BTN_B:     k = BU_CHAIN_BACK; break;
    default: return;
    }
    if (bu_chain_key(&s_chain, &k_ops, k)) {
        s_open = 0;
        if (s_dirty) panel_save(s_cfg);
    }
}

static BuColor color(BuChainColor c) {
    static const BuColorToken t[] = {
        [BU_CHAIN_C_NONE] = BU_COL_TEXT_MUTED, [BU_CHAIN_C_CARD] = BU_COL_CARD, [BU_CHAIN_C_CARD_SEL] = BU_COL_CARD_SEL,
        [BU_CHAIN_C_PANEL] = BU_COL_BG_ALT, [BU_CHAIN_C_BORDER] = BU_COL_CARD_BORDER, [BU_CHAIN_C_FOCUS] = BU_COL_FOCUS_RING,
        [BU_CHAIN_C_ACCENT] = BU_COL_ACCENT, [BU_CHAIN_C_TEXT] = BU_COL_TEXT, [BU_CHAIN_C_SUB] = BU_COL_TEXT_SUB,
        [BU_CHAIN_C_MUTED] = BU_COL_TEXT_MUTED, [BU_CHAIN_C_MODAL] = BU_COL_MODAL_BG,
    };
    return bu_theme_color(t[c]);
}

static void paint_box(void *ctx, int x, int y, int w, int h, BuChainColor fill, BuChainColor border, int px) {
    (void)ctx;
    int r = fill == BU_CHAIN_C_MODAL ? 18 : h < 24 ? 3 : 10;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (fill != BU_CHAIN_C_NONE) bu_fill_round_rect(x, y, w, h, r, color(fill));
    if (border != BU_CHAIN_C_NONE && px > 0) bu_draw_round_outline(x, y, w, h, r, px, color(border));
}

static void paint_text(void *ctx, BuChainFont font, const char *s, int x, int y, int w, int h, BuChainAlign align,
                       BuChainColor col, int wrap) {
    (void)ctx;
    if (!s || !s[0]) return;
    BuFontSlot f = font == BU_CHAIN_F_BODY ? BU_FONT_M : BU_FONT_S;
    if (wrap) bu_draw_text_wrap(f, s, x, y, w, h, BU_ALIGN_LEFT, color(col));
    else bu_draw_text_vcenter(f, s, x, y, h, w, (BuTextAlign)align, color(col));
}

void panel_draw(void) {
    static const BuChainPainter p = { NULL, paint_box, paint_text };
    if (!s_open) return;
    bu_draw_modal_backdrop(1.f);
    bu_chain_draw(&s_chain, &k_ops, &p);
}

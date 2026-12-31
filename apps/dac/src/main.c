#define _GNU_SOURCE
/* DAC mode: the handheld is a USB sound card for a computer, played through our own sound chain,
 * and optionally a media remote / keyboard for it.
 * With --bt the same program is the Bluetooth receiver app: a phone is the source, USB is left alone. */
#include "engine.h"
#include "btsink.h"
#include "panel.h"
#include "style_fx.h"
#include "remote.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"
#include "os_engine.h"

#include <SDL_ttf.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_quit;
static void on_quit(int s) { (void)s; g_quit = 1; }

/* 0 = the computer picks */
static const int k_rates[] = { 0, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
static const int k_bits[] = { 0, 16, 24, 32 };
#define COUNT(a) ((int)(sizeof(a) / sizeof((a)[0])))

static DacCfg    s_cfg = { DAC_MODE_SOUND, 0, 0, REMOTE_MEDIA, REMOTE_FN_GLOBAL, REMOTE_FN_GLOBAL };   /* 0 = the computer picks */
static DacStatus s_st;
static float     s_needle[2];            /* 0 = left stop, 1 = right stop */
static BtSinkInfo s_bt;
static int       s_lost;                 /* a computer was connected and went away */
static int       s_bt_app;               /* started as the Bluetooth receiver app */
static BtSinkCfg s_bt_cfg;

static int bt_mode(void) { return s_cfg.mode == DAC_MODE_BT; }
static int has_keys(void) { return s_cfg.mode == DAC_MODE_BOTH || s_cfg.mode == DAC_MODE_KEYS; }
static const char *app_title(void) { return s_bt_app ? bu_tr("蓝牙接收", "Bluetooth In") : bu_tr("DAC 模式", "DAC Mode"); }

static BuColor mix(BuColor a, BuColor b, float t) {
    return (BuColor){ (uint8_t)(a.r + (b.r - a.r) * t), (uint8_t)(a.g + (b.g - a.g) * t), (uint8_t)(a.b + (b.b - a.b) * t), 255 };
}

/* Drawing would disturb the sound at these rates: nothing may move by itself. */
static int still(void) {
    return (s_st.connected && s_st.in_rate > DAC_CALM_RATE) ||
           (s_st.out_ok && s_st.route == BI_ROUTE_USB && s_st.out_rate > DAC_CALM_RATE);
}

/* ---------------- meters ---------------- */

/* Same ballistics as Sonata's turntable: -30 dBFS rests at the left, -3 dBFS reaches the red zone. */
static int needles_update(void) {
    float v[2];
    int moved = 0;
    engine_vu(&v[0], &v[1]);
    for (int c = 0; c < 2; c++) {
        float x = v[c] > 1e-4f ? (20.f * log10f(v[c]) + 30.f) / 30.f : 0.f;
        x = x < 0.f ? 0.f : x > 1.f ? 1.f : x;
        float d = (x - s_needle[c]) * (x > s_needle[c] ? 0.4f : 0.15f);
        if (fabsf(x - s_needle[c]) > 0.002f) { s_needle[c] += d; moved = 1; }
    }
    return moved;
}

static void line(float x0, float y0, float x1, float y1, float w, BuColor col) {
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
    if (l < 0.01f) return;
    float nx = -dy / l * w / 2, ny = dx / l * w / 2;
    bu_fill_quad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, col);
}

static void meter(int x, int y, int w, int h, float level, const char *ch) {
    static const char *const num[] = { "-20", "-10", "-5", "0", "+3" };
    BuColor accent = bu_theme_color(BU_COL_ACCENT);
    BuColor face = mix((BuColor){ 241, 233, 212, 255 }, accent, 0.10f);
    BuColor ink = mix((BuColor){ 42, 37, 32, 255 }, accent, 0.10f);
    BuColor red = mix((BuColor){ 190, 50, 36, 255 }, bu_theme_color(BU_COL_VU_PEAK), 0.25f);
    float cx = x + w / 2.f, cy = y + h * 0.88f, r = h * 0.66f;
#define PX(a, q) (cx + (q) * 1.25f * sinf((a) * 0.0174533f))
#define PY(a, q) (cy - (q) * cosf((a) * 0.0174533f))
    bu_fill_round_rect(x, y, w, h, 12, face);
    for (int i = 0; i <= 20; i++) {
        float a = -50.f + 5.f * i;
        int major = i % 5 == 0;
        BuColor c = i >= 15 ? red : ink;
        line(PX(a, r), PY(a, r), PX(a, r + (major ? 16 : 9)), PY(a, r + (major ? 16 : 9)), major ? 3.f : 2.f, c);
        if (major)
            bu_draw_text_vcenter(BU_FONT_XS, num[i / 5], (int)PX(a, r - 20) - 40, (int)PY(a, r - 20) - 14, 28, 80, BU_ALIGN_CENTER, c);
    }
    bu_draw_text_vcenter(BU_FONT_M, "VU", (int)cx - 50, y + (int)(h * 0.56f), 34, 100, BU_ALIGN_CENTER, ink);
    bu_draw_text_vcenter(BU_FONT_S, ch, x + 20, y + h - 44, 32, 40, BU_ALIGN_LEFT, mix(ink, face, 0.25f));
    float a = -50.f + 100.f * level;
    line(cx, cy, PX(a, r + 6), PY(a, r + 6), 3.f, mix(ink, accent, 0.25f));
    bu_fill_circle((int)cx, (int)cy, 11, ink);
#undef PX
#undef PY
}

/* ---------------- pages ---------------- */

/* The theme fonts stop at about 40 px; the sample rate wants more. */
static int big_text(const char *s, int x, int y, BuColor c) {
    static TTF_Font *font;
    static SDL_Texture *tex;
    static char last[64];
    static BuColor last_c;
    static int w, h, tried;
    if (!font && !tried) {
        char path[BI_MAX_PATH];
        tried = 1;
        if (bi_resolve_asset_path(BI_ASSET_FONT_PRIMARY, NULL, path, sizeof(path)) == 0) font = TTF_OpenFont(path, 72);
    }
    if (!font) return bu_draw_text(BU_FONT_XL, s, x, y + 16, 300, BU_ALIGN_LEFT, c);
    if (!tex || strcmp(last, s) || memcmp(&last_c, &c, sizeof(c))) {
        SDL_Surface *sf = TTF_RenderUTF8_Blended(font, s, bu_color_to_sdl(c));
        if (tex) SDL_DestroyTexture(tex);
        tex = sf ? SDL_CreateTextureFromSurface(bu_gfx_renderer(), sf) : NULL;
        w = sf ? sf->w : 0;
        h = sf ? sf->h : 0;
        SDL_FreeSurface(sf);
        snprintf(last, sizeof(last), "%s", s);
        last_c = c;
    }
    if (tex) SDL_RenderCopy(bu_gfx_renderer(), tex, NULL, &(SDL_Rect){ x, y, w, h });
    return w;
}

static void rate_text(int rate, char *out, size_t n) {
    if (rate % 1000) snprintf(out, n, "%d.%d", rate / 1000, rate % 1000 / 100);
    else snprintf(out, n, "%d", rate / 1000);
}

static void effect_row(int y, const char *label, const char *value) {
    int on = value && value[0];
    bu_draw_text_vcenter(BU_FONT_S, label, 612, y, 34, 150, BU_ALIGN_LEFT, bu_theme_color(on ? BU_COL_TEXT_SUB : BU_COL_TEXT_MUTED));
    bu_draw_text_vcenter(BU_FONT_S, on ? value : bu_tr("关", "Off"), 766, y, 34, 230, BU_ALIGN_RIGHT,
                         bu_theme_color(on ? BU_COL_TEXT : BU_COL_TEXT_MUTED));
}

static int out_pill(int x, int y, const char *t, int on) {
    int w = bu_text_width(BU_FONT_XS, t) + 32;
    bu_draw_pill(x, y, w, 38, bu_theme_color(BU_COL_PILL_BG), bu_theme_color(on ? BU_COL_ACCENT : BU_COL_CARD_BORDER), BU_FONT_XS, t,
                 bu_theme_color(on ? BU_COL_ACCENT : BU_COL_TEXT_SUB));
    return x + w + 10;
}

/* In place of the meters while still(): two panels in the colours of the theme. */
static void meters_off(int y0, int y1, int h) {
    BuColor face = bu_theme_color(BU_COL_CARD_SEL), edge = bu_theme_color(BU_COL_CARD_BORDER);
    BuColor title = bu_theme_color(BU_COL_ACCENT), ink = bu_theme_color(BU_COL_TEXT), dim = bu_theme_color(BU_COL_TEXT_SUB);
    char in[16], out[16], b[64];
    int c0 = y0 + h / 2, c1 = y1 + h / 2;
    bu_fill_round_rect(53, y0, 506, h, 12, face);
    bu_fill_round_rect(53, y1, 506, h, 12, face);
    bu_draw_round_outline(53, y0, 506, h, 12, 1, edge);
    bu_draw_round_outline(53, y1, 506, h, 12, 1, edge);
    bu_draw_text_vcenter(BU_FONT_XL, bu_tr("电平表已暂停", "Meters paused"), 63, c0 - 60, 56, 486, BU_ALIGN_CENTER, title);
    bu_draw_text_vcenter(BU_FONT_S, bu_tr("高采样率下刷新画面可能引起破音", "Drawing could cause crackle at this rate"), 63, c0 + 4, 34, 486, BU_ALIGN_CENTER, ink);
    bu_draw_text_vcenter(BU_FONT_S, bu_tr("声音照常播放", "The sound is not affected"), 63, c0 + 40, 34, 486, BU_ALIGN_CENTER, ink);
    rate_text(s_st.in_rate, in, sizeof(in));
    rate_text(s_st.out_rate, out, sizeof(out));
    snprintf(b, sizeof(b), bu_tr("%s kHz / %d 位", "%s kHz / %d-bit"), in, s_st.in_bits);
    bu_draw_text_vcenter(BU_FONT_XS, bu_tr("当前格式", "Current format"), 63, c1 - 74, 30, 486, BU_ALIGN_CENTER, dim);
    bu_draw_text_vcenter(BU_FONT_XL, b, 63, c1 - 40, 56, 486, BU_ALIGN_CENTER, title);
    if (s_st.out_ok) {
        if ((s_st.swr_rate > 0 && s_st.swr_rate != s_st.in_rate) || s_st.out_rate != s_st.in_rate) {
            char chain[64];
            os_format_rate_chain(s_st.in_rate, s_st.swr_rate, s_st.out_rate, chain, sizeof(chain));
            snprintf(b, sizeof(b), bu_tr("输出 %s", "Output %s"), chain);
        } else {
            snprintf(b, sizeof(b), bu_tr("输出 %s kHz", "Output %s kHz"), out);
        }
    }
    else snprintf(b, sizeof(b), "%s", bu_tr("没有在播放", "Nothing playing"));
    bu_draw_text_vcenter(BU_FONT_S, b, 63, c1 + 24, 34, 486, BU_ALIGN_CENTER, ink);
}

/* What every button does, under the meters: in this mode they all belong to the computer. */
static void fn_help_text(char *out, size_t sz) {
    int is_zh = bu_lang_get() == BU_LANG_ZH;
    if (s_cfg.f1 == REMOTE_FN_GLOBAL && s_cfg.f2 == REMOTE_FN_GLOBAL)
        snprintf(out, sz, "%s", bu_tr("跟随全局", "Global"));
    else
        snprintf(out, sz, "%s / %s", remote_fn_short((RemoteFnKey)s_cfg.f1, is_zh), remote_fn_short((RemoteFnKey)s_cfg.f2, is_zh));
}

static void draw_keys(int x, int y) {
    int n;
    const RemoteHelp *h = remote_help((RemoteLayout)s_cfg.keys, &n);
    char fn_txt[48];
    fn_help_text(fn_txt, sizeof(fn_txt));
    int total = n + 1;
    int rows = (total + 1) / 2;
    int step = rows > 5 ? 31 : 37;
    int lh = rows > 5 ? 30 : 36;
    int y0 = rows > 5 ? y - 4 : y;
    for (int i = 0; i < total; i++) {
        int cx = x + i / rows * 254, cy = y0 + i % rows * step;
        const char *btn = i < n ? h[i].btn : "F1 F2";
        const char *lbl = i < n ? bu_tr(h[i].zh, h[i].en) : fn_txt;
        bu_draw_text_vcenter(BU_FONT_XS, btn, cx, cy, lh, 80, BU_ALIGN_LEFT, bu_theme_color(BU_COL_ACCENT));
        bu_draw_text_vcenter(BU_FONT_XS, lbl, cx + 84, cy, lh, 168, BU_ALIGN_LEFT, bu_theme_color(BU_COL_TEXT));
    }
}

/* What the phone says is playing, over AVRCP. */
static void draw_track(int x, int y, int w) {
    const BtTrack *t = &s_bt.track;
    BuColor text = bu_theme_color(BU_COL_TEXT), sub = bu_theme_color(BU_COL_TEXT_SUB);
    bu_draw_text(BU_FONT_L, t->title[0] ? t->title : bu_tr("手机没有提供曲目信息", "No track info from the phone"), x, y, w, BU_ALIGN_LEFT,
                 t->title[0] ? text : sub);
    bu_draw_text(BU_FONT_M, t->artist, x, y + 46, w, BU_ALIGN_LEFT, sub);
    bu_draw_text(BU_FONT_XS, t->album, x, y + 84, w, BU_ALIGN_LEFT, bu_theme_color(BU_COL_TEXT_MUTED));
    if (!t->duration_ms) return;
    unsigned pos = t->position_ms < t->duration_ms ? t->position_ms : t->duration_ms;
    bu_fill_round_rect(x, y + 122, w, 8, 4, bu_theme_color(BU_COL_PROG_TRACK));
    int done = (int)((double)pos / t->duration_ms * w);
    if (done > 8) bu_fill_round_rect(x, y + 122, done, 8, 4, bu_theme_color(BU_COL_ACCENT));
    char a[16], b[16];
    snprintf(a, sizeof(a), "%u:%02u", pos / 60000, pos / 1000 % 60);
    snprintf(b, sizeof(b), "%u:%02u", t->duration_ms / 60000, t->duration_ms / 1000 % 60);
    bu_draw_text(BU_FONT_XS, a, x, y + 138, 120, BU_ALIGN_LEFT, sub);
    bu_draw_text(BU_FONT_XS, b, x + w - 120, y + 138, 120, BU_ALIGN_RIGHT, sub);
}

static void draw_playing(void) {
    BuColor accent = bu_theme_color(BU_COL_ACCENT), text = bu_theme_color(BU_COL_TEXT), sub = bu_theme_color(BU_COL_TEXT_SUB);
    BuColor border = bu_theme_color(BU_COL_CARD_BORDER);
    const BiSoundCfg *snd = panel_sound();
    char b[64];

    bu_fill_round_rect(28, 84, 556, 616, 14, bu_theme_color(BU_COL_CARD));
    bu_draw_round_outline(28, 84, 556, 616, 14, 1, border);
    int both = s_cfg.mode == DAC_MODE_BOTH, small = both || bt_mode();
    int y0 = small ? 100 : 108, y1 = small ? 302 : 400, h = small ? 190 : 276;
    if (still()) meters_off(y0, y1, h);
    else {
        meter(53, y0, 506, h, s_needle[0], "L");
        meter(53, y1, 506, h, s_needle[1], "R");
    }
    if (both) draw_keys(57, 506);
    else if (small) draw_track(57, 506, 498);

    const char *head = s_st.muted ? bu_tr("已静音", "Muted")
                     : s_st.receiving && still() ? bu_tr("正在接收 · 高采样，画面静止", "Receiving, still screen (high rate)")
                     : s_st.receiving ? (bt_mode() ? bu_tr("正在接收手机音频", "Receiving from phone")
                                                   : bu_tr("正在接收电脑音频", "Receiving from computer"))
                     : bt_mode() ? bu_tr("已连接，手机没有播放", "Connected, nothing playing")
                                 : bu_tr("已连接，电脑没有播放", "Connected, nothing playing");
    bu_draw_text(BU_FONT_S, head, 612, 84, 384, BU_ALIGN_LEFT, s_st.muted ? bu_theme_color(BU_COL_WARN) : s_st.receiving ? accent : sub);
    rate_text(s_st.in_rate, b, sizeof(b));
    int w = big_text(b, 612, 112, text);
    bu_draw_text(BU_FONT_L, "kHz", 612 + w + 14, 154, 100, BU_ALIGN_LEFT, text);
    if (bt_mode()) snprintf(b, sizeof(b), bu_tr("蓝牙 %s · 立体声", "Bluetooth %s stereo"), s_bt.codec);
    else snprintf(b, sizeof(b), bu_tr("%d 位 · 立体声%s", "%d-bit stereo%s"), s_st.in_bits,
                  s_cfg.rate && s_cfg.bits ? "" : bu_tr(" · 自动", ", auto"));
    bu_draw_text(BU_FONT_M, b, 612, 218, 384, BU_ALIGN_LEFT, sub);

    bu_fill_rect(612, 270, 384, 1, border);
    bu_draw_text(BU_FONT_XS, bu_tr("音效", "Sound"), 612, 284, 384, BU_ALIGN_LEFT, accent);
    panel_eq_text(b, sizeof(b));
    effect_row(318, bu_tr("均衡器", "EQ"), b);
    effect_row(358, snd->style ? bu_tr("风格", "Style") : bu_tr("电子管", "Tube"),
               snd->style ? style_name(snd->style, bu_lang_get() == BU_LANG_ZH)
                          : snd->tube_on ? panel_tube_name(snd->tube_preset) : "");
    snprintf(b, sizeof(b), "%d Hz", snd->xf_fcut);
    effect_row(398, "Crossfeed", snd->xf_on ? b : "");
    if (s_st.out_ok && ((s_st.swr_rate > 0 && s_st.swr_rate != s_st.in_rate) || s_st.out_rate != s_st.in_rate))
        os_format_rate_chain(s_st.in_rate, s_st.swr_rate, s_st.out_rate, b, sizeof(b));
    else snprintf(b, sizeof(b), "%s", bu_tr("开", "On"));
    effect_row(438, bu_tr("超采样", "Oversampling"), snd->os_out ? b : "");

    bu_fill_rect(612, 494, 384, 1, border);
    bu_draw_text(BU_FONT_XS, bu_tr("输出到", "Output"), 612, 508, 384, BU_ALIGN_LEFT, accent);
    int usb = s_st.route == BI_ROUTE_USB, hp = !usb && s_st.headphones;
    const char *name = usb ? (s_st.out_name[0] ? s_st.out_name : bu_tr("小尾巴 DAC", "USB DAC"))
                           : hp ? bu_tr("耳机", "Headphones") : bu_tr("扬声器", "Speaker");
    bu_draw_text(BU_FONT_L, name, 612, 540, 384, BU_ALIGN_LEFT, text);
    int x = out_pill(612, 598, bu_tr("扬声器", "Speaker"), !usb && !hp);
    x = out_pill(x, 598, bu_tr("耳机", "Headphones"), hp);
    out_pill(x, 598, bu_tr("小尾巴", "USB DAC"), usb);
    if (s_st.receiving && !s_st.out_ok)
        bu_draw_text(BU_FONT_XS, bu_tr("输出打不开，可能被其他应用占用", "Output busy: another app may be using it"), 612, 654, 384,
                     BU_ALIGN_LEFT, bu_theme_color(BU_COL_DANGER));
}

static void draw_remote(void) {
    BuColor accent = bu_theme_color(BU_COL_ACCENT), text = bu_theme_color(BU_COL_TEXT), sub = bu_theme_color(BU_COL_TEXT_SUB);
    int n;
    const RemoteHelp *h = remote_help((RemoteLayout)s_cfg.keys, &n);
    bu_draw_text(BU_FONT_XL, bu_tr("正在控制电脑", "Controlling the computer"), 48, 96, 928, BU_ALIGN_LEFT, text);
    bu_draw_text(BU_FONT_S, s_cfg.keys == REMOTE_KEYBOARD ? bu_tr("键盘布局 · 在菜单里切换", "Keyboard layout; change it in the menu")
                                                          : bu_tr("媒体布局 · 在菜单里切换", "Media layout; change it in the menu"),
                 48, 150, 928, BU_ALIGN_LEFT, sub);
    char fn_txt[48];
    fn_help_text(fn_txt, sizeof(fn_txt));
    int total = n + 1;
    int rows = (total + 1) / 2;
    int step = rows > 5 ? 82 : 96;
    int ch = rows > 5 ? 68 : 80;
    int y0 = rows > 5 ? 198 : 204;
    for (int i = 0; i < total; i++) {
        int x = i < rows ? 48 : 524, y = y0 + i % rows * step;
        const char *btn = i < n ? h[i].btn : "F1 F2";
        const char *lbl = i < n ? bu_tr(h[i].zh, h[i].en) : fn_txt;
        bu_fill_round_rect(x, y, 452, ch, 14, bu_theme_color(BU_COL_CARD));
        bu_draw_round_outline(x, y, 452, ch, 14, 1, bu_theme_color(BU_COL_CARD_BORDER));
        bu_draw_text_vcenter(BU_FONT_M, btn, x + 24, y, ch, 130, BU_ALIGN_LEFT, accent);
        bu_draw_text_vcenter(BU_FONT_M, lbl, x + 160, y, ch, 272, BU_ALIGN_LEFT, text);
    }
}

static void draw_waiting_bt(void) {
    BuColor accent = bu_theme_color(BU_COL_ACCENT), text = bu_theme_color(BU_COL_TEXT), sub = bu_theme_color(BU_COL_TEXT_SUB);
    int failed = s_st.usb == DAC_USB_FAILED;
    int reconn = !failed && s_st.usb == DAC_USB_READY && s_bt.reconnecting;
    bu_draw_text(BU_FONT_XL, failed ? bu_tr("蓝牙接收没有启动", "Receiver did not start")
                             : s_st.usb == DAC_USB_STARTING ? bu_tr("正在切换蓝牙…", "Switching Bluetooth...")
                             : reconn ? bu_tr("正在自动回连…", "Auto-reconnecting...")
                                      : bu_tr("等待手机连接", "Waiting for a phone"),
                 96, 142, 832, BU_ALIGN_LEFT, text);
    if (failed) {
        char b[200];
        snprintf(b, sizeof(b), bu_tr("请确认「蓝牙」组件已安装、蓝牙可以打开（代码 %d）。按 A 重试。",
                                     "Check that the Bluetooth component is installed and Bluetooth works (code %d). A retries."), s_st.usb_error);
        bu_draw_text_wrap(BU_FONT_M, b, 96, 240, 832, 240, BU_ALIGN_LEFT, sub);
        return;
    }
    if (reconn) {
        char note[160];
        if (s_bt.reconn_peer[0])
            snprintf(note, sizeof(note), bu_tr("正在回连上次设备：%s（也可直接从手机连接）",
                                               "Reconnecting to %s (or connect from phone)"), s_bt.reconn_peer);
        else
            snprintf(note, sizeof(note), "%s", bu_tr("正在回连上一台已配对设备…", "Reconnecting to last paired device..."));
        bu_draw_text(BU_FONT_M, note, 96, 212, 832, BU_ALIGN_LEFT, accent);
    } else if (s_st.usb == DAC_USB_READY && btsink_has_last_device()) {
        bu_draw_text(BU_FONT_M, s_bt_cfg.auto_reconnect
                                    ? bu_tr("已开启自动回连 · 按 A 可再次尝试回连上次设备", "Auto-reconnect is on · Press A to retry")
                                    : bu_tr("自动回连已关闭 · 可在菜单开启或按 A 手动回连", "Auto-reconnect is off · Enable in menu or press A"),
                     96, 212, 832, BU_ALIGN_LEFT, sub);
    }
    const char *const step[3] = { bu_tr("在手机上打开蓝牙设置", "Open Bluetooth settings on the phone"),
                                  s_bt_cfg.auto_reconnect && btsink_has_last_device()
                                      ? bu_tr("自动回连上次设备，或选择「BrickToDAP」", "Auto-reconnecting last device, or pick \"BrickToDAP\"")
                                      : bu_tr("选择「BrickToDAP」配对或连接", "Pair or connect \"BrickToDAP\""),
                                  bu_tr("开始播放，声音会经过音效再输出", "Play; the sound goes through the sound chain") };
    for (int i = 0; i < 3; i++) {
        int y = 286 + i * 80;
        char n[2] = { (char)('1' + i), 0 };
        bu_draw_ring(118, y + 20, 22, 2, accent);
        bu_draw_text_vcenter(BU_FONT_S, n, 96, y - 2, 44, 44, BU_ALIGN_CENTER, accent);
        bu_draw_text_vcenter(BU_FONT_M, step[i], 162, y - 2, 44, 766, BU_ALIGN_LEFT, text);
    }
}

static void draw_waiting(void) {
    int failed = s_st.usb == DAC_USB_FAILED, lost = s_lost && s_st.usb == DAC_USB_READY;
    BuColor warn = bu_theme_color(BU_COL_WARN), accent = bu_theme_color(BU_COL_ACCENT), text = bu_theme_color(BU_COL_TEXT), sub = bu_theme_color(BU_COL_TEXT_SUB);
    BuColor key = bu_theme_color(BU_COL_PROG_TRACK);
    /* the handheld, with the cable at its bottom port */
    bu_fill_round_rect(98, 130, 260, 350, 24, bu_theme_color(BU_COL_CARD));
    bu_draw_round_outline(98, 130, 260, 350, 24, 2, bu_theme_color(BU_COL_CARD_BORDER));
    bu_fill_round_rect(120, 152, 216, 162, 6, bu_theme_color(BU_COL_CARD_SEL));
    bu_draw_text_vcenter(BU_FONT_M, "DAC", 120, 152, 162, 216, BU_ALIGN_CENTER, accent);
    bu_fill_rect(150, 368, 82, 26, key);
    bu_fill_rect(178, 340, 26, 82, key);
    bu_fill_circle(290, 350, 13, key);
    bu_fill_circle(318, 380, 13, key);
    bu_fill_circle(262, 380, 13, key);
    bu_fill_circle(290, 410, 13, key);
    bu_fill_round_rect(206, 470, 44, 12, 6, accent);
    if (lost) {
        line(217, 497, 239, 519, 4, warn);
        line(239, 497, 217, 519, 4, warn);
    } else {
        line(228, 498, 228, 522, 3, accent);
        line(218, 510, 229, 498, 3, accent);
        line(238, 510, 227, 498, 3, accent);
    }
    bu_fill_round_rect(208, 534, 40, 34, 6, lost ? warn : accent);
    bu_fill_rect(224, 568, 8, 66, lost ? warn : accent);

    bu_draw_text(BU_FONT_XL, failed ? bu_tr("DAC 模式没有启动", "DAC mode did not start")
                             : s_st.usb == DAC_USB_STARTING ? bu_tr("正在准备 USB…", "Preparing USB...")
                             : lost ? bu_tr("电脑已断开", "Computer disconnected")
                                                            : bu_tr("等待电脑连接", "Waiting for a computer"),
                 484, 190, 512, BU_ALIGN_LEFT, lost ? warn : text);
    if (failed) {
        char b[200];
        if (s_st.usb_error == 2) snprintf(b, sizeof(b), "%s", bu_tr("「USB 传歌」正在使用底部接口。请先在桌面关闭它，再按 A 重试。",
                                                                    "USB music transfer is using the port. Turn it off on the desktop, then press A."));
        else snprintf(b, sizeof(b), bu_tr("USB 声卡组件没有加载成功（代码 %d）。这个固件可能不受支持，按 A 可重试。",
                                          "The USB sound card module did not load (code %d). This firmware may not be supported. A retries."), s_st.usb_error);
        bu_draw_text_wrap(BU_FONT_M, b, 484, 270, 512, 240, BU_ALIGN_LEFT, sub);
        return;
    }
    const char *const step[3][2] = {
        { bu_tr("用底部接口连接电脑", "Connect the bottom port"), bu_tr("顶部接口留给小尾巴 DAC", "The top port is for a USB DAC") },
        { bu_tr("在电脑上选择「BrickToDAP DAC」", "Choose \"BrickToDAP DAC\""), bu_tr("使用 Voicemeeter 时，可用独占模式", "In the computer's sound settings") },
        { bu_tr("开始播放", "Play something"), bu_tr("声音会经过音效再输出", "It goes through the sound chain first") },
    };
    const char *const key_step[3][2] = {
        { step[0][0], bu_tr("电脑会把掌机当成键盘", "The computer sees a keyboard") },
        { bu_tr("按键直接控制电脑", "Buttons control the computer"), bu_tr("播放、切歌、音量或方向键", "Playback, tracks, volume or arrows") },
        { NULL, NULL },
    };
    const char *const lost_step[3][2] = {
        { bu_tr("检查底部接口的线", "Check the cable at the bottom port"), bu_tr("两端都要插紧", "Both ends must be firmly in") },
        { bu_tr("确认电脑开着", "Check that the computer is on"), bu_tr("电脑关机后也会断开", "Shutting it down disconnects too") },
        { bu_tr("连上后会自动恢复", "It resumes by itself"), bu_tr("不用重新打开 DAC 模式", "No need to reopen DAC mode") },
    };
    for (int i = 0; i < 3; i++) {
        const char *const *st = lost ? lost_step[i] : s_cfg.mode == DAC_MODE_KEYS ? key_step[i] : step[i];
        if (!st[0]) break;
        int y = 290 + i * 92;
        char n[2] = { (char)('1' + i), 0 };
        bu_draw_ring(506, y + 32, 22, 2, accent);
        bu_draw_text_vcenter(BU_FONT_S, n, 484, y + 10, 44, 44, BU_ALIGN_CENTER, accent);
        bu_draw_text(BU_FONT_M, st[0], 546, y, 450, BU_ALIGN_LEFT, text);
        bu_draw_text(BU_FONT_XS, st[1], 546, y + 36, 450, BU_ALIGN_LEFT, sub);
    }
}

/* ---------------- menu ---------------- */

enum { M_MODE = 1, M_RATE, M_BITS, M_KEYS, M_F1, M_F2, M_BT_AUTO, M_MUTE, M_ROUTE, M_SOUND, M_EXIT };
static BuMenu s_menu;
static int    s_menu_rate;               /* the rate slot as last agreed to */

static int index_of(const int *a, int n, int v) {
    for (int i = 0; i < n; i++) if (a[i] == v) return i;
    return 0;
}

static void menu_open(void) {
    const char *rates[] = { bu_tr("自动", "Auto"), "44.1 kHz", "48 kHz", "88.2 kHz", "96 kHz", "176.4 kHz", "192 kHz", "352.8 kHz", "384 kHz" };
    const char *bits[] = { bu_tr("自动", "Auto"), bu_tr("16 位", "16-bit"), bu_tr("24 位", "24-bit"), bu_tr("32 位", "32-bit") };
    const char *modes[] = { "DAC", bu_tr("DAC + 控制", "DAC + control"), bu_tr("仅控制", "Control only") };
    bu_menu_init(&s_menu, app_title());
    if (!s_bt_app) {             /* what the computer is offered; a phone decides these itself */
        bu_menu_add_choice(&s_menu, M_MODE, 0, bu_tr("模式", "Mode"), modes, DAC_MODE_BT, s_cfg.mode);
        bu_menu_add_choice(&s_menu, M_RATE, 0, bu_tr("采样率", "Sample Rate"), rates, COUNT(rates), index_of(k_rates, COUNT(k_rates), s_cfg.rate));
        bu_menu_add_choice(&s_menu, M_BITS, 0, bu_tr("位深", "Bit Depth"), bits, COUNT(bits), index_of(k_bits, COUNT(k_bits), s_cfg.bits));
        const char *keys[] = { bu_tr("媒体", "Media"), bu_tr("键盘", "Keyboard") };
        const char *fn_opts[REMOTE_FN_COUNT];
        int is_zh = bu_lang_get() == BU_LANG_ZH;
        for (int i = 0; i < REMOTE_FN_COUNT; i++) fn_opts[i] = remote_fn_name((RemoteFnKey)i, is_zh);
        bu_menu_add_choice(&s_menu, M_KEYS, 0, bu_tr("按键布局", "Buttons"), keys, REMOTE_LAYOUTS, s_cfg.keys);
        bu_menu_add_choice(&s_menu, M_F1, 0, bu_tr("F1 按键", "F1 Key"), fn_opts, REMOTE_FN_COUNT, s_cfg.f1);
        bu_menu_add_choice(&s_menu, M_F2, 0, bu_tr("F2 按键", "F2 Key"), fn_opts, REMOTE_FN_COUNT, s_cfg.f2);
    } else {
        const char *onoff[] = { bu_tr("关", "Off"), bu_tr("开", "On") };
        bu_menu_add_choice(&s_menu, M_BT_AUTO, 0, bu_tr("自动回连", "Auto Reconnect"), onoff, 2, s_bt_cfg.auto_reconnect ? 1 : 0);
    }
    bu_menu_add_item(&s_menu, M_MUTE, 1, bu_tr("掌机静音", "Mute Handheld"), s_st.muted ? bu_tr("开", "On") : bu_tr("关", "Off"));
    bu_menu_add_item(&s_menu, M_ROUTE, 1, bu_tr("切换输出", "Switch Output"), "");
    bu_menu_add_item(&s_menu, M_SOUND, 1, bu_tr("音效", "Sound"), "MENU+START");
    bu_menu_add_item(&s_menu, M_EXIT, 1, s_bt_app ? bu_tr("退出蓝牙接收", "Leave Bluetooth In") : bu_tr("退出 DAC 模式", "Leave DAC Mode"), "");
    s_menu_rate = bu_menu_get_item_choice(&s_menu, M_RATE);
    s_menu.open = 1;
    s_menu.open_ms = bp_now_ms();
}

static void rate_answer(int yes) {
    if (yes) s_menu_rate = bu_menu_get_item_choice(&s_menu, M_RATE);
    else bu_menu_set_item_choice(&s_menu, M_RATE, s_menu_rate);
}

/* Returns 1 when the user wants to leave. */
static int menu_input(const BpInputEvent *ev) {
    int id = -1;
    bu_menu_handle_input(&s_menu, ev, &id);
    if (id == M_RATE) {
        int now = k_rates[bu_menu_get_item_choice(&s_menu, M_RATE)], was = k_rates[s_menu_rate];
        if (!now && was) high_ask(HIGH_AUTO, rate_answer);
        else if (now > DAC_CALM_RATE && was && was <= DAC_CALM_RATE) high_ask(HIGH_IN, rate_answer);
        else rate_answer(1);
    } else if (id == M_MUTE) {
        engine_set_muted(!s_st.muted);
        s_menu.open = 0;
    } else if (id == M_ROUTE) {
        panel_next_route();
        s_menu.open = 0;
    } else if (id == M_SOUND) {
        s_menu.open = 0;
        panel_open();
    } else if (id == M_EXIT) {
        s_menu.open = 0;
        return 1;
    }
    /* The computer sees a reconnect for every change, so apply it once, when the menu closes. */
    if (!s_menu.open && s_bt_app) {
        int ar = bu_menu_get_item_choice(&s_menu, M_BT_AUTO) ? 1 : 0;
        if (ar != s_bt_cfg.auto_reconnect) {
            s_bt_cfg.auto_reconnect = ar;
            btsink_set_auto_reconnect(ar);
        }
    }
    if (!s_menu.open && !s_bt_app) {
        int rate = k_rates[bu_menu_get_item_choice(&s_menu, M_RATE)], bits = k_bits[bu_menu_get_item_choice(&s_menu, M_BITS)];
        int mode = bu_menu_get_item_choice(&s_menu, M_MODE), keys = bu_menu_get_item_choice(&s_menu, M_KEYS);
        int f1 = bu_menu_get_item_choice(&s_menu, M_F1), f2 = bu_menu_get_item_choice(&s_menu, M_F2);
        DacCfg next = { mode, rate, bits, keys, f1, f2 };
        if (memcmp(&next, &s_cfg, sizeof(next)) != 0) {
            int fmt_changed = mode != s_cfg.mode || rate != s_cfg.rate || bits != s_cfg.bits;
            if (s_cfg.mode == DAC_MODE_KEYS && mode != DAC_MODE_KEYS) bi_player_preempt_others(BI_PLAYER_NONE);
            s_cfg = next;
            panel_save(&s_cfg);
            remote_release();
            remote_set_fn((RemoteFnKey)s_cfg.f1, (RemoteFnKey)s_cfg.f2);
            if (fmt_changed) engine_set_format((DacMode)mode, rate, bits);
        }
    }
    return 0;
}

/* What was unplugged since the last look. A restart of the port or of the engine is not an unplugging. */
static void notice_unplugged(const DacStatus *was, const DacStatus *st) {
    if (st->usb != DAC_USB_READY || was->usb != DAC_USB_READY || st->connected) s_lost = 0;
    else if (was->connected && !bt_mode()) {
        s_lost = 1;
        /* the page says it; an open menu would hide the page */
        if (s_menu.open || panel_is_open()) bu_toast_show(bu_tr("电脑已断开", "Computer disconnected"), BU_TOAST_WARN, 4000);
    }
    if (st->usb == DAC_USB_READY && was->usb == DAC_USB_READY && was->dac_present && !st->dac_present &&
        was->route == BI_ROUTE_USB && s_cfg.mode != DAC_MODE_KEYS)
        bu_toast_show(st->headphones ? bu_tr("小尾巴已拔出，改从耳机输出", "USB DAC unplugged; now playing on headphones")
                                     : bu_tr("小尾巴已拔出，改从扬声器输出", "USB DAC unplugged; now playing on the speaker"), BU_TOAST_WARN, 4000);
}

/* ---------------- main ---------------- */

static void cpu_floor(void) {
    int khz = 0;
    if (s_st.receiving) {
        const BiSoundCfg *c = panel_sound();
        khz = os_cpu_floor_khz((OsOutMode)c->os_out, (OsFilter)c->os_filter);
        int own = s_st.in_rate > 192000 ? 1200000 : s_st.in_rate > 96000 ? 1008000 : 816000;
        if (khz < own) khz = own;
    }
    bi_powertuner_audio_floor(khz, khz ? 2 : 0);
    /* Adaptive clock: follows the input rate and filter instead of the fixed floor above */
    int need = 408000;
    if (s_st.receiving) {
        const BiSoundCfg *c = panel_sound();
        /* the convolver counts like Tube H2: one more stage at the input rate */
        need = os_adaptive_dac_khz((OsOutMode)c->os_out, (OsFilter)c->os_filter, c->tube_on || c->style || c->ir_on, s_st.in_rate, s_bt_app);
    }
    bi_powertuner_adapt_steady(need, 2, 1);
    bi_powertuner_adapt_xruns(s_st.dropouts + s_st.overruns);
}

static void farewell(const char *msg) {
    bu_gfx_clear(bu_theme_color(BU_COL_BG));
    bu_draw_text_vcenter(BU_FONT_L, msg, 0, 0, BU_SCREEN_H, BU_SCREEN_W, BU_ALIGN_CENTER, bu_theme_color(BU_COL_TEXT_SUB));
    bu_gfx_present();
}

int main(int argc, char **argv) {
    s_bt_app = argc > 1 && strcmp(argv[1], "--bt") == 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (bp_init(BP_INIT_ALL_UI | BP_INIT_LED) != 0) return 1;
    if (bu_gfx_init(s_bt_app ? "BrickToDAP Bluetooth" : "BrickToDAP DAC") != 0) { bp_shutdown(); return 1; }
    bu_gfx_set_frosted_modals(1);

    bp_keep_awake_acquire("dac");
    FILE *pf = fopen("/tmp/brick_dac.pid", "w");     /* powertuner_daemon: DAC-mode charge limit */
    if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }
    panel_init(&s_cfg);
    if (s_bt_app) s_cfg.mode = DAC_MODE_BT;
    else if (s_cfg.mode < 0 || s_cfg.mode >= DAC_MODE_BT) s_cfg.mode = DAC_MODE_SOUND;
    if (s_cfg.keys < 0 || s_cfg.keys >= REMOTE_LAYOUTS) s_cfg.keys = REMOTE_MEDIA;
    if (s_cfg.f1 < 0 || s_cfg.f1 >= REMOTE_FN_COUNT) s_cfg.f1 = REMOTE_FN_GLOBAL;
    if (s_cfg.f2 < 0 || s_cfg.f2 >= REMOTE_FN_COUNT) s_cfg.f2 = REMOTE_FN_GLOBAL;
    remote_set_fn((RemoteFnKey)s_cfg.f1, (RemoteFnKey)s_cfg.f2);
    if (s_cfg.mode != DAC_MODE_KEYS) bi_player_preempt_others(BI_PLAYER_NONE);
    s_cfg.rate = k_rates[index_of(k_rates, COUNT(k_rates), s_cfg.rate)];
    s_cfg.bits = k_bits[index_of(k_bits, COUNT(k_bits), s_cfg.bits)];
    engine_start((DacMode)s_cfg.mode, s_cfg.rate, s_cfg.bits);

    BpSysStatus sys;
    bp_poll_sys_status(&sys);
    BuModal power = { 0 }, leave = { 0 };
    uint32_t last_sys = bp_now_ms(), last_poll = 0, repeat_at = 0;
    uint32_t linked_ms = bp_now_ms();
    int held_awake = 1;
    btsink_config(&s_bt_cfg);
    int held = -1, running = 1, poweroff = 0, dirty = 1, had_toast = 0;

    while (running && !g_quit) {
        BpInputEvent evs[16];
        int visible = !bp_is_screen_off() && !bp_dim_is_active();
        int popup = panel_is_open() || s_menu.open || power.open || leave.open;
        int meters = visible && !popup && s_st.connected && s_cfg.mode != DAC_MODE_KEYS && !still();
        int remote = has_keys() && s_st.connected && !popup && !bp_is_screen_off();
        unsigned int qk_sup = 0u;
        if (remote) {
            if (s_cfg.f1 != REMOTE_FN_GLOBAL) qk_sup |= BP_QK_SUPPRESS_F1;
            if (s_cfg.f2 != REMOTE_FN_GLOBAL) qk_sup |= BP_QK_SUPPRESS_F2;
        }
        bp_input_set_qk_suppress(qk_sup);
        if (remote) remote_tick();
        else remote_release();
        engine_set_metering(meters && s_st.receiving);
        int timeout = bp_is_screen_off() ? 500 : dirty ? 1 : meters && s_st.receiving ? 33 : popup || held >= 0 ? 28 : 100;
        int n = bu_loop_wait(timeout, evs, 16, &dirty);
        uint32_t now = bp_now_ms();
        bp_led_screen_follow("dac", 30, 1);

        int toast = bu_toast_is_active(now);
        if (toast != had_toast) dirty = 1;
        had_toast = toast;

        BpPowerKeyEvent pk = bp_powerkey_poll(now);
        if (pk == BP_PWRKEY_SHORT_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            else bu_screen_off();
            dirty = 1;
        } else if (pk == BP_PWRKEY_LONG_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            bu_modal_open_poweroff(&power);
            dirty = 1;
        }

        DacStatus st;
        engine_status(&st);
        DacStatus cmp = st;
        cmp.ppm = s_st.ppm;              /* these change all the time and are not shown */
        cmp.queued_ms = s_st.queued_ms;
        cmp.dropouts = s_st.dropouts;
        cmp.overruns = s_st.overruns;
        if (memcmp(&cmp, &s_st, sizeof(st)) != 0) dirty = 1;
        if (st.dropouts != s_st.dropouts) fprintf(stderr, "dropout %u (queued %.1f ms, %.0f ppm)\n", st.dropouts, st.queued_ms, st.ppm);
        if (st.overruns != s_st.overruns) fprintf(stderr, "input overrun %u (queued %.1f ms, %.0f ppm)\n", st.overruns, st.queued_ms, st.ppm);
        notice_unplugged(&s_st, &st);
        s_st = st;
        BtSinkInfo bt;
        btsink_info(&bt);
        if (memcmp(&bt, &s_bt, sizeof(bt)) != 0) dirty = 1;
        s_bt = bt;
        /* A receiver nobody is connected to must not keep the handheld up all night. */
        if (!bt_mode() || s_st.connected) linked_ms = now;
        int awake = now - linked_ms < (uint32_t)s_bt_cfg.idle_min * 60000u;
        if (awake != held_awake) {
            if (awake) bp_keep_awake_acquire("dac");
            else bp_keep_awake_release("dac");
            held_awake = awake;
        }
        cpu_floor();
        /* A boost brings a third core online and takes it away again: not while sound is coming in */
        if (n > 0 && !s_st.receiving) bi_powertuner_adapt_boost(1200000, 1500);
        if (now - last_poll >= 1000u) { last_poll = now; panel_poll(); }
        if (now - last_sys >= 4000u) { last_sys = now; bp_poll_sys_status(&sys); if (!still()) dirty = 1; }

        for (int i = 0; i < n && running; i++) {
            BpInputEvent *ev = &evs[i];
            if (ev->kind == BP_EV_QUIT) { running = 0; break; }
            if (ev->kind == BP_EV_FN_CHANGED) {
                BpInputConfig ic;
                bp_input_get_config(&ic);
                bp_input_set_hold(bp_fn_action_holds(ic.fn_action) ? ev->value : 0);
                if (bp_fn_action_dims(ic.fn_action)) bp_dim_set(ev->value ? 1 : 0, 2, 165);
                if (bp_fn_action_blanks(ic.fn_action)) {
                    if (ev->value) bu_screen_off();
                    else if (bp_is_screen_off()) bp_screen_wake();
                }
                if (bp_fn_action_pauses(ic.fn_action)) engine_set_muted(ev->value);
                dirty = 1;
                continue;
            }
            if (bp_is_screen_off()) continue;
            int was_dirty = dirty;
            dirty = 1;
            if (ev->kind == BP_EV_DIR_PRESS) { held = (int)ev->btn; repeat_at = now + BP_REPEAT_DELAY_MS; }
            else if (ev->kind == BP_EV_DIR_RELEASE && held == (int)ev->btn) held = -1;

            if (power.open) {
                BuModalResult r = bu_modal_handle_input(&power, ev);
                if (r == BU_MODAL_RES_PRIMARY) { poweroff = 1; running = 0; }
                else if (r == BU_MODAL_RES_TERTIARY) {
                    engine_stop();          /* the port must not be ours while the system sleeps */
                    bp_keep_awake_release("dac");
                    bu_screen_off();
                    (void)bp_system_deep_sleep();
                    bp_keep_awake_acquire("dac");
                    held_awake = 1;                 /* woken by hand: the idle time starts again */
                    linked_ms = bp_now_ms();
                    engine_start((DacMode)s_cfg.mode, s_cfg.rate, s_cfg.bits);
                }
            } else if (leave.open) {
                if (bu_modal_handle_input(&leave, ev) == BU_MODAL_RES_PRIMARY) running = 0;
            } else if (high_asking()) {
                high_input(ev);
            } else if (panel_is_open()) {
                panel_input(ev);
            } else if (s_menu.open) {
                if (menu_input(ev)) running = 0;
            } else if (ev->kind == BP_EV_MENU_START) {
                panel_open();
            } else if (bt_mode() && ev->kind == BP_EV_DIR_PRESS && (ev->btn == BP_BTN_LEFT || ev->btn == BP_BTN_RIGHT)) {
                btsink_command(ev->btn == BP_BTN_LEFT ? BTSINK_PREV : BTSINK_NEXT);
            } else if (remote && remote_input((RemoteLayout)s_cfg.keys, ev)) {
                dirty = was_dirty;      /* nothing on screen changes */
            } else if (ev->kind == BP_EV_PRESS) {
                if (ev->btn == BP_BTN_MENU) menu_open();
                else if (remote) continue;
                else if (ev->btn == BP_BTN_Y) panel_next_route();
                else if (ev->btn == BP_BTN_A && s_st.usb == DAC_USB_FAILED) { engine_stop(); engine_start((DacMode)s_cfg.mode, s_cfg.rate, s_cfg.bits); }
                else if (ev->btn == BP_BTN_A && bt_mode() && !s_st.connected && s_st.usb == DAC_USB_READY && btsink_has_last_device()) {
                    btsink_command(BTSINK_RECONNECT);
                    bu_toast_show(bu_tr("正在回连上一台设备…", "Reconnecting last device..."), BU_TOAST_INFO, 2500);
                }
                else if (ev->btn == BP_BTN_A && bt_mode()) btsink_command(BTSINK_PLAY_PAUSE);
                else if (ev->btn == BP_BTN_X && bt_mode()) engine_set_muted(!s_st.muted);
                else if (ev->btn == BP_BTN_A) engine_set_muted(!s_st.muted);
                else if (ev->btn == BP_BTN_B) {
                    if (!s_st.receiving) running = 0;
                    else bu_modal_open(&leave, BU_MODAL_CONFIRM, bt_mode() ? bu_tr("退出蓝牙接收？", "Leave Bluetooth In?") : bu_tr("退出 DAC 模式？", "Leave DAC mode?"),
                                       bt_mode() ? bu_tr("手机正在播放，退出后蓝牙连接会断开。", "The phone is playing; it will be disconnected.")
                                                 : bu_tr("电脑正在播放，退出后声音会回到电脑自己的设备。", "The computer is playing; its sound will move to another device."),
                                       bu_tr("退出", "Leave"), bu_tr("取消", "Cancel"));
                }
            }
        }
        if (!running) break;
        if (high_asking()) held = -1;       /* the key that brought the question up must not answer it */
        if (held >= 0 && now >= repeat_at && (panel_is_open() || s_menu.open)) {
            BpInputEvent rep = { .kind = BP_EV_DIR_PRESS, .btn = (BpButton)held, .value = 1 };
            if (panel_is_open()) panel_input(&rep);
            else menu_input(&rep);
            repeat_at = now + BP_REPEAT_STEP_MS;
            dirty = 1;
        }

        if (still()) s_needle[0] = s_needle[1] = 0.f;
        if (meters && needles_update()) dirty = 1;
        if (bp_is_screen_off() || !dirty) continue;
        dirty = 0;

        bu_gfx_clear(bu_theme_color(BU_COL_BG));
        BuTopbarModel tb = {
            .title = app_title(), .bat_pct = sys.bat_pct, .charging = sys.charging, .wifi_up = sys.wifi_up,
            .bt_connected = sys.bt_up, .clock_str = sys.clock_str, .hold_active = bp_input_is_hold_active(),
            .route_label = s_st.route == BI_ROUTE_USB ? "USB" : s_st.headphones ? bu_tr("耳机", "HP") : bu_tr("扬声器", "SPK"),
        };
        bu_draw_topbar(&tb);
        int playing = s_st.usb == DAC_USB_READY && s_st.connected;
        BuHintItem h[6];
        int nh = 0;
        int control = playing && has_keys();
        if (control) {}                 /* the page itself lists the buttons */
        else if (playing && bt_mode()) {
            h[nh++] = (BuHintItem){ "A", bu_tr("播放 / 暂停", "Play / Pause") };
            h[nh++] = (BuHintItem){ "< >", bu_tr("切歌", "Track") };
            h[nh++] = (BuHintItem){ "X", s_st.muted ? bu_tr("取消静音", "Unmute") : bu_tr("静音", "Mute") };
        }
        else if (playing) h[nh++] = (BuHintItem){ "A", s_st.muted ? bu_tr("取消静音", "Unmute") : bu_tr("静音", "Mute") };
        else if (s_st.usb == DAC_USB_FAILED) h[nh++] = (BuHintItem){ "A", bu_tr("重试", "Retry") };
        else if (bt_mode() && s_st.usb == DAC_USB_READY && btsink_has_last_device()) h[nh++] = (BuHintItem){ "A", bu_tr("回连上次设备", "Reconnect") };
        if (!control && s_cfg.mode != DAC_MODE_KEYS) h[nh++] = (BuHintItem){ "Y", bu_tr("切换输出", "Output") };
        if (s_cfg.mode != DAC_MODE_KEYS) h[nh++] = (BuHintItem){ "MENU+START", bu_tr("音效", "Sound") };
        if (!control) h[nh++] = (BuHintItem){ "MENU", bu_tr("菜单", "Menu") };
        h[nh++] = control ? (BuHintItem){ "MENU", bu_tr("菜单 / 退出", "Menu / Leave") } : (BuHintItem){ "B", bu_tr("退出", "Leave") };
        bu_draw_bottombar(h, nh);
        (void)bu_anim_take_pending();
        if (playing && s_cfg.mode == DAC_MODE_KEYS) draw_remote();
        else if (playing) draw_playing();
        else if (bt_mode()) draw_waiting_bt();
        else draw_waiting();
        panel_draw();
        if (s_menu.open) bu_menu_render(&s_menu, now);
        high_draw(now);
        if (leave.open) bu_modal_render(&leave, now);
        if (power.open) bu_modal_render(&power, now);
        bu_toast_render(now);
        bu_gfx_present();
        if (bu_anim_take_pending()) dirty = 1;
    }

    if (!poweroff && !bp_is_screen_off()) bi_splash_cover(NULL, NULL, BI_SPLASH_HOLD_RETURN);
    if (!bp_is_screen_off()) farewell(bt_mode() ? bu_tr("正在切回耳机模式…", "Restoring Bluetooth...") : bu_tr("正在断开电脑…", "Disconnecting..."));
    bi_powertuner_audio_floor(0, 0);
    bi_powertuner_adapt(0, 0, 0);
    bp_input_set_qk_suppress(0u);
    remote_release();
    engine_stop();
    panel_shutdown();
    bp_keep_awake_release("dac");
    unlink("/tmp/brick_dac.pid");
    bu_gfx_shutdown();
    bp_shutdown();
    if (poweroff) bp_system_poweroff();
    return 0;
}

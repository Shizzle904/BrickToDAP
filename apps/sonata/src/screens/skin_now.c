#define _GNU_SOURCE
/* Skinned Now Playing screens (turntable / jewel CD / cassette deck / magazine / petal).
 *
 * Every skin shows the same facts (title, artist, album, output chain, progress, lyrics) in
 * its own machine metaphor. Lyrics always have a home: a compact two-line slot in the
 * default view, and UP (g_lrc_view) expands them into a scrolling panel inside the same
 * layout. Colours come from the resolved palette; only geometry and motion differ. */
#include "../app_state.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static SonataStyle st;
static const SDL_Color K_BLACK = { 0, 0, 0, 255 };
static const SDL_Color K_WHITE = { 255, 255, 255, 255 };

static int fh(int f) { return fonts[f] ? TTF_FontHeight(fonts[f]) : S(24); }

/* ============================ now-playing facts ============================ */
typedef struct {
    int         song;
    const char *title, *artist, *album;
    int         qcur, qtot;
    double      el, dur, frac;
    int         seeking;
    char        t1[16], t2[16];
    char        chip[4][72];
    int         nchip;
    char        src[128];
} NowInfo;

static void fmt_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static void now_collect(NowInfo *ni, int song) {
    memset(ni, 0, sizeof(*ni));
    ni->song = song;
    const Song *s = &g_songs[song];
    ni->title = s->title;
    ni->artist = s->artist[0] ? s->artist : TR("未知艺人", "Unknown artist");
    ni->album = s->album;
    ni->qcur = -1;
    ni->qtot = engine_get_queue(NULL, 0, &ni->qcur);
    ni->seeking = (g_seek_pending && sn.valid && g_seek_song == sn.song);
    ni->el = ni->seeking ? g_seek_target : sn.elapsed;
    ni->dur = sn.dur;
    ni->frac = ni->dur > 0 ? ni->el / ni->dur : 0.0;
    if (ni->frac < 0) ni->frac = 0;
    if (ni->frac > 1) ni->frac = 1;
    fmt_time(ni->el, ni->t1);
    fmt_time(ni->dur, ni->t2);

    EngineAudioInfo ai;
    engine_get_audio_info(&ai);
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    if (ai.playing_valid) {
        char sr[24];
        fmt_khz(ai.sample_rate, sr, sizeof(sr));
        const char *bd = ai.is_float ? "32-bit Float"
                       : (ai.hw_bit_depth == 32 ? "32-bit" : (ai.hw_bit_depth == 24 ? "24-bit" : "16-bit"));
        int n = 0;
        if (ai.out_route == ENGINE_ROUTE_USB) {
            snprintf(ni->chip[n++], 72, "%s", ai.direct_hw ? "USB DAC hw" : "USB DAC");
            if (ai.os_is_native_dsd || ai.os_is_dop) {
                const OsOutMeta *om = os_out_meta(ai.os_out_mode);
                snprintf(ni->chip[n++], 72, "%s %s \xC2\xB7 %s", ai.os_is_dop ? "DoP" : "Native", om->short_badge, sr);
            } else {
                snprintf(ni->chip[n++], 72, "%s \xC2\xB7 %s", bd, sr);
                if (ai.os_out_mode != OS_OUT_OFF && ai.os_factor > 1)
                    snprintf(ni->chip[n++], 72, "%dx %s", ai.os_factor, os_filter_meta(ai.os_filter)->short_badge);
                else snprintf(ni->chip[n++], 72, "%s", TR("1x 原生直通", "1x Bit-Exact"));
            }
        } else if (ai.out_route == ENGINE_ROUTE_BT) {
            snprintf(ni->chip[n++], 72, "BT %.16s", ai.bt_codec[0] ? ai.bt_codec : "A2DP");
            snprintf(ni->chip[n++], 72, "%s \xC2\xB7 %s", ai.hw_bit_depth >= 24 ? "24-bit" : "16-bit", sr);
        } else if (ai.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
            snprintf(ni->chip[n++], 72, "%s", ust.hp_plugged ? TR("内置 3.5mm 直通", "3.5mm Direct") : TR("内置扬声器直通", "Speaker Direct"));
            snprintf(ni->chip[n++], 72, "%s \xC2\xB7 %s", ai.hw_bit_depth == 24 ? "24-bit" : "16-bit", sr);
            if (ai.os_out_mode != OS_OUT_OFF && ai.os_factor > 1)
                snprintf(ni->chip[n++], 72, "%dx %s", ai.os_factor, os_filter_meta(ai.os_filter)->short_badge);
        } else {
            snprintf(ni->chip[n++], 72, "%s", TR("系统混音", "System Mix"));
            snprintf(ni->chip[n++], 72, "16-bit \xC2\xB7 %s", sr);
        }
        int usb_eq = (ai.out_route == ENGINE_ROUTE_USB && ust.daemon_alive && ust.eq_enabled);
        int bi_eq  = (ai.out_route != ENGINE_ROUTE_USB && ust.daemon_alive && ust.builtin_eq_enabled);
        int loc_eq = (engine_has_active_eq() && !engine_get_eq_bypass());
        if (n < 4 && (usb_eq || bi_eq || loc_eq)) {
            if (usb_eq) snprintf(ni->chip[n++], 72, "USB EQ%s%.24s", ust.active_preset_name[0] ? " \xC2\xB7 " : "", ust.active_preset_name);
            else if (bi_eq) snprintf(ni->chip[n++], 72, "%s%s%.24s", TR("内置 EQ", "Built-in EQ"), ust.builtin_active_preset_name[0] ? " \xC2\xB7 " : "", ust.builtin_active_preset_name);
            else snprintf(ni->chip[n++], 72, "%s", TR("播放器 EQ", "Player EQ"));
        }
        if (n < 4 && engine_tube_active()) snprintf(ni->chip[n++], 72, "%s", TR("胆味 H2", "Tube H2"));
        ni->nchip = n;

        char ssr[24] = "";
        if (ai.src_sample_rate > 0) fmt_khz(ai.src_sample_rate, ssr, sizeof(ssr));
        const char *cd = ai.src_codec[0] ? ai.src_codec : "AUDIO";
        int o = snprintf(ni->src, sizeof(ni->src), "%s", cd);
        if (ai.src_bit_depth > 0 && o < (int)sizeof(ni->src)) o += snprintf(ni->src + o, sizeof(ni->src) - o, " \xC2\xB7 %d-bit", ai.src_bit_depth);
        if (ssr[0] && o < (int)sizeof(ni->src)) o += snprintf(ni->src + o, sizeof(ni->src) - o, " \xC2\xB7 %s", ssr);
        if (ai.src_bitrate_kbps > 0 && o < (int)sizeof(ni->src)) snprintf(ni->src + o, sizeof(ni->src) - o, " \xC2\xB7 %d kbps", ai.src_bitrate_kbps);
    }
}

static const char *status_word(void) {
    if (!sn.valid || sn.ended) return TR("待机", "STANDBY");
    return sn.paused ? TR("已暂停", "PAUSED") : TR("播放中", "PLAYING");
}

/* ============================ text helpers ============================ */
/* Split s so the first part fits w (UTF-8 safe, breaks on a space when possible). */
static void split_fit(int f, const char *s, int w, char *a, size_t an, const char **rest) {
    size_t len = strlen(s);
    if (chain_width(f, s) <= w || len >= an) {
        snprintf(a, an, "%s", s);
        *rest = s + strlen(s);
        if (len >= an) *rest = s + an - 1;
        return;
    }
    size_t lo = 0, hi = len;
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        while (mid > 0 && ((unsigned char)s[mid] & 0xC0) == 0x80) mid--;
        if (mid <= lo) break;
        memcpy(a, s, mid); a[mid] = 0;
        if (chain_width(f, a) <= w) lo = mid; else hi = mid - 1;
        while (hi > lo && ((unsigned char)s[hi] & 0xC0) == 0x80) hi--;
    }
    size_t cut = lo;
    for (size_t k = lo; k > lo / 2 && k > 0; k--) if (s[k] == ' ') { cut = k; break; }
    if (cut == 0) cut = lo ? lo : 1;
    memcpy(a, s, cut); a[cut] = 0;
    const char *r = s + cut;
    while (*r == ' ') r++;
    *rest = r;
}

/* Wrapped text with alignment (0 left, 1 centre); returns the height used */
static int text_wrap_al(int f, const char *s, int x, int y, int w, int max_lines, int align, SDL_Color c) {
    if (!s || !s[0]) return 0;
    int lh = fh(f), used = 0;
    const char *p = s;
    char line[256];
    for (int ln = 0; ln < max_lines && *p; ln++) {
        const char *rest;
        if (ln == max_lines - 1) { snprintf(line, sizeof(line), "%s", p); rest = p + strlen(p); }
        else split_fit(f, p, w, line, sizeof(line), &rest);
        sk_text(f, line, align == 1 ? x + w / 2 : x, y + used, w, align, c);
        used += lh;
        p = rest;
    }
    return used;
}

/* ============================ lyrics ============================ */
static int lrc_cur(void) {
    if (g_lrc.count <= 0) return -1;
    int i;
    if (g_lrc.synced) {
        if (g_lrc_manual && (int32_t)(SDL_GetTicks() - g_lrc_manual_until) < 0) i = g_lrc_manual_idx;
        else i = lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset);
    } else {
        i = g_lrc_scroll;
    }
    if (i >= g_lrc.count) i = g_lrc.count - 1;
    return i;   /* -1 = before the first timed line */
}

/* Compact lyric slot: current line (wrapped) + the next line or translation. Returns height. */
static int lrc_compact(int x, int y, int w, int align, int f_cur, int lines_cur, SDL_Color c_cur, SDL_Color c_next) {
    if (g_lrc.count <= 0) {
        sk_text(F_S, TR("\xE2\x99\xAA 暂无歌词 \xC2\xB7 支持同名 .lrc 或内嵌歌词", "\xE2\x99\xAA No lyrics \xC2\xB7 sidecar .lrc or embedded"),
                align == 1 ? x + w / 2 : x, y, w, align, sk_a(st.text_muted, 220));
        return fh(F_S);
    }
    int i = lrc_cur();
    const char *cur = (i >= 0 && g_lrc.lines[i].text[0]) ? g_lrc.lines[i].text : "\xE2\x99\xAA";
    int h = text_wrap_al(f_cur, cur, x, y, w, lines_cur, align, c_cur);
    const char *nx = NULL;
    SDL_Color cn = c_next;
    if (i >= 0 && g_lrc.lines[i].trans && g_lrc.lines[i].trans[0]) { nx = g_lrc.lines[i].trans; cn = st.accent; }
    else if (i + 1 < g_lrc.count) nx = g_lrc.lines[i + 1].text;
    if (nx && nx[0]) {
        sk_text(F_S, nx, align == 1 ? x + w / 2 : x, y + h + S(6), w, align, cn);
        h += S(6) + fh(F_S);
    }
    return h;
}

/* Expanded lyric panel with smooth line-to-line scrolling */
static void lrc_panel(int x, int y, int w, int h, int align, SDL_Color c_cur, SDL_Color c_dim) {
    static float s_pos = 0.0f;
    static int s_song = -9;
    int ax = (align == 1) ? x + w / 2 : x;
    if (g_lrc.count <= 0) {
        sk_text(F_M, TR("暂无歌词", "No lyrics found"), ax, y + h / 2 - S(30), w, align, st.text_sub);
        sk_text(F_S, TR("支持同名 .lrc 文件或内嵌 LYRICS 标签", "Supports sidecar .lrc or embedded LYRICS tag"),
                ax, y + h / 2 + S(6), w, align, st.text_muted);
        return;
    }
    int i = lrc_cur();
    float target = (float)(i < 0 ? -1 : i);
    if (s_song != g_lrc_song) { s_pos = target; s_song = g_lrc_song; }
    float d = target - s_pos;
    if (fabsf(d) > 6.0f) s_pos = target - (d > 0 ? 6.0f : -6.0f);
    if (fabsf(d) > 0.01f && g_sk.allowed) { s_pos += d * 0.22f; anim = 1; } else s_pos = target;

    const int P = S(50);
    int has_tr = (i >= 0 && g_lrc.lines[i].trans && g_lrc.lines[i].trans[0]);
    int cy = y + h / 2 - P / 2;
    SDL_Rect clip = { x - S(6), y, w + S(12), h };
    SDL_RenderSetClipRect(ren, &clip);
    int k0 = (int)floorf(s_pos) - h / P / 2 - 2, k1 = (int)ceilf(s_pos) + h / P / 2 + 2;
    if (k0 < 0) k0 = 0;
    if (k1 >= g_lrc.count) k1 = g_lrc.count - 1;
    for (int k = k0; k <= k1; k++) {
        int ly = cy + (int)((k - s_pos) * P);
        if (has_tr && k > i) ly += S(26);
        if (ly < y - S(2) || ly + P > y + h + S(2)) continue;      /* whole lines only: no half-cut rows */
        const char *tx = g_lrc.lines[k].text[0] ? g_lrc.lines[k].text : "\xE2\x99\xAA";
        if (k == i) {
            sk_text(F_M, tx, ax, ly + (P - fh(F_M)) / 2, w, align, c_cur);
            if (has_tr) sk_text(F_S, g_lrc.lines[k].trans, ax, ly + (P + fh(F_M)) / 2 + S(2), w, align, st.accent);
        } else {
            float dist = fabsf((float)k - s_pos);
            int a = 235 - (int)(dist * 38.0f);
            if (a < 60) a = 60;
            sk_text(F_S, tx, ax, ly + (P - fh(F_S)) / 2, w, align, sk_a(c_dim, a));
        }
    }
    SDL_RenderSetClipRect(ren, NULL);
    if (g_lrc.synced && g_lrc_manual && (int32_t)(SDL_GetTicks() - g_lrc_manual_until) < 0)
        sk_text(F_S, TR("预览 \xC2\xB7 4s 自动恢复", "Preview \xC2\xB7 4s"), x + w, y - S(4), S(220), 2, st.accent);
    if (fabsf(g_lrc_offset) >= 0.05f) {
        char ob[48];
        snprintf(ob, sizeof(ob), TR("偏移 %+.1fs", "Offset %+.1fs"), g_lrc_offset);
        sk_text(F_S, ob, x + w, y + h - fh(F_S), S(180), 2, st.accent);
    }
}

/* ============================ shared widgets ============================ */
static int chips_row(const NowInfo *ni, int x, int y, int w, int max_rows) {
    int ph = fh(F_S) + S(8), px = x, rows = 1;
    if (ph < S(30)) ph = S(30);
    for (int k = 0; k < ni->nchip; k++) {
        int need = chain_width(F_S, ni->chip[k]) + S(22);
        if (px > x && px + need > x + w) { if (rows >= max_rows) break; rows++; px = x; y += ph + S(8); }
        SDL_Color bd = (k == 0) ? st.accent : st.card_border;
        SDL_Color fg = (k == 0) ? st.accent : st.text_sub;
        int pw = draw_pill_badge(px, y, x + w - px, ni->chip[k], fg, st.pill_bg.r, st.pill_bg.g, st.pill_bg.b, 255,
                                 bd.r, bd.g, bd.b, 220);
        px += pw + S(8);
    }
    return y + ph;
}

static void progress_bar(int x, int y, int w, int h, double frac) {
    int r = h / 2;
    sk_fill_round(x, y, w, h, r, st.prog_track);
    int pw = (int)(w * frac);
    if (pw > 0) sk_fill_round(x, y, pw < h ? h : pw, h, r, st.prog_fill);
}

static void g_prev(int cx, int cy, int s, SDL_Color c) {
    tri_a(cx - s / 8, cy, s, -1, c.r, c.g, c.b, c.a);
    fill(cx - s / 8 - s * 6 / 10, cy - s / 2, S(4), s, c.r, c.g, c.b, c.a);
}
static void g_next(int cx, int cy, int s, SDL_Color c) {
    tri_a(cx + s / 8, cy, s, 1, c.r, c.g, c.b, c.a);
    fill(cx + s / 8 + s * 6 / 10 - S(4), cy - s / 2, S(4), s, c.r, c.g, c.b, c.a);
}
static void g_playpause(int cx, int cy, int s, int paused, SDL_Color c) {
    if (paused) tri_a(cx + s / 10, cy, s, 1, c.r, c.g, c.b, c.a);
    else {
        int bw = s / 4;
        fill(cx - bw - s / 10, cy - s / 2, bw, s, c.r, c.g, c.b, c.a);
        fill(cx + s / 10, cy - s / 2, bw, s, c.r, c.g, c.b, c.a);
    }
}

static void ic_shuffle(int cx, int cy, SDL_Color c) {
    int w = S(36), h = S(22), x0 = cx - w / 2, y0 = cy - h / 2;
    int ax = x0 + w * 28 / 100, bx = x0 + w * 62 / 100, xe = x0 + w - S(9);
    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
    thick_line(x0, y0 + h, ax, y0 + h, 0.f, 1.f); thick_line(ax, y0 + h, bx, y0, 0.f, 1.f); thick_line(bx, y0, xe, y0, 0.f, 1.f);
    thick_line(x0, y0, ax, y0, 0.f, 1.f); thick_line(ax, y0, bx, y0 + h, 0.f, 1.f); thick_line(bx, y0 + h, xe, y0 + h, 0.f, 1.f);
    tri_a(xe, y0, S(11), 1, c.r, c.g, c.b, c.a);
    tri_a(xe, y0 + h, S(11), 1, c.r, c.g, c.b, c.a);
}

static void ic_repeat(int cx, int cy, int mode, SDL_Color c) {
    int w = S(36), h = S(22), x0 = cx - w / 2, y0 = cy - h / 2, c4 = S(4), c8 = S(8);
    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
    thick_line(x0 + c4, y0, x0 + w - c8, y0, 0.f, 1.f);
    thick_line(x0 + w, y0 + c4, x0 + w, y0 + h - c4, 1.f, 0.f);
    thick_line(x0 + c8, y0 + h, x0 + w - c4, y0 + h, 0.f, 1.f);
    thick_line(x0, y0 + c4, x0, y0 + h - c4, 1.f, 0.f);
    tri_a(x0 + w - c8, y0, S(11), 1, c.r, c.g, c.b, c.a);
    tri_a(x0 + c8, y0 + h, S(11), -1, c.r, c.g, c.b, c.a);
    if (mode == 2) sk_text(F_S, "1", cx, cy - fh(F_S) / 2, 0, 1, c);
}

/* Five-key transport: shuffle, prev, play/pause, next, repeat. style: 0 flat, 1 round pills */
static void transport_row(int x, int w, int cy, int style) {
    SDL_Color on = st.accent, off = st.text_muted, fg = st.text;
    int step = w / 4;
    int xs[5] = { x, x + step, x + 2 * step, x + 3 * step, x + 4 * step };
    if (style == 1) {
        for (int k = 0; k < 5; k++) if (k != 2) sk_disc(xs[k], cy, S(28), st.pill_bg);
    }
    ic_shuffle(xs[0], cy, sn.shuffle ? on : off);
    g_prev(xs[1], cy, S(26), fg);
    sk_disc(xs[2], cy, S(36), st.accent);
    g_playpause(xs[2], cy, S(26), sn.paused || !sn.valid, st.bg);
    g_next(xs[3], cy, S(26), fg);
    ic_repeat(xs[4], cy, sn.repeat, sn.repeat ? on : off);
}

static SDL_Texture *cover_tex(int song) {
    if (now_tex) return now_tex;
    if (th_state && song >= 0 && song < th_n && th_state[song] == 2 && th_tex[song]) return th_tex[song];
    return NULL;
}

static void now_footer(void) {
    const char *hint = g_lrc_view
        ? TR("A 暂停   \xE2\x86\x91 收起歌词   \xE2\x86\x93 翻行   L2/R2 翻页   L1/R1 切歌   MENU 菜单   B 返回",
             "A Play   Up Close   Dn Line   L2/R2 Page   L1/R1 Track   MENU Menu   B Back")
        : TR("A 暂停   \xE2\x86\x91 展开歌词   \xE2\x86\x93 收藏   L1/R1 切歌   左右 快进   MENU 菜单   B 返回",
             "A Play   Up Lyrics   Dn Fav   L1/R1 Track   L/R Seek   MENU Menu   B Back");
    draw_footer(hint);
}

/* Analog VU meter face (turntable) */
static float s_vu[2];
static void vu_levels_update(void) {
    float l = 0.f, r = 0.f;
    if (sn.valid && !sn.paused) engine_get_vu(&l, &r);
    /* VU ballistics on a dB scale: -30 dBFS rests at the left stop, -3 dBFS reaches the red zone */
    float v[2];
    for (int c = 0; c < 2; c++) {
        float x = c ? r : l;
        v[c] = x > 1e-4f ? (20.0f * log10f(x) + 30.0f) / 30.0f : 0.0f;
        if (v[c] < 0.0f) v[c] = 0.0f;
    }
    for (int c = 0; c < 2; c++) {
        if (v[c] > 1.f) v[c] = 1.f;
        s_vu[c] += (v[c] - s_vu[c]) * (v[c] > s_vu[c] ? 0.35f : 0.12f);
        if (s_vu[c] > 0.002f && g_sk.allowed) anim_slow = anim_slow ? anim_slow : 33;
    }
}

static void vu_meter(int x, int y, int w, int h, float lvl, const char *ch) {
    SDL_Color face = sk_mix((SDL_Color){ 241, 233, 212, 255 }, st.accent, 0.05f);
    SDL_Color ink = { 46, 40, 32, 255 };
    SDL_Color red = sk_mix((SDL_Color){ 214, 72, 62, 255 }, st.danger, 0.3f);
    sk_fill_round(x, y, w, h, S(10), face);
    sk_outline(x, y, w, h, S(10), 1, st.card_border);
    float pvx = x + w / 2.0f, pvy = y + h - S(16);
    float R = h - S(36);
    for (int k = 0; k <= 20; k++) {
        float a = (-50.0f + k * 5.0f) * (float)M_PI / 180.0f;
        float sx = sinf(a), cy_ = -cosf(a);
        int major = (k % 4) == 0;
        float r0 = R - (major ? S(14) : S(8));
        sk_line(pvx + sx * r0, pvy + cy_ * r0, pvx + sx * R, pvy + cy_ * R, major ? 2.0f : 1.4f, k >= 15 ? red : ink);
    }
    for (int k = 0; k < 10; k++) {                       /* red zone band */
        float a = (25.0f + k * 2.5f) * (float)M_PI / 180.0f, a2 = a + 2.6f * (float)M_PI / 180.0f;
        float r0 = R + S(2), r1 = R + S(6);
        sk_quad(pvx + sinf(a) * r0, pvy - cosf(a) * r0, pvx + sinf(a2) * r0, pvy - cosf(a2) * r0,
                pvx + sinf(a2) * r1, pvy - cosf(a2) * r1, pvx + sinf(a) * r1, pvy - cosf(a) * r1, red);
    }
    sk_text(F_S, "VU", (int)pvx, (int)(pvy - R * 0.55f), 0, 1, ink);
    sk_text(F_S, ch, x + S(12), y + h - fh(F_S) - S(6), 0, 0, sk_a(ink, 200));
    float na = (-50.0f + 100.0f * lvl) * (float)M_PI / 180.0f;
    sk_line(pvx, pvy, pvx + sinf(na) * (R + S(4)), pvy - cosf(na) * (R + S(4)), 2.2f, (SDL_Color){ 28, 26, 24, 255 });
    sk_disc((int)pvx, (int)pvy, S(8), ink);
    sk_fill_round(x + S(4), y + S(4), w - S(8), h / 2 - S(4), S(8), sk_a(K_WHITE, 26));   /* glass */
}

/* ============================ 唱机 Turntable ============================ */
static void now_turntable(const NowInfo *ni) {
    sk_fill(0, 0, W, H, st.bg);
    int px = S(28), py = S(20), pw = S(540), ph = S(690), pr = S(st.card_radius + 4);
    sk_fill_round(px, py, pw, ph, pr, st.bg_alt);
    sk_outline(px, py, pw, ph, pr, 1, st.card_border);

    int cx = px + S(270), cy = py + S(268);
    float ang = (float)fmod(g_sk.spin_ms * 360.0 / 5400.0, 360.0);
    sk_disc(cx, cy, S(245), st.card);
    sk_ring(cx, cy, S(245), S(2), st.card_border);
    sk_disc(cx + S(4), cy + S(10), S(226), sk_a(K_BLACK, 90));
    SDL_Texture *cv = cover_tex(ni->song);
    int lab = S(182);
    if (cv) sk_tex(cv, cx - lab / 2, cy - lab / 2, lab, lab, ang, 255);
    else sk_disc(cx, cy, S(92), st.accent);
    sk_tex(sk_vinyl_tex(), cx - S(225), cy - S(225), S(450), S(450), 0.0f, 255);
    sk_ring(cx, cy, S(91), S(3), (SDL_Color){ 12, 12, 12, 255 });
    if (!cv) {
        float a = ang * (float)M_PI / 180.0f;
        sk_disc(cx + (int)(S(58) * cosf(a)), cy + (int)(S(58) * sinf(a)), S(8), sk_a(st.bg, 170));
    }
    sk_disc(cx, cy, S(7), st.card);
    sk_quad(cx - S(32), cy - S(218), cx + S(8), cy - S(220), cx + S(4), cy - S(96), cx - S(14), cy - S(96), sk_a(K_WHITE, 16));
    sk_quad(cx + S(32), cy + S(218), cx - S(8), cy + S(220), cx - S(4), cy + S(96), cx + S(14), cy + S(96), sk_a(K_WHITE, 12));

    /* Tonearm: rests off the record, swings onto the run-in groove while playing */
    float pvx = px + S(492), pvy = py + S(56), len = (float)S(318);
    float a = (2.0f + 21.0f * sk_ease_io(g_sk.arm)) * (float)M_PI / 180.0f;
    float ux = -sinf(a), uy = cosf(a), nx = -uy, ny = ux;
    float ex = pvx + ux * len, ey = pvy + uy * len;
    sk_disc((int)(pvx - ux * S(34)), (int)(pvy - uy * S(34)), S(15), st.card_sel);
    sk_quad(pvx + nx * S(4), pvy + ny * S(4), ex + nx * S(3), ey + ny * S(3), ex - nx * S(3), ey - ny * S(3),
            pvx - nx * S(4), pvy - ny * S(4), st.text_sub);
    float hx = ux * cosf(0.5f) - uy * sinf(0.5f), hy = ux * sinf(0.5f) + uy * cosf(0.5f), hnx = -hy, hny = hx;
    float hl = (float)S(32), hw = (float)S(9);
    sk_quad(ex + hnx * hw, ey + hny * hw, ex + hx * hl + hnx * hw, ey + hy * hl + hny * hw,
            ex + hx * hl - hnx * hw, ey + hy * hl - hny * hw, ex - hnx * hw, ey - hny * hw, st.text);
    sk_disc((int)pvx, (int)pvy, S(26), st.card);
    sk_ring((int)pvx, (int)pvy, S(26), S(2), st.card_border);
    sk_disc((int)pvx, (int)pvy, S(9), st.accent);

    int by = cy + S(268);
    sk_text(F_S, "33-1/3 RPM", px + S(32), by, S(200), 0, st.text_sub);
    sk_text(F_S, status_word(), px + pw - S(32), by, S(220), 2, st.accent);
    progress_bar(px + S(32), by + S(34), pw - S(64), S(6), ni->frac);
    sk_text(F_S, ni->t1, px + S(32), by + S(50), S(160), 0, ni->seeking ? st.accent : st.text_sub);
    sk_text(F_S, ni->t2, px + pw - S(32), by + S(50), S(160), 2, st.text_sub);

    /* Right column */
    int x0 = S(600), w = S(396), y = S(38);
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "SONATA  \xC2\xB7  %s", status_word());
    sk_text(F_S, hdr, x0, y, w, 0, st.accent);
    y += S(30);
    y += draw_text_wrap(F_L, ni->title, x0, y, w, S(84), st.text) + S(6);
    sk_text(F_M, ni->artist, x0, y, w, 0, st.text_sub);
    y += fh(F_M) + S(4);
    char alb[200];
    if (ni->album[0] && ni->qtot > 0 && ni->qcur >= 0) snprintf(alb, sizeof(alb), TR("收录于《%s》 \xC2\xB7 %d / %d", "From \"%s\" \xC2\xB7 %d / %d"), ni->album, ni->qcur + 1, ni->qtot);
    else snprintf(alb, sizeof(alb), "%s", ni->album);
    sk_text(F_S, alb, x0, y, w, 0, st.text_muted);
    y += fh(F_S) + S(14);
    int cy_tr = S(650);
    if (g_lrc_view) {
        lrc_panel(x0, y + S(8), w, cy_tr - S(52) - (y + S(8)), 0, st.text, st.text_sub);
    } else {
        y = chips_row(ni, x0, y, w, 2) + S(20);
        int vu_y = S(440);
        if (y < S(300)) y = S(300);
        sk_fill(x0, y - S(10), S(3), S(70), st.accent);              /* lyric slot marker */
        lrc_compact(x0 + S(16), y - S(8), w - S(16), 0, F_M, 2, st.text, st.text_muted);
        vu_levels_update();
        int vw = (w - S(16)) / 2;
        vu_meter(x0, vu_y, vw, S(140), s_vu[0], "L");
        vu_meter(x0 + vw + S(16), vu_y, vw, S(140), s_vu[1], "R");
    }
    transport_row(x0 + S(22), w - S(44), cy_tr, 0);
}

/* ============================ CD 盒 Jewel case ============================ */
static void now_cd(const NowInfo *ni) {
    sk_fill(0, 0, W, H, st.bg);
    const int bx = S(44), by = S(40), bw = S(420), bh = S(372), hinge = S(18);
    sk_fill_round(bx + S(6), by + S(10), bw, bh, S(8), sk_a(K_BLACK, 90));
    sk_fill_round(bx, by, bw, bh, S(6), (SDL_Color){ 20, 20, 21, 255 });
    int cx = bx + hinge + (bw - hinge) / 2, cy = by + bh / 2;
    float ang = (float)fmod(g_sk.spin_ms * 360.0 / 3600.0, 360.0);
    sk_disc(cx, cy, S(56), (SDL_Color){ 52, 52, 54, 255 });
    for (int k = 0; k < 12; k++) {
        float a = k * 30.0f * (float)M_PI / 180.0f;
        sk_rot_rect(cx + (int)(S(46) * cosf(a)) - S(5), cy + (int)(S(46) * sinf(a)) - S(2), S(10), S(4), k * 30.0f, (SDL_Color){ 34, 34, 36, 255 });
    }
    const int dr = S(160);
    sk_tex(sk_cd_tex(), cx - dr, cy - dr, dr * 2, dr * 2, 0.0f, 255);
    if (now_round_tex) sk_tex(now_round_tex, cx - dr + S(3), cy - dr + S(3), dr * 2 - S(6), dr * 2 - S(6), ang, 228);
    sk_tex(sk_sheen_tex(), cx - dr, cy - dr, dr * 2, dr * 2, 0.0f, 255);
    sk_disc(cx, cy, S(48), (SDL_Color){ 233, 238, 242, 200 });
    sk_ring(cx, cy, S(48), S(2), sk_a(K_WHITE, 110));
    float a = ang * (float)M_PI / 180.0f;
    sk_disc(cx + (int)(S(33) * cosf(a)), cy + (int)(S(33) * sinf(a)), S(4), (SDL_Color){ 120, 126, 134, 220 });
    sk_ring(cx, cy, S(26), S(2), (SDL_Color){ 150, 156, 164, 180 });
    sk_disc(cx, cy, S(17), (SDL_Color){ 18, 18, 18, 255 });

    /* Lid with the booklet: hinged left, folds open while playing */
    float lt = sk_ease_oc(g_sk.lid);
    int lid_full = bw - hinge, lid_w = (int)(lid_full * (1.0f - 0.95f * lt)), lx = bx + hinge;
    if (lid_w > 2) {
        SDL_Texture *cv = cover_tex(ni->song);
        if (cv) { SDL_Rect d = { lx, by, lid_w, bh }; SDL_SetTextureAlphaMod(cv, 255); SDL_RenderCopy(ren, cv, NULL, &d); }
        else {
            sk_fill(lx, by, lid_w, bh, st.card);
            if (lid_w > S(220)) sk_text_vc(F_L, "SONATA", lx + lid_w / 2, by + bh / 2 - S(30), S(60), lid_w, 1, st.accent);
        }
        sk_quad(lx + lid_w * 0.55f, by, lx + lid_w * 0.75f, by, lx + lid_w * 0.35f, by + bh, lx + lid_w * 0.15f, by + bh, sk_a(K_WHITE, 34));
        sk_fill(lx + lid_w - S(2), by, S(2), bh, sk_a(K_WHITE, 80));
    }
    sk_fill_round(bx, by, hinge, bh, S(6), (SDL_Color){ 46, 46, 48, 255 });
    for (int k = by + S(14); k < by + bh - S(10); k += S(22)) sk_fill(bx + S(4), k, hinge - S(8), S(2), (SDL_Color){ 70, 70, 74, 255 });
    sk_outline(bx, by, bw, bh, S(6), 1, sk_a(K_WHITE, 40));

    /* Info column */
    int x0 = S(504), w = S(492), y = S(44);
    char hdr[64];
    snprintf(hdr, sizeof(hdr), "SONATA  \xC2\xB7  %s", status_word());
    sk_text(F_S, hdr, x0, y, w, 0, st.accent);
    y += S(30);
    y += draw_text_wrap(F_L, ni->title, x0, y, w, S(84), st.text) + S(6);
    char sub[300];
    if (ni->album[0]) snprintf(sub, sizeof(sub), "%s  \xC2\xB7  %s", ni->artist, ni->album);
    else snprintf(sub, sizeof(sub), "%s", ni->artist);
    sk_text(F_M, sub, x0, y, w, 0, st.text_sub);
    y += fh(F_M) + S(12);
    y = chips_row(ni, x0, y, w, 1) + S(18);
    if (y < S(270)) y = S(270);
    progress_bar(x0, y, w, S(6), ni->frac);
    sk_text(F_S, ni->t1, x0, y + S(14), S(160), 0, ni->seeking ? st.accent : st.text_sub);
    sk_text(F_S, ni->t2, x0 + w, y + S(14), S(160), 2, st.text_sub);
    transport_row(x0 + S(30), w - S(60), y + S(80), 0);

    /* Bottom: lyric band + spectrum strip (expanded lyrics take the whole strip) */
    int band_y = S(432);
    if (g_lrc_view) {
        sk_fill(S(28), band_y, W - S(56), 1, st.card_border);
        lrc_panel(S(60), band_y + S(12), W - S(120), H - S(48) - band_y - S(16), 1, st.text, st.text_sub);
    } else {
        int f_cur = F_L;
        int li = lrc_cur();
        if (g_lrc.count > 0 && li >= 0 && chain_width(F_L, g_lrc.lines[li].text) > W - S(120)) f_cur = F_M;
        lrc_compact(S(60), band_y + S(6), W - S(120), 1, f_cur, 1, st.text, st.text_muted);
        /* Left half = L channel, right half = R channel, low to high frequency in each */
        enum { HALF = 24 };
        float lv[2][HALF];
        vis_levels_stereo(lv[0], lv[1], HALF);
        static float peak[2][HALF];
        int sx = S(28), sw = W - S(56), gap = S(6), split = S(24), top = S(560), base = H - S(48);
        int hw = (sw - split) / 2;
        int bwid = (hw - gap * (HALF - 1)) / HALF;
        for (int c = 0; c < 2; c++) {
            int x0 = sx + c * (hw + split);
            sk_text(F_S, c ? "R" : "L", x0, top - fh(F_S), S(24), 0, st.text_sub);
            for (int b = 0; b < HALF; b++) {
                float v = powf(lv[c][b] < 0.f ? 0.f : lv[c][b], 1.5f) * 0.9f;
                int hgt = (int)(v * (base - top));
                if (hgt < S(3)) hgt = S(3);
                int x = x0 + b * (bwid + gap);
                sk_fill_round(x, base - hgt, bwid, hgt, S(3), sk_a(sk_mix(st.vu_low, st.vu_peak, v), 105));
                if (v > peak[c][b]) peak[c][b] = v; else peak[c][b] -= 0.02f;
                if (peak[c][b] < 0) peak[c][b] = 0;
                sk_fill(x, base - (int)(peak[c][b] * (base - top)) - S(4), bwid, S(3), sk_a(st.vu_peak, 200));
            }
        }
    }
}

/* ============================ 磁带机 Cassette deck ============================ */
static void draw_reel(int cx, int cy, int pack_d, float deg) {
    if (pack_d > 0) sk_disc(cx, cy, pack_d / 2, (SDL_Color){ 59, 42, 30, 255 });
    sk_disc(cx, cy, S(22), (SDL_Color){ 236, 236, 236, 255 });
    for (int k = 0; k < 6; k++) {
        float a = (deg + k * 60.0f) * (float)M_PI / 180.0f;
        int tx = cx + (int)(S(13) * cosf(a)), ty = cy + (int)(S(13) * sinf(a));
        sk_rot_rect(tx - S(5), ty - S(2), S(10), S(5), deg + k * 60.0f, (SDL_Color){ 150, 150, 150, 255 });
    }
    sk_disc(cx, cy, S(7), (SDL_Color){ 40, 40, 40, 255 });
}

/* Corner-crescent mask for the shell: opaque where the well ring shows (inside the shell's
 * rounded edge, outside the inset cover's rounded edge), so the full-bleed cover keeps a
 * uniform gap M from the shell border and rounded corners like a real cassette. */
static SDL_Texture *g_ring_mask;
static int          g_ring_w, g_ring_h, g_ring_r, g_ring_m;
static SDL_Texture *ring_mask(int w, int h, int R, int M) {
    if (g_ring_mask && g_ring_w == w && g_ring_h == h && g_ring_r == R && g_ring_m == M)
        return g_ring_mask;
    if (g_ring_mask) { SDL_DestroyTexture(g_ring_mask); g_ring_mask = NULL; }
    uint8_t *px = (uint8_t *)calloc((size_t)w * h, 4);
    if (!px) return NULL;
    for (int yy = 0; yy < h; yy++) {
        for (int xx = 0; xx < w; xx++) {
            float fx = xx + 0.5f, fy = yy + 0.5f;
            float dx = fmaxf(fmaxf((float)R - fx, fx - (w - 1.0f - R)), 0.0f);
            float dy = fmaxf(fmaxf((float)R - fy, fy - (h - 1.0f - R)), 0.0f);
            int in_shell = (dx == 0.0f || dy == 0.0f || dx * dx + dy * dy <= (float)R * R);
            float ix = fx - M, iy = fy - M;
            float dx2 = fmaxf(fmaxf((float)(R - M) - ix, ix - (w - 1.0f - R - M)), 0.0f);
            float dy2 = fmaxf(fmaxf((float)(R - M) - iy, iy - (h - 1.0f - R - M)), 0.0f);
            int in_cover = (dx2 == 0.0f || dy2 == 0.0f || dx2 * dx2 + dy2 * dy2 <= (float)(R - M) * (R - M));
            uint8_t *o = px + ((size_t)yy * w + xx) * 4;
            o[0] = o[1] = o[2] = 255;
            o[3] = (in_shell && !in_cover) ? 255 : 0;
        }
    }
    g_ring_mask = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!g_ring_mask) { free(px); return NULL; }
    SDL_UpdateTexture(g_ring_mask, NULL, px, w * 4);
    SDL_SetTextureBlendMode(g_ring_mask, SDL_BLENDMODE_BLEND);
    free(px);
    g_ring_w = w; g_ring_h = h; g_ring_r = R; g_ring_m = M;
    return g_ring_mask;
}

/* Frosted-glass backdrop for the title strip: the cover is GPU-downsampled to 96x60 (bilinear
 * 2:1 averaging), box-blurred on the CPU once per song and cached; the strip then copies a top
 * slice of that blur, so the glass really blurs what is behind it instead of just tinting. */
#define FROST_BW 96
#define FROST_BH 60
static SDL_Texture *g_frost_blur;
static int         g_frost_blur_song = -1;

static void frost_blur_box(uint8_t *img, uint8_t *tmp, int w, int h, int r) {
    const int win = 2 * r + 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = img + (size_t)y * w * 4;
        uint8_t *out = tmp + (size_t)y * w * 4;
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int k = -r; k <= r; k++) sum += row[(k < 0 ? 0 : (k >= w ? w - 1 : k)) * 4 + c];
            for (int x = 0; x < w; x++) {
                out[x * 4 + c] = (uint8_t)(sum / win);
                int xa = x + r + 1 >= w ? w - 1 : x + r + 1;
                int xr = x - r < 0 ? 0 : x - r;
                sum += row[xa * 4 + c] - row[xr * 4 + c];
            }
        }
    }
    for (int x = 0; x < w; x++) {
        for (int c = 0; c < 3; c++) {
            int sum = 0;
            for (int k = -r; k <= r; k++) sum += tmp[((size_t)(k < 0 ? 0 : (k >= h ? h - 1 : k)) * w + x) * 4 + c];
            for (int y = 0; y < h; y++) {
                img[((size_t)y * w + x) * 4 + c] = (uint8_t)(sum / win);
                int ya = y + r + 1 >= h ? h - 1 : y + r + 1;
                int yr = y - r < 0 ? 0 : y - r;
                sum += tmp[((size_t)ya * w + x) * 4 + c] - tmp[((size_t)yr * w + x) * 4 + c];
            }
        }
    }
}

static SDL_Texture *g_frost_strip;
static int          g_frost_strip_song = -1;
static int          g_frost_strip_sw, g_frost_strip_sh;
static SDL_Texture *frost_blur_tex(int song, SDL_Texture *cv);

/* The strip's blurred backdrop, baked per song with a rounded-rect alpha so the square blur
 * slice cannot leak dark corners outside the glass outline */
static SDL_Texture *frost_strip_tex(int song, SDL_Texture *cv, int sw, int sh) {
    SDL_Texture *fb = frost_blur_tex(song, cv);
    if (!fb) return NULL;
    if (g_frost_strip_song == song && g_frost_strip &&
        g_frost_strip_sw == sw && g_frost_strip_sh == sh) return g_frost_strip;
    g_frost_strip_song = song;
    g_frost_strip_sw = sw;
    g_frost_strip_sh = sh;
    uint8_t *px = (uint8_t *)calloc((size_t)sw * sh * 4, 1);
    if (!px) return g_frost_strip;
    SDL_Texture *cap = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, sw, sh);
    if (!cap) { free(px); return g_frost_strip; }
    SDL_SetRenderTarget(ren, cap);
    SDL_RenderCopy(ren, fb, &(SDL_Rect){ 0, 0, FROST_BW, FROST_BH / 3 }, NULL);
    SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, px, sw * 4);
    SDL_SetRenderTarget(ren, NULL);
    SDL_DestroyTexture(cap);
    const float r = (float)S(12);
    for (int yy = 0; yy < sh; yy++) {
        for (int xx = 0; xx < sw; xx++) {
            float fx = xx + 0.5f, fy = yy + 0.5f;
            float dx = fmaxf(fmaxf(r - fx, fx - (sw - 1.0f - r)), 0.0f);
            float dy = fmaxf(fmaxf(r - fy, fy - (sh - 1.0f - r)), 0.0f);
            px[((size_t)yy * sw + xx) * 4 + 3] =
                (dx == 0.0f || dy == 0.0f || dx * dx + dy * dy <= r * r) ? 255 : 0;
        }
    }
    if (g_frost_strip) SDL_DestroyTexture(g_frost_strip);
    g_frost_strip = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, sw, sh);
    if (!g_frost_strip) { free(px); return NULL; }
    SDL_SetTextureBlendMode(g_frost_strip, SDL_BLENDMODE_BLEND);
    SDL_UpdateTexture(g_frost_strip, NULL, px, sw * 4);
    free(px);
    return g_frost_strip;
}

static SDL_Texture *frost_blur_tex(int song, SDL_Texture *cv) {
    if (!cv) return NULL;
    if (song == g_frost_blur_song) return g_frost_blur;
    g_frost_blur_song = song;
    uint8_t *px = (uint8_t *)calloc((size_t)FROST_BW * FROST_BH * 4, 1);
    if (!px) return g_frost_blur;
    SDL_Texture *cap = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, FROST_BW, FROST_BH);
    if (!cap) { free(px); return g_frost_blur; }
    SDL_SetRenderTarget(ren, cap);
    SDL_RenderCopy(ren, cv, NULL, NULL);
    SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, px, FROST_BW * 4);
    SDL_SetRenderTarget(ren, NULL);
    uint8_t *tmp = (uint8_t *)malloc((size_t)FROST_BW * FROST_BH * 4);
    if (tmp) {
        frost_blur_box(px, tmp, FROST_BW, FROST_BH, 2);
        frost_blur_box(px, tmp, FROST_BW, FROST_BH, 2);
        free(tmp);
    }
    SDL_DestroyTexture(cap);
    if (g_frost_blur) SDL_DestroyTexture(g_frost_blur);
    g_frost_blur = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, FROST_BW, FROST_BH);
    if (!g_frost_blur) { free(px); return NULL; }
    SDL_SetTextureBlendMode(g_frost_blur, SDL_BLENDMODE_BLEND);
    SDL_UpdateTexture(g_frost_blur, NULL, px, FROST_BW * 4);
    free(px);
    return g_frost_blur;
}

static void cassette_shell(const NowInfo *ni, int x, int y) {
    const int w = S(590), h = S(360);
    const int M = S(10), R = S(28);          /* uniform cover gap + cassette-style corner radius */
    const SDL_Color well = sk_mix(st.bg, K_BLACK, 0.25f);
    sk_fill_round(x, y, w, h, R, well);

    /* Cover fills the inset shell face (centre-cropped), corners trimmed by the ring mask */
    SDL_Rect face = { x + M, y + M, w - 2 * M, h - 2 * M };
    SDL_Texture *cv = cover_tex(ni->song);
    if (cv) {
        int tw = 0, th = 0;
        SDL_QueryTexture(cv, NULL, NULL, &tw, &th);
        float ar = (float)face.w / (float)face.h;
        SDL_Rect src = { 0, 0, tw, th };
        if ((float)tw / (float)th > ar) { src.w = (int)(th * ar); src.x = (tw - src.w) / 2; }
        else { src.h = (int)(tw / ar); src.y = (th - src.h) / 2; }
        SDL_SetTextureAlphaMod(cv, 255);
        SDL_RenderCopy(ren, cv, &src, &face);
        SDL_Texture *msk = ring_mask(w, h, R, M);
        if (msk) {
            /* Only the corner crescents carry alpha: copy four small squares instead of
             * blending the whole face every frame */
            SDL_SetTextureColorMod(msk, well.r, well.g, well.b);
            const int CS = R + S(4);
            SDL_Rect s4[4] = { { 0, 0, CS, CS }, { w - CS, 0, CS, CS }, { 0, h - CS, CS, CS }, { w - CS, h - CS, CS, CS } };
            SDL_Rect d4[4] = { { x, y, CS, CS }, { x + w - CS, y, CS, CS }, { x, y + h - CS, CS, CS }, { x + w - CS, y + h - CS, CS, CS } };
            for (int i = 0; i < 4; i++) SDL_RenderCopy(ren, msk, &s4[i], &d4[i]);
        }
    } else {
        sk_fill_round(face.x, face.y, face.w, face.h, R - M, st.bg_alt);
        for (int k = 0; k < 5; k++) sk_fill(face.x + S(12), face.y + S(60) + k * S(56), face.w - S(24), S(22), sk_a(k % 2 ? st.accent2 : st.accent, 130));
    }

    /* Title strip pinned to the very top of the tape face: real backdrop blur (cached per song)
     * plus a colour tint and top sheen; no badge, title only */
    const int G = S(10), TS = S(48), HH = S(36);
    const int sh = TS - S(8);
    /* Inset from the face edges so the strip never overlaps the corner screws */
    SDL_Rect strip = { face.x + S(28), face.y + S(4), face.w - S(56), sh };
    SDL_Texture *fb = frost_strip_tex(ni->song, cv, strip.w, strip.h);
    if (fb) SDL_RenderCopy(ren, fb, NULL, &strip);
    sk_fill_round(strip.x, strip.y, strip.w, strip.h, S(12), st.light ? sk_a(K_WHITE, 150) : sk_a(K_BLACK, 120));
    sk_fill_round(strip.x, strip.y, strip.w, sh / 2, S(12), sk_a(K_WHITE, 20));
    sk_outline(strip.x, strip.y, strip.w, strip.h, S(12), 1, sk_a(st.card_border, 140));
    SDL_Color ink = st.light ? (SDL_Color){ 31, 27, 22, 255 } : st.text;
    sk_text_vc(F_M, ni->title, strip.x + S(12), strip.y, sh, strip.w - S(24), 0, ink);

    /* Reel window: capsule cut-out hugging the reel window, centred in the free band */
    const int ww = S(310), wh = S(96);
    const int hw = ww + S(16), hh = wh + S(16);
    const int zone_top = face.y + TS + G, zone_bot = y + h - M - HH - G;
    const int hx = x + (w - hw) / 2;
    const int hy = zone_top + (zone_bot - zone_top - hh) / 2;
    sk_fill_round(hx, hy, hw, hh, hh / 2, well);
    const int wx = hx + (hw - ww) / 2, wy = hy + (hh - wh) / 2;
    sk_fill_round(wx - S(4), wy - S(4), ww + S(8), wh + S(8), (wh + S(8)) / 2, st.bg_alt);
    sk_fill_round(wx, wy, ww, wh, wh / 2, (SDL_Color){ 13, 13, 13, 255 });
    float deg = (float)fmod(g_sk.spin_ms * 360.0 / 2200.0, 360.0);
    float p = (float)ni->frac;
    draw_reel(wx + S(56), wy + wh / 2, (int)(S(92) - S(44) * p), deg);
    draw_reel(wx + ww - S(56), wy + wh / 2, (int)(S(48) + S(44) * p), deg);
    sk_fill_round(wx, wy, ww, wh, wh / 2, sk_a(K_WHITE, 14));

    /* Head opening: clean trapezoid well band (v3 width) below the tape strip, no cover behind
     * it; the mechanism sits low so it is not fully embedded in the band */
    const int ox = x + S(170), ow = S(250), oy = y + h - M - HH;
    sk_fill(ox + S(8), oy + HH - S(10), ow - S(16), S(3), (SDL_Color){ 74, 54, 38, 255 }); /* tape strip low in the band */
    sk_quad(ox + S(24), oy, ox + ow - S(24), oy, ox + ow, oy + HH, ox, oy + HH, well);
    float e = sk_ease_oc(g_sk.head);
    int off = (int)((1.0f - e) * S(30) + 0.5f);
    /* Mechanism rides low: only a small slice stays visible above the shell bottom edge */
    SDL_Rect clip = { ox, oy, ow, HH + S(10) };
    SDL_RenderSetClipRect(ren, &clip);
    sk_fill_round(ox + S(40), oy + HH - S(2) + off, S(30), S(44), S(3), (SDL_Color){ 138, 138, 138, 255 });
    sk_fill_round(ox + S(106), oy + HH - S(6) + off, S(38), S(48), S(4), (SDL_Color){ 201, 201, 201, 255 });
    if (e > 0.95f) sk_fill(ox + S(108), oy + HH - S(6), S(34), S(3), st.accent);
    sk_disc(ox + S(196), oy + HH + S(6) + off, S(14), (SDL_Color){ 34, 34, 34, 255 });
    sk_ring(ox + S(196), oy + HH + S(6) + off, S(14), S(4), (SDL_Color){ 85, 85, 85, 255 });
    SDL_RenderSetClipRect(ren, NULL);

    for (int k = 0; k < 4; k++) {
        int sx = (k % 2) ? x + w - S(20) : x + S(20), sy = (k / 2) ? y + h - S(20) : y + S(20);
        sk_disc(sx, sy, S(6), well);
        sk_fill(sx - S(4), sy, S(9), 1, st.card_border);
    }
    sk_outline(x, y, w, h, R, S(2), st.card_border);
}

static void deck_key(int x, int y, int w, int h, int glyph, const char *lbl, float down, SDL_Color led) {
    int d = (int)(down * S(5) + 0.5f);
    sk_fill_round(x, y + S(6), w, h, S(6), sk_mix(st.card_border, K_BLACK, 0.35f));
    sk_fill_round(x, y + d, w, h, S(6), sk_mix(st.card, st.card_sel, down));
    sk_outline(x, y + d, w, h, S(6), 1, st.card_border);
    if (down < 0.5f) sk_fill(x + S(6), y + d + S(2), w - S(12), 1, sk_a(K_WHITE, 26));
    sk_fill_round(x + w / 2 - S(12), y + d + S(8), S(24), S(4), S(2), down > 0.5f ? led : sk_a(st.text_muted, 70));
    SDL_Color fg = down > 0.5f ? st.text : st.text_sub;
    int gx = x + w / 2 - S(34), gy = y + d + h / 2 + S(4), gs = S(18);
    switch (glyph) {
    case 0: tri_a(gx - S(4), gy, gs, -1, fg.r, fg.g, fg.b, 255); tri_a(gx + S(8), gy, gs, -1, fg.r, fg.g, fg.b, 255); break;
    case 1: tri_a(gx + S(2), gy, gs, 1, fg.r, fg.g, fg.b, 255); break;
    case 2: fill(gx - S(6), gy - gs / 2, S(5), gs, fg.r, fg.g, fg.b, 255); fill(gx + S(3), gy - gs / 2, S(5), gs, fg.r, fg.g, fg.b, 255); break;
    case 3: fill(gx - S(7), gy - S(7), S(15), S(15), fg.r, fg.g, fg.b, 255); break;
    default: tri_a(gx - S(6), gy, gs, 1, fg.r, fg.g, fg.b, 255); tri_a(gx + S(6), gy, gs, 1, fg.r, fg.g, fg.b, 255); break;
    }
    sk_text_vc(F_S, lbl, gx + S(22), y + d + S(14), h - S(14), w / 2 + S(10), 0, fg);
}

static void now_cassette(const NowInfo *ni) {
    sk_fill(0, 0, W, H, st.bg);
    const int dx = S(28), dy = S(20), dw = S(968), dh = S(466);
    sk_fill_round(dx, dy, dw, dh, S(10), st.bg_alt);
    sk_outline(dx, dy, dw, dh, S(10), 1, st.card_border);

    SDL_Rect well = { dx + S(20), dy + S(18), S(600), S(380) };
    sk_fill_round(well.x, well.y, well.w, well.h, S(14), sk_mix(st.bg, K_BLACK, 0.25f));
    float it = g_sk.insert;
    if (it > 0.001f) {
        float e = sk_ease_back(it);
        int sy = well.y + S(8) - (int)((1.0f - e) * S(420));
        SDL_RenderSetClipRect(ren, &well);
        cassette_shell(ni, well.x + S(5), sy);
        SDL_RenderSetClipRect(ren, NULL);
    } else {
        sk_text_vc(F_L, TR("未装入磁带", "NO TAPE"), well.x + well.w / 2, well.y + S(140), S(60), well.w, 1, st.text_muted);
        sk_text_vc(F_S, TR("开始播放即自动装入", "Loads when playback starts"), well.x + well.w / 2, well.y + S(200), S(40), well.w, 1, st.text_muted);
    }
    sk_outline(well.x, well.y, well.w, well.h, S(14), S(2), st.card_border);
    sk_quad(well.x + S(360), well.y + S(2), well.x + S(420), well.y + S(2), well.x + S(290), well.y + well.h - S(2),
            well.x + S(230), well.y + well.h - S(2), sk_a(K_WHITE, 10));

    int rx = dx + S(644), rw = dx + dw - S(22) - rx, y = dy + S(22);
    SDL_Color lcd = sk_mix(st.bg, K_BLACK, 0.72f);
    if (g_lrc_view) {
        sk_text(F_S, "LYRICS", rx, y, rw, 0, st.text_muted);
        sk_fill_round(rx, y + S(30), rw, dh - S(74), S(8), lcd);
        lrc_panel(rx + S(14), y + S(42), rw - S(28), dh - S(98), 0, st.accent, sk_mix(st.accent, st.text_muted, 0.5f));
    } else {
        sk_text(F_S, "COUNTER", rx, y, rw, 0, st.text_muted);
        char dg[8];
        snprintf(dg, sizeof(dg), "%04d", ((int)ni->el) % 10000);
        int cw = (rw - S(12)) / 4;
        for (int k = 0; k < 4; k++) {
            char d1[2] = { dg[k], 0 };
            int bx = rx + k * (cw + S(4));
            sk_fill_round(bx, y + S(28), cw, S(58), S(6), lcd);
            sk_fill(bx + S(3), y + S(57), cw - S(6), 1, sk_a(st.card_border, 160));
            sk_text_vc(F_XL, d1, bx + cw / 2, y + S(28), S(58), cw, 1, st.accent);
        }
        y += S(104);
        sk_text(F_S, "LEVEL", rx, y, rw, 0, st.text_muted);
        vu_levels_update();
        for (int c = 0; c < 2; c++) {
            int ly = y + S(30) + c * S(26);
            sk_text_vc(F_S, c ? "R" : "L", rx, ly, S(18), S(20), 0, st.text_sub);
            int segs = 18, sw = (rw - S(24)) / segs;
            int on = (int)(s_vu[c] * segs + 0.5f);
            for (int s = 0; s < segs; s++) {
                SDL_Color col = (s >= 15) ? st.danger : (s >= 12 ? st.accent : st.ok);
                sk_fill(rx + S(24) + s * sw, ly + S(2), sw - S(3), S(14), s < on ? col : sk_a(st.text_muted, 45));
            }
        }
        y += S(100);
        sk_text(F_S, "NOW", rx, y, rw, 0, st.text_muted);
        y += S(26);
        y += draw_text_wrap(F_M, ni->title, rx, y, rw, S(64), st.text) + S(4);
        char sub[300];
        if (ni->album[0]) snprintf(sub, sizeof(sub), "%s  \xC2\xB7  %s", ni->artist, ni->album);
        else snprintf(sub, sizeof(sub), "%s", ni->artist);
        sk_text(F_S, sub, rx, y, rw, 0, st.text_sub);
        y += fh(F_S) + S(6);
        if (ni->src[0]) sk_text(F_S, ni->src, rx, y, rw, 0, st.accent);
    }

    /* Piano keys: PLAY / PAUSE latch with the deck, REW / FF spring back after a seek */
    int ky = dy + dh + S(16), kh = S(56), kw = (dw - S(4) * S(14)) / 5;
    float stop_down = g_sk.active ? 0.0f : 1.0f;
    const char *kl[5] = { "REW", "PLAY", "PAUSE", "STOP", "FF" };
    float kd[5] = { g_sk.flash[0], g_sk.kplay, g_sk.kpause, stop_down, g_sk.flash[4] };
    SDL_Color kc[5] = { st.accent, st.ok, st.warn, st.danger, st.accent };
    for (int k = 0; k < 5; k++) deck_key(dx + k * (kw + S(14)), ky, kw, kh, k, kl[k], kd[k], kc[k]);

    /* VFD lyric strip */
    int vy = ky + kh + S(14), vh = S(80);
    sk_fill_round(dx, vy, dw, vh, S(6), lcd);
    sk_outline(dx, vy, dw, vh, S(6), 1, st.card_border);
    if (!g_lrc_view) {
        sk_text_vc(F_S, "LYRIC", dx + S(16), vy, vh, S(80), 0, st.text_muted);
        lrc_compact(dx + S(100), vy + S(8), dw - S(120), 0, F_M, 1, st.accent, sk_mix(st.accent, st.text_muted, 0.55f));
    } else {                                       /* lyrics moved to the big display: VFD shows the source */
        sk_text_vc(F_S, "SOURCE", dx + S(16), vy, vh, S(80), 0, st.text_muted);
        sk_text_vc(F_M, ni->src[0] ? ni->src : "--", dx + S(100), vy, vh, dw - S(120), 0, st.accent);
    }
    int py = vy + vh + S(12);
    sk_text(F_S, "SIDE A", dx, py - S(2), S(100), 0, st.accent);
    char tt[40];
    snprintf(tt, sizeof(tt), "%s / %s", ni->t1, ni->t2);
    int tw = chain_width(F_S, tt);
    int bx = dx + S(96), bw = dw - S(96) - tw - S(20);
    sk_fill(bx, py + S(8), bw, S(4), st.prog_track);
    for (int k = 0; k <= 20; k++) sk_fill(bx + k * bw / 20, (k % 5) ? py + S(14) : py + S(2), S(2), (k % 5) ? S(6) : S(16), sk_a(st.text_muted, 140));
    int fillw = (int)(bw * ni->frac);
    if (fillw > 0) sk_fill(bx, py + S(8), fillw, S(4), st.prog_fill);
    sk_fill_round(bx + fillw - S(6), py, S(12), S(20), S(3), st.accent);
    sk_text(F_S, tt, dx + dw, py - S(2), tw + S(4), 2, ni->seeking ? st.accent : st.text_sub);
    {
        char line[300] = "";
        int o = 0;
        for (int k = 0; k < ni->nchip && o < (int)sizeof(line); k++) o += snprintf(line + o, sizeof(line) - o, "%s%s", k ? "  \xC2\xB7  " : "", ni->chip[k]);
        sk_text(F_S, line, dx, py + S(28), dw, 0, st.text_muted);
    }
}

/* ============================ 杂志 Magazine ============================ */
static void fmt_date_line(char *out, size_t n) {
    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    char hm[16];
    strftime(hm, sizeof(hm), clock_12h ? "%I:%M %p" : "%H:%M", &tmv);
    static const char *const MZ[12] = { "一", "二", "三", "四", "五", "六", "七", "八", "九", "十", "十一", "十二" };
    static const char *const ME[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    if (g_ui_lang == LANG_ZH) snprintf(out, n, "%s \xC2\xB7 %s月%d日", hm, MZ[tmv.tm_mon % 12], tmv.tm_mday);
    else snprintf(out, n, "%s \xC2\xB7 %s %d", hm, ME[tmv.tm_mon % 12], tmv.tm_mday);
}

static void now_magazine(const NowInfo *ni) {
    sk_fill(0, 0, W, H, st.bg);
    int lx = S(36), rxe = W - S(36);
    sk_text_vc(F_L, "SONATA", lx, 0, S(60), S(300), 0, st.text);
    char dl[64], hdr[120];
    fmt_date_line(dl, sizeof(dl));
    snprintf(hdr, sizeof(hdr), "%s \xC2\xB7 %s", status_word(), dl);
    sk_text_vc(F_S, hdr, rxe, 0, S(60), S(520), 2, st.text_sub);
    sk_fill(lx, S(58), rxe - lx, S(2), st.text);

    /* Photo print: straight while playing, tilts back with a grey ribbon when paused */
    float t = sk_ease_oc(g_sk.tilt);
    float deg = -3.0f * (1.0f - t);
    int lift = (int)(-6.0f * t);
    const int ps = S(390), pb = S(10), px = S(70), py = S(118) + lift;
    SDL_Color paper = st.light ? K_WHITE : sk_mix(K_WHITE, st.text, 0.12f);
    sk_rot_rect(px - pb + S(6) + (int)(S(4) * t), py - pb + S(10) + (int)(S(6) * t), ps + pb * 2, ps + pb * 2, deg, sk_a(K_BLACK, 60 + (int)(50 * t)));
    sk_rot_rect(px - pb, py - pb, ps + pb * 2, ps + pb * 2, deg, paper);
    SDL_Texture *cv = cover_tex(ni->song);
    if (cv) sk_tex(cv, px, py, ps, ps, deg, 255);
    else {
        sk_rot_rect(px, py, ps, ps, deg, st.card);
        sk_text_vc(F_NOTE, "\xE2\x99\xAA", px + ps / 2, py, ps, ps, 1, st.accent);
    }
    {
        int playing = sn.valid && !sn.paused && !sn.ended;
        const char *rb = playing ? TR("正在播放", "NOW PLAYING") : status_word();
        int rw = chain_width(F_S, rb) + S(28);
        SDL_Color rbg = playing ? st.accent : sk_mix(st.text_muted, st.bg, 0.2f);
        sk_fill(px - S(20), py + S(20), rw, S(36), rbg);
        sk_text_vc(F_S, rb, px - S(20) + rw / 2, py + S(20), S(36), rw, 1, playing ? st.bg : K_WHITE);
    }

    int x0 = S(524), w = S(464), y = S(98);
    char fe[80];
    if (ni->qtot > 0 && ni->qcur >= 0) snprintf(fe, sizeof(fe), "FEATURE  \xC2\xB7  NO. %d / %d", ni->qcur + 1, ni->qtot);
    else snprintf(fe, sizeof(fe), "FEATURE");
    sk_text(F_S, fe, x0, y, w, 0, st.accent);
    y += S(30);
    y += draw_text_wrap(F_XL, ni->title, x0, y, w, S(112), st.text) + S(8);
    char by_[300];
    if (ni->album[0]) snprintf(by_, sizeof(by_), TR("演唱 / %s　　收录 / 《%s》", "By %s  \xC2\xB7  From \"%s\""), ni->artist, ni->album);
    else snprintf(by_, sizeof(by_), TR("演唱 / %s", "By %s"), ni->artist);
    sk_text(F_S, by_, x0, y, w, 0, st.text_sub);
    y += fh(F_S) + S(14);
    sk_fill(x0, y, w, 1, st.card_border);
    y += S(18);
    int prog_y = S(642);
    if (g_lrc_view) {
        lrc_panel(x0, y, w, prog_y - S(20) - y, 0, st.text, st.text_sub);
    } else {
        sk_text(F_XL, "\xE2\x80\x9C", x0, y - S(8), S(40), 0, st.accent);
        int qh = lrc_compact(x0 + S(44), y, w - S(44), 0, F_L, 3, st.text, st.text_muted);
        y += qh + S(22);
        char spec[260] = "";
        int o = snprintf(spec, sizeof(spec), "%s", ni->src);
        for (int k = 0; k < ni->nchip && o < (int)sizeof(spec); k++) o += snprintf(spec + o, sizeof(spec) - o, "%s%s", o ? "  \xC2\xB7  " : "", ni->chip[k]);
        if (y + fh(F_S) * 2 < prog_y - S(10)) draw_text_wrap(F_S, spec, x0, y, w, fh(F_S) * 2 + S(2), st.text_muted);
    }
    sk_fill(x0, prog_y, w, S(3), st.prog_track);
    sk_fill(x0, prog_y, (int)(w * ni->frac), S(3), st.prog_fill);
    sk_text(F_S, ni->t1, x0, prog_y + S(14), S(150), 0, ni->seeking ? st.accent : st.text_sub);
    sk_text(F_S, status_word(), x0 + w / 2, prog_y + S(14), S(160), 1, st.text_muted);
    sk_text(F_S, ni->t2, x0 + w, prog_y + S(14), S(150), 2, st.text_sub);
}

/* ============================ 花信 Petal ============================ */
static void draw_petals(void) {
    for (int k = 0; k < 7; k++) {
        double period = 11000.0 + k * 900.0;
        double ph = fmod(g_sk.amb_ms / period + k * 0.137, 1.0);
        float y = (float)(ph * (H + S(60)) - S(40));
        float x = (float)(S(60) + k * S(140) + S(40) * sin(g_sk.amb_ms / 1700.0 + k));
        float rot = (float)fmod(g_sk.amb_ms / 30.0 + k * 50.0, 360.0);
        SDL_Color c = sk_a(k % 2 ? st.accent2 : st.accent, 80);
        sk_rot_rect((int)x, (int)y, S(16), S(9), rot, c);
        sk_rot_rect((int)x + S(3), (int)y + S(1), S(10), S(7), rot + 40.0f, c);
    }
}

static void now_petal(const NowInfo *ni) {
    sk_fill(0, 0, W, H, st.bg);
    /* Expanded lyrics: the flower shrinks and rises so five lyric lines fit underneath */
    int big = !g_lrc_view;
    int cx = W / 2, cy = big ? S(262) : S(186);
    sk_disc(cx, cy, big ? S(320) : S(230), sk_a(st.accent, 14));
    sk_disc(cx, cy, big ? S(240) : S(176), sk_a(st.accent, 20));
    draw_petals();
    const int R = big ? S(190) : S(140), RT = S(6);
    sk_ring(cx, cy, R, RT, st.prog_track);
    int n = (int)(ni->frac * 240.0 + 0.5);
    for (int k = 0; k <= n; k++) {
        float a = (-90.0f + k * 1.5f) * (float)M_PI / 180.0f;
        sk_disc(cx + (int)((R - RT / 2) * cosf(a)), cy + (int)((R - RT / 2) * sinf(a)), RT / 2, st.prog_fill);
    }
    {
        float a = (-90.0f + (float)ni->frac * 360.0f) * (float)M_PI / 180.0f;
        sk_disc(cx + (int)((R - RT / 2) * cosf(a)), cy + (int)((R - RT / 2) * sinf(a)), S(8), st.accent);
    }
    const int cr = big ? S(166) : S(120);
    sk_disc(cx, cy + S(14), cr + S(2), sk_a(K_BLACK, 70));
    float ang = (float)fmod(g_sk.spin_ms * 360.0 / 6000.0, 360.0);
    if (now_round_tex) sk_tex(now_round_tex, cx - cr, cy - cr, cr * 2, cr * 2, ang, 255);
    else {
        sk_disc(cx, cy, cr, st.card);
        sk_text_vc(F_NOTE, "\xE2\x99\xAA", cx, cy - cr, cr * 2, cr * 2, 1, st.accent);
    }
    sk_disc(cx, cy, S(18), st.bg);
    int tw = S(800), tx = (W - tw) / 2, y = big ? S(474) : S(344);
    sk_text(F_L, ni->title, cx, y, tw, 1, st.text);
    y += fh(F_L) + S(6);
    if (g_lrc_view) {
        lrc_panel(tx, y + S(4), tw, S(624) - y, 1, st.accent, st.text_sub);
    } else {
        char sub[300];
        if (ni->album[0]) snprintf(sub, sizeof(sub), "%s  \xC2\xB7  %s", ni->artist, ni->album);
        else snprintf(sub, sizeof(sub), "%s", ni->artist);
        sk_text(F_M, sub, cx, y, tw, 1, st.text_sub);
        y += fh(F_M) + S(10);
        lrc_compact(tx, y, tw, 1, F_M, 1, st.accent, st.text_muted);
    }
    int ty = S(668);
    sk_text_vc(F_S, ni->t1, S(150), ty - S(16), S(32), S(110), 0, ni->seeking ? st.accent : st.text_sub);
    sk_text_vc(F_S, ni->t2, W - S(150), ty - S(16), S(32), S(110), 2, st.text_sub);
    transport_row(cx - S(2) * S(96), S(4) * S(96), ty, 1);
}

void skin_now_gfx_shutdown(void) {
    if (g_ring_mask)   { SDL_DestroyTexture(g_ring_mask);   g_ring_mask = NULL; }
    if (g_frost_blur)  { SDL_DestroyTexture(g_frost_blur);  g_frost_blur = NULL; }
    if (g_frost_strip) { SDL_DestroyTexture(g_frost_strip); g_frost_strip = NULL; }
    g_ring_w = g_ring_h = g_ring_r = g_ring_m = 0;
    g_frost_blur_song = -1;
    g_frost_strip_song = -1;
    g_frost_strip_sw = g_frost_strip_sh = 0;
}

/* ============================ entry ============================ */
void draw_now_skin(int sk) {
    theme_get_style(&st);
    int song = sn.valid ? sn.song : pending_song;
    anim = 0;
    skin_clock_update();
    if (song < 0 || song >= g_nsongs) {
        sk_fill(0, 0, W, H, st.bg);
        sk_text(F_L, TR("加载中...", "Loading..."), W / 2, H / 2, 0, 1, st.text);
        return;
    }
    lyrics_sync_for_song(song);
    glow_target(pick_color(now_tex ? now_col : th_color(song)));
    glow_step();
    NowInfo ni;
    now_collect(&ni, song);
    switch (sk) {
    case SK_TURNTABLE: now_turntable(&ni); break;
    case SK_CD:        now_cd(&ni); break;
    case SK_CASSETTE:  now_cassette(&ni); break;
    case SK_MAGAZINE:  now_magazine(&ni); break;
    default:           now_petal(&ni); break;
    }
    if (ni.seeking) {
        char sbub[48];
        int dsec = (int)lround(g_seek_target - sn.elapsed);
        snprintf(sbub, sizeof(sbub), "\xE2\x86\x92 %s (%+ds)", ni.t1, dsec);
        int bw = chain_width(F_M, sbub) + S(40), bh = fh(F_M) + S(16);
        sk_fill_round((W - bw) / 2, S(300), bw, bh, S(12), sk_a(st.modal_bg, 240));
        sk_outline((W - bw) / 2, S(300), bw, bh, S(12), S(2), st.focus_ring);
        sk_text_vc(F_M, sbub, W / 2, S(300), bh, bw, 1, st.text);
    }
    now_footer();
    skin_request_frames(sk, 1);
}

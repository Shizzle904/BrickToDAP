#define _GNU_SOURCE
/* Skinned Now Playing screens (turntable / jewel CD / cassette deck / magazine / petal).
 *
 * Every skin shows the same facts (title, artist, album, output chain, progress, lyrics) in
 * its own machine metaphor. Lyrics always have a home: a compact two-line slot in the
 * default view, and UP (g_lrc_view) expands them into a scrolling panel inside the same
 * layout. Colours come from the resolved palette; only geometry and motion differ. */
#include "../app_state.h"
#include "../ui/lyric_layout.h"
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
    char        fmt_badge[40];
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
        char sr[64];
        int cross_rate = (ai.os_out_mode != OS_OUT_OFF && ai.os_factor > 1 &&
                          !ai.os_is_native_dsd && !ai.os_is_dop &&
                          ai.swr_rate > 0 && ai.src_sample_rate > 0 &&
                          ai.swr_rate != ai.src_sample_rate && ai.sample_rate != ai.swr_rate);
        if (cross_rate) os_format_rate_chain(ai.src_sample_rate, ai.swr_rate, ai.sample_rate, sr, sizeof(sr));
        else fmt_khz(ai.sample_rate, sr, sizeof(sr));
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
                if (ai.os_out_mode != OS_OUT_OFF && ai.os_factor > 1) {
                    if (cross_rate) {
                        char swr_s[24];
                        os_format_rate_khz(ai.swr_rate, swr_s, sizeof(swr_s));
                        snprintf(ni->chip[n++], 72, "%s\xC3\x97%d %s", swr_s, ai.os_factor, os_filter_meta(ai.os_filter)->short_badge);
                    } else {
                        snprintf(ni->chip[n++], 72, "%dx %s", ai.os_factor, os_filter_meta(ai.os_filter)->short_badge);
                    }
                } else snprintf(ni->chip[n++], 72, "%s", TR("1x 原生直通", "1x Bit-Exact"));
            }
        } else if (ai.out_route == ENGINE_ROUTE_BT) {
            snprintf(ni->chip[n++], 72, "BT %.16s", ai.bt_codec[0] ? ai.bt_codec : "A2DP");
            snprintf(ni->chip[n++], 72, "%s \xC2\xB7 %s", ai.hw_bit_depth >= 24 ? "24-bit" : "16-bit", sr);
        } else if (ai.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
            snprintf(ni->chip[n++], 72, "%s", ust.hp_plugged ? TR("内置 3.5mm 直通", "3.5mm Direct") : TR("内置扬声器直通", "Speaker Direct"));
            snprintf(ni->chip[n++], 72, "%s \xC2\xB7 %s", ai.hw_bit_depth == 24 ? "24-bit" : "16-bit", sr);
            if (ai.os_out_mode != OS_OUT_OFF && ai.os_factor > 1) {
                if (cross_rate) {
                    char swr_s[24];
                    os_format_rate_khz(ai.swr_rate, swr_s, sizeof(swr_s));
                    snprintf(ni->chip[n++], 72, "%s\xC3\x97%d %s", swr_s, ai.os_factor, os_filter_meta(ai.os_filter)->short_badge);
                } else {
                    snprintf(ni->chip[n++], 72, "%dx %s", ai.os_factor, os_filter_meta(ai.os_filter)->short_badge);
                }
            }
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
        if (ai.src_bit_depth > 0 && ai.src_sample_rate > 0) {
            int khz = ai.src_sample_rate / 1000;
            if ((ai.src_sample_rate % 1000) == 0)
                snprintf(ni->fmt_badge, sizeof(ni->fmt_badge), "%s %d/%d \xC2\xB7 %s", cd, ai.src_bit_depth, khz, ni->t2);
            else
                snprintf(ni->fmt_badge, sizeof(ni->fmt_badge), "%s %d/%.1f \xC2\xB7 %s", cd, ai.src_bit_depth, (double)ai.src_sample_rate / 1000.0, ni->t2);
        } else {
            snprintf(ni->fmt_badge, sizeof(ni->fmt_badge), "%s \xC2\xB7 %s", cd, ni->t2);
        }
    } else if (ni->dur > 0) {
        snprintf(ni->fmt_badge, sizeof(ni->fmt_badge), "%s", ni->t2);
    }
}

static const char *status_word(void) {
    if (!sn.valid || sn.ended) return TR("待机", "STANDBY");
    return sn.paused ? TR("已暂停", "PAUSED") : TR("播放中", "PLAYING");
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

static const char *lrc_line_text(int k) {
    return g_lrc.lines[k].text[0] ? g_lrc.lines[k].text : "\xE2\x99\xAA";
}

/* What the compact slot shows: the current line and, under it, its translation or the next line */
static const char *lrc_pair(const char **next, int *is_trans) {
    int i = lrc_cur();
    *next = NULL;
    *is_trans = 0;
    if (i >= 0 && g_lrc.lines[i].trans && g_lrc.lines[i].trans[0]) { *next = g_lrc.lines[i].trans; *is_trans = 1; }
    else if (i + 1 < g_lrc.count) *next = g_lrc.lines[i + 1].text;
    return i >= 0 ? lrc_line_text(i) : "\xE2\x99\xAA";
}

static int lrc_measure_cb(void *ctx, const char *s) { return chain_width(*(const int *)ctx, s); }

/* Compact lyric slot: plans bilingual rows via lyric_compact_plan() and scrolls overflowing lines. */
static int lrc_compact(int x, int y, int w, int max_h, int align, int f_cur, int lines_cur,
                       SDL_Color c_cur, SDL_Color c_next) {
    if (g_lrc.count <= 0) {
        sk_text(F_S, TR("\xE2\x99\xAA 暂无歌词 \xC2\xB7 支持同名 .lrc 或内嵌歌词", "\xE2\x99\xAA No lyrics \xC2\xB7 sidecar .lrc or embedded"),
                align == 1 ? x + w / 2 : x, y, w, align, sk_a(st.text_muted, 220));
        return fh(F_S);
    }
    const char *nx;
    int is_trans;
    const char *cur = lrc_pair(&nx, &is_trans);
    int gap = S(4);
    int cur_lines = 1, sub_lines = 0;
    lyric_compact_plan(cur, nx, is_trans, w, max_h, fh(f_cur), fh(F_S), gap, lines_cur,
                       lrc_measure_cb, &f_cur, &cur_lines, &sub_lines, NULL, NULL);
    int h = draw_text_lines_marquee(f_cur, cur, x, y, w, cur_lines, align, c_cur);
    if (nx && nx[0] && sub_lines > 0) {
        SDL_Color sc_col = is_trans ? st.accent : c_next;
        int sh = is_trans
            ? draw_text_lines_marquee(F_S, nx, x, y + h + gap, w, sub_lines, align, sc_col)
            : draw_text_lines(F_S, nx, x, y + h + gap, w, sub_lines, align, sc_col);
        h += gap + sh;
    }
    return h;
}

/* A panel row is one pitch tall, plus whatever its wrapped lines and translation add */
static int lrc_row_h(int k, int cur, int w, int pitch) {
    if (k < 0 || k >= g_lrc.count) return pitch;
    int f = (k == cur) ? F_M : F_S;
    int h = pitch + (text_line_count(f, lrc_line_text(k), w, 2) - 1) * fh(f);
    if (k == cur && g_lrc.lines[k].trans && g_lrc.lines[k].trans[0])
        h += S(26) + (text_line_count(F_S, g_lrc.lines[k].trans, w, 2) - 1) * fh(F_S);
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
    /* The row at the (fractional) scroll position sits in the middle of the panel */
    int b = (int)floorf(s_pos);
    float frac = s_pos - (float)b;
    int hb = lrc_row_h(b, i, w, P);
    int ky = y + h / 2 - hb / 2 - (int)(frac * (float)(hb + lrc_row_h(b + 1, i, w, P)) / 2.0f);
    int k = b;
    while (k > 0 && ky > y) ky -= lrc_row_h(--k, i, w, P);
    SDL_Rect clip = { x - S(6), y, w + S(12), h };
    SDL_RenderSetClipRect(ren, &clip);
    for (int rh = 0; k < g_lrc.count && ky < y + h; k++, ky += rh) {
        rh = lrc_row_h(k, i, w, P);
        if (k < 0) continue;
        /* whole rows only: no half-cut lines (the current one always shows) */
        if (k != i && (ky < y - S(2) || ky + rh > y + h + S(2))) continue;
        if (k == i) {
            int ty = ky + (P - fh(F_M)) / 2;
            ty += draw_text_lines_marquee(F_M, lrc_line_text(k), x, ty, w, 2, align, c_cur);
            if (g_lrc.lines[k].trans && g_lrc.lines[k].trans[0])
                draw_text_lines_marquee(F_S, g_lrc.lines[k].trans, x, ty + S(2), w, 2, align, st.accent);
        } else {
            float dist = fabsf((float)k - s_pos);
            int a = 235 - (int)(dist * 38.0f);
            if (a < 60) a = 60;
            draw_text_lines(F_S, lrc_line_text(k), x, ky + (P - fh(F_S)) / 2, w, 2, align, sk_a(c_dim, a));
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
        lrc_compact(x0 + S(16), y - S(8), w - S(16), vu_y - (y - S(8)), 0, F_M, 2, st.text, st.text_muted);
        vu_levels_update();
        int vw = (w - S(16)) / 2;
        vu_meter(x0, vu_y, vw, S(140), s_vu[0], "L");
        vu_meter(x0 + vw + S(16), vu_y, vw, S(140), s_vu[1], "R");
    }
    transport_row(x0 + S(22), w - S(44), cy_tr, 0);
}

/* Perspective-mapped textured quad split into vertical strips so SDL_RenderGeometry stays straight */
static void sk_persp_tex(SDL_Texture *tex, float x0, float y0t, float y0b, float x1, float y1t, float y1b,
                         Uint8 alpha) {
    if (!tex || !ren || fabsf(x1 - x0) < 1.5f) return;
#if SDL_VERSION_ATLEAST(2, 0, 18)
    enum { STRIPS = 8 };
    SDL_SetTextureAlphaMod(tex, alpha);
    SDL_Color wh = { 255, 255, 255, 255 };
    for (int i = 0; i < STRIPS; i++) {
        float u0 = (float)i / STRIPS, u1 = (float)(i + 1) / STRIPS;
        float lx = x0 + (x1 - x0) * u0, rx = x0 + (x1 - x0) * u1;
        float lt = y0t + (y1t - y0t) * u0, lb = y0b + (y1b - y0b) * u0;
        float rt = y0t + (y1t - y0t) * u1, rb = y0b + (y1b - y0b) * u1;
        SDL_Vertex v[4] = {
            { { lx, lt }, wh, { u0, 0.0f } },
            { { rx, rt }, wh, { u1, 0.0f } },
            { { rx, rb }, wh, { u1, 1.0f } },
            { { lx, lb }, wh, { u0, 1.0f } }
        };
        const int idx[6] = { 0, 1, 2, 0, 2, 3 };
        SDL_RenderGeometry(ren, tex, v, 4, idx, 6);
    }
    SDL_SetTextureAlphaMod(tex, 255);
#else
    (void)y0t; (void)y0b; (void)y1t; (void)y1b; (void)alpha;
#endif
}

/* ============================ CD 盒 Jewel case (Scheme B: perspective flip) ============================ */
static void now_cd(const NowInfo *ni) {
    sk_fill(0, 0, W, H, st.bg);
    float lt = sk_ease_oc(g_sk.lid);
    const int bw = S(420), bh = S(372), hinge = S(18);
    const int bx = S(44) + (int)(S(28) * lt), by = S(40);
    const int cx = bx + hinge + (bw - hinge) / 2, cy = by + bh / 2;
    float ang = (float)fmod(g_sk.spin_ms * 360.0 / 3600.0, 360.0);

    /* Deep recessed tray base + shadow + molded horizontal ribs */
    sk_fill_round(bx + S(6), by + S(10), bw, bh, S(10), sk_a(K_BLACK, 98));
    SDL_Color tray = st.light ? sk_mix(st.bg_alt, K_BLACK, 0.08f) : (SDL_Color){ 24, 24, 26, 255 };
    sk_fill_round(bx, by, bw, bh, S(10), tray);
    for (int k = -4; k <= 4; k++) {
        sk_fill(bx + hinge + S(10), cy + k * S(32), bw - hinge - S(20), S(2),
                st.light ? sk_a(K_BLACK, 18) : sk_a(K_WHITE, 12));
    }

    /* Center spindle hub + teeth */
    sk_disc(cx, cy, S(56), st.light ? sk_mix(tray, K_BLACK, 0.14f) : (SDL_Color){ 52, 52, 54, 255 });
    for (int k = 0; k < 12; k++) {
        float ta = k * 30.0f * (float)M_PI / 180.0f;
        sk_rot_rect(cx + (int)(S(46) * cosf(ta)) - S(5), cy + (int)(S(46) * sinf(ta)) - S(2),
                    S(10), S(4), k * 30.0f, st.light ? sk_mix(tray, K_BLACK, 0.25f) : (SDL_Color){ 34, 34, 36, 255 });
    }
    const int dr = S(162);
    sk_tex(sk_cd_tex(), cx - dr, cy - dr, dr * 2, dr * 2, 0.0f, 255);
    if (now_round_tex) sk_tex(now_round_tex, cx - dr + S(3), cy - dr + S(3), dr * 2 - S(6), dr * 2 - S(6), ang, 228);
    sk_tex(sk_sheen_tex(), cx - dr, cy - dr, dr * 2, dr * 2, 0.0f, 255);
    sk_disc(cx, cy, S(48), (SDL_Color){ 233, 238, 242, 200 });
    sk_ring(cx, cy, S(48), S(2), sk_a(K_WHITE, 110));
    float a = ang * (float)M_PI / 180.0f;
    sk_disc(cx + (int)(S(33) * cosf(a)), cy + (int)(S(33) * sinf(a)), S(4), (SDL_Color){ 120, 126, 134, 220 });
    sk_ring(cx, cy, S(26), S(2), (SDL_Color){ 150, 156, 164, 180 });
    sk_disc(cx, cy, S(17), (SDL_Color){ 18, 18, 18, 255 });

    /* Perspective flipping booklet lid hinged on the left (0 -> ~97 deg) */
    {
        float flip = lt * (float)(M_PI * 0.54);
        float cosA = cosf(flip), sinA = sinf(flip);
        float full_w = (float)(bw - hinge);
        float lx = (float)(bx + hinge);
        float rx = lx + cosA * full_w;
        float persp = sinA * (float)S(22);
        float y0t = (float)by, y0b = (float)(by + bh);
        float y1t = (float)by - persp, y1b = (float)(by + bh) + persp;

        if (cosA >= 0.0f) {
            if (rx - lx > 2.0f) {
                SDL_Texture *cv = cover_tex(ni->song);
                if (cv) {
                    sk_persp_tex(cv, lx, y0t, y0b, rx, y1t, y1b, 255);
                } else {
                    sk_quad(lx, y0t, rx, y1t, rx, y1b, lx, y0b, st.card);
                    if (rx - lx > S(180)) {
                        sk_text_vc(F_L, "SONATA", (int)((lx + rx) * 0.5f), by + bh / 2 - S(30),
                                   S(60), (int)(rx - lx) - S(16), 1, st.accent);
                    }
                }
                /* Tilt shading + diagonal acrylic sheen */
                sk_quad(lx, y0t, rx, y1t, rx, y1b, lx, y0b, sk_a(K_BLACK, (int)(sinA * 72.0f)));
                float sx0 = lx + (rx - lx) * 0.55f, sx1 = lx + (rx - lx) * 0.74f;
                float sx2 = lx + (rx - lx) * 0.34f, sx3 = lx + (rx - lx) * 0.15f;
                float sy0 = y0t + (y1t - y0t) * 0.55f, sy1 = y0t + (y1t - y0t) * 0.74f;
                float sy2 = y0b + (y1b - y0b) * 0.34f, sy3 = y0b + (y1b - y0b) * 0.15f;
                sk_quad(sx0, sy0, sx1, sy1, sx2, sy2, sx3, sy3, sk_a(K_WHITE, 32));
                /* Acrylic edge highlight */
                sk_line(rx, y1t, rx, y1b, (float)S(3), sk_a(K_WHITE, 125));
            }
        } else {
            /* Flipped past 90 deg: show inner booklet flap */
            sk_quad(rx, y1t, lx, y0t, lx, y0b, rx, y1b, sk_mix(st.card, K_BLACK, 0.12f));
            float inset = 0.22f;
            float ax = rx + (lx - rx) * inset;
            float at = y1t + (y0t - y1t) * inset, ab = y1b + (y0b - y1b) * inset;
            sk_quad(ax, at + S(22), lx - S(4), y0t + S(22), lx - S(4), y0b - S(22), ax, ab - S(22),
                    sk_a(st.accent, 52));
            sk_line(rx, y1t, rx, y1b, (float)S(3), sk_a(K_WHITE, 115));
            sk_line(rx, y1t, lx, y0t, 1.5f, sk_a(K_WHITE, 55));
            sk_line(rx, y1b, lx, y0b, 1.5f, sk_a(K_WHITE, 55));
        }
    }

    /* Molded left hinge + subtle acrylic rim */
    SDL_Color hcol = st.light ? sk_mix(st.bg_alt, K_BLACK, 0.18f) : (SDL_Color){ 46, 46, 48, 255 };
    SDL_Color hrib = st.light ? sk_a(K_BLACK, 35) : (SDL_Color){ 76, 76, 82, 255 };
    sk_fill_round(bx, by, hinge, bh, S(6), hcol);
    for (int k = by + S(14); k < by + bh - S(10); k += S(20)) sk_fill(bx + S(4), k, hinge - S(8), S(2), hrib);
    sk_outline(bx, by, bw, bh, S(10), 1, sk_a(K_WHITE, st.light ? 90 : 48));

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
        int ly = band_y + S(6);
        if (g_lrc.count > 0) {          /* long lines: start higher, the transport row ends above */
            const char *nx;
            int is_trans;
            const char *cur = lrc_pair(&nx, &is_trans);
            if (text_line_count(f_cur, cur, W - S(120), 2) > 1 || text_line_count(F_S, nx, W - S(120), 2) > 1)
                ly = band_y - S(20);
        }
        lrc_compact(S(60), ly, W - S(120), S(560) - fh(F_S) - ly, 1, f_cur, 2, st.text, st.text_muted);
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

/* ============================ 磁带机 Cassette deck (方案 1 · 透明水晶壳) ============================ */
static SDL_Color ink_on(SDL_Color bg) {
    float lum = 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b;
    return lum > 155.0f ? (SDL_Color){ 17, 17, 17, 255 } : K_WHITE;
}

static void draw_screw(int cx, int cy, int r) {
    SDL_Color hole = st.light ? (SDL_Color){ 140, 130, 115, 255 } : (SDL_Color){ 21, 20, 18, 255 };
    SDL_Color rim  = st.light ? sk_a(K_BLACK, 64) : sk_a(K_WHITE, 56);
    SDL_Color slot = st.light ? sk_a(K_BLACK, 115) : sk_a(K_WHITE, 90);
    sk_disc(cx, cy, r, hole);
    sk_ring(cx, cy, r, 1, rim);
    int arm = (int)(r * 0.55f);
    if (arm < 2) arm = 2;
    sk_fill(cx - arm, cy, arm * 2 + 1, 1, slot);
    sk_fill(cx, cy - arm, 1, arm * 2 + 1, slot);
}

static void draw_reel(int cx, int cy, int pack_d, float deg) {
    const int hub_r = S(21);
    const int pack_r = pack_d / 2;
    if (pack_r > hub_r) {
        sk_disc(cx, cy, pack_r, (SDL_Color){ 48, 34, 24, 255 });
        sk_ring(cx, cy, pack_r, S(2), (SDL_Color){ 32, 22, 15, 255 });
        /* Concentric magnetic tape winding rings */
        for (int r = hub_r + S(5); r < pack_r - S(2); r += S(5)) {
            sk_ring(cx, cy, r, 1, (SDL_Color){ 96, 70, 48, 120 });
        }
    }
    sk_disc(cx, cy, hub_r, (SDL_Color){ 234, 230, 223, 255 });
    sk_ring(cx, cy, hub_r, 1, (SDL_Color){ 170, 163, 152, 255 });
    for (int k = 0; k < 6; k++) {
        float a = (deg + k * 60.0f) * (float)M_PI / 180.0f;
        int tx = cx + (int)(S(13) * cosf(a)), ty = cy + (int)(S(13) * sinf(a));
        sk_rot_rect(tx - S(4), ty - S(2), S(8), S(4), deg + k * 60.0f, (SDL_Color){ 125, 119, 109, 255 });
    }
    sk_disc(cx, cy, S(7), (SDL_Color){ 24, 22, 20, 255 });
}

/* Single rounded-corner mask (r x r): opaque outside the quarter-circle, flipped 4x to clip
 * the inset cover sheet cleanly with <1 KB VRAM and no full-frame alpha blend. */
static SDL_Texture *g_ring_mask;
static int          g_ring_r;
static SDL_Texture *corner_mask(int r) {
    if (r < 2) return NULL;
    if (g_ring_mask && g_ring_r == r) return g_ring_mask;
    if (g_ring_mask) { SDL_DestroyTexture(g_ring_mask); g_ring_mask = NULL; }
    uint8_t *px = (uint8_t *)calloc((size_t)r * r, 4);
    if (!px) return NULL;
    for (int yy = 0; yy < r; yy++) {
        for (int xx = 0; xx < r; xx++) {
            float dx = (float)r - (xx + 0.5f);
            float dy = (float)r - (yy + 0.5f);
            float dist = sqrtf(dx * dx + dy * dy);
            float cov = (dist - ((float)r - 0.5f));
            if (cov < 0.0f) cov = 0.0f;
            if (cov > 1.0f) cov = 1.0f;
            uint8_t *o = px + ((size_t)yy * r + xx) * 4;
            o[0] = o[1] = o[2] = 255;
            o[3] = (uint8_t)(cov * 255.0f + 0.5f);
        }
    }
    g_ring_mask = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, r, r);
    if (!g_ring_mask) { free(px); return NULL; }
    SDL_UpdateTexture(g_ring_mask, NULL, px, r * 4);
    SDL_SetTextureBlendMode(g_ring_mask, SDL_BLENDMODE_BLEND);
    free(px);
    g_ring_r = r;
    return g_ring_mask;
}

static void clip_cover_corners(int fx, int fy, int fw, int fh, int r, SDL_Color shell_col) {
    SDL_Texture *m = corner_mask(r);
    if (!m) return;
    SDL_SetTextureColorMod(m, shell_col.r, shell_col.g, shell_col.b);
    SDL_SetTextureAlphaMod(m, 255);
    SDL_Rect dst[4] = {
        { fx,          fy,          r, r },
        { fx + fw - r, fy,          r, r },
        { fx,          fy + fh - r, r, r },
        { fx + fw - r, fy + fh - r, r, r }
    };
    SDL_RendererFlip flp[4] = {
        SDL_FLIP_NONE,
        SDL_FLIP_HORIZONTAL,
        SDL_FLIP_VERTICAL,
        (SDL_RendererFlip)(SDL_FLIP_HORIZONTAL | SDL_FLIP_VERTICAL)
    };
    for (int i = 0; i < 4; i++) SDL_RenderCopyEx(ren, m, NULL, &dst[i], 0.0, NULL, flp[i]);
}

/* Frosted-glass backdrop for the title strip: captures the exact centre-cropped cover aspect
 * matching `face` into 96x60, box-blurs once per (song, tex), then samples the exact sub-rect
 * occupied by `strip` so background hues align 1:1 with no vertical stretch. */
#define FROST_BW 96
#define FROST_BH 60
static SDL_Texture *g_frost_blur;
static int          g_frost_blur_song = -1;
static SDL_Texture *g_frost_blur_src = NULL;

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
static SDL_Texture *g_frost_strip_src = NULL;
static int          g_frost_strip_sw, g_frost_strip_sh;

static SDL_Texture *frost_blur_tex(int song, SDL_Texture *cv, const SDL_Rect *src_crop) {
    if (!cv) return NULL;
    if (song == g_frost_blur_song && cv == g_frost_blur_src && g_frost_blur) return g_frost_blur;
    g_frost_blur_song = song;
    g_frost_blur_src = cv;
    uint8_t *px = (uint8_t *)calloc((size_t)FROST_BW * FROST_BH * 4, 1);
    if (!px) return g_frost_blur;
    SDL_Texture *cap = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, FROST_BW, FROST_BH);
    if (!cap) { free(px); return g_frost_blur; }
    SDL_SetRenderTarget(ren, cap);
    SDL_RenderCopy(ren, cv, src_crop, NULL);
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

/* Baked per (song, cover tex, size) with rounded-rect alpha matching strip radius */
static SDL_Texture *frost_strip_tex(int song, SDL_Texture *cv, const SDL_Rect *src_crop,
                                    const SDL_Rect *face, const SDL_Rect *strip, int sr) {
    SDL_Texture *fb = frost_blur_tex(song, cv, src_crop);
    if (!fb) return NULL;
    int sw = strip->w, sh = strip->h;
    if (g_frost_strip_song == song && g_frost_strip_src == cv && g_frost_strip &&
        g_frost_strip_sw == sw && g_frost_strip_sh == sh) return g_frost_strip;
    g_frost_strip_song = song;
    g_frost_strip_src = cv;
    g_frost_strip_sw = sw;
    g_frost_strip_sh = sh;
    /* Exact sub-rect inside FROST_BW x FROST_BH corresponding to strip inside face */
    int bx = (strip->x - face->x) * FROST_BW / face->w;
    int by = (strip->y - face->y) * FROST_BH / face->h;
    int bw = sw * FROST_BW / face->w;
    int bh = sh * FROST_BH / face->h;
    if (bw < 1) bw = 1;
    if (bh < 1) bh = 1;
    if (bx + bw > FROST_BW) bw = FROST_BW - bx;
    if (by + bh > FROST_BH) bh = FROST_BH - by;
    SDL_Rect bsrc = { bx, by, bw, bh };

    uint8_t *px = (uint8_t *)calloc((size_t)sw * sh * 4, 1);
    if (!px) return g_frost_strip;
    SDL_Texture *cap = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_TARGET, sw, sh);
    if (!cap) { free(px); return g_frost_strip; }
    SDL_SetRenderTarget(ren, cap);
    SDL_RenderCopy(ren, fb, &bsrc, NULL);
    SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ABGR8888, px, sw * 4);
    SDL_SetRenderTarget(ren, NULL);
    SDL_DestroyTexture(cap);
    const float r = (float)sr;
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

static void draw_head_mech(int cx, int bottom_y, int shell_w, float head_t) {
    const float e = sk_ease_oc(head_t);
    const int off = (int)((1.0f - e) * S(26) + 0.5f);
    const int trap_w = S(330), th = S(48);
    const int tx0 = cx - trap_w / 2;
    const int oy = bottom_y - th;
    const int tape_y = bottom_y - S(22);
    const int sag = (int)((1.0f - e) * S(4) + 0.5f);
    SDL_Color recess = st.light ? (SDL_Color){ 38, 34, 29, 255 } : (SDL_Color){ 9, 8, 7, 255 };
    SDL_Color rim    = st.light ? sk_a(K_BLACK, 58) : sk_a(K_WHITE, 42);

    /* 1. Trapezoid recess well */
    sk_quad((float)(tx0 + S(22)), (float)oy,
            (float)(tx0 + trap_w - S(22)), (float)oy,
            (float)(tx0 + trap_w), (float)bottom_y,
            (float)tx0, (float)bottom_y, recess);

    /* 2. Registration pin holes on the lower skirt flanks */
    for (int side = -1; side <= 1; side += 2) {
        int hx = cx + side * (trap_w * 36 / 100);
        int hy = bottom_y - S(12);
        sk_disc(hx, hy, S(6), (SDL_Color){ 31, 29, 27, 255 });
        sk_ring(hx, hy, S(6), 1, sk_a(K_WHITE, 38));
    }

    /* 3. Clip heads & tape path strictly inside the bottom trapezoid opening */
    SDL_Rect clip = { tx0 - S(4), oy - S(2), trap_w + S(8), th + S(2) };
    SDL_RenderSetClipRect(ren, &clip);

    /* Magnetic tape strip (drawn AFTER recess so it is always clearly visible) */
    const int t0x = tx0 + S(18), t1x = tx0 + trap_w - S(18);
    if (sag > 0) {
        sk_line((float)t0x, (float)(tape_y + S(2)), (float)cx, (float)(tape_y + S(2) + sag), (float)S(4), (SDL_Color){ 125, 85, 56, 255 });
        sk_line((float)cx, (float)(tape_y + S(2) + sag), (float)t1x, (float)(tape_y + S(2)), (float)S(4), (SDL_Color){ 125, 85, 56, 255 });
    } else {
        sk_fill(t0x, tape_y, t1x - t0x, S(4), (SDL_Color){ 125, 85, 56, 255 });
    }
    sk_fill(t0x + S(6), tape_y, t1x - t0x - S(12), 1, sk_a((SDL_Color){ 255, 215, 170, 255 }, 72));

    /* Dual brass guide posts */
    const int guide_dx = trap_w * 30 / 100;
    const int guide_off = (int)(off * 0.4f);
    for (int side = -1; side <= 1; side += 2) {
        int gx = cx + side * guide_dx - S(4);
        int gy = tape_y - S(10) + guide_off;
        sk_fill_round(gx, gy, S(8), S(22), S(3), (SDL_Color){ 184, 147, 90, 255 });
        sk_fill(gx + S(2), gy + S(2), S(2), S(18), sk_a(K_WHITE, 88));
    }

    /* Erase head (left) */
    int ex = cx - S(54);
    sk_fill_round(ex - S(11), tape_y + S(2) + off, S(22), S(22), S(4), (SDL_Color){ 115, 120, 128, 255 });
    sk_fill(ex - S(2), tape_y + S(4) + off, S(4), S(14), (SDL_Color){ 74, 78, 85, 255 });

    /* Main play head (center, polished metal face + accent contact glow) */
    int pw = S(38), ph = S(26);
    sk_fill_round(cx - pw / 2, tape_y + off, pw, ph, S(5), (SDL_Color){ 118, 124, 132, 255 });
    sk_fill_round(cx - pw / 2 + S(6), tape_y + off + 1, pw - S(12), ph - S(2), S(3), (SDL_Color){ 214, 218, 224, 255 });
    sk_fill(cx - S(2), tape_y + S(2) + off, S(4), S(10), (SDL_Color){ 42, 45, 50, 255 });
    if (e > 0.90f) {
        sk_fill(cx - pw / 2 + S(4), tape_y - 1, pw - S(8), S(3), st.accent);
    }

    /* Rubber pinch roller + chrome capstan pin (right) */
    int rx = cx + S(56), ry = tape_y + S(12) + off;
    sk_disc(rx, ry, S(13), (SDL_Color){ 30, 30, 32, 255 });
    sk_ring(rx, ry, S(13), S(2), (SDL_Color){ 74, 74, 79, 255 });
    sk_disc(rx, ry, S(4), (SDL_Color){ 213, 218, 224, 255 });
    sk_disc(rx, tape_y - S(3), S(3), (SDL_Color){ 220, 224, 229, 255 });

    SDL_RenderSetClipRect(ren, NULL);

    /* 4. Subtle molded trapezoid rim */
    sk_line((float)tx0, (float)bottom_y, (float)(tx0 + S(22)), (float)oy, 1.2f, rim);
    sk_line((float)(tx0 + S(22)), (float)oy, (float)(tx0 + trap_w - S(22)), (float)oy, 1.2f, rim);
    sk_line((float)(tx0 + trap_w - S(22)), (float)oy, (float)(tx0 + trap_w), (float)bottom_y, 1.2f, rim);
    (void)shell_w;
}

static void cassette_shell(const NowInfo *ni, int x, int y) {
    const int w = S(590), h = S(360);
    const int R = S(24);
    const SDL_Color shell_bg = st.light ? sk_mix(st.bg_alt, K_WHITE, 0.55f) : (SDL_Color){ 24, 22, 20, 255 };
    const SDL_Color well = st.light ? (SDL_Color){ 199, 191, 175, 255 } : (SDL_Color){ 10, 8, 7, 255 };

    /* Drop shadow + molded transparent crystal shell */
    sk_fill_round(x + S(3), y + S(6), w, h, R, sk_a(K_BLACK, st.light ? 48 : 96));
    sk_fill_round(x, y, w, h, R, shell_bg);
    sk_outline(x + S(2), y + S(2), w - S(4), h - S(4), R - S(2), S(2),
               st.light ? sk_a(K_BLACK, 36) : sk_a(K_WHITE, 40));

    /* Subtle molded grip ribs on outer left/right crystal borders */
    SDL_Color rib = st.light ? sk_a(K_BLACK, 24) : sk_a(K_WHITE, 26);
    for (int k = 0; k < 5; k++) {
        int ry = y + S(130) + k * S(18);
        sk_fill(x + S(7), ry, S(12), S(2), rib);
        sk_fill(x + w - S(19), ry, S(12), S(2), rib);
    }

    /* Inner full-bleed cover label sheet (inset so corner screws stay OUTSIDE cover art) */
    const int lx = x + S(26), ly = y + S(18), lw = w - S(52), lh = h - S(72), lr = S(14);
    SDL_Rect face = { lx, ly, lw, lh };
    SDL_Rect src = { 0, 0, 0, 0 };
    SDL_Texture *cv = cover_tex(ni->song);
    if (cv) {
        int tw = 0, th = 0;
        SDL_QueryTexture(cv, NULL, NULL, &tw, &th);
        float ar = (float)face.w / (float)face.h;
        src.w = tw; src.h = th;
        if ((float)tw / (float)th > ar) { src.w = (int)(th * ar); src.x = (tw - src.w) / 2; }
        else { src.h = (int)(tw / ar); src.y = (th - src.h) / 2; }
        SDL_SetTextureAlphaMod(cv, 255);
        SDL_RenderCopy(ren, cv, &src, &face);
        clip_cover_corners(face.x, face.y, face.w, face.h, lr, shell_bg);
    } else {
        sk_fill_round(face.x, face.y, face.w, face.h, lr, st.bg_alt);
        for (int k = 0; k < 4; k++)
            sk_fill(face.x + S(16), face.y + S(66) + k * S(52), face.w - S(32), S(20),
                    sk_a(k % 2 ? st.accent2 : st.accent, 115));
    }

    /* Fixed frosted double-segment title strip (no half-pill artifact, exact blur crop) */
    const int sr = S(10);
    SDL_Rect strip = { face.x + S(14), face.y + S(10), face.w - S(28), S(40) };
    SDL_Texture *fb = frost_strip_tex(ni->song, cv, cv ? &src : NULL, &face, &strip, sr);
    if (fb) SDL_RenderCopy(ren, fb, NULL, &strip);
    sk_fill_round(strip.x, strip.y, strip.w, strip.h, sr,
                  st.light ? sk_a(K_WHITE, 182) : sk_a(K_BLACK, 142));
    sk_fill(strip.x + sr, strip.y + 1, strip.w - 2 * sr, 1,
            sk_a(K_WHITE, st.light ? 96 : 50));
    sk_outline(strip.x, strip.y, strip.w, strip.h, sr, 1,
               st.light ? sk_a(K_BLACK, 46) : sk_a(K_WHITE, 56));
    /* Left SIDE A badge */
    sk_fill_round(strip.x + S(6), strip.y + S(6), S(28), S(28), S(6), st.accent);
    sk_text_vc(F_S, "A", strip.x + S(20), strip.y + S(6), S(28), S(28), 1, ink_on(st.accent));
    /* Right compact format/duration + left-aligned title */
    int bw = ni->fmt_badge[0] ? chain_width(F_S, ni->fmt_badge) : 0;
    if (bw > strip.w / 2) bw = strip.w / 2;
    SDL_Color ink = st.light ? (SDL_Color){ 31, 27, 22, 255 } : st.text;
    SDL_Color sub = st.light ? sk_a((SDL_Color){ 31, 27, 22, 255 }, 178) : sk_a(st.text, 190);
    if (ni->fmt_badge[0]) {
        sk_text_vc(F_S, ni->fmt_badge, strip.x + strip.w - S(12), strip.y, strip.h, bw + S(6), 2, sub);
    }
    int title_max = strip.w - S(58) - (bw > 0 ? bw + S(16) : 0);
    if (title_max < S(80)) title_max = S(80);
    sk_text_vc(F_M, ni->title, strip.x + S(44), strip.y, strip.h, title_max, 0, ink);

    /* Recessed tape window with visible tape bridge, progress-driven reels & scale ticks */
    const int ww = S(340), wh = S(118);
    const int wx = x + (w - ww) / 2, wy = y + S(114);
    const int wr = S(40);
    sk_fill_round(wx - S(8), wy - S(8), ww + S(16), wh + S(16), wr + S(8), well);
    sk_outline(wx - S(8), wy - S(8), ww + S(16), wh + S(16), wr + S(8), 1,
               st.light ? sk_a(K_BLACK, 52) : sk_a(K_WHITE, 36));
    sk_fill_round(wx, wy, ww, wh, wr, (SDL_Color){ 15, 14, 13, 255 });
    sk_fill(wx + S(26), wy + wh - S(10), ww - S(52), S(3), (SDL_Color){ 107, 76, 53, 255 });

    /* Center reels changing diameter smoothly with playback progress */
    float deg = (float)fmod(g_sk.spin_ms * 360.0 / 2200.0, 360.0);
    float p = (float)ni->frac;
    draw_reel(wx + S(72), wy + wh / 2, (int)(S(96) - S(44) * p), deg);
    draw_reel(wx + ww - S(72), wy + wh / 2, (int)(S(52) + S(44) * p), deg);

    /* Scale ticks centered in the clear gap between the two reels */
    SDL_Color tick_col = sk_a(K_WHITE, 68);
    const int mid_x = wx + ww / 2, mid_y = wy + wh / 2;
    for (int k = -4; k <= 4; k++) {
        int tx = mid_x + k * S(11);
        int th = (k % 2) ? S(12) : S(24);
        sk_fill(tx, mid_y - th / 2, 1, th, tick_col);
    }
    sk_fill(mid_x - S(44), mid_y, S(89), 1, sk_a(K_WHITE, 28));

    /* Diagonal acrylic glass sheen across window */
    sk_quad((float)(wx + S(204)), (float)wy, (float)(wx + S(254)), (float)wy,
            (float)(wx + S(174)), (float)(wy + wh), (float)(wx + S(124)), (float)(wy + wh),
            sk_a(K_WHITE, 14));

    /* 4 Phillips screws in the outer crystal frame (clear of the cover art) */
    draw_screw(x + S(14), y + S(14), S(6));
    draw_screw(x + w - S(14), y + S(14), S(6));
    draw_screw(x + S(14), y + h - S(14), S(6));
    draw_screw(x + w - S(14), y + h - S(14), S(6));

    /* Integrated bottom trapezoid head opening + full animated head mechanism */
    draw_head_mech(x + w / 2, y + h - S(2), w, g_sk.head);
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
    const int dx = S(28), dy = S(20), dw = S(968), dh = S(456);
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

    /* VFD lyric strip (extra vertical room for bilingual current line + smooth marquee) */
    int vy = ky + kh + S(12), vh = S(92);
    sk_fill_round(dx, vy, dw, vh, S(6), lcd);
    sk_outline(dx, vy, dw, vh, S(6), 1, st.card_border);
    if (!g_lrc_view) {
        sk_text_vc(F_S, "LYRIC", dx + S(16), vy, vh, S(80), 0, st.text_muted);
        lrc_compact(dx + S(100), vy + S(6), dw - S(120), vh - S(10), 0, F_M, 2, st.accent, sk_mix(st.accent, st.text_muted, 0.55f));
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
        int qh = lrc_compact(x0 + S(44), y, w - S(44), prog_y - S(16) - y, 0, F_L, 3, st.text, st.text_muted);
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
    int cx = W / 2, cy = big ? S(252) : S(186);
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
    int tw = S(800), tx = (W - tw) / 2, y = big ? S(460) : S(344);
    sk_text(F_L, ni->title, cx, y, tw, 1, st.text);
    y += fh(F_L) + S(6);
    if (g_lrc_view) {
        lrc_panel(tx, y + S(4), tw, S(624) - y, 1, st.accent, st.text_sub);
    } else {
        char sub[300];
        if (ni->album[0]) snprintf(sub, sizeof(sub), "%s  \xC2\xB7  %s", ni->artist, ni->album);
        else snprintf(sub, sizeof(sub), "%s", ni->artist);
        sk_text(F_M, sub, cx, y, tw, 1, st.text_sub);
        y += fh(F_M) + S(6);
        lrc_compact(tx, y, tw, S(634) - y, 1, F_M, 2, st.accent, st.text_muted);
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
    g_ring_r = 0;
    g_frost_blur_song = -1;
    g_frost_blur_src = NULL;
    g_frost_strip_song = -1;
    g_frost_strip_src = NULL;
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

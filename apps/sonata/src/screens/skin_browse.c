#define _GNU_SOURCE
/* Skinned browse pages: per-skin header, album/artist shelves, track lists and mini player.
 *
 *   turntable : 4x2 record sleeves, the focused record slides out   | 1-col list, mini vinyl
 *   jewel-cd  : cover flow with perspective cases + rising disc      | 2x6 TRACKS card
 *   cassette  : stack of tape spines + J-card                       | 2x6 ruled SIDE A / B paper
 *   magazine  : numbered index + tilted print                        | 2x6 index with leaders
 *   petal     : 4x2 rounded cards with circular covers               | 1-col pill rows
 *
 * Navigation that differs from the classic grid lives in skin_browse_press(); A/B/X/Y/START
 * and L2/R2 still go through the classic handler so behaviour stays identical. */
#include "../app_state.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static SonataStyle st;
static const SDL_Color K_BLACK = { 0, 0, 0, 255 };
static const SDL_Color K_WHITE = { 255, 255, 255, 255 };
static const SDL_Color K_CREAM = { 244, 240, 230, 255 };
static const SDL_Color K_INK   = { 31, 27, 22, 255 };

/* Paper surfaces (J-card, SIDE A/B sheet) follow the palette like the rest of the skin:
 * cream stock on light themes, the theme's card colour on dark ones, so no white slab
 * escapes the palette. */
static SDL_Color paper_bg(void)  { return st.light ? K_CREAM : st.card; }
static SDL_Color paper_ink(void) { return st.light ? K_INK : st.text; }

static int fh(int f) { return fonts[f] ? TTF_FontHeight(fonts[f]) : S(24); }

static int is_grid_kind(int kind) { return kind == VK_ALBUMS || kind == VK_ARTISTS || kind == VK_ARTIST_ALBUMS; }
static int is_list_kind(int kind) { return kind == VK_SONGS || kind == VK_ALBUM_SONGS || kind == VK_PL_SONGS || kind == VK_SMART_SONGS || kind == VK_FOLDERS; }

int skin_grid_kind(int sk) {
    switch (sk) {
    case SK_CD:       return 1;
    case SK_CASSETTE: return 2;
    case SK_MAGAZINE: return 3;
    default:          return 0;
    }
}
static int list_cols(int sk) { return (sk == SK_TURNTABLE || sk == SK_PETAL) ? 1 : 2; }
int skin_list_page(int sk) { return sk == SK_TURNTABLE ? 9 : (sk == SK_PETAL ? 8 : 12); }

/* ============================ data helpers ============================ */
static int album_rep(int a) {
    if (a < 0 || a >= g_nalbums || g_albums[a].n <= 0) return -1;
    Album *A = &g_albums[a];
    while (A->rep + 1 < A->n && art_missing(A->songs[A->rep])) A->rep++;
    return A->songs[A->rep];
}

typedef struct { int rep, album, count; const char *l1; char l2[200]; } Tile;

static void tile_get(const View *v, int i, Tile *t) {
    memset(t, 0, sizeof(*t));
    if (v->kind == VK_ARTISTS) {
        t->album = -1;
        t->l1 = g_artists[i].name;
        t->rep = g_artists[i].nalb > 0 ? album_rep(g_artists[i].albums[0]) : -1;
        t->count = g_artists[i].nalb;
        snprintf(t->l2, sizeof(t->l2), TR("%d 张专辑 \xC2\xB7 %d 首", "%d albums \xC2\xB7 %d tracks"), g_artists[i].nalb, g_artists[i].nsongs);
    } else {
        int a = album_of(v, i);
        t->album = a;
        t->l1 = g_albums[a].name;
        t->rep = album_rep(a);
        t->count = g_albums[a].n;
        snprintf(t->l2, sizeof(t->l2), "%s", g_albums[a].artist);
    }
}

typedef struct { int ok, is_dir, song; const char *t1; char t2[300]; } RowInfo;

static void row_get(const View *v, int i, RowInfo *r) {
    memset(r, 0, sizeof(*r));
    if (v->kind == VK_FOLDERS && i >= 0 && i < g_nfent && g_fent[i].is_dir) {
        r->ok = r->is_dir = 1;
        r->song = g_fent[i].song_idx;
        r->t1 = g_fent[i].name;
        snprintf(r->t2, sizeof(r->t2), TR("文件夹 \xC2\xB7 %d 首", "Folder \xC2\xB7 %d tracks"), g_fent[i].song_count);
        return;
    }
    int s = song_of(v, i);
    if (s < 0 || s >= g_nsongs) return;
    r->ok = 1;
    r->song = s;
    r->t1 = g_songs[s].title;
    const Song *sg = &g_songs[s];
    if (v->kind == VK_ALBUM_SONGS) snprintf(r->t2, sizeof(r->t2), "%s", sg->artist);   /* album is already the page title */
    else snprintf(r->t2, sizeof(r->t2), "%s%s%s", sg->artist, (sg->artist[0] && sg->album[0]) ? "  \xC2\xB7  " : "", sg->album);
}

static SDL_Texture *thumb_tex(int rep) {
    if (rep < 0 || rep >= th_n || !th_state) return NULL;
    request_thumb(rep, g_T);
    if (th_state[rep] == 2 && th_tex[rep]) { th_used[rep] = frame_no; return th_tex[rep]; }
    return NULL;
}

static void thumb_draw(int rep, int x, int y, int s, float deg) {
    SDL_Texture *t = thumb_tex(rep);
    if (t) { SDL_SetTextureColorMod(t, 255, 255, 255); sk_tex(t, x, y, s, s, deg, 255); return; }
    sk_rot_rect(x, y, s, s, deg, sk_mix(st.card, st.accent, 0.14f));
    if (deg == 0.0f && s >= S(36)) sk_text_vc(s >= S(140) ? F_XL : (s >= S(70) ? F_L : F_S), "\xE2\x99\xAA", x + s / 2, y, s, s, 1, sk_a(st.accent, 210));
}

static void folder_glyph(int x, int y, int s, SDL_Color bg) {
    sk_fill_round(x, y, s, s, S(10), sk_mix(bg, st.accent, 0.18f));
    sk_fill_round(x + s / 6, y + s / 3, s * 2 / 3, s / 2, S(4), sk_a(st.accent, 200));
    sk_fill_round(x + s / 6, y + s / 4, s / 3, s / 6, S(3), sk_a(st.accent, 200));
}

static void heart(int xr, int cy) {
    sk_text_vc(F_S, "\xE2\x99\xA5", xr - S(24), cy - S(15), S(30), S(24), 2, (SDL_Color){ 255, 105, 135, 255 });
}

static void eq_bars(int x, int cy, int h, SDL_Color c) {
    for (int k = 0; k < 4; k++) {
        float ph = (float)(g_sk.amb_ms / 260.0) + k * 1.7f;
        float v = sn.paused ? 0.25f : 0.35f + 0.65f * fabsf(sinf(ph));
        int bh = (int)(h * v);
        if (bh < S(3)) bh = S(3);
        sk_fill(x + k * S(6), cy + h / 2 - bh, S(4), bh, c);
    }
}

static void page_dots(int cx, int y, int pages, int cur, SDL_Color on, SDL_Color off) {
    if (pages <= 1) return;
    if (pages > 18) {
        char b[32];
        snprintf(b, sizeof(b), "%d / %d", cur + 1, pages);
        sk_text(F_S, b, cx, y - S(10), S(200), 1, off);
        return;
    }
    int gap = S(16), x0 = cx - (pages - 1) * gap / 2;
    for (int p = 0; p < pages; p++) {
        if (p == cur) sk_fill_round(x0 + p * gap - S(8), y - S(3), S(16), S(6), S(3), on);
        else sk_disc(x0 + p * gap, y, S(3), off);
    }
}

/* Textured quad for a plane tilted about a horizontal axis (CD crate). xy = TL, TR, BR, BL
 * in the texture's orientation. The quad is cut into horizontal rows and v follows the
 * projective mapping implied by the top / bottom edge widths, so a case leaning away
 * foreshortens like a real plane instead of shearing along its diagonal. */
static void tex_quad_rows(SDL_Texture *t, const float *xy, float u0, float u1, int shade) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
    if (!t || !ren) return;
    enum { NR = 12 };
    static SDL_Vertex vx[(NR + 1) * 2];
    static int idx[NR * 6];
    float wt = fabsf(xy[2] - xy[0]), wb = fabsf(xy[4] - xy[6]);
    if (wt < 1.0f) wt = 1.0f;
    if (wb < 1.0f) wb = 1.0f;
    for (int j = 0; j <= NR; j++) {
        float s = (float)j / NR;
        float vv = s * wb / ((1.0f - s) * wt + s * wb);
        for (int c = 0; c < 2; c++) {
            SDL_Vertex *p = &vx[j * 2 + c];
            if (c == 0) { p->position.x = xy[0] + (xy[6] - xy[0]) * s; p->position.y = xy[1] + (xy[7] - xy[1]) * s; }
            else        { p->position.x = xy[2] + (xy[4] - xy[2]) * s; p->position.y = xy[3] + (xy[5] - xy[3]) * s; }
            p->tex_coord.x = c ? u1 : u0;
            p->tex_coord.y = vv;
            p->color = (SDL_Color){ (Uint8)shade, (Uint8)shade, (Uint8)shade, 255 };
        }
        if (j < NR) {
            int *q = &idx[j * 6], b = j * 2;
            q[0] = b; q[1] = b + 1; q[2] = b + 3; q[3] = b; q[4] = b + 3; q[5] = b + 2;
        }
    }
    SDL_SetTextureAlphaMod(t, 255);
    SDL_SetTextureColorMod(t, 255, 255, 255);
    SDL_RenderGeometry(ren, t, vx, (NR + 1) * 2, idx, NR * 6);
#else
    (void)u0; (void)u1; (void)shade;
    if (!t) return;
    SDL_Rect d = { (int)xy[6], (int)xy[1], (int)(xy[4] - xy[6]), (int)(xy[7] - xy[1]) };
    SDL_RenderCopy(ren, t, NULL, &d);
#endif
}
/* Focused-item transition clock: restart when the selection moves within a view */
static void focus_track(const View *v) {
    static int ls = -1, lvd = -1, lk = -1;
    if (v->sel != ls || vd != lvd || v->kind != lk) {
        if (ls >= 0 && vd == lvd && v->kind == lk) g_sk.focus = 0.0f;
        ls = v->sel; lvd = vd; lk = v->kind;
    }
}

/* ============================ header ============================ */
static const char *tab_name(int i) {
    switch (i) {
    case 0:  return TR("专辑", "Albums");
    case 1:  return TR("艺人", "Artists");
    case 2:  return TR("歌曲", "Songs");
    case 3:  return TR("文件夹", "Folders");
    case 4:  return TR("歌单", "Lists");
    case 5:  return TR("智能", "Smart");
    default: return TR("下载", "DL");
    }
}

void draw_header_skin(int sk, const View *v, int n) {
    theme_get_style(&st);
    const int bh = S(60);
    SDL_Color bar = (sk == SK_MAGAZINE || sk == SK_PETAL) ? st.bg : (sk == SK_CASSETTE ? st.bg_alt : st.bar);
    sk_fill(0, 0, W, bh, bar);
    char b[200] = "";
    int x_end;
    if (vd == 0) {
        int x = S(20);
        if (sk == SK_MAGAZINE) {
            int need = 0;                 /* the wordmark gives way when the tabs would reach the clock */
            for (int i = 0; i < NTABS; i++) need += chain_width(F_M, tab_name(i)) + S(22);
            if (need + chain_width(F_L, "SONATA") + S(46) < W - S(210))
                x += sk_text_vc(F_L, "SONATA", x, 0, bh, S(220), 0, st.text) + S(26);
        }
        if (sk == SK_TURNTABLE) {
            sk_tex(sk_vinyl_tex(), x, bh / 2 - S(15), S(30), S(30), 0.0f, 255);
            sk_disc(x + S(15), bh / 2, S(5), st.accent);
            x += S(44);
        }
        for (int i = 0; i < NTABS; i++) {
            const char *nm = tab_name(i);
            int on = (i == tab), tw = chain_width(F_M, nm);
            switch (sk) {
            case SK_CD: {
                int pw = tw + S(28), ph = S(36), py = (bh - ph) / 2;
                sk_fill_round(x, py, pw, ph, ph / 2, on ? st.accent : st.pill_bg);
                sk_text_vc(F_M, nm, x + pw / 2, py, ph, pw, 1, on ? st.bg : st.text_sub);
                x += pw + S(8);
                break;
            }
            case SK_CASSETTE: {
                int pw = tw + S(34), ph = S(40), py = S(7), d = on ? S(3) : 0;
                sk_fill_round(x, py + S(4), pw, ph, S(5), sk_mix(st.card_border, K_BLACK, 0.35f));
                sk_fill_round(x, py + d, pw, ph, S(5), on ? st.card_sel : st.card);
                sk_outline(x, py + d, pw, ph, S(5), 1, st.card_border);
                sk_disc(x + S(11), py + d + S(10), S(3), on ? st.accent : sk_a(st.text_muted, 90));
                sk_text_vc(F_M, nm, x + S(4) + pw / 2, py + d + S(2), ph, pw - S(8), 1, on ? st.text : st.text_sub);
                x += pw + S(8);
                break;
            }
            case SK_PETAL: {
                int pw = tw + S(30), ph = S(38), py = (bh - ph) / 2;
                if (on) sk_fill_round(x, py, pw, ph, ph / 2, st.accent);
                else sk_outline(x, py, pw, ph, ph / 2, 1, st.card_border);
                sk_text_vc(F_M, nm, x + pw / 2, py, ph, pw, 1, on ? st.bg : st.text_sub);
                x += pw + S(8);
                break;
            }
            case SK_MAGAZINE:
                sk_text_vc(F_M, nm, x, 0, bh, tw + S(4), 0, on ? st.accent : st.text_sub);
                if (on) sk_fill(x, bh - S(14), tw, S(2), st.accent);
                x += tw + S(22);
                break;
            default:
                sk_text_vc(F_M, nm, x, 0, bh - S(4), tw + S(4), 0, on ? st.text : st.text_muted);
                if (on) sk_fill_round(x, S(49), tw, S(4), S(2), st.accent);
                x += tw + S(24);
                break;
            }
        }
        x_end = x;
        if (n > 0 && v->kind != VK_DOWNLOAD) snprintf(b, sizeof b, "%d / %d", v->sel + 1, n);
    } else {
        const char *title;
        if (v->kind == VK_FOLDERS) {
            title = g_dir_stack[vd][0] ? g_dir_stack[vd] : TR("文件夹", "Folders");
            snprintf(b, sizeof b, TR("%d 项", "%d items"), n);
        } else if (v->kind == VK_ALBUM_SONGS) {
            title = g_albums[v->param].name;
            snprintf(b, sizeof b, TR("%s  \xC2\xB7  %d 首曲目", "%s  \xC2\xB7  %d tracks"), g_albums[v->param].artist, n);
        } else if (v->kind == VK_PL_SONGS) {
            title = pls[v->param].name;
            snprintf(b, sizeof b, TR("%d 首歌曲", "%d songs"), n);
        } else if (v->kind == VK_SMART_SONGS) {
            title = smart_title(v->param);
            snprintf(b, sizeof b, TR("%d 首歌曲", "%d songs"), n);
        } else {
            title = g_artists[v->param].name;
            snprintf(b, sizeof b, TR("%d 张专辑", "%d albums"), n);
        }
        int x = S(22);
        x += sk_text_vc(F_L, "\xE2\x80\xB9", x, 0, bh - S(4), S(24), 0, st.accent) + S(10);
        x_end = x + sk_text_vc(F_L, title, x, 0, bh, W * 3 / 5 - x, 0, st.text);
    }
    int cl = draw_clock_battery();
    int gap = cl - S(24) - (x_end + S(16));
    if (b[0] && gap > S(70)) sk_text_vc(F_S, b, cl - S(20), 0, bh, gap, 2, st.text_muted);
    if (sk == SK_MAGAZINE) sk_fill(S(20), bh - S(2), W - S(40), S(2), st.text);
    else if (sk == SK_CASSETTE) { sk_fill(0, bh - S(3), W, S(2), sk_mix(st.card_border, K_BLACK, 0.3f)); sk_fill(0, bh - 1, W, 1, st.card_border); }
    else if (sk != SK_PETAL) sk_fill(0, bh - 1, W, 1, st.card_border);
}

/* ============================ mini player ============================ */
void draw_mini_player_skin(int sk) {
    if (!mini_bar_active() || sn.song < 0 || sn.song >= g_nsongs) return;
    theme_get_style(&st);
    int mh = S(38), my = H - S(40) - mh, cy = my + mh / 2;
    double frac = (sn.dur > 0) ? (sn.elapsed / sn.dur) : 0.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    const Song *sg = &g_songs[sn.song];
    char info[300], t1[16], t2[16], rinfo[80];
    if (sg->artist[0]) snprintf(info, sizeof(info), "%s  \xC2\xB7  %s", sg->title, sg->artist);
    else snprintf(info, sizeof(info), "%s", sg->title);
    fmt_time(sn.elapsed, t1);
    fmt_time(sn.dur, t2);
    /* Key hints live in the footer bar only; the mini player shows just the time */
    if (sn.dur > 0) snprintf(rinfo, sizeof(rinfo), "%s / %s", t1, t2);
    else rinfo[0] = '\0';

    if (sk == SK_PETAL) {
        SDL_Color isl = { 12, 12, 14, 250 };
        int iw = S(700), ix = (W - iw) / 2, ih = mh - S(2);
        sk_fill_round(ix, my + S(1), iw, ih, ih / 2, isl);
        int r = S(13), tcx = ix + S(26);
        thumb_draw(sn.song, tcx - r, cy - r, r * 2, 0.0f);
        sk_round_mask(tcx, cy, r, isl);
        eq_bars(ix + S(48), cy - S(9), S(18), st.accent);
        int rw = rinfo[0] ? sk_text_vc(F_S, rinfo, ix + iw - S(22), my, mh, S(250), 2, st.accent) : 0;
        sk_text_vc(F_S, info, ix + S(84), my, mh, iw - S(84) - rw - S(36), 0, K_WHITE);
        sk_fill(ix + S(24), my + mh - S(5), (int)((iw - S(48)) * frac), S(2), st.accent);
        return;
    }
    SDL_Color bar = sk == SK_MAGAZINE ? st.bg : (sk == SK_CASSETTE ? st.bg_alt : st.bar);
    sk_fill(0, my, W, mh, sk_a(bar, 245));
    if (sk == SK_MAGAZINE) {
        sk_fill(S(20), my, W - S(40), 1, st.text);
        sk_fill(S(20), my, (int)((W - S(40)) * frac), S(3), st.accent);
    } else {
        sk_fill(0, my, W, S(2), st.prog_track);
        sk_fill(0, my, (int)(W * frac), S(2), st.prog_fill);
    }
    int x = S(20);
    switch (sk) {
    case SK_TURNTABLE:
        sk_tex(sk_vinyl_tex(), x, cy - S(15), S(30), S(30), 0.0f, 255);
        sk_disc(x + S(15), cy, S(6), st.accent);
        x += S(42);
        break;
    case SK_CD:
        sk_tex(sk_cd_tex(), x, cy - S(15), S(30), S(30), 0.0f, 255);
        sk_tex(sk_sheen_tex(), x, cy - S(15), S(30), S(30), 0.0f, 255);
        sk_disc(x + S(15), cy, S(4), bar);
        x += S(42);
        break;
    case SK_CASSETTE:
        sk_fill_round(x - S(4), cy - S(13), S(62), S(26), S(5), st.card);
        for (int k = 0; k < 2; k++) {
            sk_disc(x + S(13) + k * S(28), cy, S(9), (SDL_Color){ 59, 42, 30, 255 });
            sk_disc(x + S(13) + k * S(28), cy, S(4), (SDL_Color){ 236, 236, 236, 255 });
        }
        x += S(68);
        break;
    default: {
        const char *w = (sn.paused || sn.ended) ? TR("已暂停 \xE2\x80\x94", "PAUSED \xE2\x80\x94") : TR("播放中 \xE2\x80\x94", "NOW PLAYING \xE2\x80\x94");
        x += sk_text_vc(F_S, w, x, my, mh, S(220), 0, st.accent) + S(10);
        break;
    }
    }
    int rw = rinfo[0] ? sk_text_vc(F_S, rinfo, W - S(20), my, mh, S(260), 2, st.accent) : 0;
    int maxw = W - S(20) - rw - S(20) - x;
    if (maxw > S(80)) sk_text_vc(F_S, info, x, my, mh, maxw, 0, st.text);
}

/* ============================ shelves (albums / artists) ============================ */

/* turntable sleeves (style 0) and petal cards (style 1), 4x2 per page */
static void grid_cards(View *v, int n, int top, int bot, int petal) {
    const int cols = 4, per = 8;
    int cw = S(236), chh = (bot - top - S(30)) / 2;
    int x0 = (W - cols * cw) / 2;
    int p0 = (v->sel / per) * per;
    v->top = p0 / cols;
    float e = sk_ease_oc(g_sk.focus);
    int order[8], no = 0, selk = -1;
    for (int k = 0; k < per && p0 + k < n; k++) { if (p0 + k == v->sel) selk = k; else order[no++] = k; }
    if (selk >= 0) order[no++] = selk;
    for (int oi = 0; oi < no; oi++) {
        int k = order[oi], i = p0 + k, sel = (i == v->sel);
        int cx = x0 + (k % cols) * cw, cy = top + S(12) + (k / cols) * chh;
        Tile t;
        tile_get(v, i, &t);
        if (!petal) {
            int s = S(190);
            int sx = cx + (cw - s) / 2 - (sel ? (int)(S(22) * e) : 0);
            int sy = cy + S(10) - (sel ? (int)(S(6) * e) : 0);
            if (sel) {
                int r = s * 47 / 100, vx = sx + s / 2 + (int)(s * 0.40f * e), vy = sy + s / 2;
                sk_tex(sk_vinyl_tex(), vx - r, vy - r, r * 2, r * 2, 0.0f, 255);
                sk_disc(vx, vy, r * 36 / 100, st.accent);
                sk_disc(vx, vy, S(4), st.bg);
            }
            sk_fill(sx + S(5), sy + S(8), s, s, sk_a(K_BLACK, sel ? 110 : 70));
            thumb_draw(t.rep, sx, sy, s, 0.0f);
            sk_fill(sx, sy, s, S(2), sk_a(K_WHITE, 40));
            if (sel) sk_outline(sx - S(3), sy - S(3), s + S(6), s + S(6), S(4), S(2), st.focus_ring);
            int ty = cy + S(10) + s + S(14), tw = cw - S(24);
            if (sel) draw_text_marquee(F_M, t.l1, cx + S(12), ty, tw, st.text);
            else sk_text(F_M, t.l1, cx + S(12), ty, tw, 0, st.text_sub);
            sk_text(F_S, t.l2, cx + S(12), ty + fh(F_M) + S(2), tw, 0, st.text_muted);
        } else {
            float sc = sel ? 1.0f + 0.05f * sk_ease_back(g_sk.focus) : 1.0f;
            int bw = cw - S(16), bh = chh - S(14);
            int w = (int)(bw * sc), h = (int)(bh * sc);
            int bx = cx + S(8) - (w - bw) / 2, by = cy - (h - bh) / 2;
            sk_fill_round(bx + S(2), by + S(6), w, h, S(24), sk_a(K_BLACK, sel ? 70 : 35));
            SDL_Color card = sel ? st.card_sel : st.card;
            sk_fill_round(bx, by, w, h, S(24), card);
            if (sel) sk_outline(bx, by, w, h, S(24), S(2), st.accent);
            int r = (int)(S(84) * sc), ccx = bx + w / 2, ccy = by + S(18) + r;
            thumb_draw(t.rep, ccx - r, ccy - r, r * 2, 0.0f);
            sk_round_mask(ccx, ccy, r, card);
            if (sel) sk_ring(ccx, ccy, r + S(5), S(2), sk_a(st.accent, 200));
            int ty = ccy + r + S(14), tw = w - S(32);
            if (sel && chain_width(F_M, t.l1) > tw) draw_text_marquee(F_M, t.l1, bx + S(16), ty, tw, st.text);
            else sk_text(F_M, t.l1, bx + w / 2, ty, tw, 1, sel ? st.text : st.text_sub);
            sk_text(F_S, t.l2, bx + w / 2, ty + fh(F_M) + S(2), tw, 1, st.text_muted);
        }
    }
    page_dots(W / 2, bot - S(10), (n + per - 1) / per, v->sel / per, st.accent, sk_a(st.text_muted, 150));
}

/* jewel-cd cover flow */
/* ---------------- CD crate: a row of standing jewel cases you flip through ----------------
 * Each case is a plane hinged on its bottom edge, projected through a camera above the
 * front of the crate. Cases behind the selection lean back and show their top strips; the
 * selection stands up (lifted slightly out of the stack); cases already flipped fall
 * forward onto a pile and show their backs, which opens a gap in front of the selection. */
typedef struct { float x, y; } CrP;
static float cr_x0, cr_yb;
static CrP cr_proj(float x, float y, float z) {
    const float f = (float)S(1000), zc = (float)S(1000), yc = (float)S(900);
    float k = f / (zc - z);
    CrP p = { cr_x0 + x * k, cr_yb - yc + (yc - y) * k };
    return p;
}
static void cr_card(float hw, float h, float zp, float phi, float lift, float *q) {
    float yt = lift + h * cosf(phi), zt = zp + h * sinf(phi);
    CrP a = cr_proj(-hw, yt, zt), b = cr_proj(hw, yt, zt), c = cr_proj(hw, lift, zp), d = cr_proj(-hw, lift, zp);
    q[0] = a.x; q[1] = a.y; q[2] = b.x; q[3] = b.y; q[4] = c.x; q[5] = c.y; q[6] = d.x; q[7] = d.y;
}
/* point at (u, v) in quad q (bilinear; fine for the small insets we need) */
static void cr_at(const float *q, float u, float v, float *x, float *y) {
    float tx = q[0] + (q[2] - q[0]) * u, ty = q[1] + (q[3] - q[1]) * u;
    float bx = q[6] + (q[4] - q[6]) * u, by = q[7] + (q[5] - q[7]) * u;
    *x = tx + (bx - tx) * v; *y = ty + (by - ty) * v;
}
static void cr_sub(const float *q, float u0, float v0, float u1, float v1, float *o) {
    cr_at(q, u0, v0, &o[0], &o[1]); cr_at(q, u1, v0, &o[2], &o[3]);
    cr_at(q, u1, v1, &o[4], &o[5]); cr_at(q, u0, v1, &o[6], &o[7]);
}
static void cr_fill(const float *q, SDL_Color c) { sk_quad(q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], c); }

static void grid_crate(View *v, int n, int top, int bot) {
    float d0 = (float)v->sel - v->fy;
    if (fabsf(d0) > 6.0f) v->fy = (float)v->sel - (d0 > 0 ? 6.0f : -6.0f);
    d0 = (float)v->sel - v->fy;
    if (fabsf(d0) > 0.01f && g_sk.allowed) { v->fy += d0 * 0.24f; anim = 1; } else v->fy = (float)v->sel;
    float pos = v->fy;
    const float DEG = (float)M_PI / 180.0f;
    /* G1: the gap behind the selection, so the next sleeve stands clear and shows a wide strip;
     * G: the tightly packed rest. Flipped cases tuck behind a low front wall. */
    const float hw = (float)S(190), h = (float)S(380), G1 = (float)S(110), G = (float)S(34), OPEN = (float)S(22), GF = (float)S(4);
    const float ZF = (float)S(30), WALL = (float)S(40);          /* crate front wall: depth, height */
    const float L0 = (float)S(40), L1 = (float)S(44);            /* lift: selection, next sleeve */
    const int area_w = S(630);
    cr_x0 = (float)S(318);
    cr_yb = (float)(top + S(537));
    float e = sk_ease_oc(g_sk.focus);
    SDL_Rect clip = { 0, top, area_w, bot - top };
    SDL_RenderSetClipRect(ren, &clip);

    /* crate: floor and the inner faces of the two side walls */
    const float tw = hw + (float)S(18), zb = -(G1 + G * 8.5f);
    {
        CrP a = cr_proj(-tw, 0, zb), b = cr_proj(tw, 0, zb), c = cr_proj(tw, 0, ZF), d = cr_proj(-tw, 0, ZF);
        sk_quad(a.x, a.y, b.x, b.y, c.x, c.y, d.x, d.y, sk_mix(st.bg_alt, K_BLACK, 0.35f));
        for (int sd = -1; sd <= 1; sd += 2) {
            const float SW = (float)S(110);            /* side walls stand taller and frame the stack */
            CrP p0 = cr_proj(sd * tw, 0, zb), p1 = cr_proj(sd * tw, SW, zb), p2 = cr_proj(sd * tw, SW, ZF), p3 = cr_proj(sd * tw, 0, ZF);
            sk_quad(p0.x, p0.y, p1.x, p1.y, p2.x, p2.y, p3.x, p3.y, sk_mix(st.card, K_BLACK, 0.20f));
            sk_line(p1.x, p1.y, p2.x, p2.y, 2.0f, sk_a(K_WHITE, 40));
        }
    }

    int i_hi = (int)ceilf(pos) + 8, i_lo = (int)floorf(pos) - 3;
    if (i_hi > n - 1) i_hi = n - 1;
    if (i_lo < 0) i_lo = 0;
    /* flipped cases lean out over the front wall; keep them inside the crate's width */
    CrP wl = cr_proj(-tw, WALL, ZF + (float)S(12)), wr = cr_proj(tw, WALL, ZF + (float)S(12));
    SDL_Rect fclip = { (int)wl.x, top, (int)(wr.x - wl.x), bot - top };
    int fclipped = 0;
    for (int i = i_hi; i >= i_lo; i--) {               /* far to near */
        if (!fclipped && (float)i - pos < 0.0f) { SDL_RenderSetClipRect(ren, &fclip); fclipped = 1; }
        float d = (float)i - pos, ad = fabsf(d);
        if (d < -3.2f || d > 8.4f) continue;
        float phi, zp;
        if (d >= 0.0f) {
            float t = d > 1.0f ? 1.0f : d;
            phi = -(6.0f + 8.0f * t) * DEG;           /* selection nearly upright, the rest lean back */
            zp = d <= 1.0f ? -d * G1 : -(G1 + (d - 1.0f) * G);
        } else {
            float t = -d > 1.0f ? 1.0f : -d, te = t * t * (3.0f - 2.0f * t);
            phi = (-6.0f + 50.0f * te) * DEG;          /* flip forward, top just showing over the wall */
            zp = t * OPEN;
            if (-d > 1.0f) {
                float x = (-d - 1.0f) * 2.0f;
                phi += (x > 3.0f ? 3.0f : x) * DEG;    /* older flips sink behind the wall */
                zp += (-d - 1.0f) * GF;
            }
            if (zp > ZF - (float)S(4)) zp = ZF - (float)S(4);   /* hinges stay behind the front wall */
        }
        /* the selection is pulled up out of the crate so its whole sleeve clears the front wall;
         * the next sleeve is half raised behind it, peeking above the selection */
        float lift = (ad < 1.0f ? L0 * e * (1.0f - ad) : 0.0f) + L1 * fmaxf(0.0f, 1.0f - fabsf(d - 1.0f));
        float q[8];
        cr_card(hw, h, zp, phi, lift, q);
        Tile t;
        tile_get(v, i, &t);
        SDL_Texture *tx = thumb_tex(t.rep);
        int back = q[1] > q[7] + 0.5f;                 /* top projects below the hinge: we see the back */
        if (!back) {
            int shade = d > 0.0f ? 255 - (int)(18.0f * d) : 255;
            if (shade < 110) shade = 110;
            if (d > 0.0f) {                            /* contact shadow on the case behind's face */
                float s[8] = { q[0], q[1] - S(10), q[2], q[3] - S(10), q[2], q[3], q[0], q[1] };
                cr_fill(s, sk_a(K_BLACK, 70));
            }
            if (tx) tex_quad_rows(tx, q, 0.0f, 1.0f, shade);
            else cr_fill(q, sk_mix(st.card, K_BLACK, 1.0f - shade / 255.0f));
            float hg[8];                               /* hinge strip + case edges */
            cr_sub(q, 0.0f, 0.0f, 0.05f, 1.0f, hg);
            cr_fill(hg, sk_a(K_BLACK, 100));
            sk_line(q[0], q[1], q[2], q[3], 2.0f, sk_a(K_WHITE, 110));
            sk_line(q[2], q[3], q[4], q[5], 1.0f, sk_a(K_WHITE, 40));
            if (ad < 0.5f) {                           /* glare across the selected case */
                float gl[8] = { 0 };
                cr_at(q, 0.56f, 0.0f, &gl[0], &gl[1]); cr_at(q, 0.74f, 0.0f, &gl[2], &gl[3]);
                cr_at(q, 0.36f, 1.0f, &gl[4], &gl[5]); cr_at(q, 0.18f, 1.0f, &gl[6], &gl[7]);
                cr_fill(gl, sk_a(K_WHITE, 24));
            }
        } else {
            cr_fill(q, sk_mix(st.card, K_BLACK, 0.55f));
            float in[8];
            cr_sub(q, 0.07f, 0.04f, 0.93f, 0.96f, in);
            if (tx) tex_quad_rows(tx, in, 1.0f, 0.0f, 70);   /* rear insert, mirrored and dark */
            else cr_fill(in, sk_mix(st.card, K_BLACK, 0.25f));
            float sp[8];
            cr_sub(q, 0.0f, 0.0f, 0.07f, 1.0f, sp);
            cr_fill(sp, sk_a(K_BLACK, 120));
            cr_sub(q, 0.93f, 0.0f, 1.0f, 1.0f, sp);
            cr_fill(sp, sk_a(K_BLACK, 120));
            sk_line(q[0], q[1], q[2], q[3], 2.0f, sk_a(K_WHITE, 70));   /* near edge catches the light */
        }
    }
    /* front wall, in front of every case: hides the parts still down in the crate */
    {
        float z2 = ZF + (float)S(12);
        CrP a = cr_proj(-tw, WALL, ZF), b = cr_proj(tw, WALL, ZF);
        CrP a2 = cr_proj(-tw, WALL, z2), b2 = cr_proj(tw, WALL, z2), c2 = cr_proj(tw, 0, z2), d2 = cr_proj(-tw, 0, z2);
        sk_quad(a.x, a.y, b.x, b.y, b2.x, b2.y, a2.x, a2.y, sk_mix(st.card, K_WHITE, 0.10f));      /* wall top */
        sk_quad(a2.x, a2.y, b2.x, b2.y, c2.x, c2.y, d2.x, d2.y, sk_mix(st.card, K_BLACK, 0.15f));  /* front face */
        sk_line(a2.x, a2.y, b2.x, b2.y, 2.0f, sk_a(K_WHITE, 60));
        sk_text_vc(F_S, "SONATA  \xC2\xB7  COMPACT DISC", (int)cr_x0, (int)a2.y, (int)(d2.y - a2.y), (int)(b2.x - a2.x) - S(20), 1,
                   sk_a(st.text_muted, 200));
    }
    SDL_RenderSetClipRect(ren, NULL);

    /* info column */
    Tile t;
    tile_get(v, v->sel, &t);
    int ix = S(652), iw = W - S(30) - ix, y = top + S(26);
    char lab[64];
    snprintf(lab, sizeof(lab), "%s  %d / %d", TR("唱片架", "CD RACK"), v->sel + 1, n);
    sk_text(F_S, lab, ix, y, iw, 0, st.accent);
    y += fh(F_S) + S(12);
    if (chain_width(F_L, t.l1) > iw) draw_text_marquee(F_L, t.l1, ix, y, iw, st.text);
    else sk_text(F_L, t.l1, ix, y, iw, 0, st.text);
    y += fh(F_L) + S(4);
    char meta[260];
    if (t.album >= 0) snprintf(meta, sizeof(meta), TR("%s  \xC2\xB7  %d 首", "%s  \xC2\xB7  %d tracks"), t.l2, t.count);
    else snprintf(meta, sizeof(meta), "%s", t.l2);
    sk_text(F_S, meta, ix, y, iw, 0, st.text_sub);
    y += fh(F_S) + S(16);
    sk_fill(ix, y, iw, 1, st.card_border);
    y += S(14);
    int pitch = S(34), rows = (bot - S(46) - y) / pitch;
    if (rows > 10) rows = 10;
    int total = t.album >= 0 ? g_albums[t.album].n : g_artists[v->sel].nalb;
    for (int k = 0; k < rows && k < total; k++) {
        char num[8], ln[200];
        int playing = 0;
        if (t.album >= 0) {
            int s = g_albums[t.album].songs[k];
            snprintf(ln, sizeof(ln), "%s", g_songs[s].title);
            playing = (s == sn.song);
        } else {
            snprintf(ln, sizeof(ln), "%s", g_albums[g_artists[v->sel].albums[k]].name);
        }
        snprintf(num, sizeof(num), "%02d", k + 1);
        if (k == rows - 1 && total > rows) {
            snprintf(ln, sizeof(ln), TR("\xE2\x80\xA6\xE2\x80\xA6 还有 %d 项", "... %d more"), total - k);
            num[0] = '\0';
            playing = 0;
        }
        sk_text_vc(F_S, num, ix, y, pitch, S(40), 0, playing ? st.accent : st.text_muted);
        sk_text_vc(F_S, ln, ix + S(44), y, pitch, iw - S(44), 0, playing ? st.accent : st.text_sub);
        y += pitch;
    }
    /* position in the rack */
    int by = bot - S(22);
    sk_fill(ix, by, iw, S(3), st.prog_track);
    int mw = iw / (n < 12 ? n : 12);
    if (mw < S(10)) mw = S(10);
    int mx = n > 1 ? ix + (int)((float)(iw - mw) * v->sel / (n - 1)) : ix;
    sk_fill_round(mx, by - S(2), mw, S(7), S(3), st.accent);
}
/* cassette spines + J-card */
static void grid_stack(View *v, int n, int top, int bot) {
    const int per = 8, pitch = S(70), sh = S(60), x = S(32), sw = S(620);
    int p0 = (v->sel / per) * per;
    v->top = p0;
    float e = sk_ease_oc(g_sk.focus);
    for (int k = 0; k < per && p0 + k < n; k++) {
        int i = p0 + k, sel = (i == v->sel);
        Tile t;
        tile_get(v, i, &t);
        int y = top + S(14) + k * pitch, off = sel ? (int)(S(44) * e) : 0;
        uint32_t c = t.rep >= 0 ? th_color(t.rep) : 0x808080u;
        SDL_Color stripe = sk_mix((SDL_Color){ (Uint8)(c >> 16), (Uint8)(c >> 8), (Uint8)c, 255 }, st.accent, 0.25f);
        sk_fill_round(x + off + S(3), y + S(5), sw, sh, S(6), sk_a(K_BLACK, 70));
        sk_fill_round(x + off, y, sw, sh, S(6), sel ? st.card_sel : st.card);
        sk_fill_round(x + off, y, S(18), sh, S(6), stripe);
        sk_fill(x + off + S(12), y, S(6), sh, stripe);
        sk_outline(x + off, y, sw, sh, S(6), sel ? S(2) : 1, sel ? st.accent : st.card_border);
        thumb_draw(t.rep, x + off + S(28), y + S(8), S(44), 0.0f);
        int rw = chain_width(F_S, t.l2);
        if (rw > S(190)) rw = S(190);
        if (sel) draw_text_marquee(F_M, t.l1, x + off + S(84), y + (sh - fh(F_M)) / 2, sw - S(84) - rw - S(28), st.text);
        else sk_text_vc(F_M, t.l1, x + off + S(84), y, sh, sw - S(84) - rw - S(28), 0, st.text_sub);
        sk_text_vc(F_S, t.l2, x + off + sw - S(14), y, sh, rw, 2, st.text_muted);
    }
    page_dots(x + sw / 2, bot - S(10), (n + per - 1) / per, v->sel / per, st.accent, sk_a(st.text_muted, 150));

    Tile t;
    tile_get(v, v->sel, &t);
    int jx = S(694), jy = top + S(12), jw = W - S(24) - jx, jh = bot - jy - S(26);
    sk_fill_round(jx + S(4), jy + S(6), jw, jh, S(6), sk_a(K_BLACK, 80));
    sk_fill_round(jx, jy, jw, jh, S(6), paper_bg());
    sk_outline(jx, jy, jw, jh, S(6), 1, st.card_border);
    int ts = jw - S(36);
    thumb_draw(t.rep, jx + S(18), jy + S(18), ts, 0.0f);
    int y = jy + S(18) + ts + S(12);
    sk_fill(jx, y - S(6), jw, 1, st.light ? sk_a(K_INK, 50) : st.card_border);
    sk_text(F_M, t.l1, jx + S(16), y, jw - S(32), 0, paper_ink());
    y += fh(F_M);
    sk_text(F_S, t.l2, jx + S(16), y, jw - S(32), 0, st.light ? sk_a(K_INK, 170) : st.text_muted);
    y += fh(F_S) + S(10);
    int lim = jy + jh - S(12);
    for (int k = 0; y + S(26) <= lim; k++, y += S(28)) {
        char ln[200];
        if (t.album >= 0) {
            if (k >= g_albums[t.album].n) break;
            snprintf(ln, sizeof(ln), "%c%d  %s", k < (g_albums[t.album].n + 1) / 2 ? 'A' : 'B',
                     k < (g_albums[t.album].n + 1) / 2 ? k + 1 : k + 1 - (g_albums[t.album].n + 1) / 2,
                     g_songs[g_albums[t.album].songs[k]].title);
        } else {
            if (k >= g_artists[v->sel].nalb) break;
            snprintf(ln, sizeof(ln), "%s", g_albums[g_artists[v->sel].albums[k]].name);
        }
        sk_text(F_S, ln, jx + S(16), y, jw - S(32), 0, st.light ? sk_a(K_INK, 200) : st.text_sub);
    }
}

/* magazine index + print */
static void grid_index(View *v, int n, int top, int bot) {
    const int per = 8, x = S(36), w = S(548);
    int pitch = (bot - top - S(24)) / per;
    int p0 = (v->sel / per) * per;
    v->top = p0;
    float e = sk_ease_oc(g_sk.focus);
    for (int k = 0; k < per && p0 + k < n; k++) {
        int i = p0 + k, sel = (i == v->sel), y = top + S(10) + k * pitch;
        Tile t;
        tile_get(v, i, &t);
        char num[12];
        snprintf(num, sizeof(num), "%02d", i + 1);
        sk_text(F_S, num, x, y + S(8), S(44), 0, sel ? st.accent : st.text_muted);
        int tw;
        if (sel) tw = draw_text_marquee(F_L, t.l1, x + S(50), y, w - S(50), st.text);
        else tw = sk_text(F_L, t.l1, x + S(50), y, w - S(50), 0, st.text_sub);
        if (tw <= 0 || tw > w - S(50)) tw = w - S(50);
        sk_text(F_S, t.l2, x + S(50), y + fh(F_L) - S(2), w - S(50), 0, st.text_muted);
        if (sel) sk_fill(x + S(50), y + pitch - S(9), (int)(tw * e), S(3), st.accent);
        else sk_fill(x, y + pitch - S(3), w, 1, sk_a(st.card_border, 140));
    }
    Tile t;
    tile_get(v, v->sel, &t);
    const int ps = S(300), pb = S(10);
    int px = W - S(56) - ps, py = top + S(36);
    float deg = -2.5f + 2.0f * (1.0f - e);
    SDL_Color paper = st.light ? K_WHITE : sk_mix(K_WHITE, st.text, 0.12f);
    sk_rot_rect(px - pb + S(6), py - pb + S(10), ps + pb * 2, ps + pb * 2, deg, sk_a(K_BLACK, 80));
    sk_rot_rect(px - pb, py - pb, ps + pb * 2, ps + pb * 2, deg, paper);
    thumb_draw(t.rep, px, py, ps, deg);
    int cy = py + ps + S(30);
    sk_text(F_M, t.l1, px - pb, cy, ps + pb * 2, 0, st.text);
    sk_text(F_S, t.l2, px - pb, cy + fh(F_M), ps + pb * 2, 0, st.text_sub);
    char cnt[64];
    if (t.album >= 0) snprintf(cnt, sizeof(cnt), TR("%d 首曲目", "%d tracks"), t.count);
    else snprintf(cnt, sizeof(cnt), TR("%d 张专辑", "%d albums"), t.count);
    sk_text(F_S, cnt, px - pb, cy + fh(F_M) + fh(F_S) + S(4), ps, 0, st.accent);
    int pages = (n + per - 1) / per;
    if (pages > 1) {
        char pg[40];
        snprintf(pg, sizeof(pg), "PAGE %d / %d", v->sel / per + 1, pages);
        sk_text(F_S, pg, W - S(36), bot - S(30), S(200), 2, st.text_muted);
    }
}

/* ============================ track lists ============================ */
static void list_one(int sk, View *v, int n, int top, int bot) {
    int petal = (sk == SK_PETAL);
    int pitch = petal ? S(74) : S(68), rh = petal ? S(66) : S(62);
    int vis = (bot - top - S(10)) / pitch;
    if (vis < 1) vis = 1;
    if (v->sel < v->top) v->top = v->sel;
    if (v->sel >= v->top + vis) v->top = v->sel - vis + 1;
    float d = (float)v->top - v->fy;
    if (fabsf(d) > 4.0f) v->fy = (float)v->top - (d > 0 ? 4.0f : -4.0f);
    d = (float)v->top - v->fy;
    if (fabsf(d) > 0.01f && g_sk.allowed) { v->fy += d * 0.35f; anim = 1; } else v->fy = (float)v->top;
    int x = S(28), w = W - S(56);
    SDL_Rect clip = { 0, top, W, bot - top };
    SDL_RenderSetClipRect(ren, &clip);
    int lo = (int)floorf(fminf(v->fy, (float)v->top)), hi = (int)ceilf(fmaxf(v->fy, (float)v->top)) + vis;
    if (lo < 0) lo = 0;
    for (int i = lo; i <= hi && i < n; i++) {
        RowInfo r;
        row_get(v, i, &r);
        if (!r.ok) continue;
        int sel = (i == v->sel), y = top + S(8) + (int)((i - v->fy) * pitch), cy = y + rh / 2;
        int is_now = !r.is_dir && sn.valid && sn.song == r.song;
        SDL_Color rowbg = sel ? st.card_sel : st.card;
        if (petal) {
            sk_fill_round(x, y, w, rh, rh / 2, rowbg);
            if (sel) sk_outline(x, y, w, rh, rh / 2, S(2), st.accent);
            int tr = S(24), tcx = x + S(38);
            if (r.is_dir) folder_glyph(tcx - tr, cy - tr, tr * 2, rowbg);
            else { thumb_draw(r.song, tcx - tr, cy - tr, tr * 2, 0.0f); sk_round_mask(tcx, cy, tr, rowbg); }
        } else {
            if (sel) { sk_fill_round(x, y, w, rh, S(st.card_radius), rowbg); sk_fill_round(x, y + S(8), S(4), rh - S(16), S(2), st.accent); }
            else sk_fill(x + S(14), y + rh + (pitch - rh) / 2, w - S(28), 1, sk_a(st.card_border, 120));
            if (is_now) {
                sk_tex(sk_vinyl_tex(), x + S(14), cy - S(18), S(36), S(36), 0.0f, 255);
                sk_disc(x + S(32), cy, S(7), st.accent);
            } else {
                char nb[12];
                snprintf(nb, sizeof(nb), "%d", i + 1);
                sk_text_vc(F_S, nb, x + S(48), y, rh, S(44), 2, st.text_muted);
            }
            if (r.is_dir) folder_glyph(x + S(60), y + S(6), rh - S(12), rowbg);
            else thumb_draw(r.song, x + S(60), y + S(6), rh - S(12), 0.0f);
        }
        int tx = petal ? x + S(76) : x + S(60) + rh, tw = w - (tx - x) - (petal ? S(90) : S(60));
        SDL_Color tc = is_now ? st.accent : (sel ? st.text : st.text_sub);
        int ty = y + (rh - fh(F_M) - fh(F_S)) / 2;
        if (sel) draw_text_marquee(F_M, r.t1, tx, ty, tw, tc);
        else sk_text(F_M, r.t1, tx, ty, tw, 0, tc);
        sk_text(F_S, r.t2, tx, ty + fh(F_M), tw, 0, st.text_muted);
        if (petal && is_now) eq_bars(x + w - S(66), cy - S(10), S(20), st.accent);
        if (!r.is_dir && fav_is_song(r.song)) heart(x + w - S(14), cy);
    }
    SDL_RenderSetClipRect(ren, NULL);
    draw_scrollbar(W - S(10), top + S(10), bot - top - S(20), v->fy, vis, n);
}

static void list_cell(int sk, const View *v, int i, int x, int y, int w, int h, int col, int row) {
    RowInfo r;
    row_get(v, i, &r);
    if (!r.ok) return;
    int sel = (i == v->sel), cy = y + h / 2;
    int is_now = !r.is_dir && sn.valid && sn.song == r.song;
    int fav = !r.is_dir && fav_is_song(r.song);
    if (sk == SK_CD) {
        if (sel) { sk_fill_round(x, y + S(4), w, h - S(8), S(10), st.card_sel); sk_outline(x, y + S(4), w, h - S(8), S(10), S(2), st.focus_ring); }
        if (is_now) {
            sk_tex(sk_cd_tex(), x + S(10), cy - S(20), S(40), S(40), 0.0f, 255);
            sk_tex(sk_sheen_tex(), x + S(10), cy - S(20), S(40), S(40), 0.0f, 255);
            sk_disc(x + S(30), cy, S(5), st.card);
        } else if (r.is_dir) folder_glyph(x + S(10), cy - S(20), S(40), st.card);
        else {
            char nb[12];
            snprintf(nb, sizeof(nb), "%02d", i + 1);
            sk_text_vc(F_M, nb, x + S(10), y, h, S(50), 0, st.accent);
        }
        int tx = x + S(66), tw = w - S(76) - (fav ? S(26) : 0);
        int ty = y + (h - fh(F_M) - fh(F_S)) / 2;
        SDL_Color tc = is_now ? st.accent : (sel ? st.text : st.text_sub);
        if (sel) draw_text_marquee(F_M, r.t1, tx, ty, tw, tc);
        else sk_text(F_M, r.t1, tx, ty, tw, 0, tc);
        sk_text(F_S, r.t2, tx, ty + fh(F_M), tw, 0, st.text_muted);
        if (fav) heart(x + w - S(8), cy);
        if (!sel) sk_fill(x + S(10), y + h - 1, w - S(20), 1, sk_a(st.card_border, 110));
    } else if (sk == SK_CASSETTE) {
        int d = sel ? S(2) : 0;
        if (sel) sk_fill(x - S(6), y + S(3) + d, w + S(12), h - S(6), sk_a(st.accent, 70));
        char lb[12];
        snprintf(lb, sizeof(lb), "%c%d", col ? 'B' : 'A', row + 1);
        sk_text_vc(F_M, lb, x + S(4), y + d, h, S(48), 0, (SDL_Color){ 176, 58, 46, 255 });
        int tx = x + S(56), tw = w - S(62) - (fav ? S(26) : 0);
        int ty = y + d + (h - fh(F_M) - fh(F_S)) / 2;
        SDL_Color ink = is_now ? (SDL_Color){ 176, 58, 46, 255 } : paper_ink();
        const char *t1 = r.t1;
        char buf[200];
        if (r.is_dir) { snprintf(buf, sizeof(buf), "\xE2\x96\xB8 %s", r.t1); t1 = buf; }
        if (sel) draw_text_marquee(F_M, t1, tx, ty, tw, ink);
        else sk_text(F_M, t1, tx, ty, tw, 0, ink);
        sk_text(F_S, r.t2, tx, ty + fh(F_M), tw, 0, st.light ? sk_a(K_INK, 160) : st.text_muted);
        if (fav) heart(x + w, cy + d);
    } else {                                      /* magazine */
        char nb[12];
        snprintf(nb, sizeof(nb), "%02d", i + 1);
        sk_text_vc(F_S, nb, x, y, h, S(40), 0, sel ? st.accent : st.text_muted);
        int tx = x + S(44);
        int aw = chain_width(F_S, r.t2);
        if (aw > w / 3) aw = w / 3;
        int tmax = w - S(44) - aw - S(30);
        int ty = y + (h - fh(F_M)) / 2;
        SDL_Color tc = is_now ? st.accent : (sel ? st.text : st.text_sub);
        int tw;
        if (sel) tw = draw_text_marquee(F_M, r.t1, tx, ty, tmax, tc);
        else tw = sk_text(F_M, r.t1, tx, ty, tmax, 0, tc);
        if (tw <= 0 || tw > tmax) tw = tmax;
        int l0 = tx + tw + S(10), l1 = x + w - aw - S(10);
        for (int dx = l0; dx < l1; dx += S(8)) sk_fill(dx, ty + fh(F_M) - S(8), S(2), S(2), sk_a(st.text_muted, 160));
        sk_text_vc(F_S, r.t2, x + w, y, h, aw, 2, st.text_muted);
        if (sel) sk_fill(tx, ty + fh(F_M) + S(2), tw, S(2), st.accent);
        if (fav) sk_text_vc(F_S, "\xE2\x99\xA5", tx - S(18), y, h, S(16), 0, (SDL_Color){ 255, 105, 135, 255 });
    }
}

static void list_two(int sk, View *v, int n, int top, int bot) {
    const int per = 12, rows = 6;
    int p0 = (v->sel / per) * per;
    v->top = p0;
    int px = S(24), py = top + S(8), pw = W - S(48), ph = bot - py - S(8);
    int pages = (n + per - 1) / per, pg = v->sel / per;
    int head = S(48);
    if (sk == SK_CD) {
        sk_fill_round(px, py, pw, ph, S(st.card_radius + 4), st.card);
        sk_outline(px, py, pw, ph, S(st.card_radius + 4), 1, st.card_border);
        sk_text_vc(F_S, "TRACKS", px + S(24), py, head, S(200), 0, st.accent);
    } else if (sk == SK_CASSETTE) {
        sk_fill_round(px + S(4), py + S(6), pw, ph, S(6), sk_a(K_BLACK, 80));
        sk_fill_round(px, py, pw, ph, S(6), paper_bg());
        sk_outline(px, py, pw, ph, S(6), 1, st.card_border);
    } else {
        sk_text_vc(F_L, TR("曲目索引", "Track Index"), px + S(12), py - S(4), head, S(300), 0, st.text);
        sk_fill(px + S(12), py + head - S(6), pw - S(24), S(2), st.text);
    }
    int cw = (pw - S(48) - S(32)) / 2, rh = (ph - head - S(16)) / rows;
    for (int c = 0; c < 2; c++) {
        int cx = px + S(24) + c * (cw + S(32));
        if (sk == SK_CASSETTE) {
            sk_text_vc(F_S, c ? "SIDE B" : "SIDE A", cx, py, head, S(200), 0, (SDL_Color){ 176, 58, 46, 255 });
            sk_fill(cx + S(48), py + head, 1, rows * rh, (SDL_Color){ 214, 120, 110, 160 });
            for (int r = 0; r <= rows; r++) sk_fill(cx - S(6), py + head + r * rh, cw + S(12), 1, sk_a((SDL_Color){ 80, 110, 160, 255 }, 90));
        }
        for (int r = 0; r < rows; r++) {
            int i = p0 + c * rows + r;
            if (i >= n) break;
            list_cell(sk, v, i, cx, py + head + r * rh, cw, rh, c, r);
        }
    }
    if (pages > 1) {
        char pb[40];
        snprintf(pb, sizeof(pb), "%d / %d", pg + 1, pages);
        SDL_Color pc = sk == SK_CASSETTE ? (st.light ? sk_a(K_INK, 160) : st.text_muted) : st.text_muted;
        sk_text_vc(F_S, pb, px + pw - S(24), py, head, S(160), 2, pc);
    }
}

/* ============================ entry points ============================ */
int draw_browse_skin(int sk, View *v, int n, int top_unused, int area_unused) {
    (void)top_unused; (void)area_unused;
    if (n <= 0) return 0;
    int grid = is_grid_kind(v->kind), list = is_list_kind(v->kind);
    if (!grid && !list) return 0;
    theme_get_style(&st);
    anim = 0;
    skin_clock_update();
    if (v->sel >= n) v->sel = n - 1;
    if (v->sel < 0) v->sel = 0;
    focus_track(v);
    sk_fill(0, 0, W, H, st.bg);
    int top = S(64), bot = H - S(40) - (mini_bar_active() ? S(38) : 0);
    if (grid) {
        switch (skin_grid_kind(sk)) {
        case 1:  grid_crate(v, n, top, bot); break;
        case 2:  grid_stack(v, n, top, bot); break;
        case 3:  grid_index(v, n, top, bot); break;
        default: grid_cards(v, n, top, bot, sk == SK_PETAL); break;
        }
    } else if (list_cols(sk) == 1) {
        list_one(sk, v, n, top, bot);
    } else {
        list_two(sk, v, n, top, bot);
    }
    skin_request_frames(sk, 0);
    return 1;
}

int skin_browse_press(int sk, View *v, int n, int bt) {
    if (n <= 0) return 0;
    int grid = is_grid_kind(v->kind), list = is_list_kind(v->kind);
    if (!grid && !list) return 0;
    int ud, lr, page;
    if (grid) {
        int gk = skin_grid_kind(sk);
        page = 8;
        if (gk <= 1) { lr = 1; ud = 4; }
        else { ud = 1; lr = 8; }
    } else if (list_cols(sk) == 1) {
        ud = 1; page = skin_list_page(sk); lr = page;
    } else {
        ud = 1; lr = 6; page = 12;
    }
    int s = v->sel;
    switch (bt) {
    case BT_UP:    s -= ud; if (s < 0) s = (ud > 1) ? v->sel : 0; break;
    case BT_DOWN:  s += ud; break;
    case BT_LEFT:  s -= lr; break;
    case BT_RIGHT: s += lr; break;
    case BT_L1: case BT_R1:
        if (vd == 0) return 0;
        s += (bt == BT_R1 ? 1 : -1) * page;
        break;
    default: return 0;
    }
    if (s < 0) s = 0;
    if (s >= n) s = n - 1;
    if (s / page != v->sel / page && (s - v->sel >= page || v->sel - s >= page)) art_loader_clear_thumbs();
    v->sel = s;
    return 1;
}

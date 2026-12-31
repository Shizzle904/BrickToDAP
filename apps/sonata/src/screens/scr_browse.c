#define _GNU_SOURCE
#include "../app_state.h"
#include "../library/play_stats.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* ---------- browse model: tabs + drill-down views ---------- */
View vs[8], saved_root[NTABS];
int  vd, tab;

/* ---------- smart playlists: built from the play statistics when opened ---------- */
#define SMART_MAX   50
#define SMART_KINDS 3
static int smart_song[SMART_MAX], smart_n, smart_kind = -1;

void smart_invalidate(void) { smart_kind = -1; }

static void smart_ensure(int kind) {
    if (kind == smart_kind) return;
    smart_n = ps_build_list((PsList)kind, g_songs, g_nsongs, (long long)time(NULL), smart_song, SMART_MAX);
    smart_kind = kind;
}

const char *smart_title(int kind) {
    switch (kind) {
    case PS_LIST_RECENT:    return TR("最近常听 Top 50", "Most Played Lately");
    case PS_LIST_FORGOTTEN: return TR("久未重温", "Not Heard Lately");
    default:                return TR("新导入 Top 50", "Recently Added");
    }
}

static const char *smart_hint(int kind) {
    switch (kind) {
    case PS_LIST_RECENT:    return TR("最近 30 天听得最多的歌", "Played most in the last 30 days");
    case PS_LIST_FORGOTTEN: return TR("听过，但超过 30 天没再听", "Heard before, not in the last 30 days");
    default:                return TR("最近加进曲库的歌", "Newest songs in the library");
    }
}

void grid_layout(void) {
    int area = H - S(60) - S(40);
    g_rowh = (area - S(40)) / g_rows;                 /* room above row 1 for the raised selection */
    g_T = g_rowh - S(66) - S(8);                      /* tile = row minus label space */
    int tw = (W - S(40)) / g_cols - S(8);
    if (g_T > tw) g_T = tw;
    g_gx = S(8);                                      /* tiles nearly touching */
    g_x0 = (W - (g_cols * g_T + (g_cols - 1) * g_gx)) / 2;
    g_vis = g_rows;
    g_lrow = S(104);
    g_lvis = area / g_lrow; if (g_lvis < 1) g_lvis = 1;
}

void reset_roots(void) {
    saved_root[0] = (View){ VK_ALBUMS, 0, 0, 0 };
    saved_root[1] = (View){ VK_ARTISTS, 0, 0, 0 };
    saved_root[2] = (View){ VK_SONGS, 0, 0, 0 };
    saved_root[3] = (View){ VK_FOLDERS, 0, 0, 0 };
    saved_root[4] = (View){ VK_PLAYLISTS, 0, 0, 0 };
    saved_root[5] = (View){ VK_SMART, 0, 0, 0 };
    saved_root[6] = (View){ VK_DOWNLOAD, 0, 0, 0 };
    smart_invalidate();
    memset(g_dir_stack, 0, sizeof(g_dir_stack));
    folder_invalidate();
}

int on_dl(void) {
    return scr == SCR_GRID && vd == 0 && vs[0].kind == VK_DOWNLOAD;
}

int mini_bar_active(void) {
    return scr == SCR_GRID && sn.valid && !(vd == 0 && vs[0].kind == VK_DOWNLOAD);
}

static int is_grid(int kind) {
    return kind != VK_SONGS && kind != VK_ALBUM_SONGS && kind != VK_PL_SONGS && kind != VK_SMART_SONGS && kind != VK_FOLDERS;
}

int view_n(const View *v) {
    switch (v->kind) {
    case VK_ALBUMS: return g_nalbums;
    case VK_ARTISTS: return g_nartists;
    case VK_SONGS: return g_nsongs;
    case VK_FOLDERS: folder_ensure_loaded(g_dir_stack[vd]); return g_nfent;
    case VK_DOWNLOAD: return 0;
    case VK_PLAYLISTS: return npl + 1;                 /* row 0 is "+ New Playlist" */
    case VK_PL_SONGS: return plv_n;
    case VK_SMART: return SMART_KINDS;
    case VK_SMART_SONGS: smart_ensure(v->param); return smart_n;
    case VK_ARTIST_ALBUMS: return (v->param >= 0 && v->param < g_nartists) ? g_artists[v->param].nalb : 0;
    default: return (v->param >= 0 && v->param < g_nalbums) ? g_albums[v->param].n : 0;
    }
}

int album_of(const View *v, int i) {
    return v->kind == VK_ALBUMS ? i : g_artists[v->param].albums[i];
}

int song_of(const View *v, int i) {
    if (v->kind == VK_SONGS) return g_sorted[i];
    if (v->kind == VK_PL_SONGS) return plv_song[i];
    if (v->kind == VK_SMART_SONGS) {
        smart_ensure(v->param);
        return (i >= 0 && i < smart_n) ? smart_song[i] : -1;
    }
    if (v->kind == VK_FOLDERS) {
        folder_ensure_loaded(g_dir_stack[vd]);
        return (i >= 0 && i < g_nfent && !g_fent[i].is_dir) ? g_fent[i].song_idx : -1;
    }
    return g_albums[v->param].songs[i];
}

/* Album tile art = first track that actually has art. */
static int album_rep(int a) {
    if (a < 0 || a >= g_nalbums || g_albums[a].n <= 0) return -1;
    Album *A = &g_albums[a];
    while (A->rep + 1 < A->n && art_missing(A->songs[A->rep])) A->rep++;
    return A->songs[A->rep];
}

static int item_rep(const View *v, int i) {
    switch (v->kind) {
    case VK_ARTISTS: return (i >= 0 && i < g_nartists && g_artists[i].nalb > 0) ? album_rep(g_artists[i].albums[0]) : -1;
    case VK_ALBUMS: case VK_ARTIST_ALBUMS: return album_rep(album_of(v, i));
    case VK_FOLDERS: folder_ensure_loaded(g_dir_stack[vd]); return (i >= 0 && i < g_nfent) ? g_fent[i].song_idx : -1;
    default: return song_of(v, i);
    }
}

int browse_visible_rows(void) {
    int mini_h = mini_bar_active() ? S(38) : 0;
    int area_h = H - S(60) - S(40) - mini_h;
    int r = g_lrow > 0 ? area_h / g_lrow : 1;
    return r < 1 ? 1 : r;
}

void draw_header(const View *v, int n) {
    { int sk = sonata_skin(); if (sk != SK_CLASSIC) { draw_header_skin(sk, v, n); return; } }
    SonataStyle st;
    theme_get_style(&st);
    const int bar_h = S(60);
    fill(0, 0, W, bar_h, st.bar.r, st.bar.g, st.bar.b, 255);
    char b[200] = "";
    int tabs_end = S(24);
    if (vd == 0) {
        const char *tn[NTABS] = {
            TR("专辑", "Albums"), TR("艺人", "Artists"), TR("歌曲", "Songs"),
            TR("文件夹", "Folders"), TR("歌单", "Lists"), TR("智能", "Smart"), TR("下载", "DL")
        };
        int x = S(20);
        for (int i = 0; i < NTABS; i++) {
            int w = draw_text_vcenter(F_L, tn[i], x, 0, bar_h - S(4), 0, 0, i == tab ? WHITE : DIM);
            if (i == tab) {
                fill(x, S(50), w, S(8), st.accent.r, st.accent.g, st.accent.b, 70);
                fill(x, S(53), w, S(3), st.accent.r, st.accent.g, st.accent.b, 255);
            }
            x += w + (g_ui_lang == LANG_ZH ? S(22) : S(15));   /* seven tabs: English runs long */
        }
        tabs_end = x - S(22);
        if (n > 0 && v->kind != VK_DOWNLOAD) {
            snprintf(b, sizeof b, "%d / %d", v->sel + 1, n);
        }
    } else if (v->kind == VK_FOLDERS) {
        const char *dtitle = g_dir_stack[vd][0] ? g_dir_stack[vd] : TR("文件夹", "Folders");
        tabs_end = S(24) + draw_text_vcenter(F_L, dtitle, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%d 项", "%d items"), n);
    } else if (v->kind == VK_ALBUM_SONGS) {
        tabs_end = S(24) + draw_text_vcenter(F_L, g_albums[v->param].name, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%s  \xC2\xB7  %d 首曲目", "%s  \xC2\xB7  %d tracks"), g_albums[v->param].artist, n);
    } else if (v->kind == VK_PL_SONGS) {
        tabs_end = S(24) + draw_text_vcenter(F_L, pls[v->param].name, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        if (g_ui_lang == LANG_ZH) snprintf(b, sizeof b, "%d 首歌曲", n);
        else snprintf(b, sizeof b, "%d song%s", n, n == 1 ? "" : "s");
    } else if (v->kind == VK_SMART_SONGS) {
        tabs_end = S(24) + draw_text_vcenter(F_L, smart_title(v->param), S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%d 首歌曲", "%d songs"), n);
    } else {
        tabs_end = S(24) + draw_text_vcenter(F_L, g_artists[v->param].name, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%d 张专辑", "%d albums"), n);
    }
    int cl = draw_clock_battery();
    int gap = cl - S(24) - (tabs_end + S(24)), xr = cl - S(24);
    {
        int scan_cnt = 0;
        if (bg_scan_active(&scan_cnt)) {
            snprintf(b, sizeof b, TR("后台扫描 %d...", "Scanning %d..."), scan_cnt);
        }
    }
    if (b[0] && gap > S(70)) draw_text_vcenter(F_S, b, xr, 0, bar_h, gap, 2, GRAY);
    fill(0, S(59), W, 1, st.card_border.r, st.card_border.g, st.card_border.b, 255);
}

/* ---------- U2: Compact bottom mini player bar on browse screens ---------- */
static void draw_mini_player(void) {
    if (!mini_bar_active() || sn.song < 0 || sn.song >= g_nsongs) return;
    { int sk = sonata_skin(); if (sk != SK_CLASSIC) { draw_mini_player_skin(sk); return; } }
    SonataStyle st;
    theme_get_style(&st);
    int mh = S(38), my = H - S(40) - mh;
    fill(0, my, W, mh, st.bar.r, st.bar.g, st.bar.b, 245);
    fill(0, my, W, S(2), st.prog_track.r, st.prog_track.g, st.prog_track.b, 255);
    double frac = (sn.dur > 0) ? (sn.elapsed / sn.dur) : 0.0;
    if (frac < 0.0) frac = 0.0; else if (frac > 1.0) frac = 1.0;
    fill(0, my, (int)(W * frac), S(2), st.prog_fill.r, st.prog_fill.g, st.prog_fill.b, 255);

    int x = S(20), cy = my + mh / 2;
    /* Play / pause mini glyph */
    if (sn.paused) {
        fill(x, cy - S(6), S(4), S(12), st.accent.r, st.accent.g, st.accent.b, 255);
        fill(x + S(7), cy - S(6), S(4), S(12), st.accent.r, st.accent.g, st.accent.b, 255);
    } else {
        tri(x + S(6), cy, S(14), 1, st.accent.r, st.accent.g, st.accent.b);
    }
    x += S(22);

    /* Mini cover art */
    int cs = S(28);
    if (th_state && sn.song < th_n && th_state[sn.song] == 2 && th_tex[sn.song]) {
        SDL_Rect cd = { x, my + (mh - cs) / 2, cs, cs };
        SDL_RenderCopy(ren, th_tex[sn.song], NULL, &cd);
        x += cs + S(12);
    }

    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int ty = my + (mh - fh_s) / 2;
    char t1[16], t2[16], rinfo[80];
    fmt_time(sn.elapsed, t1); fmt_time(sn.dur, t2);
    /* Key hints live in the footer bar only; the mini player shows just the time */
    if (sn.dur > 0) snprintf(rinfo, sizeof(rinfo), "%s / %s", t1, t2);
    else rinfo[0] = '\0';
    int rw = rinfo[0] ? draw_text(F_S, rinfo, W - S(20), ty, S(260), 2, ACCENT) : 0;

    char info[300];
    const Song *sg = &g_songs[sn.song];
    if (sg->artist[0]) snprintf(info, sizeof(info), "%s  \xC2\xB7  %s", sg->title, sg->artist);
    else snprintf(info, sizeof(info), "%s", sg->title);
    int maxw = W - S(20) - rw - S(20) - x;
    if (maxw > S(80)) draw_text(F_S, info, x, ty, maxw, 0, WHITE);
}

static void draw_jump_bubble(void) {
    if (!g_jump_char[0]) return;
    if (SDL_GetTicks() - g_jump_t > 1100u) { g_jump_char[0] = '\0'; return; }
    SonataStyle st;
    theme_get_style(&st);
    int sz = S(96), bw = chain_width(F_XL, g_jump_char) + S(40), by = (H - sz) / 2;
    if (bw < sz) bw = sz;
    if (bw > W - S(120)) bw = W - S(120);
    int bx = (W - bw) / 2;
    fill_round(bx, by, bw, sz, S(st.panel_radius), st.modal_bg.r, st.modal_bg.g, st.modal_bg.b, 242);
    draw_round_outline(bx, by, bw, sz, S(st.panel_radius), S(2), st.focus_ring.r, st.focus_ring.g, st.focus_ring.b, 220);
    int fh = fonts[F_XL] ? TTF_FontHeight(fonts[F_XL]) : S(48);
    draw_text(F_XL, g_jump_char, W / 2, by + (sz - fh) / 2, bw - S(12), 1, ACCENT);
}

static void draw_playlists(View *v, int n) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int mini_h = mini_bar_active() ? S(38) : 0;
    int y0 = S(60), rowh = S(78), x = S(28), w = W - S(56), vis = (H - y0 - S(40) - mini_h - S(10)) / rowh;
    if (vis < 1) vis = 1;
    if (v->sel >= n) v->sel = n - 1;
    if (v->sel < 0) v->sel = 0;
    if (v->sel < v->top) v->top = v->sel;
    if (v->sel >= v->top + vis) v->top = v->sel - vis + 1;
    for (int i = v->top; i < n && i < v->top + vis; i++) {
        int y = y0 + S(8) + (i - v->top) * rowh, sel = (i == v->sel);
        if (i == 0) draw_text(F_L, TR("+  新建歌单", "+  New Playlist"), x + S(20), y + S(18), w - S(40), 0, sel ? WHITE : ACCENT);
        else {
            char sub[48];
            if (g_ui_lang == LANG_ZH) snprintf(sub, sizeof sub, "%d 首歌曲", pls[i - 1].n);
            else snprintf(sub, sizeof sub, "%d song%s", pls[i - 1].n, pls[i - 1].n == 1 ? "" : "s");
            const char *pname = !strcasecmp(pls[i - 1].name, FAV_PL_NAME)
                                ? TR("\xE2\x99\xA5 我喜欢的音乐", "\xE2\x99\xA5 Favorites")
                                : pls[i - 1].name;
            if (sel) draw_text_marquee(F_L, pname, x + S(20), y + S(6), w - S(40), WHITE);
            else draw_text(F_L, pname, x + S(20), y + S(6), w - S(40), 0, GRAY);
            draw_text(F_S, sub, x + S(20), y + S(42), w - S(40), 0, DIM);
        }
        if (sel) glow_rect(x - S(8), y, w + S(16), rowh - S(10));
    }
    draw_scrollbar(W - S(10), y0 + S(10), H - y0 - S(40) - mini_h - S(20), (float)v->top, vis, n);
    draw_mini_player();
    {
        int can_bg = (sn.valid && !sn.ended);
        draw_footer(v->sel == 0
            ? (can_bg
               ? TR("A 新建   B 后台   L1/R1 切页   X 随机   START 播放页   MENU 菜单",
                    "A Create   B Bg   L1/R1 Tabs   X Shuffle   START Now   MENU Options")
               : TR("A 新建   B 桌面   L1/R1 切页   X 随机   START 续播   MENU 菜单",
                    "A Create   B Home   L1/R1 Tabs   X Shuffle   START Resume   MENU Options"))
            : (can_bg
               ? TR("A 打开   B 后台   Y 删除   L1/R1 切页   X 随机   START 播放页   MENU 菜单",
                    "A Open   B Bg   Y Delete   L1/R1 Tabs   X Shuffle   START Now   MENU Options")
               : TR("A 打开   B 桌面   Y 删除   L1/R1 切页   X 随机   START 续播   MENU 菜单",
                    "A Open   B Home   Y Delete   L1/R1 Tabs   X Shuffle   START Resume   MENU Options")));
    }
    draw_header(v, n);
}

static void draw_smart(View *v) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int y0 = S(60), rowh = S(96), x = S(28), w = W - S(56);
    if (v->sel >= SMART_KINDS) v->sel = SMART_KINDS - 1;
    if (v->sel < 0) v->sel = 0;
    for (int i = 0; i < SMART_KINDS; i++) {
        int y = y0 + S(8) + i * rowh, sel = (i == v->sel);
        draw_text(F_L, smart_title(i), x + S(20), y + S(10), w - S(40), 0, sel ? WHITE : GRAY);
        draw_text(F_S, smart_hint(i), x + S(20), y + S(52), w - S(40), 0, DIM);
        if (sel) glow_rect(x - S(8), y, w + S(16), rowh - S(10));
    }
    draw_mini_player();
    draw_footer(sn.valid && !sn.ended
        ? TR("A 打开   B 后台   L1/R1 切页   START 播放页   MENU 菜单",
             "A Open   B Bg   L1/R1 Tabs   START Now   MENU Options")
        : TR("A 打开   B 桌面   L1/R1 切页   START 续播   MENU 菜单",
             "A Open   B Home   L1/R1 Tabs   START Resume   MENU Options"));
    draw_header(v, SMART_KINDS);
}

static void browse_footer(const View *v);

static void draw_browse_page(void) {
    View *v = &vs[vd];
    int n = view_n(v);
    if (v->kind == VK_DOWNLOAD) { draw_dl(); return; }
    if (v->kind == VK_PLAYLISTS) { draw_playlists(v, n); return; }
    if (v->kind == VK_SMART) { draw_smart(v); return; }
    {   /* Layout skins draw their own shelves / lists; header, mini bar and footer are shared */
        int sk = sonata_skin();
        if (sk != SK_CLASSIC && draw_browse_skin(sk, v, n, 0, 0)) {
            draw_header(v, n);
            draw_mini_player();
            draw_jump_bubble();
            browse_footer(v);
            return;
        }
    }
    anim = 0;
    int bgr, bgg, bgb;
    theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    if (n > 0) {
        if (v->sel >= n) v->sel = n - 1;
        int rep0 = item_rep(v, v->sel);
        glow_target(pick_color(rep0 >= 0 ? th_color(rep0) : 0x00DCFFu));
    }
    glow_step();
    int mini_h = mini_bar_active() ? S(38) : 0;
    int top = S(60), area_h = H - top - S(40) - mini_h;
    int lvis_cur = browse_visible_rows();
    SDL_Rect area = { 0, top, W, area_h };
    SDL_RenderSetClipRect(ren, &area);
    if (n == 0) {
        SDL_RenderSetClipRect(ren, NULL);
    } else if (is_grid(v->kind)) {
        SDL_RenderSetClipRect(ren, NULL);              /* let the glow bleed; header/footer are drawn after */
        int sr = v->sel / g_cols;
        if (sr < v->top) v->top = sr;
        if (sr >= v->top + g_vis) v->top = sr - g_vis + 1;
        float dfy = (float)v->top - v->fy;
        if (fabsf(dfy) > 0.01f) { v->fy += dfy * 0.35f; anim = 1; } else v->fy = (float)v->top;
        /* selection "pop": the new tile grows/raises while the old one settles back; art never moves between tiles */
        if (!v->has_o) { v->csel = v->sel; v->camt = 1.f; v->psel = -1; v->pamt = 0.f; v->has_o = 1; }
        if (v->sel != v->csel) { v->psel = v->csel; v->pamt = v->camt; v->csel = v->sel; v->camt = 0.f; }
        if (v->camt < 1.f) { v->camt += (1.f - v->camt) * 0.4f; if (v->camt > 0.97f) v->camt = 1.f; anim = 1; }
        if (v->psel >= 0) { v->pamt -= v->pamt * 0.4f; if (v->pamt < 0.03f) { v->pamt = 0.f; v->psel = -1; } else anim = 1; }
        int raise = S(12), nr = 0;
        struct { int x, y, rep, sel; float amt; char l1[160], l2[160]; } rz[2];
        int rlo = (int)floorf(fminf(v->fy, (float)v->top)), rhi = (int)ceilf(fmaxf(v->fy, (float)v->top)) + g_vis;
        if (rlo < 0) rlo = 0;
        for (int r = rlo; r <= rhi; r++) for (int c = 0; c < g_cols; c++) {
            int i = r * g_cols + c;
            if (i >= n) break;
            int x = g_x0 + c * (g_T + g_gx), y = top + S(40) + (int)((r - v->fy) * g_rowh);
            if (y > H || y + g_rowh < 0) continue;
            int rep = item_rep(v, i);
            request_thumb(rep, g_T);
            const char *l1, *l2; char sub[48];
            if (v->kind == VK_ARTISTS) {
                l1 = g_artists[i].name;
                if (g_ui_lang == LANG_ZH) snprintf(sub, sizeof sub, "%d 张专辑", g_artists[i].nalb);
                else snprintf(sub, sizeof sub, "%d album%s", g_artists[i].nalb, g_artists[i].nalb == 1 ? "" : "s");
                l2 = sub;
            }
            else { int a = album_of(v, i); l1 = g_albums[a].name; l2 = g_albums[a].artist; }
            float amt = i == v->sel ? v->camt : (i == v->psel ? v->pamt : 0.f);
            if (amt >= 0.001f && nr < 2) {             /* drawn later, on top */
                rz[nr].x = x; rz[nr].y = y; rz[nr].rep = rep; rz[nr].sel = (i == v->sel); rz[nr].amt = amt;
                snprintf(rz[nr].l1, sizeof rz[nr].l1, "%s", l1); snprintf(rz[nr].l2, sizeof rz[nr].l2, "%s", l2);
                nr++; continue;
            }
            if (rep >= 0 && rep < th_n && th_state[rep] == 2) { th_used[rep] = frame_no; SDL_Rect d = { x, y, g_T, g_T }; SDL_RenderCopy(ren, th_tex[rep], NULL, &d); }
            else draw_placeholder(x, y, g_T, 0);
            draw_text(F_M, l1, x, y + g_T + S(6), g_T, 0, GRAY);
            draw_text(F_S, l2, x, y + g_T + S(38), g_T, 0, DIM);
        }
        if (nr == 2 && rz[0].sel) { __typeof__(rz[0]) t = rz[0]; rz[0] = rz[1]; rz[1] = t; }     /* selected tile on top */
        for (int k = 0; k < nr; k++) {
            float am = rz[k].amt;
            int cx = rz[k].x + g_T / 2, cy = rz[k].y + g_T / 2 - (int)(raise * am);
            int Tsi = (int)(g_T * (1.f + 0.12f * am) + 0.5f);
            draw_big_glow(cx, cy, g_T * 112 / 100, am);
            SDL_Rect d = { cx - Tsi / 2, cy - Tsi / 2, Tsi, Tsi };
            if (rz[k].rep >= 0 && rz[k].rep < th_n && th_state[rz[k].rep] == 2) { th_used[rz[k].rep] = frame_no; SDL_RenderCopy(ren, th_tex[rz[k].rep], NULL, &d); }
            else draw_placeholder(d.x, d.y, Tsi, 0);
            if (rz[k].sel) draw_text_marquee(F_M, rz[k].l1, rz[k].x, rz[k].y + g_T + S(6), g_T, WHITE);
            else draw_text(F_M, rz[k].l1, rz[k].x, rz[k].y + g_T + S(6), g_T, 0, GRAY);
            draw_text(F_S, rz[k].l2, rz[k].x, rz[k].y + g_T + S(38), g_T, 0, rz[k].sel ? GRAY : DIM);
        }
        {
            int tot_rows = (n + g_cols - 1) / g_cols;
            draw_scrollbar(W - S(10), top + S(12), area_h - S(24), v->fy, g_vis, tot_rows);
        }
    } else {
        int sr = v->sel;
        if (sr < v->top) v->top = sr;
        if (sr >= v->top + lvis_cur) v->top = sr - lvis_cur + 1;
        float dfy = (float)v->top - v->fy;
        if (fabsf(dfy) > 0.01f) { v->fy += dfy * 0.35f; anim = 1; } else v->fy = (float)v->top;
        int th = g_lrow - S(12), x = S(28), w = W - S(56);
        int ilo = (int)floorf(fminf(v->fy, (float)v->top)), ihi = (int)ceilf(fmaxf(v->fy, (float)v->top)) + lvis_cur;
        if (ilo < 0) ilo = 0;
        for (int i = ilo; i <= ihi && i < n; i++) {
            int isel = (i == v->sel);
            int y = top + (int)((i - v->fy) * g_lrow) + S(6);
            if (v->kind == VK_FOLDERS && i < g_nfent && g_fent[i].is_dir) {
                fill_round(x, y, th, th, S(12), 40, 48, 66, 255);
                draw_text(F_M, "DIR", x + th / 2, y + th / 2 - S(16), th - S(8), 1, ACCENT);
                char sub[64];
                if (g_ui_lang == LANG_ZH) snprintf(sub, sizeof sub, "文件夹  \xC2\xB7  %d 首歌曲", g_fent[i].song_count);
                else snprintf(sub, sizeof sub, "Folder  \xC2\xB7  %d track%s", g_fent[i].song_count, g_fent[i].song_count == 1 ? "" : "s");
                if (isel) draw_text_marquee(F_L, g_fent[i].name, x + th + S(18), y + S(4), w - th - S(80), WHITE);
                else draw_text(F_L, g_fent[i].name, x + th + S(18), y + S(4), w - th - S(80), 0, GRAY);
                draw_text(F_M, sub, x + th + S(18), y + S(54), w - th - S(80), 0, DIM);
                continue;
            }
            int song = song_of(v, i);
            if (song < 0 || song >= g_nsongs) continue;
            request_thumb(song, g_T);
            int tx = x + (v->kind == VK_ALBUM_SONGS ? S(44) : 0);
            if (v->kind == VK_ALBUM_SONGS) { char nb[16]; snprintf(nb, sizeof nb, "%d", i + 1); draw_text(F_M, nb, x + S(30), y + th / 2 - S(14), 0, 2, DIM); tx += S(8); }
            if (th_state[song] == 2) { th_used[song] = frame_no; SDL_Rect d = { tx, y, th, th }; SDL_RenderCopy(ren, th_tex[song], NULL, &d); }
            else draw_placeholder(tx, y, th, 0);
            int is_now = (sn.valid && sn.song == song);
            int is_fav = fav_is_song(song);
            char sub[300];
            snprintf(sub, sizeof sub, "%s%s%s", g_songs[song].artist, (g_songs[song].artist[0] && g_songs[song].album[0]) ? "  \xC2\xB7  " : "", g_songs[song].album);
            char tdisp[160];
            if (is_now) snprintf(tdisp, sizeof(tdisp), "\xE2\x96\xB6 %s", g_songs[song].title);
            else snprintf(tdisp, sizeof(tdisp), "%s", g_songs[song].title);
            if (isel) draw_text_marquee(F_L, tdisp, tx + th + S(18), y + S(4), w - th - S(110), is_now ? ACCENT : WHITE);
            else draw_text(F_L, tdisp, tx + th + S(18), y + S(4), w - th - S(110), 0, is_now ? ACCENT : GRAY);
            draw_text(F_M, sub, tx + th + S(18), y + S(54), w - th - S(110), 0, DIM);
            if (is_fav) draw_text(F_M, "\xE2\x99\xA5", x + w - S(14), y + th / 2 - S(14), 0, 2, (SDL_Color){ 255, 105, 135, 255 });
        }
        float ty = (float)(top + (int)((v->sel - v->fy) * g_lrow) + S(6));
        if (!v->has_o) { v->oy = ty; v->has_o = 1; }
        float dd = ty - v->oy;
        if (fabsf(dd) > 0.5f) { v->oy += dd * 0.4f; anim = 1; } else v->oy = ty;
        glow_rect(x - S(8), (int)v->oy - S(3), w + S(16), th + S(6));
        draw_scrollbar(W - S(10), top + S(10), area_h - S(20), v->fy, lvis_cur, n);
    }
    SDL_RenderSetClipRect(ren, NULL);
    if (n == 0) {
        if (v->kind == VK_SMART_SONGS && g_nsongs > 0) {
            draw_text(F_M, TR("这里还没有歌曲", "Nothing here yet."), W / 2, H / 2 - S(40), W - S(100), 1, GRAY);
            draw_text(F_S, TR("一首歌听满 30 秒记一次播放，听过之后这里才有内容",
                              "A play counts after 30 seconds of listening."),
                      W / 2, H / 2, W - S(100), 1, DIM);
        } else if (v->kind == VK_PL_SONGS) {
            draw_text(F_M, TR("此歌单为空", "This playlist is empty."), W / 2, H / 2 - S(40), W - S(100), 1, GRAY);
            draw_text(F_S, TR("在歌曲列表或播放页按 MENU 选择「添加到歌单」即可添加",
                              "Press MENU on any song and choose Add to playlist."),
                      W / 2, H / 2, W - S(100), 1, DIM);
        } else if (g_nsongs == 0) {
            int scan_cnt = 0;
            if (bg_scan_active(&scan_cnt)) {
                char sm[128];
                snprintf(sm, sizeof(sm), TR("正在后台扫描曲库... %d", "Scanning library in background... %d"), scan_cnt);
                draw_text(F_L, sm, W / 2, H / 2 - S(20), W - S(80), 1, ACCENT);
            } else {
                char em[560];
                snprintf(em, sizeof(em), TR("在 %s 中未找到音乐文件", "No music found in %s"), music_root);
                draw_text(F_L, em, W / 2, H / 2 - S(54), W - S(80), 1, WHITE);
                draw_text(F_M, TR("按 MENU 开启「USB 传歌模式」或按 R1 切到「下载」页导入音乐",
                                  "Press MENU for USB Transfer or switch to Download tab to add music"),
                          W / 2, H / 2 + S(4), W - S(80), 1, ACCENT);
                draw_text(F_S, TR("支持格式: MP3 / FLAC / OPUS / OGG / M4A / WAV",
                                  "Supported: MP3 / FLAC / OPUS / OGG / M4A / WAV"),
                          W / 2, H / 2 + S(52), W - S(80), 1, DIM);
            }
        } else {
            draw_text(F_M, TR("此目录暂无音乐文件", "No music in this folder"), W / 2, H / 2 - S(20), W - S(100), 1, GRAY);
        }
    }
    draw_header(v, n);
    draw_mini_player();
    draw_jump_bubble();
    browse_footer(v);
}

void draw_browse(void) {
    draw_browse_page();
    if (!menu_open && opt_popup_is_open()) opt_popup_draw();   /* an open menu draws the popup itself */
}

static void browse_footer(const View *v) {
    draw_footer(v->kind == VK_PL_SONGS
        ? TR("A 播放   B 返回   X 随机   Y 移除歌曲   START 播放页   SELECT 暗屏   MENU 菜单",
             "A Play   B Back   X Shuffle   Y Remove   START Player   SELECT Dim   MENU Options")
        : vd == 0
        ? ((sn.valid && !sn.ended)
           ? TR("A 打开   B 后台   L1/R1 切页   X 随机   Y 排序   START 播放   SELECT 暗屏   MENU 菜单",
                "A Open   B Bg   L1/R1 Tabs   X Shuffle   Y Sort   START Now   SELECT Dim   MENU Menu")
           : TR("A 打开   B 桌面   L1/R1 切页   X 随机   Y 排序   START 续播   SELECT 暗屏   MENU 菜单",
                "A Open   B Home   L1/R1 Tabs   X Shuffle   Y Sort   START Play   SELECT Dim   MENU Menu"))
        : TR("A 打开/播放   B 返回   X 随机播放   Y 随机开关   START 播放页   SELECT 暗屏   MENU 菜单",
             "A Open/Play   B Back   X Shuffle All   Y Shuffle Mode   START Player   SELECT Dim   MENU Options"));
}

static void push_view(int kind, int param) {
    if (vd >= 7) return;
    art_loader_clear_thumbs();
    vd++; vs[vd] = (View){ kind, param, 0, 0 };
}

void switch_tab(int d) {
    art_loader_clear_thumbs();
    saved_root[tab] = vs[0];
    tab = (tab + d + NTABS) % NTABS;
    vs[0] = saved_root[tab];
}

static void smart_press(int bt) {                           /* the Smart tab: three fixed lists */
    View *v = &vs[0];
    switch (bt) {
    case BT_L1:    switch_tab(-1); break;
    case BT_R1:    switch_tab(1); break;
    case BT_UP:    v->sel = v->sel > 0 ? v->sel - 1 : SMART_KINDS - 1; break;
    case BT_DOWN:  v->sel = v->sel < SMART_KINDS - 1 ? v->sel + 1 : 0; break;
    case BT_A:     smart_invalidate(); push_view(VK_SMART_SONGS, v->sel); break;
    case BT_B:     return_to_desktop_or_bg(); break;
    case BT_START: sonata_open_now_playing_or_resume(); break;
    }
}

static int pl_confirm = -1;
static void pl_press(int bt) {                               /* the Playlists tab: row 0 = + New Playlist */
    View *v = &vs[0]; int n = npl + 1, conf = pl_confirm; pl_confirm = -1;
    switch (bt) {
    case BT_L1:   switch_tab(-1); break;
    case BT_R1:   switch_tab(1); break;
    case BT_UP:   v->sel = v->sel > 0 ? v->sel - 1 : n - 1; break;
    case BT_DOWN: v->sel = v->sel < n - 1 ? v->sel + 1 : 0; break;
    case BT_LEFT: v->sel -= 6; if (v->sel < 0) v->sel = 0; break;
    case BT_RIGHT: v->sel += 6; if (v->sel >= n) v->sel = n - 1; break;
    case BT_A:
        if (v->sel == 0) plname_open(-1, SCR_GRID);
        else { plv_rebuild(v->sel - 1); push_view(VK_PL_SONGS, v->sel - 1); }
        break;
    case BT_B: return_to_desktop_or_bg(); break;
    case BT_Y:
        if (v->sel > 0) {
            if (conf == v->sel) { pl_delete(v->sel - 1); pl_save(); if (v->sel > npl) v->sel = npl; ui_toast(TR("歌单已删除", "Playlist deleted")); }
            else { pl_confirm = v->sel; ui_toast(TR("再按一次 Y 确认删除此歌单", "Press Y again to delete this playlist")); }
        }
        break;
    case BT_START: sonata_open_now_playing_or_resume(); break;
    case BT_X:
        if (g_nsongs > 0) { pending_song = sonata_shuffle_queue(NULL, 0); q_kind = 3; rs_valid = 0; scr = SCR_NOW; }
        break;
    }
}

/* ---------- sorting (Y on the root pages) ---------- */
#define BRPOP_SORT 301

/* The list a view shows in library order, or -1. */
static int sort_list_of(const View *v) {
    switch (v->kind) {
    case VK_ALBUMS:  return SORT_LIST_ALBUMS;
    case VK_ARTISTS: return SORT_LIST_ARTISTS;
    case VK_SONGS:   return SORT_LIST_SONGS;
    case VK_FOLDERS: return SORT_LIST_FOLDERS;
    default:         return -1;
    }
}

static void sort_open(void) {
    int list = sort_list_of(&vs[0]), rev, cur = 0;
    if (list < 0) return;
    const SortKey *keys;
    int n = browse_sort_keys((SortList)list, &keys);
    SortKey now = browse_get_sort((SortList)list, &rev);
    char lb[SORT_KEY_COUNT][96];
    const char *opts[SORT_KEY_COUNT];
    for (int i = 0; i < n; i++) {
        const char *nm = browse_sort_label((SortList)list, keys[i]);
        if (keys[i] == now) {
            cur = i;
            snprintf(lb[i], sizeof lb[i], rev ? TR("%s（倒序） \xC2\xB7 再选一次恢复正序", "%s (reversed) \xC2\xB7 pick again for normal order")
                                              : TR("%s \xC2\xB7 再选一次倒序", "%s \xC2\xB7 pick again to reverse"), nm);
        } else {
            snprintf(lb[i], sizeof lb[i], "%s", nm);
        }
        opts[i] = lb[i];
    }
    static const char *const zh[SORT_LIST_COUNT] = { "专辑排序", "艺人排序", "歌曲排序", "文件夹排序" };
    static const char *const en[SORT_LIST_COUNT] = { "Sort Albums", "Sort Artists", "Sort Songs", "Sort Folders" };
    opt_popup_open(BRPOP_SORT, TR(zh[list], en[list]), opts, n, cur);
}

static void sort_choose(int idx) {
    int list = sort_list_of(&vs[0]), rev;
    if (list < 0) return;
    const SortKey *keys;
    int n = browse_sort_keys((SortList)list, &keys);
    if (idx < 0 || idx >= n) return;
    rev = (browse_get_sort((SortList)list, &rev) == keys[idx]) ? !rev : 0;
    browse_set_sort((SortList)list, keys[idx], rev);
    browse_apply_sort((SortList)list);
    if (list == SORT_LIST_FOLDERS) folder_invalidate();
    art_loader_clear_thumbs();
    vs[0] = (View){ vs[0].kind, 0, 0, 0 };           /* show the new order from its start */
    saved_root[tab] = vs[0];
    settings_save();
    char msg[96];
    snprintf(msg, sizeof msg, rev ? TR("排序: %s（倒序）", "Sort: %s (reversed)") : TR("排序: %s", "Sort: %s"),
             browse_sort_label((SortList)list, keys[idx]));
    ui_toast(msg);
}

/* ---------- L2/R2: jump to the next / previous group of the current sort ---------- */
static void letter_label(const char *name, char *out, size_t n) {
    char b = browse_letter_bucket(name);
    if (b == '*') snprintf(out, n, "%s", TR("中", "CJK"));
    else snprintf(out, n, "%c", b);
}

/* Text shared by all neighbours of item i that belong to the same group. */
static void group_label(const View *v, int i, char *out, size_t n) {
    const char *name = "", *artist = "", *album = "", *path = "";
    long long added = 0;
    int amount = 0;
    switch (v->kind) {
    case VK_ALBUMS:  name = g_albums[i].name; artist = g_albums[i].artist; added = g_albums[i].added; amount = g_albums[i].n; break;
    case VK_ARTISTS: name = g_artists[i].name; added = g_artists[i].added; amount = g_artists[i].nalb; break;
    case VK_FOLDERS: name = g_fent[i].name; added = g_fent[i].added; amount = g_fent[i].song_count; break;
    default: {
        const Song *s = &g_songs[g_sorted[i]];
        name = s->title; artist = s->artist; album = s->album; path = s->path; added = s->added;
        break;
    }
    }
    switch (browse_get_sort((SortList)sort_list_of(v), NULL)) {
    case SORT_ARTIST: letter_label(artist, out, n); break;
    case SORT_ALBUM:  letter_label(album, out, n); break;
    case SORT_AMOUNT: snprintf(out, n, "%d", amount); break;
    case SORT_ADDED: {
        time_t t = (time_t)added;
        struct tm tm;
        if (!localtime_r(&t, &tm) || !strftime(out, n, "%Y-%m", &tm)) snprintf(out, n, "?");
        break;
    }
    case SORT_PATH: {                                /* the song's folder */
        const char *e = strrchr(path, '/'), *q = e;
        while (q && q > path && q[-1] != '/') q--;
        snprintf(out, n, "%.*s", q ? (int)(e - q) : 0, q ? q : "");
        out[utf8_trim_incomplete(out, strlen(out))] = '\0';
        break;
    }
    default: letter_label(name, out, n); break;
    }
}

static void browse_jump_group(View *v, int n, int dir) {
    if (n <= 1 || sort_list_of(v) < 0 || v->sel < 0 || v->sel >= n) return;
    char cur[48], lb[48];
    int i = v->sel;
    group_label(v, i, cur, sizeof cur);
    if (dir > 0) {
        do i++; while (i < n && (group_label(v, i, lb, sizeof lb), !strcmp(lb, cur)));
        if (i >= n) i = 0;
    } else {
        do i--; while (i >= 0 && (group_label(v, i, lb, sizeof lb), !strcmp(lb, cur)));
        if (i < 0) i = n - 1;
        else {                                       /* start of that group */
            snprintf(cur, sizeof cur, "%s", lb);
            while (i > 0 && (group_label(v, i - 1, lb, sizeof lb), !strcmp(lb, cur))) i--;
        }
    }
    v->sel = i;
    group_label(v, i, g_jump_char, sizeof(g_jump_char));
    g_jump_t = SDL_GetTicks() | 1u;
}

void browse_press(int bt) {
    View *v = &vs[vd];
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag(), chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && tag == BRPOP_SORT) sort_choose(chosen);
        return;
    }
    int n = view_n(v), grid = is_grid(v->kind);
    if (v->kind == VK_DOWNLOAD) { dl_press(bt); return; }
    if (v->kind == VK_PLAYLISTS) { pl_press(bt); return; }
    if (v->kind == VK_SMART) { smart_press(bt); return; }
    { int sk = sonata_skin(); if (sk != SK_CLASSIC && skin_browse_press(sk, v, n, bt)) return; }
    if (n <= 0 && bt != BT_B && bt != BT_L1 && bt != BT_R1) return;
    int lvis_cur = browse_visible_rows();
    switch (bt) {
    case BT_LEFT:  if (grid) { if (v->sel > 0) v->sel--; } else { art_loader_clear_thumbs(); v->sel -= lvis_cur; if (v->sel < 0) v->sel = 0; } break;
    case BT_RIGHT: if (grid) { if (v->sel < n - 1) v->sel++; } else { art_loader_clear_thumbs(); v->sel += lvis_cur; if (v->sel >= n) v->sel = n - 1; } break;
    case BT_UP:    if (grid) { if (v->sel >= g_cols) v->sel -= g_cols; } else if (v->sel > 0) v->sel--; break;
    case BT_DOWN:  if (grid) v->sel = v->sel + g_cols < n ? v->sel + g_cols : n - 1;
                   else if (v->sel < n - 1) v->sel++;
                   break;
    case BT_L1: case BT_R1: {
        int d = bt == BT_R1 ? 1 : -1;
        if (vd == 0) switch_tab(d);
        else { art_loader_clear_thumbs(); v->sel += d * (grid ? g_cols * g_vis : lvis_cur); if (v->sel < 0) v->sel = 0; if (v->sel >= n) v->sel = n - 1; }
        break; }
    case BT_L2: art_loader_clear_thumbs(); browse_jump_group(v, n, -1); break;
    case BT_R2: art_loader_clear_thumbs(); browse_jump_group(v, n, 1); break;
    case BT_B:
        if (vd > 0) { art_loader_clear_thumbs(); vd--; }
        else return_to_desktop_or_bg();
        break;
    case BT_A:
        switch (v->kind) {
        case VK_ALBUMS: case VK_ARTIST_ALBUMS: push_view(VK_ALBUM_SONGS, album_of(v, v->sel)); break;
        case VK_ARTISTS: push_view(VK_ARTIST_ALBUMS, v->sel); break;
        case VK_SONGS: pending_song = g_sorted[v->sel]; sonata_start_queue_seek(g_sorted, g_nsongs, v->sel, 0.0); q_kind = 1; rs_valid = 0; scr = SCR_NOW; break;
        case VK_ALBUM_SONGS: play_album(v->param, v->sel); break;
        case VK_SMART_SONGS:
            pending_song = smart_song[v->sel];
            sonata_start_queue_seek(smart_song, smart_n, v->sel, 0.0);
            q_kind = 1; rs_valid = 0; scr = SCR_NOW;   /* the list changes over time: resume by song */
            break;
        case VK_PL_SONGS:
            pending_song = plv_song[v->sel];
            sonata_start_queue_seek(plv_song, plv_n, v->sel, 0.0);
            q_kind = 4;
            if (v->param >= 0 && v->param < npl) snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[v->param].name);
            rs_valid = 0; scr = SCR_NOW;
            break;
        case VK_FOLDERS:
            folder_ensure_loaded(g_dir_stack[vd]);
            if (v->sel >= 0 && v->sel < g_nfent) {
                if (g_fent[v->sel].is_dir) {
                    if (vd < 7) {
                        char next_dir[512];
                        snprintf(next_dir, sizeof(next_dir), "%s", g_fent[v->sel].rel_path);
                        push_view(VK_FOLDERS, 0);
                        snprintf(g_dir_stack[vd], sizeof(g_dir_stack[vd]), "%s", next_dir);
                    }
                } else {
                    int *dir_songs = NULL;
                    int dn = browse_collect_dir_songs(music_root, g_dir_stack[vd], &dir_songs);
                    if (dn > 0 && dir_songs) {
                        int tgt = g_fent[v->sel].song_idx, start_i = 0;
                        for (int k = 0; k < dn; k++) if (dir_songs[k] == tgt) { start_i = k; break; }
                        pending_song = tgt;
                        sonata_start_queue_seek(dir_songs, dn, start_i, 0.0);
                        free(dir_songs);
                        q_kind = 5; snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", g_dir_stack[vd]); rs_valid = 0; scr = SCR_NOW;
                    }
                }
            }
            break;
        }
        break;
    case BT_X:
        if (v->kind == VK_SMART_SONGS) {
            if (smart_n > 0) {
                pending_song = sonata_shuffle_queue(smart_song, smart_n);
                q_kind = 1; rs_valid = 0; scr = SCR_NOW;
            }
        } else if (v->kind == VK_PL_SONGS) {
            if (plv_n > 0) {
                pending_song = sonata_shuffle_queue(plv_song, plv_n);
                q_kind = 4;
                if (v->param >= 0 && v->param < npl) snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[v->param].name);
                rs_valid = 0; scr = SCR_NOW;
            }
        } else if (v->kind == VK_FOLDERS) {
            int *dir_songs = NULL;
            int dn = browse_collect_dir_songs(music_root, g_dir_stack[vd], &dir_songs);
            if (dn > 0 && dir_songs) {
                pending_song = sonata_shuffle_queue(dir_songs, dn);
                free(dir_songs);
                q_kind = 5; snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", g_dir_stack[vd]); rs_valid = 0; scr = SCR_NOW;
            }
        } else if (g_nsongs > 0) {
            pending_song = sonata_shuffle_queue(NULL, 0);
            q_kind = 3; rs_valid = 0; scr = SCR_NOW;
        }
        break;
    case BT_Y:
        if (v->kind == VK_PL_SONGS) {
            pl_remove_at(v->param, plv_pi[v->sel]); pl_save(); plv_rebuild(v->param);
            if (v->sel >= plv_n && v->sel > 0) v->sel = plv_n - 1;
            ui_toast(TR("已从歌单移除", "Removed from the playlist"));
        } else if (vd == 0) sort_open();
        else engine_toggle_shuffle();
        break;
    case BT_START: sonata_open_now_playing_or_resume(); break;
    }
}

/* ---------- playlist name screen (SCR_PLNAME) ---------- */
static Kbd plkb;
static int plname_song = -1, plname_ret = SCR_GRID;

void plname_open(int song, int ret) {
    memset(&plkb, 0, sizeof plkb);
    plname_song = song;
    plname_ret = ret;
    scr = SCR_PLNAME;
}

void draw_plname(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int top = S(60), kw = S(86), kh = S(74), x0 = (W - 10 * kw) / 2;
    kbd_box(&plkb, x0, top + S(24), 10 * kw, S(60), 1, TR("输入歌单名称", "Playlist name"));
    kbd_draw(&plkb, x0, top + S(110), kw, kh, 1, TR("创建", "Create"), TR("取消", "Cancel"));
    draw_footer(TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 创建",
                   "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START Create"));
    draw_title_header(TR("新建歌单", "New playlist"), plname_song >= 0 ? TR("将自动加入当前歌曲", "the current song is added") : "");
}

void plname_press(int bt) {
    int r = kbd_press(&plkb, bt, 0);
    if (r == KR_CANCEL) { scr = plname_ret; return; }
    if (r != KR_SUBMIT) return;
    char name[64]; const char *a = plkb.text; while (*a == ' ') a++;
    snprintf(name, sizeof name, "%s", a);
    size_t n = utf8_trim_incomplete(name, strlen(name));
    while (n > 0 && name[n - 1] == ' ') name[--n] = 0;
    if (!name[0]) { ui_toast(TR("请先输入歌单名称", "Type a name first")); return; }
    int pi = pl_new(name);
    if (pi < 0) { ui_toast(TR("创建歌单失败", "Couldn't create the playlist")); scr = plname_ret; return; }
    if (plname_song >= 0) {
        char skey[560];
        song_stable_key(&g_songs[plname_song], skey, sizeof(skey));
        pl_add_path(pi, skey);
    }
    pl_save();
    char m[160]; snprintf(m, sizeof m, plname_song >= 0 ? TR("已创建「%s」并加入当前歌曲", "Created \"%s\" and added the song") : TR("已创建「%s」", "Created \"%s\""), name); ui_toast(m);
    scr = plname_ret;
    if (plname_ret == SCR_GRID && vd == 0 && vs[0].kind == VK_PLAYLISTS) vs[0].sel = pi + 1;
}

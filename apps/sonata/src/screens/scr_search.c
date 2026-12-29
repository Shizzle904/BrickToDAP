#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------- grouped search screen (songs / albums / artists + play next / append) ---------- */
enum { SRCH_SONGS = 0, SRCH_ALBUMS = 1, SRCH_ARTISTS = 2, SRCH_TAB_N = 3 };

static Kbd    skb;
static int    sfocus;
static int    stab = SRCH_SONGS;
static int    sres_song[400], sn_song;
static int    sres_alb[200],  sn_alb;
static int    sres_art[200],  sn_art;
static int    ssel, srow;
static int    search_dirty = 0;
static Uint32 search_dirty_ms = 0;
#define SEARCH_DEBOUNCE_MS 80u

static int cur_count(void) {
    if (stab == SRCH_ALBUMS) return sn_alb;
    if (stab == SRCH_ARTISTS) return sn_art;
    return sn_song;
}

static void search_update(void) {
    search_dirty = 0;
    sn_song = sn_alb = sn_art = 0;
    ssel = 0; srow = 0;
    char buf[200]; snprintf(buf, sizeof buf, "%s", skb.text);
    char *tok[8]; int nt = 0;
    char *saveptr = NULL;
    for (char *p = strtok_r(buf, " ", &saveptr); p && nt < 8; p = strtok_r(NULL, " ", &saveptr)) tok[nt++] = p;
    if (!nt) return;

    for (int q = 0; q < g_nsongs && sn_song < 400; q++) {
        int i = g_sorted[q]; const Song *s = &g_songs[i]; int ok = 1;
        for (int t = 0; t < nt && ok; t++)
            ok = strcasestr(s->title, tok[t]) || strcasestr(s->artist, tok[t]) ||
                 strcasestr(s->album, tok[t]) || strcasestr(s->albumartist, tok[t]);
        if (ok) sres_song[sn_song++] = i;
    }
    for (int a = 0; a < g_nalbums && sn_alb < 200; a++) {
        const Album *al = &g_albums[a]; int ok = 1;
        for (int t = 0; t < nt && ok; t++)
            ok = strcasestr(al->name, tok[t]) || strcasestr(al->artist, tok[t]);
        if (ok) sres_alb[sn_alb++] = a;
    }
    for (int ar = 0; ar < g_nartists && sn_art < 200; ar++) {
        const Artist *at = &g_artists[ar]; int ok = 1;
        for (int t = 0; t < nt && ok; t++)
            ok = strcasestr(at->name, tok[t]) != NULL;
        if (ok) sres_art[sn_art++] = ar;
    }
    if (cur_count() == 0) {
        if (sn_song > 0) stab = SRCH_SONGS;
        else if (sn_alb > 0) stab = SRCH_ALBUMS;
        else if (sn_art > 0) stab = SRCH_ARTISTS;
    }
}

void search_reset(void) {
    sn_song = sn_alb = sn_art = 0;
    stab = SRCH_SONGS;
    ssel = 0;
    srow = 0;
    skb.text[0] = 0;
    skb.cur = 0;
    search_dirty = 0;
}

void search_open(void) {
    sfocus = 0;
    scr = SCR_SEARCH;
}

int search_selected_song(void) {
    return (sfocus == 1 && stab == SRCH_SONGS && sn_song > 0 && ssel >= 0 && ssel < sn_song) ? sres_song[ssel] : -1;
}

void search_poll_debounce(Uint32 now) {
    if (!search_dirty) return;
    if ((Uint32)(now - search_dirty_ms) < SEARCH_DEBOUNCE_MS) return;
    search_update();
    dirty = 1;
}

static int artist_collect_songs(int art_idx, int **out_songs) {
    *out_songs = NULL;
    if (art_idx < 0 || art_idx >= g_nartists) return 0;
    const Artist *ar = &g_artists[art_idx];
    int total = 0;
    for (int j = 0; j < ar->nalb; j++) {
        int a = ar->albums[j];
        if (a >= 0 && a < g_nalbums) total += g_albums[a].n;
    }
    if (total <= 0) return 0;
    int *buf = malloc((size_t)total * sizeof(int));
    if (!buf) return 0;
    int k = 0;
    for (int j = 0; j < ar->nalb; j++) {
        int a = ar->albums[j];
        if (a < 0 || a >= g_nalbums) continue;
        for (int t = 0; t < g_albums[a].n; t++) buf[k++] = g_albums[a].songs[t];
    }
    *out_songs = buf;
    return k;
}

static int rep_song_for_item(int idx) {
    if (stab == SRCH_ALBUMS) {
        int a = sres_alb[idx];
        return (a >= 0 && a < g_nalbums && g_albums[a].n > 0) ? g_albums[a].songs[0] : -1;
    }
    if (stab == SRCH_ARTISTS) {
        int ar = sres_art[idx];
        if (ar >= 0 && ar < g_nartists && g_artists[ar].nalb > 0) {
            int a = g_artists[ar].albums[0];
            if (a >= 0 && a < g_nalbums && g_albums[a].n > 0) return g_albums[a].songs[0];
        }
        return -1;
    }
    return sres_song[idx];
}

void draw_search(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    int nres = cur_count();
    int rep_sel = (sfocus == 1 && nres > 0 && ssel < nres) ? rep_song_for_item(ssel) : -1;
    anim = 0; glow_target(pick_color(rep_sel >= 0 ? th_color(rep_sel) : 0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int top = S(60), bot = H - S(40), lw = W / 2;
    kbd_box(&skb, S(16), top + S(14), lw - S(32), S(56), sfocus == 0, TR("搜索歌曲 / 专辑 / 歌手", "Search songs / albums / artists"));
    int kw = (lw - S(32)) / 10, kh = S(78);
    kbd_draw(&skb, S(16), top + S(86), kw, kh, sfocus == 0, TR("清空", "Clear"), TR("关闭", "Close"));
    fill(lw, top + S(10), 1, bot - top - S(20), (int)gcol[0], (int)gcol[1], (int)gcol[2], 70);

    /* right half: group tabs + 2x3 result grid */
    int gx0 = lw + S(10), cw = (W - gx0 - S(10)) / 2;
    int tab_y = top + S(12), tab_h = S(34), tab_w = (W - gx0 - S(22)) / 3;
    SonataStyle st;
    theme_get_style(&st);
    const char *tn[3] = {
        TR("歌曲", "Songs"),
        TR("专辑", "Albums"),
        TR("歌手", "Artists")
    };
    int tc[3] = { sn_song, sn_alb, sn_art };
    for (int i = 0; i < SRCH_TAB_N; i++) {
        int tx = gx0 + i * (tab_w + S(4));
        int on = (i == stab);
        fill_round(tx, tab_y, tab_w, tab_h, S(8),
                   on ? st.accent.r : st.pill_bg.r,
                   on ? st.accent.g : st.pill_bg.g,
                   on ? st.accent.b : st.pill_bg.b, on ? 235 : 210);
        char lbl[48];
        if (skb.text[0]) snprintf(lbl, sizeof(lbl), "%s (%d)", tn[i], tc[i]);
        else snprintf(lbl, sizeof(lbl), "%s", tn[i]);
        SDL_Color fc = on ? (SDL_Color){ st.bg.r, st.bg.g, st.bg.b, 255 } : GRAY;
        draw_text_vcenter(F_S, lbl, tx + tab_w / 2, tab_y, tab_h, tab_w - S(8), 1, fc);
    }

    int gtop = tab_y + tab_h + S(8), ch = (bot - gtop - S(6)) / 3;
    int T = ch - S(58) - S(10); if (T > cw - S(28)) T = cw - S(28);
    int Ts = T * 112 / 100;
    if (!skb.text[0]) {
        draw_text(F_M, TR("输入关键词搜索曲库", "Type to search your library"), gx0 + (W - gx0) / 2, H / 2 - S(10), W - gx0 - S(30), 1, DIM);
    } else if (nres == 0) {
        draw_text(F_M, TR("当前分组无匹配结果", "No matches in this group"), gx0 + (W - gx0) / 2, H / 2 - S(10), W - gx0 - S(30), 1, DIM);
    } else {
        int sr = ssel / 2;
        if (sr < srow) srow = sr;
        if (sr >= srow + 3) srow = sr - 2;
        int sx = 0, sy = 0, s_idx = -1, s_rep = -1;
        for (int r = srow; r < srow + 3; r++) for (int c = 0; c < 2; c++) {
            int i = r * 2 + c;
            if (i >= nres) break;
            int rep = rep_song_for_item(i);
            int x = gx0 + c * cw + (cw - T) / 2, y = gtop + (r - srow) * ch + S(14);
            if (rep >= 0) request_thumb(rep, g_T);
            if (i == ssel && sfocus == 1) { sx = x; sy = y; s_idx = i; s_rep = rep; continue; }
            if (rep >= 0 && th_state[rep] == 2) { th_used[rep] = frame_no; SDL_Rect d = { x, y, T, T }; SDL_RenderCopy(ren, th_tex[rep], NULL, &d); }
            else draw_placeholder(x, y, T, 0);
            const char *l1 = "", *l2 = "";
            char l2buf[96];
            if (stab == SRCH_ALBUMS) {
                const Album *al = &g_albums[sres_alb[i]];
                l1 = al->name; l2 = al->artist;
            } else if (stab == SRCH_ARTISTS) {
                const Artist *ar = &g_artists[sres_art[i]];
                l1 = ar->name;
                snprintf(l2buf, sizeof(l2buf), TR("%d 张专辑 · %d 首", "%d albums · %d tracks"), ar->nalb, ar->nsongs);
                l2 = l2buf;
            } else {
                const Song *sg = &g_songs[sres_song[i]];
                l1 = sg->title; l2 = sg->artist;
            }
            draw_text(F_S, l1, x, y + T + S(6), T, 0, GRAY);
            draw_text(F_S, l2, x, y + T + S(32), T, 0, DIM);
        }
        if (s_idx >= 0) {
            int cx = sx + T / 2, cy = sy + T / 2 - S(8);
            draw_big_glow(cx, cy, Ts, 1.f);
            SDL_Rect d = { cx - Ts / 2, cy - Ts / 2, Ts, Ts };
            if (s_rep >= 0 && th_state[s_rep] == 2) { th_used[s_rep] = frame_no; SDL_RenderCopy(ren, th_tex[s_rep], NULL, &d); }
            else draw_placeholder(d.x, d.y, Ts, 0);
            const char *l1 = "", *l2 = "";
            char l2buf[96];
            if (stab == SRCH_ALBUMS) {
                const Album *al = &g_albums[sres_alb[s_idx]];
                l1 = al->name; l2 = al->artist;
            } else if (stab == SRCH_ARTISTS) {
                const Artist *ar = &g_artists[sres_art[s_idx]];
                l1 = ar->name;
                snprintf(l2buf, sizeof(l2buf), TR("%d 张专辑 · %d 首", "%d albums · %d tracks"), ar->nalb, ar->nsongs);
                l2 = l2buf;
            } else {
                const Song *sg = &g_songs[sres_song[s_idx]];
                l1 = sg->title; l2 = sg->artist;
            }
            draw_text_marquee(F_S, l1, sx, sy + T + S(6), T, WHITE);
            draw_text(F_S, l2, sx, sy + T + S(32), T, 0, GRAY);
        }
        draw_scrollbar(W - S(8), gtop + S(8), bot - gtop - S(16), (float)srow, 3, (nres + 1) / 2);
    }
    char rt[64] = "";
    if (skb.text[0]) {
        int total = sn_song + sn_alb + sn_art;
        if (g_ui_lang == LANG_ZH) snprintf(rt, sizeof rt, "%d 项匹配", total);
        else snprintf(rt, sizeof rt, "%d match%s", total, total == 1 ? "" : "es");
    }
    draw_footer(sfocus == 0
        ? TR("A 输入   B 退格   X 空格   Y 切键盘   R2 看结果   START 播放页",
             "A Type   B Delete   X Space   Y Layer   R2 Results   START Player")
        : (stab == SRCH_ARTISTS
            ? TR("A 浏览歌手   Y 追加队列   L1/R1 切分组   B 返回键盘",
                 "A Open Artist   Y Append   L1/R1 Group   B Keyboard")
            : TR("A 播放   X 插播下一首   Y 追加队列   L1/R1 切分组   B 返回键盘",
                 "A Play   X Next   Y Append   L1/R1 Group   B Keyboard")));
    draw_title_header(TR("搜索曲库", "Search Library"), rt);
}

void search_press(int bt) {
    if (sfocus == 0) {
        if (bt == BT_START) {
            if (sn.valid || pending_song >= 0 || rs_valid) {
                sonata_open_now_playing_or_resume();
                return;
            }
            if (search_dirty) search_update();
            if (sn_song + sn_alb + sn_art > 0) sfocus = 1;
            return;
        }
        if (bt == BT_R2) {
            if (search_dirty) search_update();
            if (sn_song + sn_alb + sn_art > 0) sfocus = 1;
            return;
        }
        int r = kbd_press(&skb, bt, 1);
        if (r == KR_CHANGED) {
            search_dirty = 1;
            search_dirty_ms = SDL_GetTicks();
        }
        else if (r == KR_CANCEL) { search_dirty = 0; scr = SCR_GRID; }
        else if (r == KR_SUBMIT) { skb.text[0] = 0; skb.cur = 0; search_update(); }
        else if (r == KR_RIGHT) {
            if (search_dirty) search_update();
            if (sn_song + sn_alb + sn_art > 0) sfocus = 1;
        }
    } else {
        int nres = cur_count();
        switch (bt) {
        case BT_L1:
            stab = (stab + SRCH_TAB_N - 1) % SRCH_TAB_N;
            ssel = 0; srow = 0;
            break;
        case BT_R1:
            stab = (stab + 1) % SRCH_TAB_N;
            ssel = 0; srow = 0;
            break;
        case BT_UP:    if (ssel >= 2) ssel -= 2; break;
        case BT_DOWN:  if (ssel + 2 < nres) ssel += 2; else if (nres > 0 && ssel / 2 < (nres - 1) / 2) ssel = nres - 1; break;
        case BT_LEFT:  if (ssel % 2 == 0) sfocus = 0; else ssel--; break;
        case BT_RIGHT: if (ssel % 2 == 0 && ssel + 1 < nres) ssel++; break;
        case BT_B:     sfocus = 0; break;
        case BT_START: sonata_open_now_playing_or_resume(); break;
        case BT_X:
            if (nres <= 0 || ssel < 0 || ssel >= nres) break;
            if (stab == SRCH_SONGS) {
                sonata_queue_play_next(sres_song[ssel]);
            } else if (stab == SRCH_ALBUMS) {
                const Album *al = &g_albums[sres_alb[ssel]];
                sonata_queue_append_many(al->songs, al->n, 1);
            }
            break;
        case BT_Y:
            if (nres <= 0 || ssel < 0 || ssel >= nres) break;
            if (stab == SRCH_SONGS) {
                sonata_queue_append(sres_song[ssel]);
            } else if (stab == SRCH_ALBUMS) {
                const Album *al = &g_albums[sres_alb[ssel]];
                sonata_queue_append_many(al->songs, al->n, 0);
            } else {
                int *songs = NULL;
                int cnt = artist_collect_songs(sres_art[ssel], &songs);
                if (cnt > 0 && songs) sonata_queue_append_many(songs, cnt, 0);
                free(songs);
            }
            break;
        case BT_A:
            if (nres <= 0 || ssel < 0 || ssel >= nres) break;
            if (stab == SRCH_SONGS) {
                int song = sres_song[ssel], p = 0;
                while (p < g_nsongs && g_sorted[p] != song) p++;
                pending_song = song;
                sonata_start_queue_seek(g_sorted, g_nsongs, p < g_nsongs ? p : 0, 0.0);
                q_kind = 1; rs_valid = 0; scr = SCR_NOW;
            } else if (stab == SRCH_ALBUMS) {
                play_album(sres_alb[ssel], 0);
            } else {
                saved_root[tab] = vs[0];
                tab = 1;
                vs[0] = saved_root[1];
                vs[0].kind = VK_ARTISTS;
                vs[0].sel = sres_art[ssel];
                vd = 1;
                vs[1] = (View){ VK_ARTIST_ALBUMS, sres_art[ssel], 0, 0 };
                scr = SCR_GRID;
            }
            break;
        }
    }
}

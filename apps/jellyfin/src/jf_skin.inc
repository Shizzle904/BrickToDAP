/*
 * Jellyfin layouts for the five desktop skins, included by main.c.
 *
 *   turntable -> film frames        jewel-cd -> disc cases      cassette -> VHS slipcases
 *   magazine  -> editorial list     petal    -> round cards
 *
 * Every other theme (and the "dark override" setting) keeps the classic 4-column grid.
 * Everything here is static: it only redraws when the classic grid would.
 */

static int jf_layout(void) {
    const BuTheme *th = app_theme();
    int l = th ? (int)th->layout.home_layout : -1;
    return (l >= BU_HOME_TURNTABLE && l <= BU_HOME_PETAL) ? l : -1;
}

static int jf_radius(int classic) {
    switch (jf_layout()) {
    case BU_HOME_TURNTABLE:
    case BU_HOME_JEWEL_CD: return 12;
    case BU_HOME_CASSETTE: return 6;
    case BU_HOME_MAGAZINE: return 2;
    case BU_HOME_PETAL:    return 22;
    default:               return classic;
    }
}

/* Selection movement matching what each layout puts on screen */
static void jf_nav(int *sel, int cnt, BpButton btn) {
    int lr = 1, ud = 4;                 /* classic grid */
    switch (jf_layout()) {
    case BU_HOME_MAGAZINE:  ud = 1; lr = 7; break;   /* vertical list: left/right jump a screen */
    case BU_HOME_TURNTABLE:
    case BU_HOME_JEWEL_CD:
    case BU_HOME_CASSETTE:  ud = 6; break;           /* 6 x 2 small cards */
    case BU_HOME_PETAL:     ud = 3; break;
    default: break;
    }
    int step = (btn == BP_BTN_LEFT) ? -lr : (btn == BP_BTN_RIGHT) ? lr :
               (btn == BP_BTN_UP) ? -ud : (btn == BP_BTN_DOWN) ? ud : 0;
    if (!step || cnt <= 0) return;
    int to = *sel + step;
    if (to >= 0 && to < cnt) *sel = to;
}

static const JfItem *jf_at(const void *base, size_t stride, int idx) {
    return (const JfItem *)((const char *)base + (size_t)idx * stride);
}

static void jf_item_title(const JfItem *it, char *out, size_t n) {
    if (strcmp(it->type, "Episode") == 0 && it->series_name[0])
        snprintf(out, n, "%s E%d", it->series_name, it->episode_num);
    else snprintf(out, n, "%s", it->name);
}

static void jf_item_sub(const JfItem *it, char *out, size_t n) {
    out[0] = '\0';
    if (strcmp(it->type, "Episode") == 0) snprintf(out, n, "%s", it->name);
    else if (strcmp(it->type, "Series") == 0) {
        if (it->year > 0) snprintf(out, n, bu_tr("剧集 · %d", "Series · %d"), it->year);
        else snprintf(out, n, "%s", bu_tr("剧集", "Series"));
    } else if (strcmp(it->type, "BoxSet") == 0) snprintf(out, n, "%s", bu_tr("合集", "BoxSet"));
    else if (is_container_item(it)) snprintf(out, n, "%s", bu_tr("文件夹", "Folder"));
    else {
        char dt[24] = "";
        if (it->duration_sec > 0) fmt_time(it->duration_sec, dt, sizeof(dt));
        if (it->year > 0) snprintf(out, n, "%d%s%s", it->year, dt[0] ? " · " : "", dt);
        else snprintf(out, n, "%s", dt);
    }
}

static float jf_item_ratio(const JfItem *it) {
    if (!(it->resume_sec > 5.0 && it->duration_sec > 0.0)) return 0.0f;
    float r = (float)(it->resume_sec / it->duration_sec);
    return (r > 0.0f) ? (r < 1.0f ? r : 1.0f) : 0.0f;
}

/* Poster fitted into the box; returns the drawn rectangle */
static SDL_Rect jf_art(const JfItem *it, int x, int y, int w, int h) {
    int pw = 0, ph = 0;
    SDL_Texture *tex = poster_get(it->image_id[0] ? it->image_id : it->id, &pw, &ph);
    SDL_Rect dst = { x, y, w, h };
    if (tex && pw > 0 && ph > 0) {
        float sx = (float)w / (float)pw, sy = (float)h / (float)ph;
        float s = sx < sy ? sx : sy;
        dst.w = (int)((float)pw * s + 0.5f);
        dst.h = (int)((float)ph * s + 0.5f);
        dst.x = x + (w - dst.w) / 2;
        dst.y = y + (h - dst.h) / 2;
        SDL_RenderCopy(bu_gfx_renderer(), tex, NULL, &dst);
    } else {
        bu_fill_round_rect(x, y, w, h, 6, COL_PILL);
        jf_text_box(BU_FONT_M, is_container_item(it) ? "DIR" : "JF", x, y, w, h, BU_ALIGN_CENTER, COL_DIM);
    }
    return dst;
}

/* Watched / downloaded / unwatched-count marker in the top right corner of a box */
static void jf_badge(const JfItem *it, int right, int y) {
    char txt[24] = "";
    BuColor bg = COL_BADGE, fg = COL_GREEN;
    if (it->played) { snprintf(txt, sizeof(txt), "%s", bu_tr("已看", "Seen")); bg = COL_ACCENT; fg = COL_BG; }
    else if (it->unplayed_count > 0) { snprintf(txt, sizeof(txt), "%d", it->unplayed_count); bg = COL_PURPLE; fg = COL_WHITE; }
    else if (dl_has_local_video(it->id)) snprintf(txt, sizeof(txt), "%s", bu_tr("已下", "DL"));
    if (!txt[0]) return;
    int w = bu_text_width(BU_FONT_XS, txt) + 16;
    if (w < 34) w = 34;
    bu_fill_round_rect(right - w, y, w, 28, 7, bg);
    jf_text_box(BU_FONT_XS, txt, right - w, y, w, 28, BU_ALIGN_CENTER, fg);
}

static void jf_progress(const JfItem *it, int x, int y, int w, int h) {
    float r = jf_item_ratio(it);
    if (r > 0.0f) bu_draw_progress_bar(x, y, w, h, r, COL_TRACK, COL_FILL);
}

static void jf_ring(int cx, int cy, int r, int t, BuColor col, BuColor inside) {
    bu_fill_round_rect(cx - r, cy - r, r * 2, r * 2, r, col);
    bu_fill_round_rect(cx - r + t, cy - r + t, (r - t) * 2, (r - t) * 2, r - t, inside);
}

static void jf_reel(int cx, int cy, int r, BuColor bg) {
    static const int HX[5] = { 0, 53, 33, -33, -53 }, HY[5] = { -56, -17, 45, 45, -17 };
    jf_ring(cx, cy, r, 3, COL_DIM, bg);
    for (int i = 0; i < 5; i++)
        jf_ring(cx + HX[i] * r / 100, cy + HY[i] * r / 100, r / 4, 2, COL_DIM, bg);
    jf_ring(cx, cy, r / 7 + 2, 3, COL_ACCENT, bg);
}

/* ---------------- Small cards: film frames, disc cases, VHS slipcases ---------------- */
/* Twelve per page and nothing above them: paging speed matters more than a large preview */
static void jf_grid_cards(const void *base, size_t stride, int count, int sel, int y0, int H, int l) {
    static const BuColor STRIPE[3] = { { 201, 71, 47, 255 }, { 227, 154, 45, 255 }, { 47, 127, 134, 255 } };
    static const BuColor FILM = { 12, 11, 10, 255 };
    const int w = 150, h = (H - 12) / 2, art_h = h - 92;
    int first = sel / 12 * 12;
    for (int i = 0; i < 12 && first + i < count; i++) {
        const JfItem *it = jf_at(base, stride, first + i);
        int x = 27 + (i % 6) * 164, y = y0 + (i / 6) * (h + 12), on = (first + i == sel), r = jf_radius(12);
        BuColor bg = on ? COL_CARD_SEL : COL_CARD;
        bu_fill_round_rect(x, y, w, h, r, bg);
        int ax = x + 8, ay = y + 8, aw = w - 16, ah = art_h;

        if (l == BU_HOME_TURNTABLE) {                       /* film cell with sprocket holes */
            bu_fill_rect(x + 4, y + 4, w - 8, art_h + 24, FILM);
            for (int k = 0; k < 7; k++) {
                bu_fill_round_rect(x + 10 + k * 20, y + 7, 10, 7, 2, bg);
                bu_fill_round_rect(x + 10 + k * 20, y + art_h + 18, 10, 7, 2, bg);
            }
            ay = y + 16;
        } else if (l == BU_HOME_JEWEL_CD) {                 /* case hinge, disc peeking out on top */
            jf_ring(x + w / 2, y + 30, 26, 2, COL_DIM, bg);
            bu_fill_rect(x + 12, y + 6, 2, art_h + 20, COL_BORDER);
            for (int k = 0; k < 3; k++) bu_fill_rect(x + 5, y + 16 + k * 8, 5, 2, COL_DIM);
            ax = x + 18; aw = w - 26; ay = y + 20; ah = art_h - 4;
        } else {                                            /* VHS slipcase stripes */
            for (int k = 0; k < 3; k++) bu_fill_rect(ax, y + art_h + 14 + k * 5, aw, 4, STRIPE[k]);
        }

        jf_art(it, ax, ay, aw, ah);
        jf_badge(it, x + w - 6, y + 6);
        char title[384], sub[280];
        jf_item_title(it, title, sizeof(title));
        jf_item_sub(it, sub, sizeof(sub));
        jf_text_box(BU_FONT_XS, title, x + 8, y + h - 60, w - 16, 28, BU_ALIGN_LEFT, on ? COL_WHITE : COL_GRAY);
        jf_text_box(BU_FONT_XS, sub, x + 8, y + h - 34, w - 16, 26, BU_ALIGN_LEFT, COL_DIM);
        jf_progress(it, x + 8, y + h - 7, w - 16, 3);
        if (on) bu_draw_round_outline(x, y, w, h, r, 3, COL_RING);
    }
}

/* ---------------- Magazine ---------------- */
static void jf_grid_magazine(const void *base, size_t stride, int count, int sel, int y0, int H) {
    const int n = 7, rh = H / n;
    int first = sel - 3;
    if (first > count - n) first = count - n;
    if (first < 0) first = 0;
    char title[384], sub[280], no[16];
    for (int r = 0; r < n && first + r < count; r++) {
        const JfItem *it = jf_at(base, stride, first + r);
        int y = y0 + r * rh, on = (first + r == sel);
        if (on) bu_fill_rect(40, y + 2, 440, rh - 4, COL_CARD_SEL);
        snprintf(no, sizeof(no), "%02d", first + r + 1);
        jf_text_box(BU_FONT_L, no, 48, y, 68, rh, BU_ALIGN_LEFT, on ? COL_ACCENT : COL_DIM);
        jf_item_title(it, title, sizeof(title));
        jf_item_sub(it, sub, sizeof(sub));
        jf_text_box(BU_FONT_S, title, 122, y + rh / 2 - 34, 350, 34, BU_ALIGN_LEFT, on ? COL_WHITE : COL_GRAY);
        jf_text_box(BU_FONT_XS, sub, 122, y + rh / 2, 350, 28, BU_ALIGN_LEFT, COL_DIM);
        jf_progress(it, 122, y + rh - 9, 340, 3);
        bu_fill_rect(40, y + rh - 1, 440, 1, COL_BORDER);
    }

    const JfItem *cur = jf_at(base, stride, sel);
    jf_item_title(cur, title, sizeof(title));
    jf_item_sub(cur, sub, sizeof(sub));
    bu_draw_text_wrap(BU_FONT_XL, title, 520, y0 + 4, 464, 116, BU_ALIGN_LEFT, COL_WHITE);
    jf_text_box(BU_FONT_XS, sub, 520, y0 + 124, 464, 30, BU_ALIGN_LEFT, COL_ACCENT);

    /* slightly tilted photo print: border and picture rotate about the same centre */
    static SDL_Texture *white = NULL;
    SDL_Renderer *ren = bu_gfx_renderer();
    if (!white) {
        const uint32_t px = 0xFFFFFFFFu;
        white = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 1, 1);
        if (white) SDL_UpdateTexture(white, NULL, &px, 4);
    }
    int pw = 0, ph = 0;
    SDL_Texture *tex = poster_get(cur->image_id[0] ? cur->image_id : cur->id, &pw, &ph);
    int bw = 420, bh = H - 196, cx = 752, cy = y0 + 176 + bh / 2;
    if (tex && white && pw > 0 && ph > 0) {
        float sx = (float)(bw - 24) / (float)pw, sy = (float)(bh - 40) / (float)ph;
        float s = sx < sy ? sx : sy;
        int dw = (int)((float)pw * s), dh = (int)((float)ph * s);
        SDL_Rect border = { cx - dw / 2 - 12, cy - dh / 2 - 12, dw + 24, dh + 40 };
        SDL_Rect pic = { cx - dw / 2, cy - dh / 2, dw, dh };
        SDL_Point mid_b = { cx - border.x, cy - border.y }, mid_p = { cx - pic.x, cy - pic.y };
        SDL_RenderCopyEx(ren, white, NULL, &border, -2.0, &mid_b, SDL_FLIP_NONE);
        SDL_RenderCopyEx(ren, tex, NULL, &pic, -2.0, &mid_p, SDL_FLIP_NONE);
    } else {
        jf_art(cur, cx - bw / 2, cy - bh / 2, bw, bh);
    }
    jf_badge(cur, WIN_W - 24, y0 + 124);
}

/* ---------------- Petal ---------------- */
static void jf_grid_petal(const void *base, size_t stride, int count, int sel, int y0, int H) {
    const int w = 314, h = (H - 16) / 2;
    int first = (sel / 3 >= 1) ? (sel / 3 - 1) * 3 : 0;
    for (int i = 0; i < 6 && first + i < count; i++) {
        const JfItem *it = jf_at(base, stride, first + i);
        int x = 25 + (i % 3) * (w + 16), y = y0 + (i / 3) * (h + 16), on = (first + i == sel);
        bu_fill_round_rect(x, y, w, h, 22, on ? COL_CARD_SEL : COL_CARD);
        SDL_Rect a = jf_art(it, x + 16, y + 14, w - 32, h - 94);
        jf_badge(it, a.x + a.w - 4, a.y + 4);
        char title[384], sub[280];
        jf_item_title(it, title, sizeof(title));
        jf_item_sub(it, sub, sizeof(sub));
        jf_text_box(BU_FONT_S, title, x + 20, y + h - 76, w - 40, 32, BU_ALIGN_CENTER, on ? COL_WHITE : COL_GRAY);
        jf_text_box(BU_FONT_XS, sub, x + 20, y + h - 44, w - 40, 26, BU_ALIGN_CENTER, COL_DIM);
        jf_progress(it, x + 40, y + h - 12, w - 80, 5);
        if (on) {
            bu_draw_round_outline(x, y, w, h, 22, 3, COL_RING);
            bu_fill_round_rect(x + 8, y + 10, 24, 14, 7, COL_ACCENT);
            bu_fill_round_rect(x + 18, y + 26, 14, 9, 4, COL_PURPLE);
            bu_fill_round_rect(x + w - 34, y + h - 30, 24, 14, 7, COL_ACCENT);
        }
    }
}

/* Browse/folder content in the skin's own layout; returns 0 to use the classic grid */
static int jf_skin_grid(const void *base, size_t stride, int count, int sel, int y0) {
    int l = jf_layout();
    if (l < 0) return 0;
    if (sel < 0) sel = 0;
    if (sel >= count) sel = count - 1;
    int H = WIN_H - jf_botbar_h() - y0 - 8;
    switch (l) {
    case BU_HOME_MAGAZINE:  jf_grid_magazine(base, stride, count, sel, y0, H); break;
    case BU_HOME_PETAL:     jf_grid_petal(base, stride, count, sel, y0, H); break;
    default:                jf_grid_cards(base, stride, count, sel, y0, H, l); break;
    }
    return 1;
}

/* Detail page poster surround; the art is drawn on top, inset by 10 px */
static void jf_poster_frame(int x, int y, int w, int h) {
    switch (jf_layout()) {
    case BU_HOME_TURNTABLE:                                  /* film cell */
        bu_fill_rect(x - 14, y, w + 28, h, (BuColor){ 12, 11, 10, 255 });
        for (int i = 0; i < h / 30; i++) {
            bu_fill_round_rect(x - 9, y + 10 + i * 30, 9, 14, 2, COL_CARD);
            bu_fill_round_rect(x + w, y + 10 + i * 30, 9, 14, 2, COL_CARD);
        }
        break;
    case BU_HOME_JEWEL_CD:                                   /* case with hinge */
        bu_fill_round_rect(x - 16, y, w + 20, h, 8, COL_CARD);
        bu_fill_rect(x - 4, y + 2, 2, h - 4, COL_BORDER);
        bu_draw_round_outline(x - 16, y, w + 20, h, 8, 2, COL_BORDER);
        break;
    case BU_HOME_CASSETTE:                                   /* VHS slipcase */
        bu_fill_round_rect(x - 10, y - 4, w + 20, h + 8, 6, (BuColor){ 22, 20, 19, 255 });
        bu_fill_rect(x - 10, y + h - 30, w + 20, 6, (BuColor){ 201, 71, 47, 255 });
        bu_fill_rect(x - 10, y + h - 22, w + 20, 6, (BuColor){ 227, 154, 45, 255 });
        bu_fill_rect(x - 10, y + h - 14, w + 20, 6, (BuColor){ 47, 127, 134, 255 });
        break;
    case BU_HOME_MAGAZINE:                                   /* photo print */
        bu_fill_rect(x, y, w, h, (BuColor){ 244, 240, 232, 255 });
        break;
    default:
        bu_fill_round_rect(x, y, w, h, jf_radius(14), COL_CARD);
        break;
    }
}

/* Player OSD: each skin's mark before the title; returns the title's x */
static int jf_osd_mark(void) {
    BuColor bg = { 10, 12, 20, 255 };
    switch (jf_layout()) {
    case BU_HOME_TURNTABLE:
        jf_reel(34, 27, 18, bg);
        return 62;
    case BU_HOME_JEWEL_CD:
        jf_ring(34, 27, 18, 3, COL_ACCENT, bg);
        jf_ring(34, 27, 5, 2, COL_DIM, bg);
        return 62;
    case BU_HOME_CASSETTE:
        jf_text_box(BU_FONT_S, "> SP", 20, 0, 70, 54, BU_ALIGN_LEFT, COL_GREEN);
        return 96;
    case BU_HOME_MAGAZINE: {
        char no[24];
        snprintf(no, sizeof(no), "No.%02d", g_play_item.episode_num > 0 ? g_play_item.episode_num : 1);
        jf_text_box(BU_FONT_S, no, 20, 0, 90, 54, BU_ALIGN_LEFT, COL_ACCENT);
        return 118;
    }
    case BU_HOME_PETAL:
        bu_fill_round_rect(22, 16, 24, 14, 7, COL_ACCENT);
        bu_fill_round_rect(34, 28, 16, 10, 5, COL_PURPLE);
        return 62;
    default:
        return 24;
    }
}

static void jf_osd_progress(float ratio) {
    const int x = 28, y = WIN_H - 76, w = WIN_W - 56;
    switch (jf_layout()) {
    case BU_HOME_TURNTABLE:                                  /* sprocket strip above the bar */
        for (int i = 0; i < w / 28; i++) bu_fill_round_rect(x + i * 28, y - 14, 12, 7, 2, COL_DIM);
        bu_draw_progress_bar(x, y, w, 10, ratio, COL_TRACK, COL_FILL);
        break;
    case BU_HOME_CASSETTE: {
        int lit = (int)(ratio * 44.0f + 0.5f);
        for (int i = 0; i < 44; i++)
            bu_fill_rect(x + i * w / 44, y - 6, w / 44 - 5, 18, i < lit ? COL_FILL : COL_TRACK);
        break;
    }
    case BU_HOME_MAGAZINE:
        bu_draw_progress_bar(x, y + 4, w, 3, ratio, COL_TRACK, COL_FILL);
        break;
    case BU_HOME_PETAL:
        bu_draw_progress_bar(x, y - 2, w, 14, ratio, COL_TRACK, COL_FILL);
        break;
    default:
        bu_draw_progress_bar(x, y, w, 10, ratio, COL_TRACK, COL_FILL);
        break;
    }
}

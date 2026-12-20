#define _GNU_SOURCE

#include "home_cards.h"
#include "brick_ipc.h"
#include "brick_ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HC_CONF_PATH "/mnt/SDCARD/System/bricktodap/home_cards.conf"
#define HC_TOKEN_MAX 72
#define HC_MAX_CAND  40

/* Tokens: built-ins by name, everything else as "app:<registry id>" */
static const char *const DEFAULT_TOKENS[HV_USER_SLOTS] = {
    "sonata", "kikoeru", "jellyfin", "settings", "usb_music"
};

typedef struct {
    const char *token;
    HvKind      kind;
    const char *reg_id; /* Registry id the built-in launches (NULL = not an app) */
} HcBuiltin;

static const HcBuiltin BUILTINS[] = {
    { "sonata",    HV_K_SONATA,   "SonataBrick" },
    { "kikoeru",   HV_K_KIKOERU,  "Kikoeru"     },
    { "jellyfin",  HV_K_JELLYFIN, "Jellyfin"    },
    { "settings",  HV_K_SETTINGS, NULL          },
    { "usb_music", HV_K_MTP,      NULL          }
};
#define N_BUILTINS ((int)(sizeof(BUILTINS) / sizeof(BUILTINS[0])))

static char g_tok[HV_USER_SLOTS][HC_TOKEN_MAX];

static void set_defaults(void) {
    for (int i = 0; i < HV_USER_SLOTS; i++) snprintf(g_tok[i], HC_TOKEN_MAX, "%s", DEFAULT_TOKENS[i]);
}

/* "app:SonataBrick" and friends collapse onto the built-in so they keep their icon & subtitle */
static void normalise(char *tok) {
    if (strncmp(tok, "app:", 4) != 0) return;
    for (int b = 0; b < N_BUILTINS; b++) {
        if (BUILTINS[b].reg_id && strcmp(tok + 4, BUILTINS[b].reg_id) == 0) {
            snprintf(tok, HC_TOKEN_MAX, "%s", BUILTINS[b].token);
            return;
        }
    }
}

static int token_valid(const char *tok) {
    if (strncmp(tok, "app:", 4) == 0) return tok[4] != '\0';
    for (int b = 0; b < N_BUILTINS; b++) {
        if (strcmp(tok, BUILTINS[b].token) == 0) return 1;
    }
    return 0;
}

static void trim(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
    size_t k = 0;
    while (s[k] == ' ' || s[k] == '\t') k++;
    if (k) memmove(s, s + k, n - k + 1);
}

void hc_load(void) {
    set_defaults();
    FILE *f = fopen(HC_CONF_PATH, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (line[0] == '#' || strncmp(line, "slot", 4) != 0) continue;
        int idx = line[4] - '1';
        char *eq = strchr(line, '=');
        if (idx < 0 || idx >= HV_USER_SLOTS || !eq) continue;
        char tok[HC_TOKEN_MAX];
        snprintf(tok, sizeof(tok), "%s", eq + 1);
        trim(tok);
        normalise(tok);
        if (token_valid(tok)) snprintf(g_tok[idx], HC_TOKEN_MAX, "%s", tok);
    }
    fclose(f);
    /* A hand-edited file may repeat an entry: keep the first, restore defaults for the rest */
    for (int i = 1; i < HV_USER_SLOTS; i++) {
        for (int j = 0; j < i; j++) {
            if (strcmp(g_tok[i], g_tok[j]) == 0) {
                snprintf(g_tok[i], HC_TOKEN_MAX, "%s", DEFAULT_TOKENS[i]);
                break;
            }
        }
    }
}

static void hc_save(void) {
    char buf[600];
    int n = snprintf(buf, sizeof(buf), "# BrickToDAP home cards: slot1..slot5 (slot 6 is always All Apps)\n");
    for (int i = 0; i < HV_USER_SLOTS && n < (int)sizeof(buf); i++) {
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "slot%d=%s\n", i + 1, g_tok[i]);
    }
    if (n > (int)sizeof(buf)) n = (int)sizeof(buf);
    if (bi_write_file_atomic(HC_CONF_PATH, buf, (size_t)n) != 0) {
        bu_toast_show(bu_tr("桌面卡片保存失败", "Could not save home cards"), BU_TOAST_ERR, 1600);
    }
}

static void card_from_token(HvCard *c, const char *tok, const BtAppEntry *apps, int app_count) {
    memset(c, 0, sizeof(*c));
    for (int b = 0; b < N_BUILTINS; b++) {
        if (strcmp(tok, BUILTINS[b].token) != 0) continue;
        c->kind = BUILTINS[b].kind;
        c->installed = BUILTINS[b].reg_id ? (app_registry_find_by_id(apps, app_count, BUILTINS[b].reg_id) >= 0) : 1;
        if (BUILTINS[b].reg_id) snprintf(c->app_id, sizeof(c->app_id), "%s", BUILTINS[b].reg_id);
        return;
    }
    c->kind = HV_K_APP;
    snprintf(c->app_id, sizeof(c->app_id), "%s", tok + 4);
    int idx = app_registry_find_by_id(apps, app_count, c->app_id);
    c->installed = idx >= 0;
    if (idx >= 0) {
        snprintf(c->title, sizeof(c->title), "%s", apps[idx].label);
        snprintf(c->sub, sizeof(c->sub), "%.95s", apps[idx].desc);
        for (char *p = c->sub; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    }
}

void hc_build(HvCard out[HV_ITEM_COUNT], const BtAppEntry *apps, int app_count) {
    for (int i = 0; i < HV_USER_SLOTS; i++) card_from_token(&out[i], g_tok[i], apps, app_count);
    memset(&out[HV_SLOT_ALL], 0, sizeof(out[HV_SLOT_ALL]));
    out[HV_SLOT_ALL].kind = HV_K_ALL_APPS;
    out[HV_SLOT_ALL].installed = 1;
}

/* =========================================================================
 * Candidates: the five built-ins, then every other /Apps entry
 * ========================================================================= */

typedef struct {
    char        token[HC_TOKEN_MAX];
    const char *title;
    const char *tag;   /* "媒体" / "工具" / "系统" */
} HcCand;

static int list_candidates(HcCand *out, const BtAppEntry *apps, int app_count) {
    int n = 0;
    for (int b = 0; b < N_BUILTINS && n < HC_MAX_CAND; b++) {
        HvCard tmp;
        card_from_token(&tmp, BUILTINS[b].token, apps, app_count);
        snprintf(out[n].token, HC_TOKEN_MAX, "%s", BUILTINS[b].token);
        out[n].title = home_view_card_title(&tmp);
        out[n].tag = BUILTINS[b].reg_id ? bu_tr("媒体", "Media") : bu_tr("系统", "System");
        n++;
    }
    for (int i = 0; i < app_count && n < HC_MAX_CAND; i++) {
        char tok[HC_TOKEN_MAX];
        snprintf(tok, sizeof(tok), "app:%s", apps[i].id);
        normalise(tok);
        if (strncmp(tok, "app:", 4) != 0) continue; /* Already listed as a built-in */
        snprintf(out[n].token, HC_TOKEN_MAX, "%s", tok);
        out[n].title = apps[i].label;
        out[n].tag = (apps[i].cat == BT_CAT_MEDIA) ? bu_tr("媒体", "Media") : bu_tr("工具", "Tool");
        n++;
    }
    return n;
}

static int slot_of_token(const char *tok) {
    for (int i = 0; i < HV_USER_SLOTS; i++) {
        if (strcmp(g_tok[i], tok) == 0) return i;
    }
    return -1;
}

/* =========================================================================
 * Editor
 * ========================================================================= */

void hc_editor_open(HcEditor *e) {
    memset(e, 0, sizeof(*e));
    e->open = 1;
}

int hc_editor_input(HcEditor *e, const BpInputEvent *ev, const BtAppEntry *apps, int app_count) {
    if (!e->open) return 0;
    static HcCand cand[HC_MAX_CAND];
    int nc = list_candidates(cand, apps, app_count);
    const int rows = HV_USER_SLOTS + 1; /* + restore default */

    if (e->focus == 0) {
        if (ev->kind == BP_EV_DIR_PRESS) {
            if (ev->btn == BP_BTN_UP)   e->slot = (e->slot + rows - 1) % rows;
            if (ev->btn == BP_BTN_DOWN) e->slot = (e->slot + 1) % rows;
            if (ev->btn == BP_BTN_RIGHT && e->slot < HV_USER_SLOTS) goto enter_pick;
            return 0;
        }
        if (ev->kind != BP_EV_PRESS) return 0;
        if (ev->btn == BP_BTN_B || ev->btn == BP_BTN_MENU) {
            e->open = 0;
        } else if (ev->btn == BP_BTN_A) {
            if (e->slot < HV_USER_SLOTS) goto enter_pick;
            set_defaults();
            hc_save();
            bu_toast_show(bu_tr("已恢复默认桌面卡片", "Home cards reset"), BU_TOAST_OK, 1300);
            return 1;
        }
        return 0;
    enter_pick:
        e->focus = 1;
        e->pick = 0;
        for (int k = 0; k < nc; k++) {
            if (strcmp(cand[k].token, g_tok[e->slot]) == 0) { e->pick = k; break; }
        }
        return 0;
    }

    /* App list */
    if (nc <= 0) { e->focus = 0; return 0; }
    if (ev->kind == BP_EV_DIR_PRESS) {
        if (ev->btn == BP_BTN_UP)   e->pick = (e->pick + nc - 1) % nc;
        if (ev->btn == BP_BTN_DOWN) e->pick = (e->pick + 1) % nc;
        if (ev->btn == BP_BTN_LEFT) e->focus = 0;
        return 0;
    }
    if (ev->kind != BP_EV_PRESS) return 0;
    if (ev->btn == BP_BTN_L1) { e->pick = e->pick >= 8 ? e->pick - 8 : 0; return 0; }
    if (ev->btn == BP_BTN_R1) { e->pick = e->pick + 8 < nc ? e->pick + 8 : nc - 1; return 0; }
    if (ev->btn == BP_BTN_B) { e->focus = 0; return 0; }
    if (ev->btn != BP_BTN_A) return 0;

    const char *want = cand[e->pick].token;
    int other = slot_of_token(want);
    e->focus = 0;
    if (other == e->slot) return 0;
    if (other >= 0) {
        /* Already on another card: the two cards trade places so nothing is shown twice */
        snprintf(g_tok[other], HC_TOKEN_MAX, "%s", g_tok[e->slot]);
    }
    snprintf(g_tok[e->slot], HC_TOKEN_MAX, "%s", want);
    hc_save();
    return 1;
}

void hc_editor_render(const HcEditor *e, const BtAppEntry *apps, int app_count) {
    if (!e->open) return;
    const BuTheme *th = bu_theme_get_active();
    const BuColor *C = th->colors;
    static HcCand cand[HC_MAX_CAND];
    int nc = list_candidates(cand, apps, app_count);

    BuColor scrim = C[BU_COL_MODAL_SCRIM];
    bu_fill_rect(0, 0, BU_SCREEN_W, BU_SCREEN_H, scrim);
    const int px = 72, py = 60, pw = 880, ph = 648;
    int prad = th->popup.panel_radius;
    /* Opaque underlay: the editor sits on top of the All Apps sheet, whose text must not show through */
    bu_fill_round_rect(px, py, pw, ph, prad, C[BU_COL_BG]);
    bu_fill_round_rect(px, py, pw, ph, prad, C[BU_COL_MODAL_BG]);
    bu_draw_round_outline(px, py, pw, ph, prad, 2, C[BU_COL_FOCUS_RING]);

    bu_draw_text(BU_FONT_L, bu_tr("桌面卡片", "Home Cards"), px + 28, py + 20, 360, BU_ALIGN_LEFT, C[BU_COL_TEXT]);
    char sk[128];
    snprintf(sk, sizeof(sk), "%s %s", bu_tr("当前主题", "Theme"), bu_skin_display_name(&th->meta));
    bu_draw_text(BU_FONT_XS, sk, px + pw - 328, py + 30, 300, BU_ALIGN_RIGHT, C[BU_COL_TEXT_MUTED]);
    bu_fill_rect(px + 28, py + 70, pw - 56, 1, C[BU_COL_CARD_BORDER]);

    /* Left: card slots */
    const int lx = px + 28, lw = 396, ly = py + 88, step = 70, rh = 62;
    int ir = th->layout.item_radius > 0 ? th->layout.item_radius : 10;
    for (int i = 0; i < HV_ITEM_COUNT; i++) {
        int y = ly + i * step;
        int fixed = (i == HV_SLOT_ALL);
        int sel = (!fixed && e->slot == i);
        int lit = sel && e->focus == 0;
        BuColor bg = lit ? C[BU_COL_CARD_SEL] : C[BU_COL_CARD];
        if (fixed) bg.a = (uint8_t)(bg.a / 2);
        bu_fill_round_rect(lx, y, lw, rh, ir, bg);
        if (lit) bu_draw_round_outline(lx, y, lw, rh, ir, 2, C[BU_COL_FOCUS_RING]);
        else if (sel) bu_draw_round_outline(lx, y, lw, rh, ir, 2, C[BU_COL_ACCENT_2]);

        char no[4];
        snprintf(no, sizeof(no), "%d", i + 1);
        bu_fill_round_rect(lx + 14, y + 15, 32, 32, 16, fixed ? C[BU_COL_PILL_BG] : (sel ? C[BU_COL_ACCENT] : C[BU_COL_PILL_BG]));
        bu_draw_text_vcenter(BU_FONT_XS, no, lx + 14, y + 15, 32, 32, BU_ALIGN_CENTER,
                             (sel && !fixed) ? C[BU_COL_BG] : C[BU_COL_TEXT_SUB]);

        HvCard card;
        if (fixed) {
            memset(&card, 0, sizeof(card));
            card.kind = HV_K_ALL_APPS;
            card.installed = 1;
        } else {
            card_from_token(&card, g_tok[i], apps, app_count);
        }
        bu_draw_text_vcenter(BU_FONT_M, home_view_card_title(&card), lx + 62, y, rh, lw - 190, BU_ALIGN_LEFT,
                             fixed ? C[BU_COL_TEXT_MUTED] : C[BU_COL_TEXT]);
        const char *tag = fixed ? bu_tr("固定入口", "Fixed")
                        : (card.kind == HV_K_APP || card.kind <= HV_K_JELLYFIN)
                            ? (card.installed ? "" : bu_tr("未安装", "Missing")) : "";
        if (tag[0]) {
            bu_draw_text_vcenter(BU_FONT_XS, tag, lx + lw - 124, y, rh, 108, BU_ALIGN_RIGHT,
                                 fixed ? C[BU_COL_TEXT_MUTED] : C[BU_COL_WARN]);
        } else if (sel) {
            bu_draw_text_vcenter(BU_FONT_XS, e->focus ? bu_tr("选择中 >", "Picking >") : bu_tr("A 更换", "A Change"),
                                 lx + lw - 124, y, rh, 108, BU_ALIGN_RIGHT, C[BU_COL_ACCENT]);
        }
    }
    /* Restore default */
    {
        int y = ly + HV_ITEM_COUNT * step + 8;
        int lit = (e->slot == HV_USER_SLOTS && e->focus == 0);
        bu_fill_round_rect(lx, y, lw, 52, ir, lit ? C[BU_COL_CARD_SEL] : C[BU_COL_PILL_BG]);
        if (lit) bu_draw_round_outline(lx, y, lw, 52, ir, 2, C[BU_COL_FOCUS_RING]);
        bu_draw_text_vcenter(BU_FONT_S, bu_tr("恢复默认布局", "Restore default cards"), lx, y, 52, lw, BU_ALIGN_CENTER,
                             lit ? C[BU_COL_TEXT] : C[BU_COL_TEXT_SUB]);
    }

    /* Right: app list for the selected card */
    const int rx = lx + lw + 28, rw = px + pw - 28 - rx, ry = py + 88;
    int active = (e->focus == 1);
    char hdr[64];
    if (e->slot < HV_USER_SLOTS) snprintf(hdr, sizeof(hdr), "%s %d %s", bu_tr("卡片", "Card"), e->slot + 1,
                                          bu_tr("显示", "shows"));
    else snprintf(hdr, sizeof(hdr), "%s", bu_tr("应用列表", "Apps"));
    bu_draw_text(BU_FONT_S, hdr, rx, ry, rw, BU_ALIGN_LEFT, active ? C[BU_COL_ACCENT] : C[BU_COL_TEXT_MUTED]);

    const int vis = 9, crh = 48, cstep = 52, cy0 = ry + 40;
    int cur_pick = active ? e->pick : -1;
    int anchor = active ? e->pick : 0;
    if (!active && e->slot < HV_USER_SLOTS) {
        for (int k = 0; k < nc; k++) if (strcmp(cand[k].token, g_tok[e->slot]) == 0) { anchor = k; break; }
    }
    int first = anchor - vis / 2;
    if (first > nc - vis) first = nc - vis;
    if (first < 0) first = 0;
    int list_w = (nc > vis) ? rw - 14 : rw;
    for (int r = 0; r < vis && first + r < nc; r++) {
        int k = first + r;
        int y = cy0 + r * cstep;
        int focus = (k == cur_pick);
        int used = slot_of_token(cand[k].token);
        int mine = (e->slot < HV_USER_SLOTS && used == e->slot);
        BuColor bg = focus ? C[BU_COL_CARD_SEL] : C[BU_COL_CARD];
        if (!active) bg.a = (uint8_t)(bg.a * 3 / 5);
        bu_fill_round_rect(rx, y, list_w, crh, ir, bg);
        if (focus) bu_draw_round_outline(rx, y, list_w, crh, ir, 2, C[BU_COL_FOCUS_RING]);
        else if (mine) bu_draw_round_outline(rx, y, list_w, crh, ir, 1, C[BU_COL_ACCENT_2]);
        bu_draw_text_vcenter(BU_FONT_S, cand[k].title, rx + 16, y, crh, list_w - 150, BU_ALIGN_LEFT,
                             (focus || mine) ? C[BU_COL_TEXT] : C[BU_COL_TEXT_SUB]);
        char tag[32];
        if (mine) snprintf(tag, sizeof(tag), "%s", bu_tr("当前", "Current"));
        else if (used >= 0) snprintf(tag, sizeof(tag), "%s %d", bu_tr("卡片", "Card"), used + 1);
        else snprintf(tag, sizeof(tag), "%s", cand[k].tag);
        bu_draw_text_vcenter(BU_FONT_XS, tag, rx + list_w - 126, y, crh, 110, BU_ALIGN_RIGHT,
                             mine ? C[BU_COL_ACCENT] : (used >= 0 ? C[BU_COL_ACCENT_2] : C[BU_COL_TEXT_MUTED]));
    }
    if (nc > vis) {
        int th_y = cy0, tr_h = vis * cstep - (cstep - crh);
        bu_fill_rect(rx + rw - 4, th_y, 4, tr_h, C[BU_COL_CARD_BORDER]);
        int thumb = tr_h * vis / nc;
        if (thumb < 24) thumb = 24;
        int off = (nc - vis) > 0 ? (tr_h - thumb) * first / (nc - vis) : 0;
        bu_fill_rect(rx + rw - 4, th_y + off, 4, thumb, C[BU_COL_ACCENT]);
    }

    const char *hint = active
        ? bu_tr("上下: 选择   L1/R1: 翻页   A: 放到这张卡片 (已在别处则互换)   B: 返回",
                "Up/Down: Pick   L1/R1: Page   A: Place (swaps if used)   B: Back")
        : bu_tr("上下: 选择卡片   A/右: 更换应用   B: 完成",
                "Up/Down: Card   A/Right: Change app   B: Done");
    bu_draw_text(BU_FONT_XS, hint, px + 28, py + ph - 34, pw - 56, BU_ALIGN_CENTER, C[BU_COL_TEXT_MUTED]);
}

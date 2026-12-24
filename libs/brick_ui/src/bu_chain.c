#include "bu_chain.h"

#include <stdio.h>
#include <string.h>

/* Builds the view and clamps the remembered focus: stages and rows may change between calls. */
static void chain_view(BuChain *c, const BuChainOps *ops, BuChainView *v) {
    for (int pass = 0; pass < 2; pass++) {
        if (c->stage < 0 || c->stage >= BU_CHAIN_MAX_STAGES) c->stage = 0;
        memset(v, 0, sizeof(*v));
        ops->build(ops->user, c->stage, c->row[c->stage], v);
        if (v->stage_count > BU_CHAIN_MAX_STAGES) v->stage_count = BU_CHAIN_MAX_STAGES;
        if (v->row_count > BU_CHAIN_MAX_ROWS) v->row_count = BU_CHAIN_MAX_ROWS;
        int stage = c->stage, row = c->row[c->stage];
        if (stage >= v->stage_count) c->stage = 0;
        if (row >= v->row_count) c->row[stage] = v->row_count > 0 ? v->row_count - 1 : 0;
        if (stage == c->stage && row == c->row[stage]) return;
    }
}

int bu_chain_key(BuChain *c, const BuChainOps *ops, BuChainKey key) {
    if (key == BU_CHAIN_BACK) return 1;

    BuChainView v;
    chain_view(c, ops, &v);
    int *row = &c->row[c->stage];
    const BuChainRow *r = v.row_count > 0 ? &v.rows[*row] : NULL;

    switch (key) {
    case BU_CHAIN_PREV_STAGE:
    case BU_CHAIN_NEXT_STAGE:
        if (v.stage_count > 0)
            c->stage = (c->stage + (key == BU_CHAIN_NEXT_STAGE ? 1 : v.stage_count - 1)) % v.stage_count;
        break;
    case BU_CHAIN_UP:
    case BU_CHAIN_DOWN:
        if (v.row_count > 0)
            *row = (*row + (key == BU_CHAIN_DOWN ? 1 : v.row_count - 1)) % v.row_count;
        break;
    case BU_CHAIN_LEFT:
    case BU_CHAIN_RIGHT:
    case BU_CHAIN_BIG_LEFT:
    case BU_CHAIN_BIG_RIGHT:
        if (r && r->kind == BU_CHAIN_ROW_VALUE && ops->step) {
            int dir = (key == BU_CHAIN_RIGHT || key == BU_CHAIN_BIG_RIGHT) ? 1 : -1;
            ops->step(ops->user, r->id, dir, key == BU_CHAIN_BIG_LEFT || key == BU_CHAIN_BIG_RIGHT);
        }
        break;
    case BU_CHAIN_ACTIVATE:
        if (r && ops->activate) ops->activate(ops->user, r->id);
        break;
    case BU_CHAIN_BYPASS:
        if (c->stage < v.stage_count && v.stages[c->stage].state >= 0 && ops->bypass)
            ops->bypass(ops->user, c->stage);
        break;
    case BU_CHAIN_RESET:
        if (!v.can_reset) break;
        if (ops->reset_row) {
            if (r) ops->reset_row(ops->user, c->stage, r->id);
        } else if (ops->reset) {
            ops->reset(ops->user, c->stage);
        }
        break;
    default:
        break;
    }
    return 0;
}

/* The popup: 960x728, centred on the 1024x768 screen. */
#define PANEL_X        32
#define PANEL_Y        20
#define PANEL_W        (1024 - 2 * PANEL_X)
#define PANEL_H        728
#define CHAIN_X        56
#define CHAIN_W        (1024 - 2 * CHAIN_X)
#define CHAIN_TITLE_Y  30
#define CHAIN_TAB_Y    86
#define CHAIN_TAB_H    62
#define CHAIN_ROW_Y    160
#define CHAIN_ROW_H    46
#define CHAIN_ROW_STEP 52
#define CHAIN_HELP_END 700
#define CHAIN_FOOT_Y   706

void bu_chain_draw(BuChain *c, const BuChainOps *ops, const BuChainPainter *p) {
    BuChainView v;
    chain_view(c, ops, &v);

    p->box(p->ctx, PANEL_X, PANEL_Y, PANEL_W, PANEL_H, BU_CHAIN_C_MODAL, BU_CHAIN_C_FOCUS, 2);
    p->text(p->ctx, BU_CHAIN_F_BODY, v.title, CHAIN_X, CHAIN_TITLE_Y, 440, 44, BU_CHAIN_LEFT_ALIGN, BU_CHAIN_C_TEXT, 0);
    p->text(p->ctx, BU_CHAIN_F_SMALL, v.status, CHAIN_X + 452, CHAIN_TITLE_Y, CHAIN_W - 452, 44,
            BU_CHAIN_RIGHT_ALIGN, BU_CHAIN_C_SUB, 0);

    if (v.stage_count > 0) {
        int gap = 14;
        int tw = (CHAIN_W - gap * (v.stage_count - 1)) / v.stage_count;
        for (int i = 0; i < v.stage_count; i++) {
            int x = CHAIN_X + i * (tw + gap), on = (i == c->stage), st = v.stages[i].state;
            p->box(p->ctx, x, CHAIN_TAB_Y, tw, CHAIN_TAB_H, on ? BU_CHAIN_C_CARD_SEL : BU_CHAIN_C_CARD,
                   on ? BU_CHAIN_C_FOCUS : BU_CHAIN_C_BORDER, on ? 2 : 1);
            p->text(p->ctx, BU_CHAIN_F_SMALL, v.stages[i].name, x + 4, CHAIN_TAB_Y + 4, tw - 8, 32,
                    BU_CHAIN_CENTER_ALIGN, on ? BU_CHAIN_C_TEXT : BU_CHAIN_C_SUB, 0);
            /* Status lamp: lit = processing, hollow = bypassed. Drawn, so no glyph is needed. */
            p->box(p->ctx, x + tw / 2 - 14, CHAIN_TAB_Y + 43, 28, 8,
                   st != 0 ? BU_CHAIN_C_ACCENT : BU_CHAIN_C_NONE,
                   st != 0 ? BU_CHAIN_C_ACCENT : BU_CHAIN_C_MUTED, 1);
            if (v.stages[i].changed)
                p->box(p->ctx, x + tw - 18, CHAIN_TAB_Y + 8, 10, 10, BU_CHAIN_C_ACCENT, BU_CHAIN_C_NONE, 0);
            if (i + 1 < v.stage_count)
                p->box(p->ctx, x + tw + 3, CHAIN_TAB_Y + CHAIN_TAB_H / 2 - 1, gap - 6, 2,
                       BU_CHAIN_C_MUTED, BU_CHAIN_C_NONE, 0);
        }
    }

    /* scroll just far enough to keep the focused row on screen */
    int shown = v.row_count < BU_CHAIN_VIEW_ROWS ? v.row_count : BU_CHAIN_VIEW_ROWS;
    int cur = c->row[c->stage], *top = &c->top[c->stage];
    if (cur < *top) *top = cur;
    if (cur >= *top + shown) *top = cur - shown + 1;
    if (*top > v.row_count - shown) *top = v.row_count - shown;
    if (*top < 0) *top = 0;
    if (v.row_count > shown) {
        int track = shown * CHAIN_ROW_STEP - (CHAIN_ROW_STEP - CHAIN_ROW_H);
        int thumb = track * shown / v.row_count;
        int at = (track - thumb) * *top / (v.row_count - shown);
        p->box(p->ctx, CHAIN_X + CHAIN_W + 8, CHAIN_ROW_Y, 6, track, BU_CHAIN_C_CARD, BU_CHAIN_C_NONE, 0);
        p->box(p->ctx, CHAIN_X + CHAIN_W + 8, CHAIN_ROW_Y + at, 6, thumb, BU_CHAIN_C_SUB, BU_CHAIN_C_NONE, 0);
    }

    for (int n = 0; n < shown; n++) {
        int i = *top + n;
        const BuChainRow *r = &v.rows[i];
        int y = CHAIN_ROW_Y + n * CHAIN_ROW_STEP, sel = (i == cur);
        int in = r->indent ? 32 : 0;
        p->box(p->ctx, CHAIN_X + in, y, CHAIN_W - in, CHAIN_ROW_H, sel ? BU_CHAIN_C_CARD_SEL : BU_CHAIN_C_CARD,
               sel ? BU_CHAIN_C_FOCUS : (r->changed ? BU_CHAIN_C_ACCENT : BU_CHAIN_C_BORDER), sel ? 2 : 1);
        if (r->changed)
            p->box(p->ctx, CHAIN_X + in + 6, y + 8, 6, CHAIN_ROW_H - 16, BU_CHAIN_C_ACCENT, BU_CHAIN_C_NONE, 0);
        BuChainColor name_col = r->dim ? BU_CHAIN_C_MUTED : (sel ? BU_CHAIN_C_TEXT : BU_CHAIN_C_SUB);
        BuChainColor val_col = r->dim ? BU_CHAIN_C_MUTED : (sel ? BU_CHAIN_C_TEXT : BU_CHAIN_C_ACCENT);
        p->text(p->ctx, BU_CHAIN_F_BODY, r->label, CHAIN_X + in + 20, y, 420 - in, CHAIN_ROW_H,
                BU_CHAIN_LEFT_ALIGN, name_col, 0);
        char val[96];
        if (sel && r->kind == BU_CHAIN_ROW_VALUE)
            snprintf(val, sizeof(val), "\xE2\x97\x82  %s  \xE2\x96\xB8", r->value);
        else
            snprintf(val, sizeof(val), "%s", r->value);
        p->text(p->ctx, BU_CHAIN_F_BODY, val, CHAIN_X + 448, y, CHAIN_W - 468, CHAIN_ROW_H,
                BU_CHAIN_RIGHT_ALIGN, val_col, 0);
    }

    int help_y = CHAIN_ROW_Y + shown * CHAIN_ROW_STEP + 6;
    int help_h = CHAIN_HELP_END - help_y;
    if ((v.help_title[0] || v.help[0]) && help_h >= 44) {
        if (help_h > 270) help_h = 270;
        p->box(p->ctx, CHAIN_X, help_y, CHAIN_W, help_h, BU_CHAIN_C_PANEL, BU_CHAIN_C_BORDER, 1);
        p->text(p->ctx, BU_CHAIN_F_SMALL, v.help_title, CHAIN_X + 20, help_y + 6, CHAIN_W - 40, 32,
                BU_CHAIN_LEFT_ALIGN, BU_CHAIN_C_ACCENT, 0);
        if (help_h >= 76)
            p->text(p->ctx, BU_CHAIN_F_SMALL, v.help, CHAIN_X + 20, help_y + 40, CHAIN_W - 40, help_h - 44,
                    BU_CHAIN_LEFT_ALIGN, BU_CHAIN_C_SUB, 1);
    }

    p->text(p->ctx, BU_CHAIN_F_SMALL, v.footer, CHAIN_X, CHAIN_FOOT_Y, CHAIN_W, 36,
            BU_CHAIN_CENTER_ALIGN, BU_CHAIN_C_MUTED, 0);
}

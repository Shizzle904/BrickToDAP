/* Host test for the signal-chain panel: navigation, focus memory, clamping and dispatch. */
#include "bu_chain.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int g_rows[3] = { 8, 3, 1 };
static int g_step_id, g_step_dir, g_step_big, g_steps, g_act_id, g_bypassed = -1, g_reset = -1, g_low;
static int g_reset_row = -1, g_changed, g_accent;

static void build(void *u, int stage, int row, BuChainView *v) {
    (void)u; (void)row;
    v->stage_count = 3;
    for (int i = 0; i < 3; i++) {
        snprintf(v->stages[i].name, sizeof(v->stages[i].name), "s%d", i);
        v->stages[i].state = i == 2 ? -1 : 1;
    }
    v->row_count = g_rows[stage];
    for (int i = 0; i < v->row_count; i++) {
        v->rows[i].id = stage * 100 + i;
        v->rows[i].kind = stage == 2 ? BU_CHAIN_ROW_ACTION : BU_CHAIN_ROW_VALUE;
        snprintf(v->rows[i].label, sizeof(v->rows[i].label), "row%d", i);
    }
    if (g_changed) { v->stages[1].changed = 1; v->rows[0].changed = 1; }
    v->can_reset = (stage == 1);
    snprintf(v->help_title, sizeof(v->help_title), "help");
}
static void step(void *u, int id, int dir, int big) { (void)u; g_step_id = id; g_step_dir = dir; g_step_big = big; g_steps++; }
static void activate(void *u, int id) { (void)u; g_act_id = id; }
static void bypass(void *u, int s) { (void)u; g_bypassed = s; }
static void reset(void *u, int s) { (void)u; g_reset = s; }
static void reset_row(void *u, int s, int id) { (void)u; (void)s; g_reset_row = id; }

static void box(void *c, int x, int y, int w, int h, BuChainColor f, BuChainColor b, int px) {
    (void)c; (void)b; (void)px;
    if (f == BU_CHAIN_C_ACCENT) g_accent++;
    assert(x >= 0 && y >= 0 && w > 0 && h > 0 && x + w <= 1024);
    if (y + h > g_low) g_low = y + h;
}
static void text(void *c, BuChainFont f, const char *s, int x, int y, int w, int h,
                 BuChainAlign a, BuChainColor col, int wrap) {
    (void)c; (void)f; (void)s; (void)a; (void)col; (void)wrap;
    assert(x >= 0 && w > 0 && x + w <= 1024);
    if (y + h > g_low) g_low = y + h;
}

int main(void) {
    BuChainOps ops = { NULL, build, step, activate, bypass, reset, NULL };
    BuChainPainter p = { NULL, box, text };
    BuChain c;
    memset(&c, 0, sizeof(c));

    assert(bu_chain_key(&c, &ops, BU_CHAIN_UP) == 0 && c.row[0] == 7);      /* wraps */
    assert(bu_chain_key(&c, &ops, BU_CHAIN_DOWN) == 0 && c.row[0] == 0);
    bu_chain_key(&c, &ops, BU_CHAIN_DOWN);
    bu_chain_key(&c, &ops, BU_CHAIN_NEXT_STAGE);
    assert(c.stage == 1 && c.row[1] == 0);
    bu_chain_key(&c, &ops, BU_CHAIN_PREV_STAGE);
    assert(c.stage == 0 && c.row[0] == 1);                                   /* focus remembered */

    bu_chain_key(&c, &ops, BU_CHAIN_BIG_LEFT);
    assert(g_step_id == 1 && g_step_dir == -1 && g_step_big == 1);
    bu_chain_key(&c, &ops, BU_CHAIN_RIGHT);
    assert(g_step_dir == 1 && g_step_big == 0 && g_steps == 2);
    bu_chain_key(&c, &ops, BU_CHAIN_ACTIVATE);
    assert(g_act_id == 1);
    bu_chain_key(&c, &ops, BU_CHAIN_RESET);
    assert(g_reset == -1);                                                   /* stage 0 has no reset */
    bu_chain_key(&c, &ops, BU_CHAIN_BYPASS);
    assert(g_bypassed == 0);

    bu_chain_key(&c, &ops, BU_CHAIN_PREV_STAGE);                             /* wraps to the last */
    assert(c.stage == 2);
    g_bypassed = -1;
    bu_chain_key(&c, &ops, BU_CHAIN_BYPASS);
    bu_chain_key(&c, &ops, BU_CHAIN_RIGHT);
    assert(g_bypassed == -1 && g_steps == 2);                                /* action row, no bypass */

    c.stage = 0; c.row[0] = 7; g_rows[0] = 4;                                /* list shrank */
    bu_chain_key(&c, &ops, BU_CHAIN_ACTIVATE);
    assert(c.row[0] == 3 && g_act_id == 3);

    g_rows[0] = BU_CHAIN_MAX_ROWS; g_low = 0;
    bu_chain_draw(&c, &ops, &p);
    assert(g_low <= 748);                                                    /* inside the popup */

    c.row[0] = 12; bu_chain_draw(&c, &ops, &p);              /* a long page scrolls to the focus */
    assert(c.top[0] == 12 - BU_CHAIN_VIEW_ROWS + 1);
    c.row[0] = 2; bu_chain_draw(&c, &ops, &p);
    assert(c.top[0] == 2);
    c.row[0] = 0; g_accent = 0; bu_chain_draw(&c, &ops, &p);
    assert(c.top[0] == 0);

    int plain = g_accent; g_accent = 0; g_changed = 1;
    bu_chain_draw(&c, &ops, &p);
    assert(g_accent == plain + 2);                              /* one tab dot, one row bar */

    c.stage = 1; c.row[1] = 2;
    bu_chain_key(&c, &ops, BU_CHAIN_RESET);
    assert(g_reset == 1 && g_reset_row == -1);
    ops.reset_row = reset_row; g_reset = -1;
    bu_chain_key(&c, &ops, BU_CHAIN_RESET);
    assert(g_reset == -1 && g_reset_row == 102);                             /* the row, not the stage */
    c.stage = 0; g_reset_row = -1;
    bu_chain_key(&c, &ops, BU_CHAIN_RESET);
    assert(g_reset_row == -1);

    assert(bu_chain_key(&c, &ops, BU_CHAIN_BACK) == 1);
    puts("test_chain: OK");
    return 0;
}

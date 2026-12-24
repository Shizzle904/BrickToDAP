#ifndef BU_CHAIN_H
#define BU_CHAIN_H

/*
 * Signal-chain settings panel: a floating popup with one page per processing stage and every
 * setting one level deep. The app draws whatever is underneath and the scrim first.
 *
 *   L1/R1 page    Up/Down row   Left/Right step   L2/R2 quick change (big step)
 *   A submenu/action   Y bypass the stage   X reset (stage, or row when reset_row is set)   B close
 *
 * Plain C with no SDL: the app fills a BuChainView (what to show), receives the edits through
 * BuChainOps and draws through BuChainPainter with its own colours and fonts. Coordinates are
 * on the 1024x768 screen. List popups belong to the app (see BuChainOps.activate).
 */

#ifdef __cplusplus
extern "C" {
#endif

#define BU_CHAIN_MAX_STAGES 8
#define BU_CHAIN_MAX_ROWS   16   /* a longer page scrolls */
#define BU_CHAIN_VIEW_ROWS  8    /* rows on screen at once */

typedef enum {
    BU_CHAIN_UP, BU_CHAIN_DOWN, BU_CHAIN_LEFT, BU_CHAIN_RIGHT, BU_CHAIN_BIG_LEFT, BU_CHAIN_BIG_RIGHT,
    BU_CHAIN_PREV_STAGE, BU_CHAIN_NEXT_STAGE, BU_CHAIN_ACTIVATE, BU_CHAIN_BYPASS, BU_CHAIN_RESET, BU_CHAIN_BACK
} BuChainKey;

typedef enum {
    BU_CHAIN_ROW_VALUE = 0,   /* Left/Right steps it; A goes to activate() too */
    BU_CHAIN_ROW_ACTION       /* A only (opens another screen) */
} BuChainRowKind;

typedef struct {
    int            id;          /* app-defined, passed back to step()/activate() */
    BuChainRowKind kind;
    int            dim;         /* 1 = has no effect right now */
    int            changed;     /* 1 = differs from the shared default: drawn highlighted */
    int            indent;      /* 1 = a detail of the row above it */
    char           label[64];
    char           value[80];
} BuChainRow;

typedef struct {
    char name[24];
    int  state;                 /* 1 = processing, 0 = bypassed, -1 = cannot be bypassed */
    int  changed;               /* 1 = holds at least one changed row */
} BuChainStage;

typedef struct {
    int          stage_count;
    BuChainStage stages[BU_CHAIN_MAX_STAGES];
    int          row_count;     /* rows of the current stage */
    BuChainRow   rows[BU_CHAIN_MAX_ROWS];
    int          can_reset;     /* current stage answers X */
    char         title[48];
    char         status[96];    /* right side of the title bar */
    char         help_title[160];
    char         help[512];
    char         footer[200];
} BuChainView;

typedef struct {
    void *user;
    /* Fill *out (zeroed by the caller) for this stage and focused row. */
    void (*build)(void *user, int stage, int row, BuChainView *out);
    void (*step)(void *user, int row_id, int dir, int big);
    void (*activate)(void *user, int row_id);
    void (*bypass)(void *user, int stage);
    void (*reset)(void *user, int stage);
    /* Optional: X acts on the focused row instead of the whole stage. */
    void (*reset_row)(void *user, int stage, int row_id);
} BuChainOps;

typedef enum {
    BU_CHAIN_C_NONE = 0, BU_CHAIN_C_CARD, BU_CHAIN_C_CARD_SEL, BU_CHAIN_C_PANEL, BU_CHAIN_C_BORDER,
    BU_CHAIN_C_FOCUS, BU_CHAIN_C_ACCENT, BU_CHAIN_C_TEXT, BU_CHAIN_C_SUB, BU_CHAIN_C_MUTED,
    BU_CHAIN_C_MODAL          /* the popup's own background */
} BuChainColor;

typedef enum { BU_CHAIN_F_SMALL, BU_CHAIN_F_BODY } BuChainFont;
typedef enum { BU_CHAIN_LEFT_ALIGN, BU_CHAIN_CENTER_ALIGN, BU_CHAIN_RIGHT_ALIGN } BuChainAlign;

typedef struct {
    void *ctx;
    void (*box)(void *ctx, int x, int y, int w, int h, BuChainColor fill, BuChainColor border, int border_px);
    /* One line, vertically centred in the box; wrap = 1 flows from the top of the box instead. */
    void (*text)(void *ctx, BuChainFont font, const char *s, int x, int y, int w, int h,
                 BuChainAlign align, BuChainColor color, int wrap);
} BuChainPainter;

typedef struct {
    int stage;
    int row[BU_CHAIN_MAX_STAGES];   /* focus is remembered per stage */
    int top[BU_CHAIN_MAX_STAGES];   /* first row on screen, kept by bu_chain_draw() */
} BuChain;

/* Returns 1 when the panel should close. */
int  bu_chain_key(BuChain *c, const BuChainOps *ops, BuChainKey key);
void bu_chain_draw(BuChain *c, const BuChainOps *ops, const BuChainPainter *p);

#ifdef __cplusplus
}
#endif
#endif /* BU_CHAIN_H */

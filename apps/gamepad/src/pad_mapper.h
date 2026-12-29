#ifndef PAD_MAPPER_H
#define PAD_MAPPER_H

#include "brick_platform.h"
#include "hid_desc.h"

#include <stddef.h>
#include <stdint.h>

typedef enum {
    PAD_MODE_GAMEPAD = 0,
    PAD_MODE_MEDIA,
    PAD_MODE_KEYBOARD,
    PAD_MODE_COUNT
} PadMode;

typedef enum {
    PAD_LAYOUT_XBOX = 0,     /* Physical B->South(A), A->East(B), Y->West(X), X->North(Y) */
    PAD_LAYOUT_NINTENDO,     /* Physical A->Btn0, B->Btn1, X->Btn2, Y->Btn3 */
    PAD_LAYOUT_DINPUT,       /* Old PC DirectInput order: Btn0=West, 1=South, 2=East, 3=North */
    PAD_LAYOUT_COUNT
} PadLayout;

typedef enum {
    PAD_DPAD_HAT = 0,        /* D-Pad -> 8-way Hat Switch */
    PAD_DPAD_LSTICK,         /* D-Pad -> Left Stick X/Y (-127..+127) */
    PAD_DPAD_FN_SWITCH,      /* FN switch OFF = Hat, ON = Left Stick */
    PAD_DPAD_MODE_COUNT
} PadDpadMode;

typedef enum {
    PAD_FN_STICK_SWAP = 0,   /* Toggle D-Pad <-> Left Stick */
    PAD_FN_SCREEN_OFF,       /* Blank screen via /dev/disp while keeping wireless control active */
    PAD_FN_HOLD,             /* Lock all inputs (send neutral state) */
    PAD_FN_NONE,             /* Ignore FN switch */
    PAD_FN_MODE_COUNT
} PadFnMode;

typedef struct {
    PadMode     mode;
    PadLayout   layout;
    PadDpadMode dpad_mode;
    PadFnMode   fn_mode;
    int         idle_min;       /* Auto-release keep_awake when disconnected for N minutes */
    char        bt_name[32];    /* Advertised Bluetooth device name */
    char        last_mac[20];   /* Preferred host MAC for quick reconnect */
} PadCfg;

typedef struct {
    uint32_t btn_mask;          /* Bit (1u << BpButton) for each currently held physical button */
    int      fn_on;             /* 1 if physical FN switch is active */
} PadRawState;

typedef struct {
    uint8_t data[HID_RPT_MAX_LEN]; /* Report ID + payload (no 0xA1 HIDP header) */
    size_t  len;
} PadHidPacket;

typedef struct {
    const char *btn;
    const char *zh;
    const char *en;
} PadHelpItem;

typedef struct {
    PadHidPacket last[3];       /* Indexed by (report_id - 1): 0=gamepad, 1=keyboard, 2=consumer */
    int          has_last[3];
} PadMapperState;

void pad_cfg_default(PadCfg *cfg);
void pad_mapper_init(PadMapperState *st);

/* Encodes the current physical state into 0..3 changed HID packets.
 * Always emits neutral packets for previously active report IDs when switching modes or releasing keys. */
int pad_mapper_encode(PadMapperState *st, const PadCfg *cfg, const PadRawState *raw,
                      PadHidPacket out[3]);

/* Emits neutral release reports for all 3 report IDs and updates mapper state. */
int pad_mapper_release_all(PadMapperState *st, PadHidPacket out[3]);

/* Helper: 1 if the D-Pad is currently mapped to Left Stick under cfg + raw->fn_on. */
int pad_mapper_is_lstick_active(const PadCfg *cfg, int fn_on);

/* Returns localized help rows for the active mode & layout. */
const PadHelpItem *pad_mapper_help(PadMode mode, PadLayout layout, int *out_count);

#endif

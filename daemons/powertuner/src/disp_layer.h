/* sunxi disp2 layer config, as taken by /dev/disp on the A133P. */
#ifndef BRICK_DISP_LAYER_H
#define BRICK_DISP_LAYER_H

#include <stddef.h>
#include <stdint.h>

#define SUNXI_DISP_LAYER_SET_CONFIG 0x47UL
#define SUNXI_DISP_LAYER_GET_CONFIG 0x48UL

#pragma pack(push, 1)
typedef struct {
    uint32_t mode;
    uint8_t  zorder;
    uint8_t  alpha_mode;
    uint8_t  alpha_value;
    uint8_t  pad0;
    int32_t  win_x;
    int32_t  win_y;
    uint32_t win_w;
    uint32_t win_h;
    uint8_t  b_trd_out;
    uint8_t  pad1[3];
    uint32_t out_trd_mode;
    uint64_t fb_addr[3];
    struct {
        uint32_t w;
        uint32_t h;
    } fb_size[3];
    uint32_t fb_align[3];
    uint32_t fb_format;
    uint32_t fb_color_space;
    uint32_t fb_trd_right_addr[3];
    uint8_t  fb_pre_multiply;
    uint8_t  pad2[7];
    int64_t  crop_x;
    int64_t  crop_y;
    int64_t  crop_w;
    int64_t  crop_h;
    uint32_t fb_flags;
    uint32_t fb_scan;
    uint32_t id;
    uint32_t pad3;
    uint8_t  enable;
    uint8_t  pad4[3];
    uint32_t channel;
    uint32_t layer_id;
    uint32_t pad5;
} SunxiDispLayerCfg;
#pragma pack(pop)

typedef char AssertDispCfgSize[(sizeof(SunxiDispLayerCfg) == 184) ? 1 : -1];
typedef char AssertDispCfgEnOff[(offsetof(SunxiDispLayerCfg, enable) == 168) ? 1 : -1];
typedef char AssertDispCfgChOff[(offsetof(SunxiDispLayerCfg, channel) == 172) ? 1 : -1];

#endif

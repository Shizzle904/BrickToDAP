#ifndef CEDAR_DEC_H
#define CEDAR_DEC_H

/*
 * Allwinner CedarC-v1.3.0 hardware video decoder wrapper (runtime dlopen).
 *
 * Exact LP64/aarch64 ABI layouts were extracted from TrimUI Brick's pre-installed
 * /usr/lib/libvdecoder.so DWARF debug info. ZERO proprietary vendor libraries
 * are bundled or linked at build time.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* CedarC-v1.3.0 enums (verified from /usr/lib/libvdecoder.so DWARF) */
#define CDC_CODEC_UNKNOWN   0
#define CDC_CODEC_H264      277
#define CDC_CODEC_H265      278

#define CDC_PIX_PLANAR_420  1
#define CDC_PIX_YV12        4
#define CDC_PIX_NV21        5
#define CDC_PIX_NV12        6

#define CDC_RES_UNSUPPORTED (-1)
#define CDC_RES_OK          0
#define CDC_RES_FRAME_DEC   1
#define CDC_RES_CONTINUE    2
#define CDC_RES_KEY_DEC     3
#define CDC_RES_NO_FBUF     4
#define CDC_RES_NO_BS       5
#define CDC_RES_RES_CHANGE  6

typedef struct {
    int  use_hw;          /* 1 = use Cedar HW decode, 0 = SW FFmpeg */
    int  codec_id;        /* CDC_CODEC_H264 / CDC_CODEC_H265 / 0 */
    int  scale_ratio;     /* 0 = 1:1, 1 = 1/2, 2 = 1/4 */
    char reason[96];      /* Diagnostic explanation */
} CedarPolicy;

/* Exact metadata subset used by policy selector (avoids circular includes) */
typedef struct {
    const char *codec;
    const char *profile;
    const char *pix_fmt;
    const char *video_range;
    int         bit_depth;
    int         width;
    int         height;
} CedarVideoMeta;

int  cedar_hw_available(void);
int  cedar_calc_scale_ratio(int src_w, int src_h);
void cedar_select_policy(const CedarVideoMeta *meta, int is_hls_transcode,
                         int hw_mode /* 0=auto, 1=sw_only */, int hw_avail,
                         CedarPolicy *out);

/* Host-testable planar YUV420 converter (YV12 / PLANAR_420 / NV21 / NV12 -> tight IYUV) */
int cedar_copy_picture_to_iyuv(int pix_fmt, int pic_w, int pic_h, int stride,
                               int left, int top, int right, int bottom,
                               const uint8_t *p0, const uint8_t *p1, const uint8_t *p2,
                               uint8_t *dst_iyuv, size_t dst_cap,
                               int *out_w, int *out_h);

/*
 * Host-testable HW seek PTS synchronization & GOP pre-roll dropper.
 * Returns:
 *   0 = emit frame with *out_rel_pts (seconds from seek target / stream start)
 *   1 = drop pre-roll reference frame prior to seek target
 *  -1 = invalid PTS (caller should fall back to frame_idx / fps)
 */
int cedar_hw_sync_pts(int64_t pts_us, double seek_sec,
                      int *pts_base_set, int64_t *pts_base_us,
                      int *drop_preroll, double *out_rel_pts);

/* Host-testable smooth monotonic A/V clock PLL (absorbs bursty BT period refills). */
typedef struct {
    double clk_sec;
    double last_mono;
    int    inited;
} CedarAvPll;

double cedar_av_pll_step(CedarAvPll *pll, double raw_clk_sec,
                         double now_mono, int paused, double *out_err_sec);

typedef struct CedarDec CedarDec;

typedef struct {
    int      width;
    int      height;
    int64_t  pts_us;
    int      pix_fmt;
    int      stride;
    int      left, top, right, bottom;
    int      is_10bit;
    void    *handle; /* opaque VideoPicture* for cedar_dec_return_pic */
    const uint8_t *p0;
    const uint8_t *p1;
    const uint8_t *p2;
} CedarFrame;

CedarDec *cedar_dec_open(int codec_id, int src_w, int src_h, int fps, int scale_ratio,
                         char *err, size_t err_sz);
void      cedar_dec_close(CedarDec *d);
int       cedar_dec_submit(CedarDec *d, const uint8_t *data, size_t len, int64_t pts_us);
int       cedar_dec_decode(CedarDec *d, int eos);
int       cedar_dec_request_pic(CedarDec *d, CedarFrame *out);
void      cedar_dec_return_pic(CedarDec *d, const CedarFrame *fr);
void      cedar_dec_flush_pic_cache(CedarDec *d, const CedarFrame *fr);
int       cedar_dec_valid_pics(CedarDec *d);

#ifdef __cplusplus
}
#endif

#endif /* CEDAR_DEC_H */

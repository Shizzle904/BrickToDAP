#define _POSIX_C_SOURCE 200809L
#include "cedar_dec.h"

#include <ctype.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#endif

/* ---------------- Exact LP64/aarch64 ABI structs (CedarC-v1.3.0) ---------------- */
typedef struct {
    int  (*open)(void);
    void  *open2;
    void (*close)(void);
    void  *total_size;
    void  *palloc;
    void  *palloc_no_cache;
    void  *pfree;
    void (*flush_cache)(void *mem, int size);
    void  *pad[16];
} CdcScMemOpsS;

typedef struct {
    uint8_t raw[208];
} CdcVConfig;

typedef struct {
    uint8_t raw[64];
} CdcVideoStreamInfo;

typedef struct {
    uint8_t raw[64];
} CdcVideoStreamDataInfo;

typedef struct {
    uint8_t raw[336];
} CdcVideoPicture;

#if defined(__aarch64__)
_Static_assert(sizeof(CdcScMemOpsS) == 192, "CdcScMemOpsS size mismatch");
_Static_assert(offsetof(CdcScMemOpsS, close) == 16, "CdcScMemOpsS.close offset mismatch");
_Static_assert(offsetof(CdcScMemOpsS, flush_cache) == 56, "CdcScMemOpsS.flush_cache offset mismatch");
#endif

static inline void wr_i32(uint8_t *b, size_t off, int32_t v) { memcpy(b + off, &v, 4); }
static inline void wr_i64(uint8_t *b, size_t off, int64_t v) { memcpy(b + off, &v, 8); }
static inline void wr_ptr(uint8_t *b, size_t off, const void *p) { memcpy(b + off, &p, sizeof(p)); }
static inline int32_t rd_i32(const uint8_t *b, size_t off) { int32_t v = 0; memcpy(&v, b + off, 4); return v; }
static inline int64_t rd_i64(const uint8_t *b, size_t off) { int64_t v = 0; memcpy(&v, b + off, 8); return v; }
static inline void *rd_ptr(const uint8_t *b, size_t off) { void *p = NULL; memcpy(&p, b + off, sizeof(p)); return p; }

/* ---------------- Policy & Host-Testable Utilities ---------------- */
static int ci_contains(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return 1;
    }
    return 0;
}

int cedar_calc_scale_ratio(int src_w, int src_h) {
    if (src_w >= 2560 || src_h >= 1440) return 2; /* 1/4 hardware scale-down */
    if (src_w > 1024 || src_h > 768) return 1;    /* 1/2 hardware scale-down */
    return 0;                                     /* 1:1 */
}

void cedar_select_policy(const CedarVideoMeta *meta, int is_hls_transcode,
                         int hw_mode, int hw_avail, CedarPolicy *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (hw_mode == 1) {
        snprintf(out->reason, sizeof(out->reason), "user sw_only");
        return;
    }
    if (!hw_avail) {
        snprintf(out->reason, sizeof(out->reason), "cedar unavailable");
        return;
    }
    if (is_hls_transcode) {
        out->use_hw = 1;
        out->codec_id = CDC_CODEC_H264;
        out->scale_ratio = meta ? cedar_calc_scale_ratio(meta->width, meta->height) : 0;
        snprintf(out->reason, sizeof(out->reason), "hls h264 hw");
        return;
    }
    if (!meta || !meta->codec || !meta->codec[0]) {
        snprintf(out->reason, sizeof(out->reason), "missing video codec metadata");
        return;
    }

    int is_h264 = (strcasecmp(meta->codec, "h264") == 0 ||
                   strcasecmp(meta->codec, "avc") == 0 ||
                   strcasecmp(meta->codec, "avc1") == 0);
    int is_h265 = (strcasecmp(meta->codec, "hevc") == 0 ||
                   strcasecmp(meta->codec, "h265") == 0 ||
                   strcasecmp(meta->codec, "hev1") == 0 ||
                   strcasecmp(meta->codec, "hvc1") == 0);
    if (!is_h264 && !is_h265) {
        snprintf(out->reason, sizeof(out->reason), "unsupported codec: %.32s", meta->codec);
        return;
    }
    if (meta->bit_depth > 8) {
        snprintf(out->reason, sizeof(out->reason), "%d-bit unsupported", meta->bit_depth);
        return;
    }
    if (meta->profile && (ci_contains(meta->profile, "10") ||
                          ci_contains(meta->profile, "422") ||
                          ci_contains(meta->profile, "444"))) {
        snprintf(out->reason, sizeof(out->reason), "profile unsupported: %.32s", meta->profile);
        return;
    }
    if (meta->pix_fmt && meta->pix_fmt[0]) {
        if (ci_contains(meta->pix_fmt, "10") ||
            ci_contains(meta->pix_fmt, "12") ||
            ci_contains(meta->pix_fmt, "422") ||
            ci_contains(meta->pix_fmt, "444")) {
            snprintf(out->reason, sizeof(out->reason), "pix_fmt unsupported: %.32s", meta->pix_fmt);
            return;
        }
    }
    if (is_h265 && meta->video_range && ci_contains(meta->video_range, "HDR")) {
        snprintf(out->reason, sizeof(out->reason), "hevc hdr fallback to sw");
        return;
    }

    out->use_hw = 1;
    out->codec_id = is_h264 ? CDC_CODEC_H264 : CDC_CODEC_H265;
    out->scale_ratio = cedar_calc_scale_ratio(meta->width, meta->height);
    snprintf(out->reason, sizeof(out->reason), "%s 8bit 420 hw (sd=%d)",
             is_h264 ? "h264" : "hevc", out->scale_ratio);
}

static inline void copy_decimate2_row(uint8_t *dst, const uint8_t *src, int dst_w) {
    int col = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
    for (; col + 16 <= dst_w; col += 16) {
        uint8x16x2_t v = vld2q_u8(src + (size_t)col * 2);
        vst1q_u8(dst + col, v.val[0]);
    }
#endif
    for (; col < dst_w; col++) {
        dst[col] = src[col * 2];
    }
}

int cedar_copy_picture_to_iyuv(int pix_fmt, int pic_w, int pic_h, int stride,
                               int left, int top, int right, int bottom,
                               const uint8_t *p0, const uint8_t *p1, const uint8_t *p2,
                               uint8_t *dst_iyuv, size_t dst_cap,
                               int *out_w, int *out_h) {
    if (!p0 || !p1 || !dst_iyuv || pic_w < 2 || pic_h < 2) return -1;
    if (stride < pic_w) stride = pic_w;

    int x0 = left, y0 = top, x1 = right, y1 = bottom;
    if (x1 <= x0 || y1 <= y0 || x0 < 0 || y0 < 0 || x1 > pic_w || y1 > pic_h) {
        x0 = 0; y0 = 0; x1 = pic_w; y1 = pic_h;
    }
    x0 &= ~1; y0 &= ~1;
    int cw = (x1 - x0) & ~1;
    int ch = (y1 - y0) & ~1;
    if (cw < 2 || ch < 2) return -1;

    int ds = 1;
    size_t y_bytes = (size_t)cw * (size_t)ch;
    size_t c_bytes = y_bytes / 4u;
    size_t total = y_bytes + 2u * c_bytes;
    if (cw > 1280 || ch > 768 || dst_cap < total) {
        int hw = (cw / 2) & ~1;
        int hh = (ch / 2) & ~1;
        if (hw < 2 || hh < 2) return -1;
        size_t hy = (size_t)hw * (size_t)hh;
        size_t hc = hy / 4u;
        size_t htot = hy + 2u * hc;
        if (dst_cap < htot) return -1;
        ds = 2;
        cw = hw;
        ch = hh;
        y_bytes = hy;
        c_bytes = hc;
    }

    uint8_t *dy = dst_iyuv;
    uint8_t *du = dy + y_bytes;
    uint8_t *dv = du + c_bytes;

    if (ds == 1) {
        for (int row = 0; row < ch; row++) {
            memcpy(dy + (size_t)row * (size_t)cw,
                   p0 + (size_t)(y0 + row) * (size_t)stride + (size_t)x0,
                   (size_t)cw);
        }
    } else {
        for (int row = 0; row < ch; row++) {
            const uint8_t *sy = p0 + (size_t)(y0 + row * 2) * (size_t)stride + (size_t)x0;
            uint8_t *ry = dy + (size_t)row * (size_t)cw;
            copy_decimate2_row(ry, sy, cw);
        }
    }

    int cstride = stride / 2;
    int cw2 = cw / 2;
    int ch2 = ch / 2;
    int cx0 = x0 / 2;
    int cy0 = y0 / 2;

    if (pix_fmt == CDC_PIX_YV12 || pix_fmt == CDC_PIX_PLANAR_420) {
        const uint8_t *sp1 = p1;
        const uint8_t *sp2 = p2 ? p2 : (p1 + (size_t)cstride * (size_t)(pic_h / 2));
        const uint8_t *su = (pix_fmt == CDC_PIX_YV12) ? sp2 : sp1;
        const uint8_t *sv = (pix_fmt == CDC_PIX_YV12) ? sp1 : sp2;
        if (ds == 1) {
            for (int row = 0; row < ch2; row++) {
                memcpy(du + (size_t)row * (size_t)cw2,
                       su + (size_t)(cy0 + row) * (size_t)cstride + (size_t)cx0,
                       (size_t)cw2);
                memcpy(dv + (size_t)row * (size_t)cw2,
                       sv + (size_t)(cy0 + row) * (size_t)cstride + (size_t)cx0,
                       (size_t)cw2);
            }
        } else {
            for (int row = 0; row < ch2; row++) {
                const uint8_t *rsu = su + (size_t)(cy0 + row * 2) * (size_t)cstride + (size_t)cx0;
                const uint8_t *rsv = sv + (size_t)(cy0 + row * 2) * (size_t)cstride + (size_t)cx0;
                uint8_t *ru = du + (size_t)row * (size_t)cw2;
                uint8_t *rv = dv + (size_t)row * (size_t)cw2;
                copy_decimate2_row(ru, rsu, cw2);
                copy_decimate2_row(rv, rsv, cw2);
            }
        }
    } else if (pix_fmt == CDC_PIX_NV21 || pix_fmt == CDC_PIX_NV12) {
        int u_off = (pix_fmt == CDC_PIX_NV12) ? 0 : 1;
        int v_off = 1 - u_off;
        for (int row = 0; row < ch2; row++) {
            const uint8_t *src = p1 + (size_t)(cy0 + row * ds) * (size_t)stride + (size_t)(cx0 * 2);
            uint8_t *ru = du + (size_t)row * (size_t)cw2;
            uint8_t *rv = dv + (size_t)row * (size_t)cw2;
            for (int col = 0; col < cw2; col++) {
                ru[col] = src[col * 2 * ds + u_off];
                rv[col] = src[col * 2 * ds + v_off];
            }
        }
    } else {
        return -1;
    }

    if (out_w) *out_w = cw;
    if (out_h) *out_h = ch;
    return 0;
}

int cedar_hw_sync_pts(int64_t pts_us, double seek_sec,
                      int *pts_base_set, int64_t *pts_base_us,
                      int *drop_preroll, double *out_rel_pts) {
    if (pts_us < 0 || !pts_base_set || !pts_base_us || !drop_preroll || !out_rel_pts) {
        return -1;
    }
    if (!*pts_base_set) {
        int64_t seek_us = (seek_sec > 0.25) ? (int64_t)(seek_sec * 1e6 + 0.5) : 0;
        if (seek_us > 0 && pts_us >= seek_us - 30000000LL && pts_us <= seek_us + 2000000LL) {
            *pts_base_us = seek_us;
            *pts_base_set = 1;
            *drop_preroll = 1;
        } else {
            *pts_base_us = pts_us;
            *pts_base_set = 1;
            *drop_preroll = 0;
        }
    }
    if (*drop_preroll && pts_us < *pts_base_us - 20000LL) {
        return 1; /* drop GOP pre-roll frame prior to seek target */
    }
    double rel = (double)(pts_us - *pts_base_us) * 1e-6;
    if (rel < 0.0) rel = 0.0;
    *out_rel_pts = rel;
    return 0;
}

double cedar_av_pll_step(CedarAvPll *pll, double raw_clk_sec,
                         double now_mono, int paused, double *out_err_sec) {
    if (!pll) return raw_clk_sec;
    if (!pll->inited) {
        pll->clk_sec = raw_clk_sec;
        pll->last_mono = now_mono;
        pll->inited = 1;
        if (out_err_sec) *out_err_sec = 0.0;
        return pll->clk_sec;
    }
    double dt = now_mono - pll->last_mono;
    pll->last_mono = now_mono;
    if (dt < 0.0) dt = 0.0;
    else if (dt > 0.100) dt = 0.100;

    if (paused) {
        if (out_err_sec) *out_err_sec = raw_clk_sec - pll->clk_sec;
        return pll->clk_sec;
    }

    double err = raw_clk_sec - pll->clk_sec;
    if (out_err_sec) *out_err_sec = err;
    double abs_err = (err < 0.0) ? -err : err;
    if (abs_err > 0.300) {
        pll->clk_sec = raw_clk_sec;
    } else {
        double rate_adj = 0.0;
        if (abs_err > 0.012) {
            rate_adj = err * 0.25;
            if (rate_adj > 0.03) rate_adj = 0.03;
            else if (rate_adj < -0.03) rate_adj = -0.03;
        }
        pll->clk_sec += dt * (1.0 + rate_adj);
    }
    return pll->clk_sec;
}

/* ---------------- Runtime dlopen Wrapper ---------------- */
typedef struct {
    void *dl_mem;
    void *dl_ve;
    void *dl_vd;
    int   ok;

    CdcScMemOpsS *(*MemAdapterGetOpsS)(void);
    void (*AddVDPlugin)(void);

    void *(*CreateVideoDecoder)(void);
    void (*DestroyVideoDecoder)(void *dec);
    int  (*InitializeVideoDecoder)(void *dec, CdcVideoStreamInfo *info, CdcVConfig *cfg);
    void (*ResetVideoDecoder)(void *dec);
    int  (*RequestVideoStreamBuffer)(void *dec, int req_sz, char **pp_buf, int *p_buf_sz,
                                     char **pp_ring, int *p_ring_sz, int idx);
    int  (*SubmitVideoStreamData)(void *dec, CdcVideoStreamDataInfo *info, int idx);
    int  (*DecodeVideoStream)(void *dec, int eos, int key_only, int drop_b, int64_t cur_us);
    void *(*RequestPicture)(void *dec, int idx);
    int  (*ReturnPicture)(void *dec, void *pic);
    int  (*ValidPictureNum)(void *dec, int idx);
} CedarApi;

static pthread_once_t g_api_once = PTHREAD_ONCE_INIT;
static CedarApi       g_api;

static void cedar_load_api_once(void) {
    if (access("/dev/cedar_dev", R_OK | W_OK) != 0) return;

    g_api.dl_mem = dlopen("/usr/lib/libMemAdapter.so", RTLD_NOW | RTLD_GLOBAL);
    g_api.dl_ve  = dlopen("/usr/lib/libvideoengine.so", RTLD_NOW | RTLD_GLOBAL);
    g_api.dl_vd  = dlopen("/usr/lib/libvdecoder.so", RTLD_NOW | RTLD_GLOBAL);
    if (!g_api.dl_mem || !g_api.dl_ve || !g_api.dl_vd) {
        fprintf(stderr, "[cedar] dlopen failed: %s\n", dlerror());
        return;
    }

    g_api.MemAdapterGetOpsS = dlsym(g_api.dl_mem, "MemAdapterGetOpsS");
    g_api.AddVDPlugin       = dlsym(g_api.dl_ve,  "AddVDPlugin");
    g_api.CreateVideoDecoder       = dlsym(g_api.dl_vd, "CreateVideoDecoder");
    g_api.DestroyVideoDecoder      = dlsym(g_api.dl_vd, "DestroyVideoDecoder");
    g_api.InitializeVideoDecoder   = dlsym(g_api.dl_vd, "InitializeVideoDecoder");
    g_api.ResetVideoDecoder        = dlsym(g_api.dl_vd, "ResetVideoDecoder");
    g_api.RequestVideoStreamBuffer = dlsym(g_api.dl_vd, "RequestVideoStreamBuffer");
    g_api.SubmitVideoStreamData    = dlsym(g_api.dl_vd, "SubmitVideoStreamData");
    g_api.DecodeVideoStream        = dlsym(g_api.dl_vd, "DecodeVideoStream");
    g_api.RequestPicture           = dlsym(g_api.dl_vd, "RequestPicture");
    g_api.ReturnPicture            = dlsym(g_api.dl_vd, "ReturnPicture");
    g_api.ValidPictureNum          = dlsym(g_api.dl_vd, "ValidPictureNum");

    if (!g_api.MemAdapterGetOpsS || !g_api.CreateVideoDecoder || !g_api.DestroyVideoDecoder ||
        !g_api.InitializeVideoDecoder || !g_api.RequestVideoStreamBuffer ||
        !g_api.SubmitVideoStreamData || !g_api.DecodeVideoStream ||
        !g_api.RequestPicture || !g_api.ReturnPicture) {
        fprintf(stderr, "[cedar] missing required libvdecoder symbols\n");
        return;
    }

    if (g_api.AddVDPlugin) g_api.AddVDPlugin();
    g_api.ok = 1;
}

int cedar_hw_available(void) {
    pthread_once(&g_api_once, cedar_load_api_once);
    return g_api.ok;
}

struct CedarDec {
    void         *dec;
    CdcScMemOpsS *memops;
    int           mem_opened;
    int           logged_pic;
};

CedarDec *cedar_dec_open(int codec_id, int src_w, int src_h, int fps, int scale_ratio,
                         char *err, size_t err_sz) {
    if (err && err_sz) err[0] = '\0';
    if (!cedar_hw_available()) {
        if (err && err_sz) snprintf(err, err_sz, "cedar libs/device unavailable");
        return NULL;
    }
    if (codec_id != CDC_CODEC_H264 && codec_id != CDC_CODEC_H265) {
        if (err && err_sz) snprintf(err, err_sz, "unsupported codec id %d", codec_id);
        return NULL;
    }

    CedarDec *d = (CedarDec *)calloc(1, sizeof(CedarDec));
    if (!d) return NULL;

    d->memops = g_api.MemAdapterGetOpsS();
    if (!d->memops || !d->memops->open || d->memops->open() != 0) {
        if (err && err_sz) snprintf(err, err_sz, "MemAdapter open failed");
        free(d);
        return NULL;
    }
    d->mem_opened = 1;

    d->dec = g_api.CreateVideoDecoder();
    if (!d->dec) {
        if (err && err_sz) snprintf(err, err_sz, "CreateVideoDecoder failed");
        cedar_dec_close(d);
        return NULL;
    }

    CdcVConfig vcfg;
    memset(&vcfg, 0, sizeof(vcfg));
    if (scale_ratio > 0) {
        if (scale_ratio > 2) scale_ratio = 2;
        wr_i32(vcfg.raw, 0, 1);            /* bScaleDownEn */
        wr_i32(vcfg.raw, 12, scale_ratio); /* nHorizonScaleDownRatio */
        wr_i32(vcfg.raw, 16, scale_ratio); /* nVerticalScaleDownRatio */
    }
    wr_i32(vcfg.raw, 48, CDC_PIX_YV12);       /* eOutputPixelFormat */
    wr_i32(vcfg.raw, 72, 4 * 1024 * 1024);    /* nVbvBufferSize */
    wr_i32(vcfg.raw, 88, 16);                 /* nAlignStride */
    wr_i32(vcfg.raw, 108, 2);                 /* nDisplayHoldingFrameBufferNum */
    wr_i32(vcfg.raw, 116, 3);                 /* nDecodeSmoothFrameBufferNum */
    wr_ptr(vcfg.raw, 136, d->memops);         /* memops */

    CdcVideoStreamInfo sinfo;
    memset(&sinfo, 0, sizeof(sinfo));
    wr_i32(sinfo.raw, 0, codec_id);
    wr_i32(sinfo.raw, 4, src_w > 0 ? src_w : 0);
    wr_i32(sinfo.raw, 8, src_h > 0 ? src_h : 0);
    wr_i32(sinfo.raw, 12, (fps > 0 && fps <= 120) ? (fps * 1000) : 0);
    wr_i32(sinfo.raw, 48, 1); /* bIsFramePackage */

    int rc = g_api.InitializeVideoDecoder(d->dec, &sinfo, &vcfg);
    if (rc != 0) {
        if (err && err_sz) snprintf(err, err_sz, "InitializeVideoDecoder rc=%d", rc);
        cedar_dec_close(d);
        return NULL;
    }
    fprintf(stderr, "[HW:Cedar] opened codec=%d src=%dx%d fps=%d sd=%d\n",
            codec_id, src_w, src_h, fps, scale_ratio);
    return d;
}

void cedar_dec_close(CedarDec *d) {
    if (!d) return;
    if (d->dec) {
        g_api.DestroyVideoDecoder(d->dec);
        d->dec = NULL;
    }
    if (d->mem_opened && d->memops && d->memops->close) {
        d->memops->close();
        d->mem_opened = 0;
    }
    free(d);
}

int cedar_dec_submit(CedarDec *d, const uint8_t *data, size_t len, int64_t pts_us) {
    if (!d || !d->dec || !data || len == 0 || len > (size_t)0x3FFFFFFF) return -1;
    char *buf = NULL, *ring = NULL;
    int buf_sz = 0, ring_sz = 0;
    int rc = g_api.RequestVideoStreamBuffer(d->dec, (int)len, &buf, &buf_sz, &ring, &ring_sz, 0);
    if (rc != 0 || !buf || (buf_sz + ring_sz) < (int)len) {
        return CDC_RES_NO_FBUF; /* caller should drain decoder and retry */
    }
    size_t first = ((size_t)buf_sz < len) ? (size_t)buf_sz : len;
    memcpy(buf, data, first);
    if (len > first && ring && ring_sz > 0) {
        memcpy(ring, data + first, len - first);
    }
    if (d->memops && d->memops->flush_cache) {
        d->memops->flush_cache(buf, (int)first);
        if (len > first && ring) d->memops->flush_cache(ring, (int)(len - first));
    }

    CdcVideoStreamDataInfo info;
    memset(&info, 0, sizeof(info));
    wr_ptr(info.raw, 0, buf);
    wr_i32(info.raw, 8, (int32_t)len);
    wr_i64(info.raw, 16, pts_us);
    wr_i32(info.raw, 32, 1); /* bIsFirstPart */
    wr_i32(info.raw, 36, 1); /* bIsLastPart */
    wr_i32(info.raw, 48, 1); /* bValid */
    return g_api.SubmitVideoStreamData(d->dec, &info, 0);
}

int cedar_dec_decode(CedarDec *d, int eos) {
    if (!d || !d->dec) return CDC_RES_UNSUPPORTED;
    return g_api.DecodeVideoStream(d->dec, eos ? 1 : 0, 0, 0, 0);
}

int cedar_dec_request_pic(CedarDec *d, CedarFrame *out) {
    if (!d || !d->dec || !out) return 0;
    uint8_t *pic = (uint8_t *)g_api.RequestPicture(d->dec, 0);
    if (!pic) return 0;
    memset(out, 0, sizeof(*out));
    out->handle   = pic;
    out->pix_fmt  = rd_i32(pic, 8);
    out->width    = rd_i32(pic, 12);
    out->height   = rd_i32(pic, 16);
    out->stride   = rd_i32(pic, 20);
    out->top      = rd_i32(pic, 24);
    out->left     = rd_i32(pic, 28);
    out->bottom   = rd_i32(pic, 32);
    out->right    = rd_i32(pic, 36);
    out->pts_us   = rd_i64(pic, 64);
    out->p0       = (const uint8_t *)rd_ptr(pic, 80);
    out->p1       = (const uint8_t *)rd_ptr(pic, 88);
    out->p2       = (const uint8_t *)rd_ptr(pic, 96);
    out->is_10bit = rd_i32(pic, 228);

    if (!d->logged_pic) {
        d->logged_pic = 1;
        fprintf(stderr, "[HW:Cedar] pic fmt=%d %dx%d stride=%d crop=(%d,%d)-(%d,%d) 10bit=%d p1=%p p2=%p\n",
                out->pix_fmt, out->width, out->height, out->stride,
                out->left, out->top, out->right, out->bottom, out->is_10bit,
                (const void *)out->p1, (const void *)out->p2);
    }
    return 1;
}

void cedar_dec_flush_pic_cache(CedarDec *d, const CedarFrame *fr) {
    if (!d || !fr || !d->memops || !d->memops->flush_cache || !fr->p0) return;
    int st = (fr->stride >= fr->width) ? fr->stride : fr->width;
    if (st <= 0 || fr->height <= 0) return;
    int ysz = st * fr->height;
    d->memops->flush_cache((void *)fr->p0, ysz);
    if (fr->p1) {
        int csz = (st / 2) * ((fr->height + 1) / 2);
        if (fr->p2) {
            d->memops->flush_cache((void *)fr->p1, csz);
            d->memops->flush_cache((void *)fr->p2, csz);
        } else {
            d->memops->flush_cache((void *)fr->p1, csz * 2);
        }
    }
}

void cedar_dec_return_pic(CedarDec *d, const CedarFrame *fr) {
    if (!d || !d->dec || !fr || !fr->handle) return;
    (void)g_api.ReturnPicture(d->dec, fr->handle);
}

int cedar_dec_valid_pics(CedarDec *d) {
    if (!d || !d->dec || !g_api.ValidPictureNum) return 0;
    return g_api.ValidPictureNum(d->dec, 0);
}

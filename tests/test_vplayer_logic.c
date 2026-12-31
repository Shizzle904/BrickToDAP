#define _POSIX_C_SOURCE 200809L

#include "vplayer_err.h"
#include "cedar_dec.h"
#include "ts_demux.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void test_ffmpeg_err_parser(void) {
    char out[160];

    vplayer_parse_ffmpeg_err_text(
        "[hls] Server returned 500 Internal Server Error\n"
        "http://host/seg.ts: Error opening input files\n",
        out, sizeof(out));
    assert(strstr(out, "500") != NULL);

    vplayer_parse_ffmpeg_err_text(
        "HTTP error 401 Unauthorized\nError opening input files\n",
        out, sizeof(out));
    assert(strstr(out, "401") != NULL);

    vplayer_parse_ffmpeg_err_text(
        "Server returned 404 Not Found\n",
        out, sizeof(out));
    assert(strstr(out, "404") != NULL);

    vplayer_parse_ffmpeg_err_text(
        "Server returned 400 Bad Request\n",
        out, sizeof(out));
    assert(strstr(out, "400") != NULL);

    vplayer_parse_ffmpeg_err_text(
        "tcp: Connection refused\n",
        out, sizeof(out));
    assert(strlen(out) > 0);

    vplayer_parse_ffmpeg_err_text("", out, sizeof(out));
    assert(out[0] == '\0');
    printf("[PASS] test_ffmpeg_err_parser\n");
}

static void test_av_pll_and_seek_sync(void) {
    CedarAvPll pll;
    memset(&pll, 0, sizeof(pll));
    double err = 0.0;

    double c0 = cedar_av_pll_step(&pll, 10.0, 100.0, 0, &err);
    assert(fabs(c0 - 10.0) < 1e-6);

    /* Normal step with slight positive jitter converges smoothly */
    double c1 = cedar_av_pll_step(&pll, 10.10, 100.05, 0, &err);
    assert(c1 > 10.04 && c1 < 10.10);

    /* Paused keeps clock frozen */
    double c2 = cedar_av_pll_step(&pll, 10.10, 101.05, 1, &err);
    assert(fabs(c2 - c1) < 1e-6);

    /* Seek PTS sync: drops GOP pre-roll before seek_sec */
    int base_set = 0, drop = 1;
    int64_t base_us = 0;
    double rel = 0.0;
    assert(cedar_hw_sync_pts(9500000LL, 10.0, &base_set, &base_us, &drop, &rel) == 1);
    assert(cedar_hw_sync_pts(10000000LL, 10.0, &base_set, &base_us, &drop, &rel) == 0);
    assert(fabs(rel - 0.0) < 0.01);
    assert(cedar_hw_sync_pts(10500000LL, 10.0, &base_set, &base_us, &drop, &rel) == 0);
    assert(fabs(rel - 0.5) < 0.01);
    printf("[PASS] test_av_pll_and_seek_sync\n");
}

typedef struct {
    int     au_count;
    size_t  last_len;
    int64_t last_pts;
} AuSink;

static void on_au(const uint8_t *data, size_t len, int64_t pts_us, void *ud) {
    (void)data;
    AuSink *s = (AuSink *)ud;
    s->au_count++;
    s->last_len = len;
    s->last_pts = pts_us;
}

static void encode_pts90k(uint8_t out[5], uint64_t pts) {
    out[0] = (uint8_t)(0x21u | (((pts >> 30) & 0x07u) << 1));
    out[1] = (uint8_t)((pts >> 22) & 0xFFu);
    out[2] = (uint8_t)(0x01u | (((pts >> 15) & 0x7Fu) << 1));
    out[3] = (uint8_t)((pts >> 7) & 0xFFu);
    out[4] = (uint8_t)(0x01u | ((pts & 0x7Fu) << 1));
}

static void test_ts_demux_pat_pmt_pes(void) {
    TsDemux d;
    AuSink sink = {0};
    ts_demux_init(&d, on_au, &sink);

    /* 1. PAT packet: program 1 -> PMT PID 0x0100 */
    uint8_t pat[TS_PACKET_SIZE];
    memset(pat, 0xFF, sizeof(pat));
    pat[0] = 0x47; pat[1] = 0x40; pat[2] = 0x00; pat[3] = 0x10;
    pat[4] = 0x00; /* pointer field */
    pat[5] = 0x00; /* table_id PAT */
    pat[6] = 0xB0; pat[7] = 0x0D; /* section_length = 13 */
    pat[8] = 0x00; pat[9] = 0x01;
    pat[10] = 0xC1; pat[11] = 0x00; pat[12] = 0x00;
    pat[13] = 0x00; pat[14] = 0x01; /* program_number = 1 */
    pat[15] = 0xE1; pat[16] = 0x00; /* PMT PID = 0x0100 */
    ts_demux_feed(&d, pat, sizeof(pat));
    assert(d.pmt_pid == 0x0100);

    /* 2. PMT packet: H.264 (0x1B) on PID 0x0101 */
    uint8_t pmt[TS_PACKET_SIZE];
    memset(pmt, 0xFF, sizeof(pmt));
    pmt[0] = 0x47; pmt[1] = 0x41; pmt[2] = 0x00; pmt[3] = 0x10;
    pmt[4] = 0x00; /* pointer */
    pmt[5] = 0x02; /* table_id PMT */
    pmt[6] = 0xB0; pmt[7] = 0x12; /* section_length = 18 */
    pmt[8] = 0x00; pmt[9] = 0x01;
    pmt[10] = 0xC1; pmt[11] = 0x00; pmt[12] = 0x00;
    pmt[13] = 0xE1; pmt[14] = 0x01; /* PCR PID */
    pmt[15] = 0xF0; pmt[16] = 0x00; /* program_info_length = 0 */
    pmt[17] = 0x1B;                 /* H.264 */
    pmt[18] = 0xE1; pmt[19] = 0x01; /* video PID 0x0101 */
    pmt[20] = 0xF0; pmt[21] = 0x00; /* ES_info_length = 0 */
    ts_demux_feed(&d, pmt, sizeof(pmt));
    assert(d.video_pid == 0x0101 && d.video_stream_type == 0x1B);

    /* 3. Garbage + truncated prefix + valid video PES packet (PTS = 90000 = 1.0s) */
    uint8_t junk[5] = { 0x00, 0x11, 0x22, 0x33, 0x44 };
    ts_demux_feed(&d, junk, sizeof(junk));

    uint8_t pes[TS_PACKET_SIZE];
    memset(pes, 0x00, sizeof(pes));
    pes[0] = 0x47; pes[1] = 0x41; pes[2] = 0x01; pes[3] = 0x10;
    pes[4] = 0x00; pes[5] = 0x00; pes[6] = 0x01; pes[7] = 0xE0; /* video PES */
    pes[8] = 0x00; pes[9] = 0x00;
    pes[10] = 0x80; pes[11] = 0x80; pes[12] = 0x05;
    encode_pts90k(&pes[13], 90000ULL);
    pes[18] = 0x00; pes[19] = 0x00; pes[20] = 0x00; pes[21] = 0x01; pes[22] = 0x65;
    /* Feed split across two calls */
    ts_demux_feed(&d, pes, 50);
    ts_demux_feed(&d, pes + 50, sizeof(pes) - 50);
    ts_demux_flush(&d);
    assert(sink.au_count == 1);
    assert(sink.last_pts == 1000000LL);
    assert(sink.last_len > 0);

    ts_demux_free(&d);
    printf("[PASS] test_ts_demux_pat_pmt_pes\n");
}

int main(void) {
    test_ffmpeg_err_parser();
    test_av_pll_and_seek_sync();
    test_ts_demux_pat_pmt_pes();
    printf("ALL test_vplayer_logic TESTS PASSED\n");
    return 0;
}

#define _POSIX_C_SOURCE 200809L
#include "http.h"
#include "jellyfin.h"
#include "cedar_dec.h"
#include "ts_demux.h"
#include "cache_mgr.h"
#include "vplayer_err.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

static int abort_after_4k_cb(uint64_t downloaded, uint64_t total, void *ud) {
    (void)total;
    uint64_t *seen = (uint64_t *)ud;
    if (downloaded > *seen) *seen = downloaded;
    return (downloaded >= 4096) ? 1 : 0;
}

static void test_unit(void) {
    char enc[128];
    http_url_encode("hello world/测试", enc, sizeof(enc));
    assert(strcmp(enc, "hello%20world%2F%E6%B5%8B%E8%AF%95") == 0);

    JfConfig cfg;
    JfSession sess;
    jf_config_init_defaults(&cfg);
    jf_session_init(&sess);
    snprintf(cfg.server, sizeof(cfg.server), "http://example.invalid:8096");
    snprintf(sess.token, sizeof(sess.token), "tok123");

    JfItem item;
    memset(&item, 0, sizeof(item));
    snprintf(item.id, sizeof(item.id), "item1");
    snprintf(item.media_source_id, sizeof(item.media_source_id), "ms1");
    item.sub_count = 2;
    item.subs[0].index = 0;
    snprintf(item.subs[0].lang, sizeof(item.subs[0].lang), "eng");
    item.subs[1].index = 1;
    snprintf(item.subs[1].lang, sizeof(item.subs[1].lang), "zho");
    snprintf(item.subs[1].title, sizeof(item.subs[1].title), "Chinese ASS");

    assert(jf_pick_default_sub(&item, "zho") == 1);

    char url[1024];
    jf_build_stream_url(&cfg, &sess, &item, 3, 1, JF_QUAL_540P, 120.0, "ps-unit-1", url, sizeof(url));
    assert(strstr(url, "/Videos/item1/main.m3u8?") != NULL);
    assert(strstr(url, "SegmentContainer=ts") != NULL);
    assert(strstr(url, "DeviceId=") != NULL);
    assert(strstr(url, "PlaySessionId=ps-unit-1") != NULL);
    assert(strstr(url, "MaxWidth=960&MaxHeight=540") != NULL);
    assert(strstr(url, "StartTimeTicks=") == NULL);
    assert(strstr(url, "AudioStreamIndex=3") != NULL);
    assert(strstr(url, "SubtitleStreamIndex=1&SubtitleMethod=Encode") != NULL);
    assert(strstr(url, "api_key=tok123") != NULL);

    char dl_url[1024];
    jf_build_download_url(&cfg, &sess, &item, 3, 1, JF_QUAL_540P, JF_DL_TRANSCODE, dl_url, sizeof(dl_url));
    assert(strstr(dl_url, "/Videos/item1/stream.mp4?Static=false") != NULL);

    JfItem low_br;
    memset(&low_br, 0, sizeof(low_br));
    snprintf(low_br.id, sizeof(low_br.id), "lowbr1");
    snprintf(low_br.media_source_id, sizeof(low_br.media_source_id), "lowms1");
    low_br.duration_sec = 1440.0;
    low_br.size_bytes = 150ULL * 1024ULL * 1024ULL; /* ~873 kbps total */
    low_br.bitrate = 850000;
    int eff_vb = 0, eff_ab = 0;
    jf_effective_transcode_bitrates(&low_br, JF_QUAL_720P, &eff_vb, &eff_ab);
    assert(eff_vb + eff_ab < 850000);
    assert(eff_vb >= 200000);
    jf_build_download_url(&cfg, &sess, &low_br, 0, -1, JF_QUAL_720P, JF_DL_TRANSCODE, dl_url, sizeof(dl_url));
    char exp_vb[64];
    snprintf(exp_vb, sizeof(exp_vb), "VideoBitRate=%d", eff_vb);
    assert(strstr(dl_url, exp_vb) != NULL);

    jf_build_download_url_ex(&cfg, &sess, &low_br, 0, -1, JF_QUAL_720P, JF_DL_TRANSCODE,
                             "dl-unit-99", dl_url, sizeof(dl_url));
    assert(strstr(dl_url, "PlaySessionId=dl-unit-99") != NULL);
    assert(strstr(dl_url, exp_vb) != NULL);

    /* audio_delay_ms clamping */
    assert(jf_clamp_audio_delay_ms(-500) == -300);
    assert(jf_clamp_audio_delay_ms(-300) == -300);
    assert(jf_clamp_audio_delay_ms(-125) == -125);
    assert(jf_clamp_audio_delay_ms(0) == 0);
    assert(jf_clamp_audio_delay_ms(75) == 0);

    /* URL redaction */
    char red[512];
    jf_redact_url("http://user:secretpass@jf.local:8096/Videos/1/stream?api_key=abc123&Static=true&token=xyz",
                  red, sizeof(red));
    assert(strstr(red, "secretpass") == NULL);
    assert(strstr(red, "abc123") == NULL);
    assert(strstr(red, "xyz") == NULL);
    assert(strstr(red, "api_key=***") != NULL);
    assert(strstr(red, "token=***") != NULL);
    assert(strstr(red, "Static=true") != NULL);

    /* App settings roundtrip */
    {
        const char *tmp_app = ".test_jf_app.cfg";
        JfAppSettings s1, s2;
        jf_app_settings_init(&s1);
        s1.quality = JF_QUAL_720P;
        s1.download_mode = JF_DL_DIRECT;
        s1.sort_mode = JF_SORT_RATING;
        s1.scale_mode = 2;
        s1.audio_delay_ms = -150;
        s1.theme_override = 1;
        snprintf(s1.shader, sizeof(s1.shader), "zfast-crt.glslp");
        assert(jf_save_app_cfg(tmp_app, &s1) == 0);
        assert(jf_load_app_cfg(tmp_app, &s2) == 0);
        assert(s2.quality == JF_QUAL_720P);
        assert(s2.download_mode == JF_DL_DIRECT);
        assert(s2.sort_mode == JF_SORT_RATING);
        assert(s2.scale_mode == 2);
        assert(s2.audio_delay_ms == -150);
        assert(s2.theme_override == 1);
        assert(strcmp(s2.shader, "zfast-crt.glslp") == 0);

        /* Clamping out-of-range persisted delay */
        FILE *cf = fopen(tmp_app, "a");
        assert(cf != NULL);
        fprintf(cf, "audio_delay_ms=-999\n");
        fclose(cf);
        assert(jf_load_app_cfg(tmp_app, &s2) == 0);
        assert(s2.audio_delay_ms == -300);
        remove(tmp_app);
    }

    /* Config.ini roundtrip */
    {
        const char *tmp_cfg = ".test_jf_config.ini";
        JfConfig c1, c2;
        jf_config_init_defaults(&c1);
        snprintf(c1.server, sizeof(c1.server), "http://192.168.1.5:8096/");
        snprintf(c1.username, sizeof(c1.username), "alice");
        snprintf(c1.password, sizeof(c1.password), "pw123");
        c1.quality = JF_QUAL_480P;
        c1.download_mode = JF_DL_DIRECT;
        snprintf(c1.sub_lang, sizeof(c1.sub_lang), "eng");
        assert(jf_save_config(tmp_cfg, &c1) == 0);
        assert(jf_load_config(tmp_cfg, &c2) == 0);
        assert(strcmp(c2.server, "http://192.168.1.5:8096") == 0);
        assert(strcmp(c2.username, "alice") == 0);
        assert(strcmp(c2.password, "pw123") == 0);
        assert(c2.quality == JF_QUAL_480P);
        assert(c2.download_mode == JF_DL_DIRECT);
        assert(strcmp(c2.sub_lang, "eng") == 0);
        remove(tmp_cfg);
    }

    /* CA cert resolver smoke test */
    {
        char ca[256];
        (void)http_resolve_cacert(ca, sizeof(ca));
    }

    /* ffmpeg stderr diagnostic parsing */
    {
        char msg[160];
        vplayer_parse_ffmpeg_err_text(
            "Server returned 500 Internal Server Error\n"
            "http://example.invalid/main.m3u8: Error opening input files: Server returned 500\n",
            msg, sizeof(msg));
        assert(strstr(msg, "500") != NULL && strstr(msg, "转码失败") != NULL);
        vplayer_parse_ffmpeg_err_text("HTTP error 401 Unauthorized\nError opening input files\n", msg, sizeof(msg));
        assert(strstr(msg, "401") != NULL);
        vplayer_parse_ffmpeg_err_text("HTTP error 404 Not Found\nError opening input files\n", msg, sizeof(msg));
        assert(strstr(msg, "404") != NULL);
        vplayer_parse_ffmpeg_err_text("tcp://x: Connection refused\nError opening input files\n", msg, sizeof(msg));
        assert(strstr(msg, "网络不可达") != NULL);
        vplayer_parse_ffmpeg_err_text("Operation timed out\nError opening input files\n", msg, sizeof(msg));
        assert(strstr(msg, "超时") != NULL);
        vplayer_parse_ffmpeg_err_text("Some custom demux warning\nError opening input files\n", msg, sizeof(msg));
        assert(strstr(msg, "custom demux warning") != NULL);
    }

    /* Multi-server config roundtrip, dedupe, and cycle */
    {
        const char *tmp_ms = ".test_jf_multi.ini";
        JfConfig mc1, mc2;
        jf_config_init_defaults(&mc1);
        assert(jf_config_add_server(&mc1, "http://srv-a.local:8096/") == 0);
        assert(jf_config_add_server(&mc1, "http://srv-b.local:8096") == 1);
        assert(jf_config_add_server(&mc1, "http://SRV-A.local:8096") == 0); /* dedupe */
        assert(jf_config_add_server(&mc1, "http://srv-c.local:8096") == 2);
        assert(mc1.server_count == 3);
        assert(jf_config_select_server(&mc1, 1) == 1);
        assert(strcmp(mc1.server, "http://srv-b.local:8096") == 0);
        assert(jf_save_config(tmp_ms, &mc1) == 0);
        assert(jf_load_config(tmp_ms, &mc2) == 0);
        assert(mc2.server_count == 3);
        assert(strcmp(mc2.server, "http://srv-b.local:8096") == 0);
        assert(jf_config_cycle_server(&mc2, 1) == 1);
        assert(strcmp(mc2.server, "http://srv-a.local:8096") == 0);
        remove(tmp_ms);
    }

    /* Cache manager stats & cleanup */
    {
        char root[] = "/tmp/test_jf_cache_XXXXXX";
        assert(mkdtemp(root) != NULL);
        char pdir[256], ddir[256], sdir[256], p1[320], pt[320], v1[320], meta[320], dp[320];
        snprintf(pdir, sizeof(pdir), "%s/posters", root);
        snprintf(ddir, sizeof(ddir), "%s/downloads", root);
        snprintf(sdir, sizeof(sdir), "%s/downloads/JF_item1", root);
        assert(mkdir(pdir, 0755) == 0 && mkdir(ddir, 0755) == 0 && mkdir(sdir, 0755) == 0);
        snprintf(p1, sizeof(p1), "%s/a.img", pdir);
        snprintf(pt, sizeof(pt), "%s/b.img.tmp.1", pdir);
        snprintf(v1, sizeof(v1), "%s/video.mp4", sdir);
        snprintf(meta, sizeof(meta), "%s/meta.json", sdir);
        snprintf(dp, sizeof(dp), "%s/video.mp4.part", sdir);

        FILE *f;
        f = fopen(p1, "wb"); assert(f); fwrite("1234567890", 1, 10, f); fclose(f);
        f = fopen(pt, "wb"); assert(f); fwrite("12345", 1, 5, f); fclose(f);
        f = fopen(v1, "wb"); assert(f); fwrite("0123456789abcdef", 1, 16, f); fclose(f);
        f = fopen(meta, "wb"); assert(f); fwrite("{}", 1, 2, f); fclose(f);
        f = fopen(dp, "wb"); assert(f); fwrite("partdata", 1, 8, f); fclose(f);

        JfCacheStats st;
        jf_cache_scan_stats(pdir, ddir, &st);
        assert(st.poster_files == 1 && st.poster_bytes == 10);
        assert(st.offline_files == 2 && st.offline_bytes == 18);
        assert(st.temp_files == 2 && st.temp_bytes == 13);

        uint64_t freed = 0;
        assert(jf_cache_clear_temps(ddir, &freed) == 1 && freed == 8);
        assert(access(dp, F_OK) != 0);
        assert(access(v1, F_OK) == 0 && access(meta, F_OK) == 0);
        assert(access(sdir, F_OK) == 0);

        freed = 0;
        assert(jf_cache_clear_posters(pdir, &freed) == 2 && freed == 15);
        assert(access(p1, F_OK) != 0 && access(pt, F_OK) != 0 && access(pdir, F_OK) == 0);

        char fsz[32];
        jf_cache_fmt_size(0, fsz, sizeof(fsz)); assert(strcmp(fsz, "0 B") == 0);
        jf_cache_fmt_size(1536, fsz, sizeof(fsz)); assert(strcmp(fsz, "1.5 KB") == 0);
        jf_cache_fmt_size(2ULL * 1024ULL * 1024ULL, fsz, sizeof(fsz)); assert(strcmp(fsz, "2.0 MB") == 0);

        unlink(v1); unlink(meta); rmdir(sdir); rmdir(ddir); rmdir(pdir); rmdir(root);
    }

    printf("[PASS] unit tests\n");
}

static int jf_read_hdr_req(int fd, char *buf, size_t cap) {
    size_t len = 0;
    while (len + 1 < cap) {
        ssize_t n = recv(fd, buf + len, cap - 1 - len, 0);
        if (n <= 0) return -1;
        len += (size_t)n;
        buf[len] = '\0';
        if (strstr(buf, "\r\n\r\n")) return (int)len;
    }
    return -1;
}

static struct {
    int lfd_a, lfd_b, port_a, port_b;
    int accepts_a;
    int saw_auth_on_b;
    int saw_auth_back_on_a;
    uint8_t gz_buf[256];
    size_t gz_len;
} g_jfhttp;

static void *jf_srv_b(void *arg) {
    (void)arg;
    struct sockaddr_in ca;
    socklen_t cl = sizeof(ca);
    int fd = accept(g_jfhttp.lfd_b, (struct sockaddr *)&ca, &cl);
    if (fd >= 0) {
        char req[2048];
        if (jf_read_hdr_req(fd, req, sizeof(req)) > 0) {
            if (strstr(req, "Authorization:") != NULL || strstr(req, "X-MediaBrowser-Token:") != NULL) {
                g_jfhttp.saw_auth_on_b = 1;
            }
            char resp[512];
            int rn = snprintf(resp, sizeof(resp),
                              "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%d/back\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n",
                              g_jfhttp.port_a);
            (void)send(fd, resp, (size_t)rn, MSG_NOSIGNAL);
        }
        close(fd);
    }
    return NULL;
}

static void *jf_srv_a(void *arg) {
    (void)arg;
    for (;;) {
        struct sockaddr_in ca;
        socklen_t cl = sizeof(ca);
        int fd = accept(g_jfhttp.lfd_a, (struct sockaddr *)&ca, &cl);
        if (fd < 0) break;
        g_jfhttp.accepts_a++;
        for (;;) {
            char req[2048];
            if (jf_read_hdr_req(fd, req, sizeof(req)) <= 0) break;
            if (strncmp(req, "GET /ka1 ", 9) == 0) {
                const char *r = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: keep-alive\r\n\r\n3\r\none\r\n0\r\n\r\n";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
            } else if (strncmp(req, "GET /ka2 ", 9) == 0) {
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\ntwo";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /gz ", 8) == 0) {
                char hdr[256];
                int hn = snprintf(hdr, sizeof(hdr),
                                  "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                                  g_jfhttp.gz_len);
                (void)send(fd, hdr, (size_t)hn, MSG_NOSIGNAL);
                (void)send(fd, g_jfhttp.gz_buf, g_jfhttp.gz_len, MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /redir-a ", 13) == 0) {
                char resp[512];
                int rn = snprintf(resp, sizeof(resp),
                                  "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%d/bounce\r\n"
                                  "Content-Length: 0\r\nConnection: close\r\n\r\n",
                                  g_jfhttp.port_b);
                (void)send(fd, resp, (size_t)rn, MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /back ", 10) == 0) {
                if (strstr(req, "Authorization: Bearer tok-jf") != NULL) g_jfhttp.saw_auth_back_on_a = 1;
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nback";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            } else {
                const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            }
        }
        close(fd);
    }
    return NULL;
}

static void test_http_loopback(void) {
    memset(&g_jfhttp, 0, sizeof(g_jfhttp));
    g_jfhttp.lfd_a = socket(AF_INET, SOCK_STREAM, 0);
    g_jfhttp.lfd_b = socket(AF_INET, SOCK_STREAM, 0);
    assert(g_jfhttp.lfd_a >= 0 && g_jfhttp.lfd_b >= 0);
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(g_jfhttp.lfd_a, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(g_jfhttp.lfd_a, 8) == 0);
    assert(bind(g_jfhttp.lfd_b, (struct sockaddr *)&sa, sizeof(sa)) == 0 && listen(g_jfhttp.lfd_b, 8) == 0);
    socklen_t alen = sizeof(sa);
    getsockname(g_jfhttp.lfd_a, (struct sockaddr *)&sa, &alen);
    g_jfhttp.port_a = ntohs(sa.sin_port);
    alen = sizeof(sa);
    getsockname(g_jfhttp.lfd_b, (struct sockaddr *)&sa, &alen);
    g_jfhttp.port_b = ntohs(sa.sin_port);

    const char *plain = "hello-gzip-jellyfin-payload";
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    assert(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    zs.next_in = (Bytef *)plain;
    zs.avail_in = (uInt)strlen(plain);
    zs.next_out = g_jfhttp.gz_buf;
    zs.avail_out = (uInt)sizeof(g_jfhttp.gz_buf);
    assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    g_jfhttp.gz_len = (size_t)zs.total_out;
    deflateEnd(&zs);

    pthread_t ta, tb;
    pthread_create(&ta, NULL, jf_srv_a, NULL);
    pthread_create(&tb, NULL, jf_srv_b, NULL);

    char url[256];
    HttpResponse resp;

    /* Chunked Keep-Alive reuse */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/ka1", g_jfhttp.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0 && resp.status == 200 && strcmp((char *)resp.body, "one") == 0);
    http_response_free(&resp);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/ka2", g_jfhttp.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0 && resp.status == 200 && strcmp((char *)resp.body, "two") == 0);
    http_response_free(&resp);
    assert(g_jfhttp.accepts_a == 1);

    /* gzip decompression */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/gz", g_jfhttp.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0 && resp.status == 200 && strcmp((char *)resp.body, plain) == 0);
    http_response_free(&resp);

    /* Cross-origin redirect A -> B -> A strips on B, restores on A */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/redir-a", g_jfhttp.port_a);
    assert(http_request("GET", url, "tok-jf", NULL, NULL, &resp) == 0 && resp.status == 200 && strcmp((char *)resp.body, "back") == 0);
    http_response_free(&resp);
    assert(!g_jfhttp.saw_auth_on_b && g_jfhttp.saw_auth_back_on_a);

    shutdown(g_jfhttp.lfd_a, SHUT_RDWR);
    close(g_jfhttp.lfd_a);
    shutdown(g_jfhttp.lfd_b, SHUT_RDWR);
    close(g_jfhttp.lfd_b);
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
}

static void write_pts90k(uint8_t *dst, uint64_t pts) {
    dst[0] = (uint8_t)(0x21u | (((pts >> 30) & 0x07u) << 1));
    dst[1] = (uint8_t)((pts >> 22) & 0xFFu);
    dst[2] = (uint8_t)(0x01u | (((pts >> 15) & 0x7Fu) << 1));
    dst[3] = (uint8_t)((pts >> 7) & 0xFFu);
    dst[4] = (uint8_t)(0x01u | ((pts & 0x7Fu) << 1));
}

typedef struct {
    int     count;
    int64_t pts[8];
    size_t  len[8];
    uint8_t data[8][64];
} TsTestCap;

static void ts_test_cb(const uint8_t *data, size_t len, int64_t pts_us, void *ud) {
    TsTestCap *c = (TsTestCap *)ud;
    if (c->count < 8) {
        c->pts[c->count] = pts_us;
        c->len[c->count] = len;
        if (len <= 64) memcpy(c->data[c->count], data, len);
    }
    c->count++;
}

static void make_ts_pkt(uint8_t pkt[188], uint16_t pid, int pusi, const uint8_t *pay, size_t plen) {
    memset(pkt, 0xFF, 188);
    pkt[0] = 0x47;
    pkt[1] = (uint8_t)((pusi ? 0x40u : 0x00u) | ((pid >> 8) & 0x1Fu));
    pkt[2] = (uint8_t)(pid & 0xFFu);
    if (plen <= 183) {
        size_t pad = 183 - plen;
        pkt[3] = 0x30;
        pkt[4] = (uint8_t)pad;
        if (pad > 0) memset(pkt + 5, 0xFF, pad);
        if (plen > 0) memcpy(pkt + 5 + pad, pay, plen);
    } else {
        pkt[3] = 0x10;
        memcpy(pkt + 4, pay, 184);
    }
}

static void test_cedar_and_ts(void) {
    /* 1. hw_decode config roundtrip */
    {
        const char *tmp = ".test_jf_hw.cfg";
        JfAppSettings s1, s2;
        jf_app_settings_init(&s1);
        assert(s1.hw_decode == 0);
        s1.hw_decode = 1;
        assert(jf_save_app_cfg(tmp, &s1) == 0);
        assert(jf_load_app_cfg(tmp, &s2) == 0);
        assert(s2.hw_decode == 1);
        s1.hw_decode = 0;
        assert(jf_save_app_cfg(tmp, &s1) == 0);
        assert(jf_load_app_cfg(tmp, &s2) == 0);
        assert(s2.hw_decode == 0);
        remove(tmp);
    }

    /* 2. cedar_select_policy matrix */
    {
        CedarPolicy p;
        CedarVideoMeta m = { "h264", "High", "yuv420p", "SDR", 8, 1920, 1080 };
        cedar_select_policy(&m, 0, 0, 1, &p);
        assert(p.use_hw == 1 && p.codec_id == CDC_CODEC_H264 && p.scale_ratio == 1);

        m.width = 3840; m.height = 2160;
        cedar_select_policy(&m, 0, 0, 1, &p);
        assert(p.use_hw == 1 && p.scale_ratio == 2);

        m.width = 854; m.height = 480;
        cedar_select_policy(&m, 0, 0, 1, &p);
        assert(p.use_hw == 1 && p.scale_ratio == 0);

        m.profile = "High 10"; m.bit_depth = 10;
        cedar_select_policy(&m, 0, 0, 1, &p);
        assert(p.use_hw == 0);

        m.profile = "High"; m.bit_depth = 8; m.pix_fmt = "yuv422p";
        cedar_select_policy(&m, 0, 0, 1, &p);
        assert(p.use_hw == 0);

        CedarVideoMeta hevc = { "hevc", "Main", "yuv420p", "SDR", 8, 1920, 1080 };
        cedar_select_policy(&hevc, 0, 0, 1, &p);
        assert(p.use_hw == 1 && p.codec_id == CDC_CODEC_H265 && p.scale_ratio == 1);

        hevc.profile = "Main 10"; hevc.bit_depth = 10;
        cedar_select_policy(&hevc, 0, 0, 1, &p);
        assert(p.use_hw == 0);

        hevc.profile = "Main"; hevc.bit_depth = 8; hevc.video_range = "HDR10";
        cedar_select_policy(&hevc, 0, 0, 1, &p);
        assert(p.use_hw == 0);

        CedarVideoMeta av1 = { "av1", "Main", "yuv420p", "SDR", 8, 1920, 1080 };
        cedar_select_policy(&av1, 0, 0, 1, &p);
        assert(p.use_hw == 0);

        CedarVideoMeta miss = { "", "", "", "", 0, 1920, 1080 };
        cedar_select_policy(&miss, 0, 0, 1, &p);
        assert(p.use_hw == 0);
        cedar_select_policy(&miss, 1, 0, 1, &p); /* HLS always H.264 */
        assert(p.use_hw == 1 && p.codec_id == CDC_CODEC_H264);

        cedar_select_policy(&m, 1, 1, 1, &p); /* sw_only */
        assert(p.use_hw == 0);
        cedar_select_policy(&m, 1, 0, 0, &p); /* hw_avail=0 */
        assert(p.use_hw == 0);
    }

    /* 3. ts_demux: PAT + PMT + adaptation + PTS 33-bit wrap + long (>32B) PES header */
    {
        uint8_t stream[188 * 5];
        uint8_t pat[17] = { 0, 0x00, 0xB0, 0x0D, 0, 1, 0xC1, 0, 0, 0, 1, 0xE1, 0x00, 0, 0, 0, 0 };
        make_ts_pkt(stream + 0 * 188, 0x0000, 1, pat, sizeof(pat));

        uint8_t pmt[22] = { 0, 0x02, 0xB0, 0x12, 0, 1, 0xC1, 0, 0, 0xE1, 0x01, 0xF0, 0,
                            0x1B, 0xE1, 0x01, 0xF0, 0, 0, 0, 0, 0 };
        make_ts_pkt(stream + 1 * 188, 0x0100, 1, pmt, sizeof(pmt));

        uint8_t pes1[9 + 30 + 6]; /* 39-byte header (>32B) + 6-byte AU */
        memset(pes1, 0xAA, sizeof(pes1));
        pes1[0] = 0; pes1[1] = 0; pes1[2] = 1; pes1[3] = 0xE0;
        pes1[4] = 0; pes1[5] = 0; pes1[6] = 0x80; pes1[7] = 0x80; pes1[8] = 30;
        write_pts90k(pes1 + 9, (1ULL << 33) - 9000ULL);
        memcpy(pes1 + 39, "\x00\x00\x00\x01\x67\x42", 6);
        make_ts_pkt(stream + 2 * 188, 0x0101, 1, pes1, 20);      /* split inside long header */
        make_ts_pkt(stream + 3 * 188, 0x0101, 0, pes1 + 20, 25); /* remainder + AU */

        uint8_t pes2[9 + 5 + 4];
        pes2[0] = 0; pes2[1] = 0; pes2[2] = 1; pes2[3] = 0xE0;
        pes2[4] = 0; pes2[5] = 0; pes2[6] = 0x80; pes2[7] = 0x80; pes2[8] = 5;
        write_pts90k(pes2 + 9, 9000ULL); /* wrapped past 2^33 by 18000 ticks = 200 ms */
        memcpy(pes2 + 14, "\x00\x00\x01\x65", 4);
        make_ts_pkt(stream + 4 * 188, 0x0101, 1, pes2, sizeof(pes2));

        TsTestCap cap;
        memset(&cap, 0, sizeof(cap));
        TsDemux d;
        ts_demux_init(&d, ts_test_cb, &cap);
        ts_demux_feed(&d, stream, sizeof(stream));
        ts_demux_flush(&d);
        ts_demux_free(&d);

        assert(d.video_pid == 0x0101 && d.video_stream_type == 0x1B);
        assert(cap.count == 2);
        assert(cap.len[0] == 6 && memcmp(cap.data[0], "\x00\x00\x00\x01\x67\x42", 6) == 0);
        assert(cap.len[1] == 4 && memcmp(cap.data[1], "\x00\x00\x01\x65", 4) == 0);
        assert(cap.pts[1] - cap.pts[0] == 200000);
    }

    /* 4. cedar_copy_picture_to_iyuv: YV12 (separate & contiguous p2), NV21, NV12 + stride + crop */
    {
        const int pw = 8, ph = 4, stride = 12;
        uint8_t y[12 * 4], u[6 * 2], v[6 * 2], vu[6 * 2 * 2], uv[6 * 2 * 2], out[16 * 16];
        memset(y, 0x10, sizeof(y));
        memset(u, 0x20, sizeof(u));
        memset(v, 0x30, sizeof(v));
        for (int r = 0; r < 2; r++) {
            for (int c = 0; c < 4; c++) {
                y[(r + 0) * stride + (c + 2)] = (uint8_t)(100 + r * 4 + c);
            }
        }
        /* cropped region [2,6) x [0,4) -> 4x4 */
        u[0 * 6 + 1] = 0x51; u[0 * 6 + 2] = 0x52; u[1 * 6 + 1] = 0x53; u[1 * 6 + 2] = 0x54;
        v[0 * 6 + 1] = 0x61; v[0 * 6 + 2] = 0x62; v[1 * 6 + 1] = 0x63; v[1 * 6 + 2] = 0x64;
        for (int r = 0; r < 2; r++) {
            for (int c = 0; c < 6; c++) {
                uv[r * stride + c * 2 + 0] = u[r * 6 + c];
                uv[r * stride + c * 2 + 1] = v[r * 6 + c];
                vu[r * stride + c * 2 + 0] = v[r * 6 + c];
                vu[r * stride + c * 2 + 1] = u[r * 6 + c];
            }
        }
        int ow = 0, oh = 0;
        /* YV12 separate p1=V, p2=U */
        assert(cedar_copy_picture_to_iyuv(CDC_PIX_YV12, pw, ph, stride, 2, 0, 6, 4,
                                          y, v, u, out, sizeof(out), &ow, &oh) == 0);
        assert(ow == 4 && oh == 4);
        assert(out[0] == 100 && out[16] == 0x51 && out[17] == 0x52 && out[20] == 0x61 && out[21] == 0x62);

        /* YV12 contiguous p2=NULL (U follows V) */
        uint8_t vu_contig[6 * 2 * 2];
        memcpy(vu_contig, v, sizeof(v));
        memcpy(vu_contig + sizeof(v), u, sizeof(u));
        assert(cedar_copy_picture_to_iyuv(CDC_PIX_YV12, pw, ph, stride, 2, 0, 6, 4,
                                          y, vu_contig, NULL, out, sizeof(out), &ow, &oh) == 0);
        assert(out[16] == 0x51 && out[20] == 0x61);

        /* NV21 */
        assert(cedar_copy_picture_to_iyuv(CDC_PIX_NV21, pw, ph, stride, 2, 0, 6, 4,
                                          y, vu, NULL, out, sizeof(out), &ow, &oh) == 0);
        assert(out[16] == 0x51 && out[20] == 0x61);

        /* NV12 */
        assert(cedar_copy_picture_to_iyuv(CDC_PIX_NV12, pw, ph, stride, 2, 0, 6, 4,
                                          y, uv, NULL, out, sizeof(out), &ow, &oh) == 0);
        assert(out[16] == 0x51 && out[20] == 0x61);
    }

    /* 5. cedar_hw_sync_pts: seek=0, mid-GOP pre-roll drop, and out-of-window fallback */
    {
        int base_set = 0, drop_pre = 0;
        int64_t base_us = 0;
        double rel = -1.0;
        /* seek=0: anchors to first PTS */
        assert(cedar_hw_sync_pts(83000LL, 0.0, &base_set, &base_us, &drop_pre, &rel) == 0);
        assert(base_set == 1 && base_us == 83000LL && drop_pre == 0 && rel == 0.0);
        assert(cedar_hw_sync_pts(125000LL, 0.0, &base_set, &base_us, &drop_pre, &rel) == 0);
        assert(rel > 0.041 && rel < 0.043);
        /* invalid PTS returns -1 */
        assert(cedar_hw_sync_pts(-1LL, 0.0, &base_set, &base_us, &drop_pre, &rel) == -1);

        /* Mid-GOP resume at 509.37s: frames from 504.0..509.33s dropped, 509.375s emitted ~0.005s */
        base_set = 0; base_us = 0; drop_pre = 0; rel = -1.0;
        assert(cedar_hw_sync_pts(504000000LL, 509.37, &base_set, &base_us, &drop_pre, &rel) == 1);
        assert(base_set == 1 && base_us == 509370000LL && drop_pre == 1);
        assert(cedar_hw_sync_pts(509333000LL, 509.37, &base_set, &base_us, &drop_pre, &rel) == 1);
        assert(cedar_hw_sync_pts(509375000LL, 509.37, &base_set, &base_us, &drop_pre, &rel) == 0);
        assert(rel > 0.004 && rel < 0.006);

        /* Out-of-window container PTS falls back safely to first PTS without dropping */
        base_set = 0; base_us = 0; drop_pre = 0; rel = -1.0;
        assert(cedar_hw_sync_pts(1483000LL, 509.37, &base_set, &base_us, &drop_pre, &rel) == 0);
        assert(drop_pre == 0 && base_us == 1483000LL && rel == 0.0);
    }

    /* 6. cedar_copy_picture_to_iyuv: 2x downscale when full-res exceeds slot cap */
    {
        uint8_t y[8 * 4];
        uint8_t u[4 * 2];
        uint8_t v[4 * 2];
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 8; c++)
                y[r * 8 + c] = (uint8_t)(r * 16 + c);
        for (int r = 0; r < 2; r++)
            for (int c = 0; c < 4; c++) {
                u[r * 4 + c] = (uint8_t)(0x40 + r * 8 + c);
                v[r * 4 + c] = (uint8_t)(0x80 + r * 8 + c);
            }
        uint8_t out_ds[4 * 2 * 3 / 2];
        int ow = 0, oh = 0;
        assert(cedar_copy_picture_to_iyuv(CDC_PIX_YV12, 8, 4, 8, 0, 0, 8, 4,
                                          y, v, u, out_ds, sizeof(out_ds), &ow, &oh) == 0);
        assert(ow == 4 && oh == 2);
        assert(out_ds[0] == 0 && out_ds[1] == 2 && out_ds[4] == 32 && out_ds[5] == 34);
        assert(out_ds[8] == 0x40 && out_ds[9] == 0x42);
        assert(out_ds[10] == 0x80 && out_ds[11] == 0x82);
    }

    /* 7. cedar_copy_picture_to_iyuv: 1920x1088 YV12 downscale (exercises NEON 16-px + tail) */
    {
        const int pw = 1920, ph = 1088, st = 1920;
        size_t ysz = (size_t)st * (size_t)ph;
        size_t csz = (size_t)(st / 2) * (size_t)(ph / 2);
        uint8_t *y = (uint8_t *)malloc(ysz);
        uint8_t *u = (uint8_t *)malloc(csz);
        uint8_t *v = (uint8_t *)malloc(csz);
        size_t cap = (size_t)960 * 544 * 3 / 2;
        uint8_t *out = (uint8_t *)malloc(cap);
        assert(y && u && v && out);
        for (int r = 0; r < ph; r++)
            for (int c = 0; c < pw; c++)
                y[(size_t)r * st + c] = (uint8_t)((c + r) & 0xFF);
        for (size_t i = 0; i < csz; i++) {
            u[i] = (uint8_t)((i * 3) & 0xFF);
            v[i] = (uint8_t)((i * 5 + 17) & 0xFF);
        }
        int ow = 0, oh = 0;
        assert(cedar_copy_picture_to_iyuv(CDC_PIX_YV12, pw, ph, st, 0, 0, pw, ph,
                                          y, v, u, out, cap, &ow, &oh) == 0);
        assert(ow == 960 && oh == 544);
        assert(out[0] == y[0] && out[17] == y[34] && out[959] == y[1918]);
        assert(out[960 * 544 + 0] == u[0] && out[960 * 544 + 479] == u[958]);
        free(y); free(u); free(v); free(out);
    }

    /* 8. cedar_av_pll_step: bursty 60ms BT period refills stay monotonic with 0 drops */
    {
        int fps_list[2] = { 24, 30 };
        for (int fi = 0; fi < 2; fi++) {
            int fps = fps_list[fi];
            CedarAvPll pll;
            memset(&pll, 0, sizeof(pll));
            double prev_clk = -1.0;
            double next_pts = 0.0;
            double raw_bt = 0.0;
            double last_burst = 0.0;
            int drops = 0;
            double dt = 1.0 / 60.0;
            for (int i = 0; i < 600; i++) { /* 10 s @ 60 Hz VSync */
                double now = (double)i * dt;
                if (now - last_burst >= 0.060) {
                    /* Simulate alternating 42ms / 85ms BT chunk arrivals */
                    double jump = ((i / 4) & 1) ? 0.085 : 0.035;
                    raw_bt = now + (jump - 0.060);
                    last_burst = now;
                }
                double clk = cedar_av_pll_step(&pll, raw_bt, now, 0, NULL);
                if (prev_clk >= 0.0) {
                    assert(clk >= prev_clk);
                    assert(clk - prev_clk < 0.020);
                }
                prev_clk = clk;
                while (next_pts + (1.0 / (double)fps) <= clk) {
                    drops++;
                    next_pts += 1.0 / (double)fps;
                }
                if (next_pts <= clk + 0.0083) {
                    next_pts += 1.0 / (double)fps;
                }
            }
            assert(drops == 0);
        }
        /* Pause freezes clock and >0.35s seek snaps cleanly */
        CedarAvPll pll;
        memset(&pll, 0, sizeof(pll));
        double c0 = cedar_av_pll_step(&pll, 10.0, 1.0, 0, NULL);
        double c1 = cedar_av_pll_step(&pll, 10.05, 1.05, 1, NULL);
        assert(c1 == c0);
        double c2 = cedar_av_pll_step(&pll, 10.05, 5.0, 0, NULL);
        assert(c2 >= c0 && c2 - c0 < 0.15);
        double c3 = cedar_av_pll_step(&pll, 50.0, 5.02, 0, NULL);
        assert(c3 == 50.0);
    }
    printf("[PASS] cedar_dec policy, ts_demux, YUV420 conversion, hw_sync_pts, and PLL tests passed\n");
}

int main(void) {
    test_unit();
    test_cedar_and_ts();
    test_http_loopback();

    const char *srv = getenv("JF_SERVER");
    const char *usr = getenv("JF_USER");
    const char *pw  = getenv("JF_PASS");
    if (!srv || !srv[0] || !usr || !usr[0] || !pw) {
        printf("[SKIP] Live Jellyfin tests (set JF_SERVER, JF_USER, JF_PASS to run)\n");
        return 0;
    }

    JfConfig cfg;
    JfSession sess;
    jf_config_init_defaults(&cfg);
    snprintf(cfg.server, sizeof(cfg.server), "%s", srv);
    snprintf(cfg.username, sizeof(cfg.username), "%s", usr);
    snprintf(cfg.password, sizeof(cfg.password), "%s", pw);
    jf_session_init(&sess);

    char err[160] = "";
    assert(jf_check_public_info(&cfg, &sess, err, sizeof(err)) == 0);
    printf("[PASS] public info: server=%s ver=%s qc=%d\n",
           sess.server_name, sess.server_version, sess.quick_connect_enabled);

    assert(jf_auth_password(&cfg, &sess, err, sizeof(err)) == 0);
    assert(sess.token[0] != '\0');
    assert(sess.user_id[0] != '\0');
    printf("[PASS] auth ok: user=%s\n", sess.user_name);

    JfLibrary libs[JF_MAX_LIBS];
    int lcnt = 0;
    assert(jf_get_libraries(&cfg, &sess, libs, JF_MAX_LIBS, &lcnt, err, sizeof(err)) == 0);
    assert(lcnt > 0);
    for (int i = 0; i < lcnt; i++) {
        assert(strcmp(libs[i].collection_type, "books") != 0);
    }
    printf("[PASS] libraries count=%d (books filtered)\n", lcnt);

    JfItemList resume = { 0 }, latest = { 0 };
    assert(jf_get_resume(&cfg, &sess, 5, &resume, err, sizeof(err)) == 0);
    assert(jf_get_latest(&cfg, &sess, 5, &latest, err, sizeof(err)) == 0);
    printf("[PASS] resume=%d latest=%d\n", resume.count, latest.count);

    const char *vid_id = NULL;
    const char *poster_id = NULL;
    for (int i = 0; i < lcnt && !vid_id; i++) {
        if (strcmp(libs[i].collection_type, "tvshows") == 0) {
            JfItemList shows = { 0 };
            assert(jf_get_library_items(&cfg, &sess, libs[i].id, 0, 3, JF_SORT_NAME_ASC, NULL, &shows, err, sizeof(err)) == 0);
            if (shows.count > 0) {
                poster_id = shows.items[0].id;
                JfItemList seasons = { 0 };
                assert(jf_get_seasons(&cfg, &sess, shows.items[0].id, &seasons, err, sizeof(err)) == 0);
                if (seasons.count > 0) {
                    JfItemList eps = { 0 };
                    assert(jf_get_episodes(&cfg, &sess, shows.items[0].id, seasons.items[0].id,
                                           &eps, err, sizeof(err)) == 0);
                    if (eps.count > 0) {
                        JfItem det;
                        assert(jf_get_item_detail(&cfg, &sess, eps.items[0].id, &det, err, sizeof(err)) == 0);
                        assert(det.media_source_id[0] != '\0');
                        assert(det.video_w > 0 && det.video_h > 0 && det.video_dar > 0.5);
                        printf("[PASS] series/season/episode detail: %s (video=%dx%d dar=%.3f audios=%d subs=%d)\n",
                               det.name, det.video_w, det.video_h, det.video_dar, det.audio_count, det.sub_count);

                        /* Verify transcoded HLS main.m3u8 slices cleanly & first TS segment returns 200 OK + sync byte 0x47,
                           and transcoded download URL uses stream.mp4 */
                        char surl[1024], durl[1024];
                        const char *psid = "test-api-ps-1";
                        jf_build_stream_url(&cfg, &sess, &det, jf_pick_default_audio(&det),
                                            jf_pick_default_sub(&det, "zho"), JF_QUAL_480P, 60.0,
                                            psid, surl, sizeof(surl));
                        assert(strstr(surl, "main.m3u8?") != NULL);
                        assert(strstr(surl, "SegmentContainer=ts") != NULL);
                        assert(strstr(surl, "PlaySessionId=test-api-ps-1") != NULL);
                        jf_build_download_url(&cfg, &sess, &det, jf_pick_default_audio(&det),
                                              jf_pick_default_sub(&det, "zho"), JF_QUAL_480P,
                                              JF_DL_TRANSCODE, durl, sizeof(durl));
                        assert(strstr(durl, "stream.mp4?Static=false") != NULL);

                        const char *tmp_m3u8 = "/tmp/jf_test_hls.m3u8";
                        double rem_sec = -1.0;
                        char hls_err[128] = "";
                        assert(jf_prepare_hls_playlist(surl, 60.0, tmp_m3u8, &rem_sec, hls_err, sizeof(hls_err)) == 0);
                        assert(rem_sec >= 0.0 && rem_sec < 4.0);

                        FILE *mfp = fopen(tmp_m3u8, "r");
                        assert(mfp != NULL);
                        char line[2048], seg_url[2048] = "";
                        int saw_extm3u = 0, media_seq = -1;
                        while (fgets(line, sizeof(line), mfp)) {
                            size_t l = strlen(line);
                            while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
                            if (strcmp(line, "#EXTM3U") == 0) saw_extm3u = 1;
                            else if (strncmp(line, "#EXT-X-MEDIA-SEQUENCE:", 22) == 0) media_seq = atoi(line + 22);
                            else if (!seg_url[0] && (strncmp(line, "http://", 7) == 0 || strncmp(line, "https://", 8) == 0)) {
                                snprintf(seg_url, sizeof(seg_url), "%s", line);
                            }
                        }
                        fclose(mfp);
                        remove(tmp_m3u8);
                        assert(saw_extm3u && media_seq > 0 && seg_url[0] != '\0');

                        uint64_t seen = 0;
                        int hst = 0;
                        char dl_err[128] = "";
                        const char *tmp_seg = "/tmp/jf_test_seg.ts";
                        int drc = http_download_file_ex(seg_url, NULL, tmp_seg, 0, 1,
                                                        abort_after_4k_cb, &seen, &hst, dl_err, sizeof(dl_err));
                        assert(hst == 200 && (drc == 0 || drc == -2) && seen >= 188);
                        FILE *fp = fopen(tmp_seg, "rb");
                        assert(fp != NULL);
                        unsigned char hdr[192] = { 0 };
                        size_t rlen = fread(hdr, 1, sizeof(hdr), fp);
                        fclose(fp);
                        remove(tmp_seg);
                        assert(rlen >= 189 && hdr[0] == 0x47 && hdr[188] == 0x47);
                        assert(jf_stop_active_encoding(&cfg, &sess, psid) == 0);
                        printf("[PASS] HLS main.m3u8 seq=%d rem=%.2fs + TS segment 200 OK (%llu bytes sampled)\n",
                               media_seq, rem_sec, (unsigned long long)seen);
                        vid_id = strdup(det.id);
                    }
                    jf_item_list_free(&eps);
                }
                jf_item_list_free(&seasons);
            }
            if (poster_id) {
                uint8_t *img = NULL;
                size_t ilen = 0;
                assert(jf_fetch_poster(&cfg, &sess, poster_id, 260, &img, &ilen) == 0);
                assert(ilen > 100 && img[0] == 0xFF && img[1] == 0xD8);
                free(img);
                printf("[PASS] poster JPG fetched (%zu bytes)\n", ilen);
            }
            poster_id = NULL;
            jf_item_list_free(&shows);
        }
        /* Check Folder / BoxSet is_folder detection and sorting */
        if (strcmp(libs[i].collection_type, "boxsets") == 0 ||
            strcmp(libs[i].collection_type, "movies") == 0) {
            JfItemList li = { 0 };
            assert(jf_get_library_items(&cfg, &sess, libs[i].id, 0, 10, JF_SORT_RATING, NULL, &li, err, sizeof(err)) == 0);
            for (int j = 0; j < li.count; j++) {
                if (li.items[j].is_folder) {
                    JfItemList sub = { 0 };
                    assert(jf_get_library_items(&cfg, &sess, li.items[j].id, 0, 5, JF_SORT_DATE_ADDED, NULL, &sub, err, sizeof(err)) == 0);
                    printf("[PASS] container %s (%s) opened (%d children)\n",
                           li.items[j].name, li.items[j].type, sub.count);
                    jf_item_list_free(&sub);
                    break;
                }
            }
            jf_item_list_free(&li);
        }
    }

    free((void *)vid_id);
    jf_item_list_free(&resume);
    jf_item_list_free(&latest);
    printf("[PASS] all live Jellyfin integration tests passed\n");
    return 0;
}

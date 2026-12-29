#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include "http.h"
#include "kikoeru.h"
#include "download.h"
#include "stream_policy.h"
#include "brick_json_file.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

static const char *tab_name(KikoeruTab tab)
{
    switch (tab) {
    case TAB_LATEST:  return "TAB_LATEST";
    case TAB_RELEASE: return "TAB_RELEASE";
    case TAB_RANDOM:  return "TAB_RANDOM";
    case TAB_HISTORY: return "TAB_HISTORY";
    case TAB_REVIEW:  return "TAB_REVIEW";
    default:          return "TAB_UNKNOWN";
    }
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  KIKOERU_SERVER=http://host:port KIKOERU_USER=user KIKOERU_PASS=pass %s\n"
            "  %s <path/to/config.ini>\n",
            prog, prog);
}

static int load_test_config(int argc, char **argv, KikoeruConfig *cfg)
{
    const char *env_server = getenv("KIKOERU_SERVER");
    const char *env_user = getenv("KIKOERU_USER");
    const char *env_pass = getenv("KIKOERU_PASS");

    if (argc > 1 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        print_usage(argv[0]);
        return 1;
    }

    if (env_server && env_server[0] && env_user && env_user[0] && env_pass && env_pass[0]) {
        memset(cfg, 0, sizeof(*cfg));
        snprintf(cfg->server, sizeof(cfg->server), "%s", env_server);
        snprintf(cfg->username, sizeof(cfg->username), "%s", env_user);
        snprintf(cfg->password, sizeof(cfg->password), "%s", env_pass);
        snprintf(cfg->download_dir, sizeof(cfg->download_dir), "./downloads");
        printf("[CFG] Loaded from environment (server=%s, user=%s)\n",
               cfg->server, cfg->username);
        return 0;
    }

    if (argc > 1) {
        if (kikoeru_load_config(argv[1], cfg) == 0 && cfg->server[0] && cfg->username[0]) {
            printf("[CFG] Loaded %s (server=%s, user=%s)\n",
                   argv[1], cfg->server, cfg->username);
            return 0;
        }
        fprintf(stderr, "[CFG] Failed to load config file: %s\n", argv[1]);
        print_usage(argv[0]);
        return 1;
    }

    if (kikoeru_load_config("pkg/config.ini", cfg) == 0 && cfg->server[0] && cfg->username[0]) {
        printf("[CFG] Loaded pkg/config.ini (server=%s, user=%s)\n",
               cfg->server, cfg->username);
        return 0;
    }
    if (kikoeru_load_config("../pkg/config.ini", cfg) == 0 && cfg->server[0] && cfg->username[0]) {
        printf("[CFG] Loaded ../pkg/config.ini (server=%s, user=%s)\n",
               cfg->server, cfg->username);
        return 0;
    }

    fprintf(stderr, "[CFG] No credentials provided via environment variables or config file.\n");
    print_usage(argv[0]);
    return 1;
}

/* A local HTTP server that sends part of a media file and then stalls, so a download can be
 * stopped half way: by leaving the app (.part stays) or by cancelling it (.part goes). */
#define FAKE_PART_BYTES 49152

static void *fake_conn(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char req[2048];
    ssize_t n = recv(fd, req, sizeof(req) - 1, 0);
    if (n > 0) {
        req[n] = '\0';
        if (strncmp(req, "GET /media/", 11) == 0) {
            static const char hdr[] = "HTTP/1.1 200 OK\r\nContent-Length: 200000\r\n\r\n";
            static char body[FAKE_PART_BYTES];
            if (send(fd, hdr, sizeof(hdr) - 1, MSG_NOSIGNAL) > 0 &&
                send(fd, body, sizeof(body), MSG_NOSIGNAL) > 0) {
                while (recv(fd, req, sizeof(req), 0) > 0) { }   /* until the client gives up */
            }
        } else {
            static const char nf[] = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            (void)send(fd, nf, sizeof(nf) - 1, MSG_NOSIGNAL);
        }
    }
    close(fd);
    return NULL;
}

static void *fake_accept(void *arg)
{
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) return NULL;
        pthread_t th;
        if (pthread_create(&th, NULL, fake_conn, (void *)(intptr_t)fd) != 0) close(fd);
        else pthread_detach(th);
    }
}

static long file_size_of(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

/* Starts a one-track download and waits until data is in the .part file. */
static int start_stalled_download(const KikoeruConfig *cfg, const char *dir,
                                  const TrackTree *tree, const char *part, int *job_id)
{
    WorkItem work;
    memset(&work, 0, sizeof(work));
    work.id = 20001;
    snprintf(work.title, sizeof(work.title), "Demo");
    if (dl_init(cfg, dir) != 0) return -1;
    if (dl_enqueue_track(&work, tree, 0) < 0) return -1;
    DlJobSnap snap[2];
    if (dl_get_jobs(snap, 2) < 1) return -1;
    *job_id = snap[0].job_id;
    for (int i = 0; i < 500 && file_size_of(part) <= 0; i++) usleep(10000);
    return file_size_of(part) > 0 ? 0 : -1;
}

static int test_part_on_quit_and_cancel(void)
{
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    socklen_t slen = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (ls < 0 || bind(ls, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(ls, 8) != 0 ||
        getsockname(ls, (struct sockaddr *)&sa, &slen) != 0) return -1;
    pthread_t srv;
    if (pthread_create(&srv, NULL, fake_accept, (void *)(intptr_t)ls) != 0) return -1;
    pthread_detach(srv);

    char dir[] = "/tmp/test_kiko_part_XXXXXX";
    if (!mkdtemp(dir)) return -1;
    char part[320];
    snprintf(part, sizeof(part), "%s/RJ20001/tracks/t_1.flac.part", dir);

    KikoeruConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.server, sizeof(cfg.server), "http://127.0.0.1:%d", (int)ntohs(sa.sin_port));
    snprintf(cfg.download_dir, sizeof(cfg.download_dir), "%s", dir);

    static TrackNode node;
    node.type = NODE_AUDIO;
    node.track_index = 1;
    node.parent_idx = -1;
    node.first_child = -1;
    snprintf(node.title, sizeof(node.title), "one.flac");
    snprintf(node.stream_url, sizeof(node.stream_url), "%s/media/one.flac", cfg.server);
    TrackTree tree;
    memset(&tree, 0, sizeof(tree));
    tree.nodes = &node;
    tree.count = 1;

    int job = 0, rc = -1;
    if (start_stalled_download(&cfg, dir, &tree, part, &job) != 0) {
        fprintf(stderr, "[FAIL] part test: download did not start\n");
    } else {
        dl_shutdown();                              /* leaving the app */
        if (file_size_of(part) != FAKE_PART_BYTES) {
            fprintf(stderr, "[FAIL] quitting left .part size %ld, want %d\n",
                    file_size_of(part), FAKE_PART_BYTES);
        } else {
            /* Next launch: the .part of the still-queued job survives the start-up scan. */
            char qjson[320];
            snprintf(qjson, sizeof(qjson), "%s/queue.json", dir);
            int reopened = dl_init(&cfg, dir);
            long kept = file_size_of(part);
            dl_shutdown();
            /* Fresh queue for the cancel case. */
            unlink(qjson);
            unlink(part);
            if (reopened != 0 || kept != FAKE_PART_BYTES) {
                fprintf(stderr, "[FAIL] restart left .part size %ld, want %d\n", kept, FAKE_PART_BYTES);
            } else if (start_stalled_download(&cfg, dir, &tree, part, &job) != 0) {
                fprintf(stderr, "[FAIL] part test: second download did not start\n");
            } else {
                (void)dl_cancel_job(job);
                for (int i = 0; i < 500 && file_size_of(part) >= 0; i++) usleep(10000);
                if (file_size_of(part) >= 0)
                    fprintf(stderr, "[FAIL] cancel kept .part (size=%ld)\n", file_size_of(part));
                else
                    rc = 0;
            }
        }
    }
    dl_shutdown();
    return rc;
}

static int kiko_read_hdr_req(int fd, char *buf, size_t cap)
{
    size_t len = 0;
    while (len + 1 < cap) {
        ssize_t n = recv(fd, buf + len, cap - 1 - len, 0);
        if (n <= 0) return -1;
        len += (size_t)n;
        buf[len] = '\0';
        char *end = strstr(buf, "\r\n\r\n");
        if (end) {
            const char *cl = strstr(buf, "Content-Length:");
            size_t body_need = 0;
            if (cl) body_need = (size_t)strtoul(cl + 15, NULL, 10);
            size_t have = len - (size_t)((end + 4) - buf);
            while (have < body_need && len + 1 < cap) {
                n = recv(fd, buf + len, cap - 1 - len, 0);
                if (n <= 0) break;
                len += (size_t)n;
                have += (size_t)n;
                buf[len] = '\0';
            }
            return (int)len;
        }
    }
    return -1;
}

static struct {
    int lfd_a, lfd_b, port_a, port_b;
    int accepts_a;
    int saw_auth_on_b;
    int saw_auth_back_on_a;
    int saw_gzip_accept;
    int saw_303_get;
    uint8_t gz_buf[256];
    size_t gz_len;
} g_khttp;

static void *kiko_srv_b(void *arg)
{
    (void)arg;
    struct sockaddr_in ca;
    socklen_t cl = sizeof(ca);
    int fd = accept(g_khttp.lfd_b, (struct sockaddr *)&ca, &cl);
    if (fd >= 0) {
        char req[2048];
        if (kiko_read_hdr_req(fd, req, sizeof(req)) > 0) {
            if (strstr(req, "Authorization:") != NULL) g_khttp.saw_auth_on_b = 1;
            char resp[512];
            int rn = snprintf(resp, sizeof(resp),
                              "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%d/back\r\n"
                              "Content-Length: 0\r\nConnection: close\r\n\r\n",
                              g_khttp.port_a);
            (void)send(fd, resp, (size_t)rn, MSG_NOSIGNAL);
        }
        close(fd);
    }
    return NULL;
}

static void *kiko_srv_a(void *arg)
{
    (void)arg;
    for (;;) {
        struct sockaddr_in ca;
        socklen_t cl = sizeof(ca);
        int fd = accept(g_khttp.lfd_a, (struct sockaddr *)&ca, &cl);
        if (fd < 0) break;
        g_khttp.accepts_a++;
        for (;;) {
            char req[2048];
            if (kiko_read_hdr_req(fd, req, sizeof(req)) <= 0) break;
            if (strstr(req, "Accept-Encoding: gzip") != NULL) g_khttp.saw_gzip_accept = 1;
            if (strncmp(req, "GET /ka1 ", 9) == 0) {
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: keep-alive\r\n\r\none";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
            } else if (strncmp(req, "GET /ka2 ", 9) == 0) {
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\ntwo";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /gz ", 8) == 0) {
                char hdr[256];
                int hn = snprintf(hdr, sizeof(hdr),
                                  "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                                  g_khttp.gz_len);
                (void)send(fd, hdr, (size_t)hn, MSG_NOSIGNAL);
                (void)send(fd, g_khttp.gz_buf, g_khttp.gz_len, MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "POST /c100 ", 11) == 0) {
                const char *c = "HTTP/1.1 100 Continue\r\n\r\n"
                                "HTTP/1.1 303 See Other\r\nLocation: /after303\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                (void)send(fd, c, strlen(c), MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /after303 ", 14) == 0) {
                g_khttp.saw_303_get = 1;
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /redir-a ", 13) == 0) {
                char resp[512];
                int rn = snprintf(resp, sizeof(resp),
                                  "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%d/bounce\r\n"
                                  "Content-Length: 0\r\nConnection: close\r\n\r\n",
                                  g_khttp.port_b);
                (void)send(fd, resp, (size_t)rn, MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /back ", 10) == 0) {
                if (strstr(req, "Authorization: Bearer tok-kiko") != NULL) g_khttp.saw_auth_back_on_a = 1;
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nback";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /bad206 ", 12) == 0) {
                const char *r = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-3/10\r\nContent-Length: 4\r\nConnection: close\r\n\r\nabcd";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                break;
            } else if (strncmp(req, "GET /good206 ", 13) == 0) {
                const char *r = "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 4-7/8\r\nContent-Length: 4\r\nConnection: close\r\n\r\nefgh";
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

static int test_kiko_http_loopback(void)
{
    memset(&g_khttp, 0, sizeof(g_khttp));
    g_khttp.lfd_a = socket(AF_INET, SOCK_STREAM, 0);
    g_khttp.lfd_b = socket(AF_INET, SOCK_STREAM, 0);
    if (g_khttp.lfd_a < 0 || g_khttp.lfd_b < 0) return 1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_khttp.lfd_a, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(g_khttp.lfd_a, 8) != 0) return 1;
    if (bind(g_khttp.lfd_b, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(g_khttp.lfd_b, 8) != 0) return 1;
    socklen_t alen = sizeof(sa);
    getsockname(g_khttp.lfd_a, (struct sockaddr *)&sa, &alen);
    g_khttp.port_a = ntohs(sa.sin_port);
    alen = sizeof(sa);
    getsockname(g_khttp.lfd_b, (struct sockaddr *)&sa, &alen);
    g_khttp.port_b = ntohs(sa.sin_port);

    const char *plain = "hello-gzip-kikoeru-payload";
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) return 1;
    zs.next_in = (Bytef *)plain;
    zs.avail_in = (uInt)strlen(plain);
    zs.next_out = g_khttp.gz_buf;
    zs.avail_out = (uInt)sizeof(g_khttp.gz_buf);
    if (deflate(&zs, Z_FINISH) != Z_STREAM_END) { deflateEnd(&zs); return 1; }
    g_khttp.gz_len = (size_t)zs.total_out;
    deflateEnd(&zs);

    pthread_t ta, tb;
    pthread_create(&ta, NULL, kiko_srv_a, NULL);
    pthread_create(&tb, NULL, kiko_srv_b, NULL);

    char url[256];
    HttpResponse resp;
    int rc = 0;

    /* 1) Keep-Alive reuse: 2 requests -> 1 TCP accept */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/ka1", g_khttp.port_a);
    if (http_request("GET", url, NULL, NULL, NULL, &resp) != 0 || resp.status != 200 || strcmp((char *)resp.body, "one") != 0) rc = 1;
    http_response_free(&resp);
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/ka2", g_khttp.port_a);
    if (http_request("GET", url, NULL, NULL, NULL, &resp) != 0 || resp.status != 200 || strcmp((char *)resp.body, "two") != 0) rc = 1;
    http_response_free(&resp);
    if (g_khttp.accepts_a != 1) {
        fprintf(stderr, "[FAIL] kikoeru keep-alive expected 1 accept, got %d\n", g_khttp.accepts_a);
        rc = 1;
    }

    /* 2) gzip decompression */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/gz", g_khttp.port_a);
    if (http_request("GET", url, NULL, NULL, NULL, &resp) != 0 || resp.status != 200 ||
        strcmp((char *)resp.body, plain) != 0 || !g_khttp.saw_gzip_accept) {
        fprintf(stderr, "[FAIL] kikoeru gzip failed\n");
        rc = 1;
    }
    http_response_free(&resp);

    /* 3) 100 Continue + 303 See Other -> GET */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/c100", g_khttp.port_a);
    if (http_request("POST", url, NULL, "{}", "application/json", &resp) != 0 ||
        resp.status != 200 || strcmp((char *)resp.body, "ok") != 0 || !g_khttp.saw_303_get) {
        fprintf(stderr, "[FAIL] kikoeru 100+303 failed\n");
        rc = 1;
    }
    http_response_free(&resp);

    /* 4) Cross-origin redirect A -> B -> A strips on B, restores on A */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/redir-a", g_khttp.port_a);
    if (http_request("GET", url, "tok-kiko", NULL, NULL, &resp) != 0 ||
        resp.status != 200 || strcmp((char *)resp.body, "back") != 0 ||
        g_khttp.saw_auth_on_b || !g_khttp.saw_auth_back_on_a) {
        fprintf(stderr, "[FAIL] kikoeru redirect auth restore failed (b=%d a=%d)\n",
                g_khttp.saw_auth_on_b, g_khttp.saw_auth_back_on_a);
        rc = 1;
    }
    http_response_free(&resp);

    /* 5) 206 Content-Range start offset check */
    const char *tmp_part = "/tmp/test_kiko_206.part";
    FILE *pf = fopen(tmp_part, "wb");
    if (pf) { fputs("abcd", pf); fclose(pf); }
    int st = 0;
    char eb[128] = "";
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/bad206", g_khttp.port_a);
    if (http_download_file(url, NULL, tmp_part, NULL, NULL, &st, eb, sizeof(eb)) == 0) {
        fprintf(stderr, "[FAIL] kikoeru bad206 was accepted\n");
        rc = 1;
    }
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/good206", g_khttp.port_a);
    if (http_download_file(url, NULL, tmp_part, NULL, NULL, &st, eb, sizeof(eb)) != 0) {
        fprintf(stderr, "[FAIL] kikoeru good206 failed: %s\n", eb);
        rc = 1;
    } else {
        char got[16] = "";
        pf = fopen(tmp_part, "rb");
        if (pf) { size_t nr = fread(got, 1, 8, pf); (void)nr; fclose(pf); }
        if (strcmp(got, "abcdefgh") != 0) {
            fprintf(stderr, "[FAIL] kikoeru good206 content='%s'\n", got);
            rc = 1;
        }
    }
    unlink(tmp_part);

    shutdown(g_khttp.lfd_a, SHUT_RDWR);
    close(g_khttp.lfd_a);
    shutdown(g_khttp.lfd_b, SHUT_RDWR);
    close(g_khttp.lfd_b);
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    return rc;
}


static struct {
    int lfd;
    int port;
    int media_hits;
} g_dl_p2_srv;

static void *dl_p2_srv_fn(void *arg)
{
    (void)arg;
    for (;;) {
        struct sockaddr_in ca;
        socklen_t cl = sizeof(ca);
        int fd = accept(g_dl_p2_srv.lfd, (struct sockaddr *)&ca, &cl);
        if (fd < 0) break;
        char req[2048];
        int rn = kiko_read_hdr_req(fd, req, sizeof(req));
        if (rn > 0) {
            if (strncmp(req, "GET /flaky ", 11) == 0 || strncmp(req, "GET /flaky?", 11) == 0) {
                g_dl_p2_srv.media_hits++;
                if (g_dl_p2_srv.media_hits < 3) {
                    const char *r = "HTTP/1.1 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                    (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                } else {
                    const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello";
                    (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                }
            } else if (strncmp(req, "GET /slow ", 10) == 0 || strncmp(req, "GET /slow?", 10) == 0) {
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\n";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
                usleep(120 * 1000);
                (void)send(fd, "world", 5, MSG_NOSIGNAL);
            } else if (strncmp(req, "GET /hang ", 10) == 0) {
                usleep(1500 * 1000);
            } else if (strncmp(req, "GET /ping ", 10) == 0) {
                const char *r = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\npong";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
            } else {
                const char *r = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                (void)send(fd, r, strlen(r), MSG_NOSIGNAL);
            }
        }
        close(fd);
    }
    return NULL;
}

static volatile int g_test_thr_abort = 0;

static void *dl_p2_abort_thr(void *arg)
{
    const char *url = (const char *)arg;
    http_set_thread_abort_ptr(&g_test_thr_abort);
    HttpResponse r;
    int rc = http_request("GET", url, NULL, NULL, NULL, &r);
    http_response_free(&r);
    http_set_thread_abort_ptr(NULL);
    return (void *)(intptr_t)rc;
}

static int test_stream_policy(void)
{
    /* S02: mid-stream drop => -2, near end => 1, zero audio => -1, exit_ok => 1 */
    if (kikoeru_classify_stream_exit(1, 1, 1, 10.0, 100.0) != 1) return 1;
    if (kikoeru_classify_stream_exit(1, 0, 0, 0.0, 100.0) != -1) return 1;
    if (kikoeru_classify_stream_exit(1, 1, 0, 45.0, 100.0) != -2) return 1;
    if (kikoeru_classify_stream_exit(1, 1, 0, 45.0, 0.0) != -2) return 1;
    if (kikoeru_classify_stream_exit(1, 1, 0, 99.0, 100.0) != 1) return 1;
    if (kikoeru_classify_stream_exit(0, 1, 0, 20.0, 100.0) != 1) return 1;
    if (kikoeru_stream_retry_delay_ms(0) != 1000 ||
        kikoeru_stream_retry_delay_ms(1) != 2000 ||
        kikoeru_stream_retry_delay_ms(2) != 4000 ||
        kikoeru_stream_retry_delay_ms(3) >= 0) return 1;
    /* S03: prefetch list includes next track then current track, deduped */
    int cands[8];
    int n = kikoeru_prefetch_candidates(1, 5, 0, 3, cands, 8);
    if (n != 4 || cands[0] != 2 || cands[1] != 1 || cands[2] != 3 || cands[3] != 4) return 1;
    n = kikoeru_prefetch_candidates(2, 3, 1, 3, cands, 8);
    if (n != 3 || cands[0] != 0 || cands[1] != 2 || cands[2] != 1) return 1;
    n = kikoeru_prefetch_candidates(1, 4, 2, 3, cands, 8);
    if (n != 1 || cands[0] != 1) return 1;
    return 0;
}

static int test_dl_p2_enhancements(void)
{
    memset(&g_dl_p2_srv, 0, sizeof(g_dl_p2_srv));
    g_dl_p2_srv.lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_dl_p2_srv.lfd < 0) return 1;
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(g_dl_p2_srv.lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
        listen(g_dl_p2_srv.lfd, 8) != 0) return 1;
    socklen_t slen = sizeof(sa);
    getsockname(g_dl_p2_srv.lfd, (struct sockaddr *)&sa, &slen);
    g_dl_p2_srv.port = ntohs(sa.sin_port);

    pthread_t srv_t;
    pthread_create(&srv_t, NULL, dl_p2_srv_fn, NULL);

    /* S04: thread-local abort cancels blocked request without blocking main thread */
    char hang_url[128], ping_url[128];
    snprintf(hang_url, sizeof(hang_url), "http://127.0.0.1:%d/hang", g_dl_p2_srv.port);
    snprintf(ping_url, sizeof(ping_url), "http://127.0.0.1:%d/ping", g_dl_p2_srv.port);
    g_test_thr_abort = 0;
    pthread_t ab_t;
    pthread_create(&ab_t, NULL, dl_p2_abort_thr, hang_url);
    usleep(80 * 1000);
    HttpResponse pr;
    int ping_ok = (http_request("GET", ping_url, NULL, NULL, NULL, &pr) == 0 &&
                   pr.status == 200 && strcmp((char *)pr.body, "pong") == 0);
    http_response_free(&pr);
    g_test_thr_abort = 1;
    void *ab_rc = NULL;
    pthread_join(ab_t, &ab_rc);
    if (!ping_ok || (intptr_t)ab_rc == 0) {
        fprintf(stderr, "[FAIL] S04 thread abort ping=%d ab_rc=%ld\n", ping_ok, (long)(intptr_t)ab_rc);
        shutdown(g_dl_p2_srv.lfd, SHUT_RDWR); close(g_dl_p2_srv.lfd); pthread_join(srv_t, NULL);
        return 1;
    }

    char dir[] = "/tmp/test_kiko_p2_XXXXXX";
    if (!mkdtemp(dir)) {
        shutdown(g_dl_p2_srv.lfd, SHUT_RDWR); close(g_dl_p2_srv.lfd); pthread_join(srv_t, NULL);
        return 1;
    }
    setenv("KIKOERU_TEST_FAST_RETRY", "1", 1);

    KikoeruConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.server, sizeof(cfg.server), "http://127.0.0.1:%d", g_dl_p2_srv.port);
    snprintf(cfg.username, sizeof(cfg.username), "alice");
    snprintf(cfg.download_dir, sizeof(cfg.download_dir), "%s", dir);

    static TrackNode n_flaky, n_slow;
    memset(&n_flaky, 0, sizeof(n_flaky));
    n_flaky.type = NODE_AUDIO; n_flaky.track_index = 1; n_flaky.parent_idx = -1; n_flaky.first_child = -1;
    snprintf(n_flaky.title, sizeof(n_flaky.title), "flaky.flac");
    snprintf(n_flaky.stream_url, sizeof(n_flaky.stream_url), "%s/flaky", cfg.server);
    memset(&n_slow, 0, sizeof(n_slow));
    n_slow.type = NODE_AUDIO; n_slow.track_index = 2; n_slow.parent_idx = -1; n_slow.first_child = -1;
    snprintf(n_slow.title, sizeof(n_slow.title), "slow.flac");
    snprintf(n_slow.stream_url, sizeof(n_slow.stream_url), "%s/slow", cfg.server);

    TrackTree t1 = { .nodes = &n_flaky, .count = 1 };
    TrackTree t2 = { .nodes = &n_slow, .count = 1 };
    WorkItem w1 = { .id = 30001 };
    WorkItem w2 = { .id = 30002 };
    snprintf(w1.title, sizeof(w1.title), "Flaky");
    snprintf(w2.title, sizeof(w2.title), "Slow");

    int rc = 1;
    if (dl_init(&cfg, dir) == 0) {
        int j1 = dl_enqueue_track(&w1, &t1, 0);
        int j2 = dl_enqueue_track(&w2, &t2, 0);
        /* S05: username set with empty token => jobs must remain QUEUED */
        usleep(180 * 1000);
        DlJobSnap snaps[4];
        int jn = dl_get_jobs(snaps, 4);
        int gated_ok = (jn == 2 && snaps[0].state == DL_ST_QUEUED && snaps[1].state == DL_ST_QUEUED);
        /* Cancel j1 before releasing token, then clear finished jobs while j2 runs (#25) */
        (void)dl_cancel_job(j1);
        dl_set_token("tok-ready");
        usleep(30 * 1000);
        dl_clear_finished_jobs();
        int j2_done = 0;
        for (int i = 0; i < 200; i++) {
            jn = dl_get_jobs(snaps, 4);
            for (int k = 0; k < jn; k++) {
                if (snaps[k].job_id == j2 && snaps[k].state == DL_ST_DONE) j2_done = 1;
            }
            if (j2_done) break;
            usleep(20 * 1000);
        }
        /* S06: retry flaky download (503 -> 503 -> 200) */
        int j3 = dl_enqueue_track(&w1, &t1, 0);
        int j3_done = 0;
        for (int i = 0; i < 200; i++) {
            jn = dl_get_jobs(snaps, 4);
            for (int k = 0; k < jn; k++) {
                if (snaps[k].job_id == j3 && snaps[k].state == DL_ST_DONE) j3_done = 1;
            }
            if (j3_done) break;
            usleep(20 * 1000);
        }
        dl_shutdown();
        if (gated_ok && j2_done && j3_done && g_dl_p2_srv.media_hits == 3) {
            rc = 0;
        } else {
            fprintf(stderr, "[FAIL] dl_p2 gated=%d j2_done=%d j3_done=%d hits=%d\n",
                    gated_ok, j2_done, j3_done, g_dl_p2_srv.media_hits);
        }
    }
    unsetenv("KIKOERU_TEST_FAST_RETRY");
    shutdown(g_dl_p2_srv.lfd, SHUT_RDWR);
    close(g_dl_p2_srv.lfd);
    pthread_join(srv_t, NULL);
    return rc;
}

static void *kiko_b3_srv(void *arg)
{
    int lfd = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(lfd, NULL, NULL);
        if (fd < 0) break;
        char req[2048];
        if (kiko_read_hdr_req(fd, req, sizeof(req)) > 0) {
            const char *body = NULL;
            if (strncmp(req, "GET /api/search/RJ123456", 24) == 0) {
                body = "{\"works\":[],\"pagination\":{\"currentPage\":1,\"pageSize\":20,\"totalCount\":0}}";
            } else if (strncmp(req, "GET /api/work/123456 ", 21) == 0) {
                body = "{\"id\":123456,\"title\":\"Fallback Work\",\"circle\":{\"id\":1,\"name\":\"DemoCircle\"}}";
            } else if (strncmp(req, "GET /api/search/hello", 21) == 0) {
                body = "{\"works\":[{\"id\":777,\"title\":\"Hello Work\",\"circle\":{\"id\":2,\"name\":\"C2\"}}],"
                       "\"pagination\":{\"currentPage\":1,\"pageSize\":20,\"totalCount\":1}}";
            }
            if (body) {
                char resp[1024];
                int rn = snprintf(resp, sizeof(resp),
                                  "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                                  "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
                                  strlen(body), body);
                (void)send(fd, resp, (size_t)rn, MSG_NOSIGNAL);
            } else {
                const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                (void)send(fd, nf, strlen(nf), MSG_NOSIGNAL);
            }
        }
        close(fd);
    }
    return NULL;
}

static int test_kiko_p2b3_search_and_subtitles(void)
{
    char q[128];
    int rj = 0;
    if (kikoeru_build_search_query("  RJ123456  ", q, sizeof(q), &rj) != 0 ||
        rj != 123456 || strcmp(q, "RJ123456") != 0) {
        fprintf(stderr, "[FAIL] search query RJ123456 got q='%s' rj=%d\n", q, rj);
        return 1;
    }
    rj = 0;
    if (kikoeru_build_search_query("987654", q, sizeof(q), &rj) != 0 || rj != 987654) {
        fprintf(stderr, "[FAIL] search query 987654 got q='%s' rj=%d\n", q, rj);
        return 1;
    }
    rj = 0;
    if (kikoeru_build_search_query("  $circle:Demo$  ", q, sizeof(q), &rj) != 0 ||
        rj != 0 || strcmp(q, "$circle:Demo$") != 0) {
        fprintf(stderr, "[FAIL] search query circle got q='%s' rj=%d\n", q, rj);
        return 1;
    }
    if (kikoeru_build_search_query("   ", q, sizeof(q), &rj) == 0) {
        fprintf(stderr, "[FAIL] empty search query should fail\n");
        return 1;
    }

    /* Loopback search + RJ fallback */
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa;
    socklen_t slen = sizeof(sa);
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (lfd < 0 || bind(lfd, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(lfd, 8) != 0 ||
        getsockname(lfd, (struct sockaddr *)&sa, &slen) != 0) {
        if (lfd >= 0) close(lfd);
        return 1;
    }
    pthread_t srv;
    pthread_create(&srv, NULL, kiko_b3_srv, (void *)(intptr_t)lfd);

    KikoeruConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    snprintf(cfg.server, sizeof(cfg.server), "http://127.0.0.1:%d", (int)ntohs(sa.sin_port));
    KikoeruClient cli;
    kikoeru_init(&cli, &cfg);

    WorkPage wp;
    int rc = 0;
    if (kikoeru_fetch_works_search(&cli, "RJ123456", 1, &wp) != 0 ||
        wp.count != 1 || wp.items[0].id != 123456) {
        fprintf(stderr, "[FAIL] RJ fallback search failed count=%d\n", wp.count);
        rc = 1;
    }
    kikoeru_work_page_free(&wp);

    if (kikoeru_fetch_works_search(&cli, "hello", 1, &wp) != 0 ||
        wp.count != 1 || wp.items[0].id != 777) {
        fprintf(stderr, "[FAIL] keyword search failed count=%d\n", wp.count);
        rc = 1;
    }
    kikoeru_work_page_free(&wp);

    shutdown(lfd, SHUT_RDWR);
    close(lfd);
    pthread_join(srv, NULL);
    if (rc != 0) return 1;

    /* LRC parsing: UTF-8 BOM + [offset:] + inline tag strip + bilingual merge */
    const char *lrc_txt = "\xEF\xBB\xBF[offset:500]\n[00:01.00]<00:01.00>Hello\n[00:01.00]你好\n[00:03.25]World\n";
    LyricList ll;
    if (kikoeru_parse_subtitle_text(lrc_txt, strlen(lrc_txt), 0, &ll) != 0 || ll.count != 2 ||
        ll.lines[0].time_ms != 500 || !ll.lines[0].text || strcmp(ll.lines[0].text, "Hello") != 0 ||
        !ll.lines[0].trans || strcmp(ll.lines[0].trans, "你好") != 0 ||
        ll.lines[1].time_ms != 2750) {
        fprintf(stderr, "[FAIL] LRC parse mismatch count=%d t0=%d txt0='%s' tr0='%s' t1=%d\n",
                ll.count, ll.count > 0 ? ll.lines[0].time_ms : -1,
                (ll.count > 0 && ll.lines[0].text) ? ll.lines[0].text : "",
                (ll.count > 0 && ll.lines[0].trans) ? ll.lines[0].trans : "",
                ll.count > 1 ? ll.lines[1].time_ms : -1);
        kikoeru_lyric_list_free(&ll);
        return 1;
    }
    kikoeru_lyric_list_free(&ll);

    /* WebVTT parsing: HH:MM:SS.mmm + tag strip + 2-line bilingual */
    const char *vtt_txt = "\xEF\xBB\xBFWEBVTT\n\n00:00:02.500 --> 00:00:05.000 align:start\n<i>Line1</i>\n第一行\n\n"
                          "01:02.000 --> 01:04.000\n<b>Second</b>\n";
    if (kikoeru_parse_subtitle_text(vtt_txt, strlen(vtt_txt), 1, &ll) != 0 || ll.count != 2 ||
        ll.lines[0].time_ms != 2500 || !ll.lines[0].text || strcmp(ll.lines[0].text, "Line1") != 0 ||
        !ll.lines[0].trans || strcmp(ll.lines[0].trans, "第一行") != 0 ||
        ll.lines[1].time_ms != 62000 || strcmp(ll.lines[1].text, "Second") != 0) {
        fprintf(stderr, "[FAIL] VTT parse mismatch count=%d t0=%d txt0='%s' tr0='%s' t1=%d\n",
                ll.count, ll.count > 0 ? ll.lines[0].time_ms : -1,
                (ll.count > 0 && ll.lines[0].text) ? ll.lines[0].text : "",
                (ll.count > 0 && ll.lines[0].trans) ? ll.lines[0].trans : "",
                ll.count > 1 ? ll.lines[1].time_ms : -1);
        kikoeru_lyric_list_free(&ll);
        return 1;
    }
    kikoeru_lyric_list_free(&ll);

    /* Sidecar subtitle discovery */
    char dir[] = "/tmp/test_kiko_sub_XXXXXX";
    if (!mkdtemp(dir)) return 1;
    char wdir[256], tdir[256], ldir[256], vpath[320], lpath[320];
    snprintf(wdir, sizeof(wdir), "%s/RJ55555", dir);
    snprintf(tdir, sizeof(tdir), "%s/tracks", wdir);
    snprintf(ldir, sizeof(ldir), "%s/lrc", wdir);
    mkdir(wdir, 0755); mkdir(tdir, 0755); mkdir(ldir, 0755);
    snprintf(vpath, sizeof(vpath), "%s/track1.mp3.vtt", tdir);
    snprintf(lpath, sizeof(lpath), "%s/track2.lrc", ldir);
    FILE *vf = fopen(vpath, "wb"); if (vf) { fputs("WEBVTT\n\n00:00:01.000 --> 00:00:03.000\nSubOne\n", vf); fclose(vf); }
    FILE *lf = fopen(lpath, "wb"); if (lf) { fputs("[00:02.00]SubTwo\n", lf); fclose(lf); }

    KikoeruConfig dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    snprintf(dcfg.download_dir, sizeof(dcfg.download_dir), "%s", dir);
    if (dl_init(&dcfg, dir) == 0) {
        int ok1 = (dl_load_sidecar_subtitle(55555, 1, "track1.mp3", &ll) == 0 &&
                   ll.count == 1 && ll.lines[0].text && strcmp(ll.lines[0].text, "SubOne") == 0);
        kikoeru_lyric_list_free(&ll);
        int ok2 = (dl_load_sidecar_subtitle(55555, 2, "track2.flac", &ll) == 0 &&
                   ll.count == 1 && ll.lines[0].text && strcmp(ll.lines[0].text, "SubTwo") == 0);
        kikoeru_lyric_list_free(&ll);
        dl_shutdown();
        if (!ok1 || !ok2) {
            fprintf(stderr, "[FAIL] dl_load_sidecar_subtitle ok1=%d ok2=%d\n", ok1, ok2);
            rc = 1;
        }
    } else {
        rc = 1;
    }
    unlink(vpath); unlink(lpath); rmdir(tdir); rmdir(ldir); rmdir(wdir); rmdir(dir);
    return rc;
}

static int run_offline_unit_tests(void)
{
    char enc[64];
    http_url_encode("RJ0123/a b", enc, sizeof(enc));
    if (strcmp(enc, "RJ0123%2Fa%20b") != 0) {
        fprintf(stderr, "[FAIL] http_url_encode got '%s'\n", enc);
        return 1;
    }

    const char *tmp_ini = "/tmp/test_kikoeru_cfg.ini";
    FILE *fp = fopen(tmp_ini, "w");
    if (!fp) return 1;
    fprintf(fp, "server = https://asmr.example.com/\nusername = alice\npassword = secret\n"
                "sort_order = release\nlanguage = zh\ndownload_dir = /tmp/kiko_dl/\n");
    fclose(fp);

    KikoeruConfig cfg;
    int rc = kikoeru_load_config(tmp_ini, &cfg);
    unlink(tmp_ini);
    if (rc != 0 || strcmp(cfg.server, "https://asmr.example.com") != 0 ||
        strcmp(cfg.username, "alice") != 0 || strcmp(cfg.password, "secret") != 0 ||
        strcmp(cfg.download_dir, "/tmp/kiko_dl") != 0) {
        fprintf(stderr, "[FAIL] kikoeru_load_config rc=%d server='%s' user='%s' dl='%s'\n",
                rc, cfg.server, cfg.username, cfg.download_dir);
        return 1;
    }

    KikoeruClient cli;
    kikoeru_init(&cli, &cfg);
    if (strcmp(cli.cfg.server, cfg.server) != 0 || cli.token[0] != '\0') {
        fprintf(stderr, "[FAIL] kikoeru_init state mismatch\n");
        return 1;
    }

    /* Offline download queue persistence & .part retention test (no network server) */
    {
        char qdir[] = "/tmp/test_kiko_q_XXXXXX";
        if (!mkdtemp(qdir)) return 1;
        char w1_tracks[256], w2_tracks[256], p1[320], p2[320], qjson[320], qbad[320];
        snprintf(w1_tracks, sizeof(w1_tracks), "%s/RJ10001/tracks", qdir);
        snprintf(w2_tracks, sizeof(w2_tracks), "%s/RJ10002/tracks", qdir);
        char w1[256], w2[256];
        snprintf(w1, sizeof(w1), "%s/RJ10001", qdir);
        snprintf(w2, sizeof(w2), "%s/RJ10002", qdir);
        mkdir(w1, 0755); mkdir(w1_tracks, 0755);
        mkdir(w2, 0755); mkdir(w2_tracks, 0755);
        snprintf(p1, sizeof(p1), "%s/t_0.flac.part", w1_tracks);
        snprintf(p2, sizeof(p2), "%s/t_0.flac.part", w2_tracks);
        snprintf(qjson, sizeof(qjson), "%s/queue.json", qdir);
        snprintf(qbad, sizeof(qbad), "%s/queue.json.bad", qdir);

        FILE *f1 = fopen(p1, "wb"); if (f1) { fputs("partial1", f1); fclose(f1); }
        FILE *f2 = fopen(p2, "wb"); if (f2) { fputs("orphan2", f2); fclose(f2); }

        /* 1) Malformed queue.json is quarantined to queue.json.bad */
        FILE *fb = fopen(qjson, "wb"); if (fb) { fputs("{broken json", fb); fclose(fb); }
        KikoeruConfig off_cfg;
        memset(&off_cfg, 0, sizeof(off_cfg));
        snprintf(off_cfg.download_dir, sizeof(off_cfg.download_dir), "%s", qdir);
        if (dl_init(&off_cfg, qdir) != 0) return 1;
        dl_shutdown();
        if (access(qbad, F_OK) != 0) {
            fprintf(stderr, "[FAIL] malformed queue.json was not quarantined\n");
            return 1;
        }
        unlink(qbad);

        /* 2) Pending work keeps its .part; orphan work's .part is removed */
        FILE *f1b = fopen(p1, "wb"); if (f1b) { fputs("partial1", f1b); fclose(f1b); }
        FILE *f2b = fopen(p2, "wb"); if (f2b) { fputs("orphan2", f2b); fclose(f2b); }
        FILE *fq = fopen(qjson, "wb");
        if (!fq) return 1;
        fprintf(fq,
                "{\"schema_version\":1,\"jobs\":[{\"scope\":0,\"state\":0,\"work_id\":10001,"
                "\"work_title\":\"Demo\",\"circle_id\":42,\"circle\":\"Demo Circle\","
                "\"vas\":\"VA Alpha, VA Beta\",\"first_va_id\":\"va-1\","
                "\"first_va_name\":\"VA Alpha\",\"release\":\"2026-01-15\","
                "\"has_lyric\":1,\"total_duration\":123.5,\"scope_label\":\"All\"}]}\n");
        fclose(fq);

        if (dl_init(&off_cfg, qdir) != 0) return 1;
        /* S08: initial scan & orphan .part cleanup run on background thread */
        for (int wi = 0; wi < 200 && access(p2, F_OK) == 0; wi++) usleep(10000);
        int keep_ok = (access(p1, F_OK) == 0);
        int clean_ok = (access(p2, F_OK) != 0);
        DlJobSnap snaps[4];
        int jn = dl_get_jobs(snaps, 4);
        dl_shutdown();

        /* 3) Verify persisted queue.json retains WorkItem metadata and never contains credentials */
        FILE *fr = fopen(qjson, "rb");
        char qbuf[4096];
        size_t qnr = 0;
        if (fr) { qnr = fread(qbuf, 1, sizeof(qbuf) - 1, fr); fclose(fr); }
        qbuf[qnr] = '\0';
        int meta_ok = (strstr(qbuf, "\"circle_id\":42") != NULL &&
                       strstr(qbuf, "\"circle\":\"Demo Circle\"") != NULL &&
                       strstr(qbuf, "\"vas\":\"VA Alpha, VA Beta\"") != NULL &&
                       strstr(qbuf, "\"first_va_id\":\"va-1\"") != NULL &&
                       strstr(qbuf, "\"first_va_name\":\"VA Alpha\"") != NULL &&
                       strstr(qbuf, "\"release\":\"2026-01-15\"") != NULL &&
                       strstr(qbuf, "\"has_lyric\":1") != NULL &&
                       strstr(qbuf, "\"total_duration\":123.5") != NULL);

        unlink(p1); unlink(p2); unlink(qjson);
        rmdir(w1_tracks); rmdir(w1); rmdir(w2_tracks); rmdir(w2); rmdir(qdir);

        if (!keep_ok || !clean_ok || !meta_ok || jn < 1 ||
            strstr(qbuf, "token") || strstr(qbuf, "password") || strstr(qbuf, "secret")) {
            fprintf(stderr, "[FAIL] kikoeru queue test keep=%d clean=%d meta=%d jn=%d\n",
                    keep_ok, clean_ok, meta_ok, jn);
            return 1;
        }
    }

    if (test_part_on_quit_and_cancel() != 0) return 1;
    if (test_kiko_http_loopback() != 0) return 1;
    if (test_stream_policy() != 0) {
        fprintf(stderr, "[FAIL] test_stream_policy\n");
        return 1;
    }
    if (test_dl_p2_enhancements() != 0) return 1;
    if (test_kiko_p2b3_search_and_subtitles() != 0) return 1;

    printf("[PASS] kikoeru offline unit tests (url_encode, config roundtrip, client init, dl queue, p2 policy/http/dl/search/sub)\n");
    return 0;
}

int main(int argc, char **argv)
{
    KikoeruConfig cfg;
    KikoeruClient cli;
    int failures = 0;
    int target_work_id = 0;
    int target_has_lyric = 0;
    int first_audio_track_idx = 0;

    if (run_offline_unit_tests() != 0) {
        return 1;
    }

    if (load_test_config(argc, argv, &cfg) != 0) {
        return 0;
    }

    kikoeru_init(&cli, &cfg);

    /* 1) Login */
    printf("\n=== Test 1: kikoeru_login ===\n");
    if (kikoeru_login(&cli) != 0 || cli.token[0] == '\0') {
        fprintf(stderr, "[FAIL] kikoeru_login: %s\n", cli.last_error);
        return 1;
    }
    printf("[PASS] Login succeeded, token len=%zu\n", strlen(cli.token));

    /* 2) Fetch works for all 5 tabs */
    printf("\n=== Test 2: kikoeru_fetch_works (all 5 tabs) ===\n");
    for (int t = 0; t < TAB_COUNT; t++) {
        WorkPage page;
        KikoeruTab tab = (KikoeruTab)t;
        if (kikoeru_fetch_works(&cli, tab, 1, &page) != 0) {
            fprintf(stderr, "[FAIL] %s: %s\n", tab_name(tab), cli.last_error);
            failures++;
            continue;
        }
        printf("[PASS] %s: count=%d current_page=%d page_size=%d total=%d\n",
               tab_name(tab), page.count, page.current_page,
               page.page_size, page.total_count);
        if (page.count > 0) {
            const WorkItem *w = &page.items[0];
            printf("       first: RJ%d title=\"%s\" circle=\"%s\" vas=\"%s\" "
                   "release=\"%s\" lyric=%d dur=%.1fs\n",
                   w->id, w->title, w->circle, w->vas,
                   w->release, w->has_lyric, w->total_duration);
            if (target_work_id == 0) {
                target_work_id = w->id;
                target_has_lyric = w->has_lyric;
            }
        }
        kikoeru_work_page_free(&page);
    }

    if (target_work_id <= 0) {
        fprintf(stderr, "[FAIL] No works returned by /api/works; cannot run track/cover/lrc/download tests.\n");
        return 1;
    }

    /* 3) Fetch tracks on first work returned by /api/works */
    printf("\n=== Test 3: kikoeru_fetch_tracks ===\n");
    {
        TrackTree tree;
        int rc = kikoeru_fetch_tracks(&cli, target_work_id, &tree);
        if (rc != 0 || tree.count == 0) {
            fprintf(stderr, "[FAIL] kikoeru_fetch_tracks(%d): %s\n",
                    target_work_id, cli.last_error);
            failures++;
        } else {
            int n_folder = 0, n_audio = 0, n_other = 0;
            int bad_stream = 0, bad_tree = 0;
            int found_audio = 0;

            for (int i = 0; i < tree.count; i++) {
                const TrackNode *nd = &tree.nodes[i];
                if (nd->type == NODE_FOLDER) {
                    n_folder++;
                    if (nd->child_count > 0) {
                        if (nd->first_child < 0 ||
                            nd->first_child + nd->child_count > tree.count) {
                            bad_tree++;
                        } else {
                            for (int c = 0; c < nd->child_count; c++) {
                                if (tree.nodes[nd->first_child + c].parent_idx != i) {
                                    bad_tree++;
                                }
                            }
                        }
                    }
                } else if (nd->type == NODE_AUDIO) {
                    n_audio++;
                    if (nd->stream_url[0] == '\0') {
                        bad_stream++;
                    }
                    if (!found_audio) {
                        found_audio = 1;
                        first_audio_track_idx = nd->track_index;
                        printf("       sample audio: idx=%d dur=%.1fs title=\"%s\"\n"
                               "       stream_url=%s\n",
                               nd->track_index, nd->duration, nd->title, nd->stream_url);
                    }
                } else {
                    n_other++;
                }
            }

            if (n_audio == 0 || bad_stream > 0 || bad_tree > 0) {
                fprintf(stderr, "[FAIL] TrackTree(%d): total=%d folders=%d audio=%d "
                        "other=%d bad_stream=%d bad_tree=%d\n",
                        target_work_id, tree.count, n_folder, n_audio,
                        n_other, bad_stream, bad_tree);
                failures++;
            } else {
                printf("[PASS] TrackTree(%d): total=%d folders=%d audio=%d other=%d\n",
                       target_work_id, tree.count, n_folder, n_audio, n_other);
            }
        }
        kikoeru_track_tree_free(&tree);
    }

    /* 4) Fetch cover (240x240) and decode via stb_image */
    printf("\n=== Test 4: kikoeru_fetch_cover (240x240) ===\n");
    {
        uint8_t *cover_data = NULL;
        size_t cover_len = 0;
        if (kikoeru_fetch_cover(&cli, target_work_id, "240x240", &cover_data, &cover_len) != 0 ||
            !cover_data || cover_len == 0) {
            fprintf(stderr, "[FAIL] kikoeru_fetch_cover(%d): %s\n",
                    target_work_id, cli.last_error);
            failures++;
        } else {
            int w = 0, h = 0, comp = 0;
            stbi_uc *pixels = stbi_load_from_memory(cover_data, (int)cover_len,
                                                    &w, &h, &comp, 4);
            if (!pixels || w <= 0 || h <= 0) {
                fprintf(stderr, "[FAIL] stbi_load_from_memory failed (%s)\n",
                        stbi_failure_reason());
                failures++;
            } else {
                printf("[PASS] Cover(%d): bytes=%zu decoded=%dx%d comp=%d\n",
                       target_work_id, cover_len, w, h, comp);
                stbi_image_free(pixels);
            }
        }
        free(cover_data);
    }

    /* 5) Fetch LRC on target_work_id/first_audio_track_idx */
    printf("\n=== Test 5: kikoeru_fetch_lrc ===\n");
    {
        LyricList lrc;
        int lrc_track = first_audio_track_idx;
        if (kikoeru_fetch_lrc(&cli, target_work_id, lrc_track, &lrc) != 0) {
            fprintf(stderr, "[FAIL] kikoeru_fetch_lrc(%d, %d): %s\n",
                    target_work_id, lrc_track, cli.last_error);
            failures++;
        } else if (lrc.count <= 0) {
            if (target_has_lyric) {
                fprintf(stderr, "[FAIL] kikoeru_fetch_lrc(%d, %d): lrc.count=%d (expected > 0)\n",
                        target_work_id, lrc_track, lrc.count);
                failures++;
            } else {
                printf("[PASS] LRC(%d/%d): endpoint ok (work has no subtitle on track %d)\n",
                       target_work_id, lrc_track, lrc_track);
            }
        } else {
            printf("[PASS] LRC(%d/%d): count=%d first=[%dms] \"%s\"\n",
                   target_work_id, lrc_track, lrc.count,
                   lrc.lines[0].time_ms, lrc.lines[0].text ? lrc.lines[0].text : "");
        }
        kikoeru_lyric_list_free(&lrc);
    }

    /* 6) Local Download Engine & Manager */
    printf("\n=== Test 6: Local Download Engine & Manager ===\n");
    {
        const char *test_dir = "/tmp/kikoeru_dl_test";
        TrackTree dl_tree = {0};
        if (dl_init(&cfg, test_dir) != 0) {
            fprintf(stderr, "[FAIL] dl_init failed\n");
            failures++;
        } else if (kikoeru_fetch_tracks(&cli, target_work_id, &dl_tree) != 0 || dl_tree.count == 0) {
            fprintf(stderr, "[FAIL] kikoeru_fetch_tracks for Test 6 failed\n");
            failures++;
            dl_shutdown();
        } else {
            dl_set_token(cli.token);
            int pick_idx = -1;
            double best_dur = 1e18;
            for (int i = 0; i < dl_tree.count; i++) {
                if (dl_tree.nodes[i].type == NODE_AUDIO) {
                    double d = dl_tree.nodes[i].duration > 0.0 ? dl_tree.nodes[i].duration : 99999.0;
                    if (pick_idx < 0 || d < best_dur) {
                        best_dur = d;
                        pick_idx = i;
                    }
                }
            }
            if (pick_idx < 0) {
                fprintf(stderr, "[FAIL] No audio node found for Test 6\n");
                failures++;
            } else {
                WorkItem w = {0};
                w.id = target_work_id;
                snprintf(w.title, sizeof(w.title), "Test Work RJ%d", target_work_id);
                int pick_tidx = dl_tree.nodes[pick_idx].track_index;
                int jid = dl_enqueue_track(&w, &dl_tree, pick_idx);
                if (jid <= 0) {
                    fprintf(stderr, "[FAIL] dl_enqueue_track returned %d\n", jid);
                    failures++;
                } else {
                    DlJobSnap snap = {0};
                    int done = 0;
                    for (int wait_ms = 0; wait_ms < 45000; wait_ms += 100) {
                        DlJobSnap jobs[8];
                        int jn = dl_get_jobs(jobs, 8);
                        for (int k = 0; k < jn; k++) {
                            if (jobs[k].job_id == jid) {
                                snap = jobs[k];
                                break;
                            }
                        }
                        if (snap.state == DL_ST_DONE || snap.state == DL_ST_FAILED || snap.state == DL_ST_CANCELLED) {
                            done = 1;
                            break;
                        }
                        usleep(100000);
                    }
                    if (!done || snap.state != DL_ST_DONE) {
                        fprintf(stderr, "[FAIL] Download job %d state=%d err=%s\n",
                                jid, (int)snap.state, snap.error);
                        failures++;
                    } else {
                        DlWorkEntry ents[8];
                        int wc = dl_list_works(ents, 8);
                        char local_path[512] = "";
                        struct stat st;
                        TrackTree local_tree = {0};
                        uint8_t *cov = NULL;
                        size_t cov_len = 0;

                        if (wc != 1 || ents[0].work.id != target_work_id || ents[0].downloaded_tracks != 1 || ents[0].total_bytes == 0) {
                            fprintf(stderr, "[FAIL] dl_list_works mismatch: wc=%d id=%d tracks=%d bytes=%llu\n",
                                    wc, wc > 0 ? ents[0].work.id : -1,
                                    wc > 0 ? ents[0].downloaded_tracks : -1,
                                    wc > 0 ? (unsigned long long)ents[0].total_bytes : 0ULL);
                            failures++;
                        } else if (dl_get_local_track_path(target_work_id, pick_tidx, local_path, sizeof(local_path)) != 0 ||
                                   stat(local_path, &st) != 0 || st.st_size <= 0) {
                            fprintf(stderr, "[FAIL] Local track path invalid: %s\n", local_path);
                            failures++;
                        } else if (dl_load_local_tree(target_work_id, &local_tree) != 0 || local_tree.count == 0) {
                            fprintf(stderr, "[FAIL] dl_load_local_tree failed\n");
                            failures++;
                        } else if (dl_read_local_cover(target_work_id, 0, &cov, &cov_len) != 0 || !cov || cov_len == 0) {
                            fprintf(stderr, "[FAIL] dl_read_local_cover failed\n");
                            failures++;
                        } else {
                            int cw = 0, ch = 0, cc = 0;
                            stbi_uc *px = stbi_load_from_memory(cov, (int)cov_len, &cw, &ch, &cc, 4);
                            if (!px || cw <= 0 || ch <= 0) {
                                fprintf(stderr, "[FAIL] Local cover decode failed\n");
                                failures++;
                            } else {
                                stbi_image_free(px);
                                if (dl_delete_track(target_work_id, pick_tidx) != 0 || dl_list_works(ents, 8) != 0) {
                                    fprintf(stderr, "[FAIL] dl_delete_track cleanup failed\n");
                                    failures++;
                                } else {
                                    printf("[PASS] Download & Manager: path=%s (%lld B), local_nodes=%d, cover=%dx%d, deleted cleanly\n",
                                           local_path, (long long)st.st_size, local_tree.count, cw, ch);
                                }
                            }
                        }
                        free(cov);
                        kikoeru_track_tree_free(&local_tree);
                    }
                }
            }
            kikoeru_track_tree_free(&dl_tree);
            dl_shutdown();
        }
    }

    printf("\n=== Summary: %s (failures=%d) ===\n",
           failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}

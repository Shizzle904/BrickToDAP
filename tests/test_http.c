#define _POSIX_C_SOURCE 200809L

#include "http.h"

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include <zlib.h>

typedef struct {
    int lfd_a;
    int lfd_b;
    int port_a;
    int port_b;
    int stop;
    int pool_hits;
    int saw_auth_on_b;
    int saw_auth_back_on_a;
    int stale_served;
    int r416_hits;
} FakeHttpSrv;

static int make_listener(int *out_port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    int yes = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    assert(bind(fd, (struct sockaddr *)&sin, sizeof(sin)) == 0);
    assert(listen(fd, 16) == 0);
    socklen_t sl = sizeof(sin);
    assert(getsockname(fd, (struct sockaddr *)&sin, &sl) == 0);
    *out_port = ntohs(sin.sin_port);
    return fd;
}

static void send_str(int fd, const char *s) {
    size_t n = strlen(s), off = 0;
    while (off < n) {
        ssize_t w = send(fd, s + off, n - off, 0);
        if (w <= 0) return;
        off += (size_t)w;
    }
}

static int read_req(int fd, char *buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        ssize_t r = recv(fd, buf + n, cap - 1 - n, 0);
        if (r <= 0) return (int)n;
        n += (size_t)r;
        buf[n] = '\0';
        if (strstr(buf, "\r\n\r\n")) return (int)n;
    }
    return (int)n;
}

static int has_auth_header(const char *req) {
    return (strstr(req, "\r\nAuthorization:") != NULL ||
            strstr(req, "\r\nauthorization:") != NULL);
}

static int has_range_from(const char *req, const char *want) {
    const char *p = strstr(req, "\r\nRange:");
    if (!p) p = strstr(req, "\r\nrange:");
    if (!p) return 0;
    return strstr(p, want) != NULL;
}

static void *srv_a_thread(void *arg) {
    FakeHttpSrv *s = (FakeHttpSrv *)arg;
    while (!__atomic_load_n(&s->stop, __ATOMIC_ACQUIRE)) {
        int cfd = accept(s->lfd_a, NULL, NULL);
        if (cfd < 0) break;

        for (int req_idx = 0; req_idx < 8; req_idx++) {
            char req[2048] = "";
            int n = read_req(cfd, req, sizeof(req));
            if (n <= 0) break;

            if (strncmp(req, "GET /chunked ", 13) == 0) {
                send_str(cfd,
                         "HTTP/1.1 200 OK\r\n"
                         "Transfer-Encoding: chunked\r\n"
                         "Connection: keep-alive\r\n\r\n"
                         "5\r\nhello\r\n"
                         "1\r\n \r\n"
                         "5\r\nworld\r\n"
                         "0\r\n\r\n");
                if (req_idx > 0) s->pool_hits++;
                continue;
            }
            if (strncmp(req, "GET /gzip ", 10) == 0) {
                const char *plain = "compressed-payload-1234567890-compressed-payload";
                Bytef gz[256];
                z_stream zs;
                memset(&zs, 0, sizeof(zs));
                assert(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
                                    16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
                zs.next_in = (Bytef *)plain;
                zs.avail_in = (uInt)strlen(plain);
                zs.next_out = gz;
                zs.avail_out = sizeof(gz);
                assert(deflate(&zs, Z_FINISH) == Z_STREAM_END);
                uLong gz_len = zs.total_out;
                deflateEnd(&zs);

                char hdr[256];
                snprintf(hdr, sizeof(hdr),
                         "HTTP/1.1 200 OK\r\n"
                         "Content-Encoding: gzip\r\n"
                         "Content-Length: %lu\r\n"
                         "Connection: keep-alive\r\n\r\n", gz_len);
                send_str(cfd, hdr);
                (void)send(cfd, gz, gz_len, 0);
                continue;
            }
            if (strncmp(req, "GET /stale ", 11) == 0) {
                int hit = __atomic_fetch_add(&s->stale_served, 1, __ATOMIC_ACQ_REL);
                if (hit == 0) {
                    /* First request succeeds with keep-alive, then server closes after sending. */
                    send_str(cfd,
                             "HTTP/1.1 200 OK\r\n"
                             "Content-Length: 4\r\n"
                             "Connection: keep-alive\r\n\r\nstl1");
                    break; /* Force stale pooled fd on next request */
                }
                send_str(cfd,
                         "HTTP/1.1 200 OK\r\n"
                         "Content-Length: 4\r\n"
                         "Connection: close\r\n\r\nstl2");
                break;
            }
            if (strncmp(req, "GET /dl200fallback ", 19) == 0) {
                send_str(cfd,
                         "HTTP/1.1 200 OK\r\n"
                         "Content-Length: 6\r\n"
                         "Connection: close\r\n\r\nABCDEF");
                break;
            }
            if (strncmp(req, "GET /dl206good ", 15) == 0) {
                if (has_range_from(req, "bytes=4-")) {
                    send_str(cfd,
                             "HTTP/1.1 206 Partial Content\r\n"
                             "Content-Range: bytes 4-7/8\r\n"
                             "Content-Length: 4\r\n"
                             "Connection: close\r\n\r\nEFGH");
                } else {
                    send_str(cfd,
                             "HTTP/1.1 200 OK\r\n"
                             "Content-Length: 8\r\n"
                             "Connection: close\r\n\r\nABCDEFGH");
                }
                break;
            }
            if (strncmp(req, "GET /dl206bad ", 14) == 0) {
                send_str(cfd,
                         "HTTP/1.1 206 Partial Content\r\n"
                         "Content-Range: bytes 2-5/8\r\n"
                         "Content-Length: 4\r\n"
                         "Connection: close\r\n\r\nCDEF");
                break;
            }
            if (strncmp(req, "GET /dl416 ", 11) == 0) {
                int hit = __atomic_fetch_add(&s->r416_hits, 1, __ATOMIC_ACQ_REL);
                if (hit == 0 && has_range_from(req, "bytes=")) {
                    send_str(cfd,
                             "HTTP/1.1 416 Range Not Satisfiable\r\n"
                             "Content-Length: 0\r\n"
                             "Connection: close\r\n\r\n");
                } else {
                    send_str(cfd,
                             "HTTP/1.1 200 OK\r\n"
                             "Content-Length: 5\r\n"
                             "Connection: close\r\n\r\nRETRY");
                }
                break;
            }
            if (strncmp(req, "GET /redir-a ", 13) == 0) {
                char hdr[256];
                snprintf(hdr, sizeof(hdr),
                         "HTTP/1.1 302 Found\r\n"
                         "Location: http://127.0.0.1:%d/redir-b\r\n"
                         "Content-Length: 0\r\n"
                         "Connection: close\r\n\r\n", s->port_b);
                send_str(cfd, hdr);
                break;
            }
            if (strncmp(req, "GET /final-a ", 13) == 0) {
                if (has_auth_header(req)) s->saw_auth_back_on_a = 1;
                send_str(cfd,
                         "HTTP/1.1 200 OK\r\n"
                         "Content-Length: 4\r\n"
                         "Connection: close\r\n\r\nback");
                break;
            }
            send_str(cfd, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            break;
        }
        close(cfd);
    }
    return NULL;
}

static void *srv_b_thread(void *arg) {
    FakeHttpSrv *s = (FakeHttpSrv *)arg;
    while (!__atomic_load_n(&s->stop, __ATOMIC_ACQUIRE)) {
        int cfd = accept(s->lfd_b, NULL, NULL);
        if (cfd < 0) break;
        char req[2048] = "";
        int n = read_req(cfd, req, sizeof(req));
        if (n > 0 && strncmp(req, "GET /redir-b ", 13) == 0) {
            if (has_auth_header(req)) s->saw_auth_on_b = 1;
            char hdr[256];
            snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 302 Found\r\n"
                     "Location: http://127.0.0.1:%d/final-a\r\n"
                     "Content-Length: 0\r\n"
                     "Connection: close\r\n\r\n", s->port_a);
            send_str(cfd, hdr);
        }
        close(cfd);
    }
    return NULL;
}

static void read_file_str(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = '\0';
}

int main(void) {
    FakeHttpSrv srv;
    memset(&srv, 0, sizeof(srv));
    srv.lfd_a = make_listener(&srv.port_a);
    srv.lfd_b = make_listener(&srv.port_b);

    pthread_t ta, tb;
    assert(pthread_create(&ta, NULL, srv_a_thread, &srv) == 0);
    assert(pthread_create(&tb, NULL, srv_b_thread, &srv) == 0);

    char url[256];
    HttpResponse resp;

    /* 1. Chunked transfer decoding */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/chunked", srv.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0);
    assert(resp.status == 200 && resp.len == 11 && strcmp((char *)resp.body, "hello world") == 0);
    http_response_free(&resp);

    /* 2. Gzip decompression over pooled keep-alive connection */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/gzip", srv.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0);
    assert(resp.status == 200 && strcmp((char *)resp.body, "compressed-payload-1234567890-compressed-payload") == 0);
    http_response_free(&resp);

    /* Second chunked hits keep-alive pool */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/chunked", srv.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0);
    assert(resp.status == 200 && strcmp((char *)resp.body, "hello world") == 0);
    http_response_free(&resp);
    assert(srv.pool_hits >= 1);

    /* 3. Stale keep-alive retry */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/stale", srv.port_a);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0);
    assert(resp.status == 200 && strcmp((char *)resp.body, "stl1") == 0);
    http_response_free(&resp);
    assert(http_request("GET", url, NULL, NULL, NULL, &resp) == 0);
    assert(resp.status == 200 && strcmp((char *)resp.body, "stl2") == 0);
    http_response_free(&resp);

    /* 4. Cross-origin redirect A -> B -> A strips Authorization on B and restores on A */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/redir-a", srv.port_a);
    assert(http_request("GET", url, "secret-token", NULL, NULL, &resp) == 0);
    assert(resp.status == 200 && strcmp((char *)resp.body, "back") == 0);
    assert(srv.saw_auth_on_b == 0 && srv.saw_auth_back_on_a == 1);
    http_response_free(&resp);

    /* 5. http_download_file_ex: 206 resume, bad Content-Range reject, 200 fallback rewrite */
    char part[128], got[64];
    snprintf(part, sizeof(part), "/tmp/test_http_%ld.part", (long)getpid());
    FILE *pf = fopen(part, "wb");
    assert(pf != NULL);
    fputs("ABCD", pf);
    fclose(pf);

    int st = 0;
    char err[128] = "";
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/dl206bad", srv.port_a);
    assert(http_download_file_ex(url, NULL, part, 4, 1, NULL, NULL, &st, err, sizeof(err)) != 0);

    snprintf(url, sizeof(url), "http://127.0.0.1:%d/dl206good", srv.port_a);
    assert(http_download_file_ex(url, NULL, part, 4, 1, NULL, NULL, &st, err, sizeof(err)) == 0);
    read_file_str(part, got, sizeof(got));
    assert(strcmp(got, "ABCDEFGH") == 0);

    snprintf(url, sizeof(url), "http://127.0.0.1:%d/dl200fallback", srv.port_a);
    assert(http_download_file_ex(url, NULL, part, 4, 1, NULL, NULL, &st, err, sizeof(err)) == 0);
    read_file_str(part, got, sizeof(got));
    assert(strcmp(got, "ABCDEF") == 0);

    /* 6. http_download_file (Kikoeru wrapper): 416 retry resets from byte 0 */
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/dl416", srv.port_a);
    assert(http_download_file(url, NULL, part, NULL, NULL, &st, err, sizeof(err)) == 0);
    assert(srv.r416_hits >= 2);
    read_file_str(part, got, sizeof(got));
    assert(strcmp(got, "RETRY") == 0);
    unlink(part);

    /* 7. Thread-local abort pointer prevents DNS resolution from blocking */
    volatile int thr_abort = 1;
    http_set_thread_abort_ptr(&thr_abort);
    assert(http_is_aborted() == 1);
    assert(http_request("GET", "http://nonexistent.invalid.test:8096/", NULL, NULL, NULL, &resp) != 0);
    assert(strstr(resp.error, "DNS aborted") != NULL);
    http_set_thread_abort_ptr(NULL);
    assert(http_is_aborted() == 0);

    __atomic_store_n(&srv.stop, 1, __ATOMIC_RELEASE);
    shutdown(srv.lfd_a, SHUT_RDWR);
    shutdown(srv.lfd_b, SHUT_RDWR);
    close(srv.lfd_a);
    close(srv.lfd_b);
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);

    printf("ALL test_http TESTS PASSED\n");
    return 0;
}

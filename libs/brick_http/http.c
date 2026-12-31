#define _POSIX_C_SOURCE 200809L

#include "http.h"
#include "brick_ipc.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#define HTTP_TIMEOUT_SEC    15
#define HTTP_TIMEOUT_MS     15000
#define HTTP_DNS_TIMEOUT_MS 8000
#define HTTP_MAX_HDR_BYTES  (64U * 1024U)
#define HTTP_MAX_BODY_BYTES (64U * 1024U * 1024U)
#define HTTP_MAX_REDIRECTS  3
#define HTTP_POOL_SLOTS     4
#define HTTP_POOL_TTL_MS    30000LL

typedef struct {
    char host[256];
    int port;
    char path[2048];
} ParsedUrl;

typedef struct {
    int fd;
    uint8_t *buf;
    size_t cap;
    size_t len;
    size_t pos;
    int eof;
    int err;
    int64_t deadline_ms;
} SockReader;

static volatile int g_http_abort = 0;
static __thread const volatile int *tl_http_abort_ptr = NULL;

void http_set_abort(int abort_flag) {
    __atomic_store_n(&g_http_abort, abort_flag ? 1 : 0, __ATOMIC_RELEASE);
}

void http_set_thread_abort_ptr(const volatile int *flag_ptr) {
    tl_http_abort_ptr = flag_ptr;
}

int http_is_aborted(void) {
    if (__atomic_load_n(&g_http_abort, __ATOMIC_ACQUIRE)) return 1;
    if (tl_http_abort_ptr && __atomic_load_n(tl_http_abort_ptr, __ATOMIC_ACQUIRE)) return 1;
    return 0;
}

static void fmt_errno(int errnum, char *buf, size_t sz)
{
    if (!buf || sz == 0) return;
    buf[0] = '\0';
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char *s = strerror_r(errnum, buf, sz);
    if (s && s != buf) snprintf(buf, sz, "%s", s);
#else
    if (strerror_r(errnum, buf, sz) != 0) {
        snprintf(buf, sz, "errno %d", errnum);
    }
#endif
}

static int64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

typedef struct {
    int fd;
    char host[256];
    int port;
    int64_t last_used_ms;
} HttpPoolSlot;

static pthread_mutex_t g_pool_mu = PTHREAD_MUTEX_INITIALIZER;
static HttpPoolSlot g_pool[HTTP_POOL_SLOTS] = {
    { -1, "", 0, 0 }, { -1, "", 0, 0 }, { -1, "", 0, 0 }, { -1, "", 0, 0 }
};

static int pool_fd_alive(int fd)
{
    struct pollfd pfd = { fd, POLLIN, 0 };
    int prc = poll(&pfd, 1, 0);
    if (prc < 0) return 0;
    if (prc > 0) {
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) return 0;
        /* Idle keep-alive socket must not have unexpected unread bytes or EOF */
        uint8_t b;
        (void)recv(fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
        return 0;
    }
    return 1;
}

static int pool_take(const char *host, int port)
{
    int64_t now = mono_ms();
    int found = -1;
    pthread_mutex_lock(&g_pool_mu);
    for (int i = 0; i < HTTP_POOL_SLOTS; i++) {
        if (g_pool[i].fd < 0) continue;
        if (now - g_pool[i].last_used_ms > HTTP_POOL_TTL_MS) {
            close(g_pool[i].fd);
            g_pool[i].fd = -1;
            continue;
        }
        if (found < 0 && g_pool[i].port == port && strcasecmp(g_pool[i].host, host) == 0) {
            int fd = g_pool[i].fd;
            g_pool[i].fd = -1;
            if (pool_fd_alive(fd)) {
                found = fd;
            } else {
                close(fd);
            }
        }
    }
    pthread_mutex_unlock(&g_pool_mu);
    return found;
}

static void pool_put(const char *host, int port, int fd)
{
    if (fd < 0 || !host || !host[0] || !pool_fd_alive(fd)) {
        if (fd >= 0) close(fd);
        return;
    }
    int64_t now = mono_ms();
    pthread_mutex_lock(&g_pool_mu);
    int slot = -1;
    int oldest_idx = 0;
    int64_t oldest_ms = g_pool[0].last_used_ms;
    for (int i = 0; i < HTTP_POOL_SLOTS; i++) {
        if (g_pool[i].fd < 0) {
            slot = i;
            break;
        }
        if (g_pool[i].last_used_ms < oldest_ms) {
            oldest_ms = g_pool[i].last_used_ms;
            oldest_idx = i;
        }
    }
    if (slot < 0) {
        slot = oldest_idx;
        close(g_pool[slot].fd);
    }
    g_pool[slot].fd = fd;
    snprintf(g_pool[slot].host, sizeof(g_pool[slot].host), "%s", host);
    g_pool[slot].port = port;
    g_pool[slot].last_used_ms = now;
    pthread_mutex_unlock(&g_pool_mu);
}

static int gunzip_body(const uint8_t *in, size_t in_len, uint8_t **out_buf, size_t *out_len)
{
    if (in_len == 0) {
        uint8_t *empty = (uint8_t *)malloc(1);
        if (!empty) return -1;
        empty[0] = '\0';
        *out_buf = empty;
        *out_len = 0;
        return 0;
    }
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) {
        return -1;
    }
    size_t cap = in_len < 2048 ? 4096 : (in_len * 2);
    if (cap > HTTP_MAX_BODY_BYTES + 1) cap = HTTP_MAX_BODY_BYTES + 1;
    uint8_t *buf = (uint8_t *)malloc(cap);
    if (!buf) {
        inflateEnd(&zs);
        return -1;
    }
    zs.next_in = (Bytef *)in;
    zs.avail_in = (uInt)(in_len > UINT_MAX ? UINT_MAX : in_len);
    size_t total = 0;
    int rc = Z_OK;
    for (;;) {
        if (total + 1 >= cap) {
            if (cap >= HTTP_MAX_BODY_BYTES + 1) {
                free(buf);
                inflateEnd(&zs);
                return -1;
            }
            size_t new_cap = cap * 2;
            if (new_cap < cap || new_cap > HTTP_MAX_BODY_BYTES + 1) new_cap = HTTP_MAX_BODY_BYTES + 1;
            uint8_t *nbuf = (uint8_t *)realloc(buf, new_cap);
            if (!nbuf) {
                free(buf);
                inflateEnd(&zs);
                return -1;
            }
            buf = nbuf;
            cap = new_cap;
        }
        zs.next_out = buf + total;
        size_t avail = cap - total - 1;
        zs.avail_out = (uInt)(avail > UINT_MAX ? UINT_MAX : avail);
        rc = inflate(&zs, Z_NO_FLUSH);
        total = (size_t)zs.total_out;
        if (rc == Z_STREAM_END) break;
        if (rc != Z_OK) {
            free(buf);
            inflateEnd(&zs);
            return -1;
        }
        if (zs.avail_in == 0 && zs.avail_out > 0) {
            free(buf);
            inflateEnd(&zs);
            return -1;
        }
    }
    inflateEnd(&zs);
    buf[total] = '\0';
    *out_buf = buf;
    *out_len = total;
    return 0;
}

static int has_crlf(const char *s)
{
    if (!s) return 0;
    for (; *s; s++) {
        if (*s == '\r' || *s == '\n') return 1;
    }
    return 0;
}

static int has_bad_url_chars(const char *s)
{
    if (!s) return 0;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x21 || c == 0x7F) return 1;
    }
    return 0;
}

static void set_error(HttpResponse *out, const char *msg)
{
    if (out) {
        snprintf(out->error, sizeof(out->error), "%s", msg ? msg : "unknown error");
    }
}

static const char *ci_strstr(const char *haystack, const char *needle)
{
    size_t nlen;
    if (!haystack || !needle) {
        return NULL;
    }
    nlen = strlen(needle);
    if (nlen == 0) {
        return haystack;
    }
    for (; *haystack; haystack++) {
        if (strncasecmp(haystack, needle, nlen) == 0) {
            return haystack;
        }
    }
    return NULL;
}

static int parse_url(const char *url, ParsedUrl *u, char *err, size_t err_sz)
{
    const char *p;
    const char *host_start;
    const char *host_end;
    const char *port_start = NULL;
    const char *path_start;
    const char *hash;
    size_t host_len;
    size_t path_len;

    if (!url || !u) {
        snprintf(err, err_sz, "Invalid URL");
        return -1;
    }

    if (strncasecmp(url, "https://", 8) == 0) {
        snprintf(err, err_sz, "HTTPS is not supported directly");
        return -1;
    }
    if (strncasecmp(url, "http://", 7) != 0) {
        snprintf(err, err_sz, "URL must start with http://");
        return -1;
    }

    p = url + 7;
    if (*p == '\0') {
        snprintf(err, err_sz, "Empty host in URL");
        return -1;
    }

    u->port = 80;

    if (*p == '[') {
        const char *rb = strchr(p + 1, ']');
        if (!rb) {
            snprintf(err, err_sz, "Malformed IPv6 host");
            return -1;
        }
        host_start = p + 1;
        host_end = rb;
        p = rb + 1;
        if (*p == ':') {
            port_start = p + 1;
        }
    } else {
        host_start = p;
        while (*p && *p != '/' && *p != '?' && *p != '#' && *p != ':') {
            p++;
        }
        host_end = p;
        if (*p == ':') {
            port_start = p + 1;
        }
    }

    host_len = (size_t)(host_end - host_start);
    if (host_len == 0 || host_len >= sizeof(u->host)) {
        snprintf(err, err_sz, "Invalid host length");
        return -1;
    }
    memcpy(u->host, host_start, host_len);
    u->host[host_len] = '\0';
    if (has_bad_url_chars(u->host)) {
        snprintf(err, err_sz, "Invalid characters in host");
        return -1;
    }

    if (port_start) {
        char *endp = NULL;
        long port_val;
        if (!isdigit((unsigned char)*port_start)) {
            snprintf(err, err_sz, "Invalid port in URL");
            return -1;
        }
        port_val = strtol(port_start, &endp, 10);
        if (port_val < 1 || port_val > 65535) {
            snprintf(err, err_sz, "Port out of range");
            return -1;
        }
        u->port = (int)port_val;
        p = endp;
    }

    if (*p == '\0' || *p == '#') {
        snprintf(u->path, sizeof(u->path), "/");
        return 0;
    }

    path_start = p;
    hash = strchr(path_start, '#');
    path_len = hash ? (size_t)(hash - path_start) : strlen(path_start);

    if (*path_start == '?') {
        if (path_len + 2 > sizeof(u->path)) {
            snprintf(err, err_sz, "URL path too long");
            return -1;
        }
        u->path[0] = '/';
        memcpy(u->path + 1, path_start, path_len);
        u->path[1 + path_len] = '\0';
    } else if (*path_start == '/') {
        if (path_len + 1 > sizeof(u->path)) {
            snprintf(err, err_sz, "URL path too long");
            return -1;
        }
        memcpy(u->path, path_start, path_len);
        u->path[path_len] = '\0';
    } else {
        snprintf(err, err_sz, "Malformed URL path");
        return -1;
    }

    if (has_bad_url_chars(u->path)) {
        snprintf(err, err_sz, "Invalid characters in URL path");
        return -1;
    }

    return 0;
}

static int set_socket_timeouts(int fd)
{
    struct timeval tv;
    tv.tv_sec = HTTP_TIMEOUT_SEC;
    tv.tv_usec = 0;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
        return -1;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) < 0) {
        return -1;
    }
    return 0;
}

static int connect_with_timeout(int fd, const struct sockaddr *addr, socklen_t addrlen, int timeout_ms)
{
    int flags;
    int rc;

    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;

    rc = connect(fd, addr, addrlen);
    if (rc < 0) {
        if (errno != EINPROGRESS) {
            fcntl(fd, F_SETFL, flags);
            return -1;
        }
        int64_t deadline = mono_ms() + timeout_ms;
        for (;;) {
            if (http_is_aborted()) {
                errno = ECANCELED;
                fcntl(fd, F_SETFL, flags);
                return -1;
            }
            struct pollfd pfd;
            int prc;
            int64_t rem = deadline - mono_ms();
            if (rem <= 0) {
                errno = ETIMEDOUT;
                fcntl(fd, F_SETFL, flags);
                return -1;
            }
            int wait_ms = (rem > 250) ? 250 : (int)rem;
            pfd.fd = fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            prc = poll(&pfd, 1, wait_ms);
            if (prc < 0) {
                if (errno == EINTR) continue;
                fcntl(fd, F_SETFL, flags);
                return -1;
            }
            if (prc == 0) continue;
            if (pfd.revents & POLLNVAL) {
                errno = EBADF;
                fcntl(fd, F_SETFL, flags);
                return -1;
            }
            if (pfd.revents & (POLLERR | POLLHUP | POLLOUT)) {
                int so_err = 0;
                socklen_t len = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) < 0) {
                    fcntl(fd, F_SETFL, flags);
                    return -1;
                }
                if (so_err != 0) {
                    errno = so_err;
                    fcntl(fd, F_SETFL, flags);
                    return -1;
                }
                if ((pfd.revents & (POLLERR | POLLHUP)) && !(pfd.revents & POLLOUT)) {
                    errno = ECONNREFUSED;
                    fcntl(fd, F_SETFL, flags);
                    return -1;
                }
                break;
            }
        }
    }

    if (fcntl(fd, F_SETFL, flags) < 0) return -1;
    set_socket_timeouts(fd);
    return 0;
}

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    char            host[256];
    char            port[16];
    int             done;
    int             abandoned;
    int             gai_rc;
    struct addrinfo *res;
} DnsJob;

static void dns_job_destroy(DnsJob *job)
{
    if (job->res) {
        freeaddrinfo(job->res);
        job->res = NULL;
    }
    pthread_cond_destroy(&job->cv);
    pthread_mutex_destroy(&job->mu);
    free(job);
}

static void *dns_resolve_worker(void *arg)
{
    DnsJob *job = (DnsJob *)arg;
    struct addrinfo hints;
    struct addrinfo *res = NULL;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    int rc = getaddrinfo(job->host, job->port, &hints, &res);

    pthread_mutex_lock(&job->mu);
    job->gai_rc = rc;
    job->res = (rc == 0) ? res : NULL;
    job->done = 1;
    int abandoned = job->abandoned;
    if (!abandoned) {
        pthread_cond_signal(&job->cv);
    }
    pthread_mutex_unlock(&job->mu);

    if (abandoned) {
        dns_job_destroy(job);
    }
    return NULL;
}

/* Bounded, abort-responsive DNS resolution using a detached worker thread.
 * Returns 0 and sets *out_res on success; -1 on abort/timeout/DNS error. */
static int resolve_host_bounded(const char *host, const char *port_str,
                                int timeout_ms, struct addrinfo **out_res,
                                char *err, size_t err_sz)
{
    *out_res = NULL;
    if (http_is_aborted()) {
        errno = ECANCELED;
        snprintf(err, err_sz, "DNS aborted");
        return -1;
    }

    DnsJob *job = (DnsJob *)calloc(1, sizeof(*job));
    if (!job) {
        snprintf(err, err_sz, "DNS out of memory");
        return -1;
    }
    if (snprintf(job->host, sizeof(job->host), "%s", host) >= (int)sizeof(job->host) ||
        snprintf(job->port, sizeof(job->port), "%s", port_str) >= (int)sizeof(job->port)) {
        free(job);
        snprintf(err, err_sz, "Host or port too long");
        return -1;
    }
    if (pthread_mutex_init(&job->mu, NULL) != 0) {
        free(job);
        snprintf(err, err_sz, "DNS mutex init failed");
        return -1;
    }
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    int crc = pthread_cond_init(&job->cv, &ca);
    pthread_condattr_destroy(&ca);
    if (crc != 0) {
        pthread_mutex_destroy(&job->mu);
        free(job);
        snprintf(err, err_sz, "DNS cond init failed");
        return -1;
    }

    pthread_attr_t ta;
    pthread_attr_init(&ta);
    pthread_attr_setdetachstate(&ta, PTHREAD_CREATE_DETACHED);
    pthread_t thr;
    int trc = pthread_create(&thr, &ta, dns_resolve_worker, job);
    pthread_attr_destroy(&ta);
    if (trc != 0) {
        pthread_cond_destroy(&job->cv);
        pthread_mutex_destroy(&job->mu);
        free(job);
        snprintf(err, err_sz, "DNS thread create failed");
        return -1;
    }

    int64_t deadline = mono_ms() + (timeout_ms > 0 ? timeout_ms : HTTP_DNS_TIMEOUT_MS);
    pthread_mutex_lock(&job->mu);
    while (!job->done) {
        if (http_is_aborted()) {
            job->abandoned = 1;
            pthread_mutex_unlock(&job->mu);
            errno = ECANCELED;
            snprintf(err, err_sz, "DNS aborted");
            return -1;
        }
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) {
            job->abandoned = 1;
            pthread_mutex_unlock(&job->mu);
            errno = ETIMEDOUT;
            snprintf(err, err_sz, "DNS timeout");
            return -1;
        }
        int wait_ms = (rem > 100) ? 100 : (int)rem;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        ts.tv_sec += wait_ms / 1000;
        ts.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec++;
            ts.tv_nsec -= 1000000000L;
        }
        (void)pthread_cond_timedwait(&job->cv, &job->mu, &ts);
    }

    int gai_rc = job->gai_rc;
    struct addrinfo *res = job->res;
    job->res = NULL;
    pthread_mutex_unlock(&job->mu);
    dns_job_destroy(job);

    if (gai_rc != 0 || !res) {
        if (res) freeaddrinfo(res);
        snprintf(err, err_sz, "DNS failed: %s", gai_strerror(gai_rc));
        return -1;
    }
    *out_res = res;
    return 0;
}

static int dial_host(const char *host, int port, char *err, size_t err_sz)
{
    struct in_addr ipv4;
    struct in6_addr ipv6;
    struct addrinfo *res = NULL;
    struct addrinfo *rp;
    char port_str[16];
    char ebuf[128];

    if (inet_pton(AF_INET, host, &ipv4) == 1) {
        struct sockaddr_in sin;
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            fmt_errno(errno, ebuf, sizeof(ebuf));
            snprintf(err, err_sz, "socket() failed: %s", ebuf);
            return -1;
        }
        memset(&sin, 0, sizeof(sin));
        sin.sin_family = AF_INET;
        sin.sin_port = htons((uint16_t)port);
        sin.sin_addr = ipv4;
        if (connect_with_timeout(fd, (struct sockaddr *)&sin, sizeof(sin), HTTP_TIMEOUT_MS) < 0) {
            fmt_errno(errno, ebuf, sizeof(ebuf));
            snprintf(err, err_sz, "connect() failed: %s", ebuf);
            close(fd);
            return -1;
        }
        return fd;
    }

    if (inet_pton(AF_INET6, host, &ipv6) == 1) {
        struct sockaddr_in6 sin6;
        int fd = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            fmt_errno(errno, ebuf, sizeof(ebuf));
            snprintf(err, err_sz, "socket() failed: %s", ebuf);
            return -1;
        }
        memset(&sin6, 0, sizeof(sin6));
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = htons((uint16_t)port);
        sin6.sin6_addr = ipv6;
        if (connect_with_timeout(fd, (struct sockaddr *)&sin6, sizeof(sin6), HTTP_TIMEOUT_MS) < 0) {
            fmt_errno(errno, ebuf, sizeof(ebuf));
            snprintf(err, err_sz, "connect() failed: %s", ebuf);
            close(fd);
            return -1;
        }
        return fd;
    }

    snprintf(port_str, sizeof(port_str), "%d", port);

    if (resolve_host_bounded(host, port_str, HTTP_DNS_TIMEOUT_MS, &res, err, err_sz) != 0) {
        return -1;
    }

    int64_t overall_deadline = mono_ms() + HTTP_TIMEOUT_MS;
    for (rp = res; rp != NULL; rp = rp->ai_next) {
        if (http_is_aborted()) break;
        int64_t rem = overall_deadline - mono_ms();
        if (rem <= 0) break;
        int attempt_ms = (rp->ai_next && rem > 5000) ? 5000 : (int)rem;
        int fd = socket(rp->ai_family, rp->ai_socktype | SOCK_CLOEXEC, rp->ai_protocol);
        if (fd < 0) continue;
        if (connect_with_timeout(fd, rp->ai_addr, rp->ai_addrlen, attempt_ms) == 0) {
            freeaddrinfo(res);
            return fd;
        }
        close(fd);
    }

    freeaddrinfo(res);
    snprintf(err, err_sz, "Unable to connect to %.64s:%d", host, port);
    return -1;
}

static int send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;

    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static ssize_t recv_raw(int fd, void *buf, size_t cap)
{
    int64_t deadline = mono_ms() + HTTP_TIMEOUT_MS;
    for (;;) {
        if (http_is_aborted()) {
            errno = ECANCELED;
            return -1;
        }
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }
        struct pollfd pfd = { fd, POLLIN, 0 };
        int wait_ms = (rem > 250) ? 250 : (int)rem;
        int prc = poll(&pfd, 1, wait_ms);
        if (prc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (prc == 0) continue;
        ssize_t n = recv(fd, buf, cap, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        return n;
    }
}

static int sr_fill(SockReader *sr)
{
    uint8_t tmp[4096];
    ssize_t n;

    if (sr->eof || sr->err) return -1;
    if (sr->deadline_ms > 0 && mono_ms() > sr->deadline_ms) {
        sr->err = 1;
        errno = ETIMEDOUT;
        return -1;
    }
    n = recv_raw(sr->fd, tmp, sizeof(tmp));
    if (n < 0) {
        sr->err = 1;
        return -1;
    }
    if (n == 0) {
        sr->eof = 1;
        return 0;
    }

    if (sr->pos > 0) {
        size_t rem = sr->len - sr->pos;
        if (rem > 0) memmove(sr->buf, sr->buf + sr->pos, rem);
        sr->len = rem;
        sr->pos = 0;
    }

    size_t need = sr->len + (size_t)n;
    if (need > sr->cap) {
        size_t new_cap = sr->cap ? sr->cap : 4096;
        while (new_cap < need) new_cap *= 2;
        uint8_t *nbuf = (uint8_t *)realloc(sr->buf, new_cap);
        if (!nbuf) {
            sr->err = 1;
            return -1;
        }
        sr->buf = nbuf;
        sr->cap = new_cap;
    }
    memcpy(sr->buf + sr->len, tmp, (size_t)n);
    sr->len += (size_t)n;
    return 1;
}

static int sr_read_byte(SockReader *sr)
{
    while (sr->pos >= sr->len) {
        int r = sr_fill(sr);
        if (r <= 0) return -1;
    }
    return (int)sr->buf[sr->pos++];
}

static int sr_read_line(SockReader *sr, char *line, size_t cap)
{
    size_t i = 0;
    for (;;) {
        int c = sr_read_byte(sr);
        if (c < 0) return -1;
        if (c == '\n') {
            if (i > 0 && line[i - 1] == '\r') i--;
            line[i] = '\0';
            return 0;
        }
        if (i + 1 < cap) line[i++] = (char)c;
        else return -1;
    }
}

static int sr_read_exact(SockReader *sr, uint8_t *dst, size_t n)
{
    size_t got = 0;

    if (sr->pos < sr->len) {
        size_t avail = sr->len - sr->pos;
        size_t take = avail < n ? avail : n;
        memcpy(dst, sr->buf + sr->pos, take);
        sr->pos += take;
        got += take;
    }

    while (got < n) {
        if (sr->deadline_ms > 0 && mono_ms() > sr->deadline_ms) {
            sr->err = 1;
            errno = ETIMEDOUT;
            return -1;
        }
        ssize_t r = recv_raw(sr->fd, dst + got, n - got);
        if (r < 0) {
            sr->err = 1;
            return -1;
        }
        if (r == 0) {
            sr->eof = 1;
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int read_body_chunked(SockReader *sr, uint8_t **out_buf, size_t *out_len)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    size_t cap = 0;

    for (;;) {
        char line[256];
        char *endp = NULL;
        unsigned long long chunk_sz;
        uint8_t *nbuf;

        if (sr_read_line(sr, line, sizeof(line)) < 0) {
            free(buf);
            return -1;
        }
        if (!isxdigit((unsigned char)line[0])) {
            free(buf);
            return -1;
        }
        errno = 0;
        chunk_sz = strtoull(line, &endp, 16);
        if (errno != 0 || endp == line) {
            free(buf);
            return -1;
        }
        while (*endp == ' ' || *endp == '\t') endp++;
        if (*endp != '\0' && *endp != ';') {
            free(buf);
            return -1;
        }
        if (chunk_sz == 0) {
            /* Consume optional trailers and terminating empty line for clean Keep-Alive reuse */
            for (;;) {
                if (sr_read_line(sr, line, sizeof(line)) < 0) {
                    free(buf);
                    return -1;
                }
                if (line[0] == '\0') break;
            }
            break;
        }
        if (chunk_sz > HTTP_MAX_BODY_BYTES || len > HTTP_MAX_BODY_BYTES - (size_t)chunk_sz) {
            free(buf);
            return -1;
        }

        if (len + (size_t)chunk_sz + 1 > cap) {
            size_t new_cap = cap ? cap : 4096;
            while (new_cap < len + (size_t)chunk_sz + 1) {
                if (new_cap > HTTP_MAX_BODY_BYTES / 2) {
                    new_cap = HTTP_MAX_BODY_BYTES + 1;
                    break;
                }
                new_cap *= 2;
            }
            if (new_cap < len + (size_t)chunk_sz + 1) {
                new_cap = len + (size_t)chunk_sz + 1;
            }
            nbuf = (uint8_t *)realloc(buf, new_cap);
            if (!nbuf) {
                free(buf);
                return -1;
            }
            buf = nbuf;
            cap = new_cap;
        }

        if (sr_read_exact(sr, buf + len, (size_t)chunk_sz) < 0) {
            free(buf);
            return -1;
        }
        len += (size_t)chunk_sz;

        if (sr_read_line(sr, line, sizeof(line)) < 0 || line[0] != '\0') {
            free(buf);
            return -1;
        }
    }

    if (!buf) {
        buf = (uint8_t *)malloc(1);
        if (!buf) return -1;
    }
    buf[len] = '\0';
    *out_buf = buf;
    *out_len = len;
    return 0;
}

static int read_body_content_length(SockReader *sr, uint64_t content_len, uint8_t **out_buf, size_t *out_len)
{
    uint8_t *buf;

    if (content_len > HTTP_MAX_BODY_BYTES) return -1;
    buf = (uint8_t *)malloc((size_t)content_len + 1);
    if (!buf) return -1;

    if (content_len > 0) {
        if (sr_read_exact(sr, buf, (size_t)content_len) < 0) {
            free(buf);
            return -1;
        }
    }
    buf[content_len] = '\0';
    *out_buf = buf;
    *out_len = (size_t)content_len;
    return 0;
}

static int read_body_until_eof(SockReader *sr, uint8_t **out_buf, size_t *out_len)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    size_t cap = 0;

    if (sr->pos < sr->len) {
        size_t rem = sr->len - sr->pos;
        if (rem > HTTP_MAX_BODY_BYTES) return -1;
        cap = rem + 4096;
        if (cap > HTTP_MAX_BODY_BYTES + 1) cap = HTTP_MAX_BODY_BYTES + 1;
        buf = (uint8_t *)malloc(cap);
        if (!buf) return -1;
        memcpy(buf, sr->buf + sr->pos, rem);
        len = rem;
        sr->pos = sr->len;
    } else {
        cap = 4096;
        buf = (uint8_t *)malloc(cap);
        if (!buf) return -1;
    }

    for (;;) {
        uint8_t tmp[4096];
        if (sr->deadline_ms > 0 && mono_ms() > sr->deadline_ms) {
            free(buf);
            errno = ETIMEDOUT;
            return -1;
        }
        ssize_t n = recv_raw(sr->fd, tmp, sizeof(tmp));
        if (n < 0) {
            free(buf);
            return -1;
        }
        if (n == 0) break;
        if ((size_t)n > HTTP_MAX_BODY_BYTES - len) {
            free(buf);
            return -1;
        }
        if (len + (size_t)n + 1 > cap) {
            size_t new_cap = cap;
            while (new_cap < len + (size_t)n + 1) {
                if (new_cap > HTTP_MAX_BODY_BYTES / 2) {
                    new_cap = HTTP_MAX_BODY_BYTES + 1;
                    break;
                }
                new_cap *= 2;
            }
            if (new_cap < len + (size_t)n + 1) {
                new_cap = len + (size_t)n + 1;
            }
            uint8_t *nbuf = (uint8_t *)realloc(buf, new_cap);
            if (!nbuf) {
                free(buf);
                return -1;
            }
            buf = nbuf;
            cap = new_cap;
        }
        memcpy(buf + len, tmp, (size_t)n);
        len += (size_t)n;
    }

    buf[len] = '\0';
    *out_buf = buf;
    *out_len = len;
    return 0;
}

typedef struct {
    int status;
    int is_http10;
    int is_chunked;
    int is_gzip;
    int conn_close;
    int has_content_length;
    uint64_t content_length;
    int has_content_range;
    uint64_t content_range_start;
    char location[2048];
} ParsedHeaders;

static int parse_headers(const char *hdr_text, size_t hdr_len, ParsedHeaders *ph)
{
    const char *p = hdr_text;
    const char *end = hdr_text + hdr_len;
    const char *eol;
    int first_line = 1;

    memset(ph, 0, sizeof(*ph));

    while (p < end) {
        const char *line_end;
        size_t line_len;

        eol = (const char *)memchr(p, '\n', (size_t)(end - p));
        line_end = eol ? eol : end;
        line_len = (size_t)(line_end - p);
        if (line_len > 0 && p[line_len - 1] == '\r') {
            line_len--;
        }

        if (first_line) {
            first_line = 0;
            if (line_len < 12 || strncasecmp(p, "HTTP/1.", 7) != 0) return -1;
            if (p[7] == '0') ph->is_http10 = 1;
            const char *sp = (const char *)memchr(p, ' ', line_len);
            if (!sp) return -1;
            while (sp < p + line_len && *sp == ' ') sp++;
            if (sp + 3 > p + line_len ||
                !isdigit((unsigned char)sp[0]) ||
                !isdigit((unsigned char)sp[1]) ||
                !isdigit((unsigned char)sp[2])) {
                return -1;
            }
            ph->status = (sp[0] - '0') * 100 + (sp[1] - '0') * 10 + (sp[2] - '0');
        } else if (line_len > 0) {
            const char *colon = (const char *)memchr(p, ':', line_len);
            if (colon) {
                size_t klen = (size_t)(colon - p);
                const char *val = colon + 1;
                size_t vlen = (size_t)((p + line_len) - val);

                while (vlen > 0 && (*val == ' ' || *val == '\t')) {
                    val++;
                    vlen--;
                }
                while (vlen > 0 && (val[vlen - 1] == ' ' || val[vlen - 1] == '\t')) {
                    vlen--;
                }

                if (klen == 14 && strncasecmp(p, "Content-Length", 14) == 0) {
                    char num_buf[32];
                    if (vlen == 0 || vlen >= sizeof(num_buf)) return -1;
                    for (size_t i = 0; i < vlen; i++) {
                        if (!isdigit((unsigned char)val[i])) return -1;
                    }
                    memcpy(num_buf, val, vlen);
                    num_buf[vlen] = '\0';
                    char *ep = NULL;
                    errno = 0;
                    unsigned long long cl = strtoull(num_buf, &ep, 10);
                    if (errno != 0 || !ep || (size_t)(ep - num_buf) != vlen) return -1;
                    if (ph->has_content_length && ph->content_length != (uint64_t)cl) return -1;
                    ph->has_content_length = 1;
                    ph->content_length = (uint64_t)cl;
                } else if (klen == 13 && strncasecmp(p, "Content-Range", 13) == 0) {
                    if (vlen > 6 && strncasecmp(val, "bytes ", 6) == 0 && isdigit((unsigned char)val[6])) {
                        char cr_buf[64];
                        size_t clen = vlen < sizeof(cr_buf) - 1 ? vlen : sizeof(cr_buf) - 1;
                        memcpy(cr_buf, val, clen);
                        cr_buf[clen] = '\0';
                        char *ep = NULL;
                        errno = 0;
                        unsigned long long start_off = strtoull(cr_buf + 6, &ep, 10);
                        if (errno == 0 && ep && *ep == '-') {
                            ph->has_content_range = 1;
                            ph->content_range_start = (uint64_t)start_off;
                        }
                    }
                } else if (klen == 17 && strncasecmp(p, "Transfer-Encoding", 17) == 0) {
                    char te_buf[128];
                    size_t copy_len = vlen < sizeof(te_buf) - 1 ? vlen : sizeof(te_buf) - 1;
                    memcpy(te_buf, val, copy_len);
                    te_buf[copy_len] = '\0';
                    if (ci_strstr(te_buf, "chunked") != NULL) {
                        ph->is_chunked = 1;
                    }
                } else if (klen == 16 && strncasecmp(p, "Content-Encoding", 16) == 0) {
                    char ce_buf[64];
                    size_t copy_len = vlen < sizeof(ce_buf) - 1 ? vlen : sizeof(ce_buf) - 1;
                    memcpy(ce_buf, val, copy_len);
                    ce_buf[copy_len] = '\0';
                    if (ci_strstr(ce_buf, "gzip") != NULL) {
                        ph->is_gzip = 1;
                    }
                } else if (klen == 10 && strncasecmp(p, "Connection", 10) == 0) {
                    char cn_buf[64];
                    size_t copy_len = vlen < sizeof(cn_buf) - 1 ? vlen : sizeof(cn_buf) - 1;
                    memcpy(cn_buf, val, copy_len);
                    cn_buf[copy_len] = '\0';
                    if (ci_strstr(cn_buf, "close") != NULL) {
                        ph->conn_close = 1;
                    }
                } else if (klen == 8 && strncasecmp(p, "Location", 8) == 0) {
                    if (vlen >= sizeof(ph->location)) return -1;
                    for (size_t i = 0; i < vlen; i++) {
                        unsigned char c = (unsigned char)val[i];
                        if (c < 0x20 || c == 0x7F) return -1;
                    }
                    memcpy(ph->location, val, vlen);
                    ph->location[vlen] = '\0';
                }
            }
        }

        if (!eol) break;
        p = eol + 1;
    }

    return ph->status > 0 ? 0 : -1;
}

static int find_header_end(const uint8_t *buf, size_t len, size_t start_off,
                           size_t *hdr_end, size_t *sep_len)
{
    size_t i = start_off;
    for (; i + 1 < len; i++) {
        if (i + 3 < len && buf[i] == '\r' && buf[i + 1] == '\n' &&
            buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            *hdr_end = i;
            *sep_len = 4;
            return 1;
        }
        if (buf[i] == '\n' && buf[i + 1] == '\n') {
            *hdr_end = i;
            *sep_len = 2;
            return 1;
        }
    }
    return 0;
}

static int is_same_origin(const ParsedUrl *a, const ParsedUrl *b)
{
    if (!a || !b) return 0;
    return (a->port == b->port && strcasecmp(a->host, b->host) == 0);
}

static void strip_auth_headers(const char *headers, char *out, size_t out_sz)
{
    if (!out || out_sz == 0) return;
    if (!headers || !headers[0]) {
        out[0] = '\0';
        return;
    }
    char *copy = NULL;
    if (headers == out) {
        size_t sl = strlen(headers);
        copy = (char *)malloc(sl + 1);
        if (!copy) {
            out[0] = '\0';
            return;
        }
        memcpy(copy, headers, sl + 1);
        headers = copy;
    }
    out[0] = '\0';
    size_t pos = 0;
    const char *p = headers;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p + 1) : strlen(p);
        int is_auth = (strncasecmp(p, "Authorization:", 14) == 0 ||
                       strncasecmp(p, "X-Emby-Authorization:", 21) == 0 ||
                       strncasecmp(p, "X-MediaBrowser-Token:", 21) == 0);
        if (!is_auth && pos + len < out_sz) {
            memcpy(out + pos, p, len);
            pos += len;
        }
        if (!eol) break;
        p = eol + 1;
    }
    out[pos] = '\0';
    free(copy);
}

static int build_redirect_url(const ParsedUrl *cur, const char *location, char *dst, size_t dst_sz)
{
    char host_fmt[264];
    if (strchr(cur->host, ':') != NULL) {
        snprintf(host_fmt, sizeof(host_fmt), "[%s]", cur->host);
    } else {
        snprintf(host_fmt, sizeof(host_fmt), "%s", cur->host);
    }

    if (strncasecmp(location, "http://", 7) == 0 || strncasecmp(location, "https://", 8) == 0) {
        if (strlen(location) >= dst_sz) return -1;
        snprintf(dst, dst_sz, "%s", location);
        return 0;
    }

    if (location[0] == '/') {
        int n;
        if (cur->port == 80) {
            n = snprintf(dst, dst_sz, "http://%s%s", host_fmt, location);
        } else {
            n = snprintf(dst, dst_sz, "http://%s:%d%s", host_fmt, cur->port, location);
        }
        return (n > 0 && (size_t)n < dst_sz) ? 0 : -1;
    }

    {
        char base_path[2048];
        char *last_slash;
        int n;
        snprintf(base_path, sizeof(base_path), "%s", cur->path);
        last_slash = strrchr(base_path, '/');
        if (last_slash) last_slash[1] = '\0';
        else snprintf(base_path, sizeof(base_path), "/");
        if (cur->port == 80) {
            n = snprintf(dst, dst_sz, "http://%s%s%s", host_fmt, base_path, location);
        } else {
            n = snprintf(dst, dst_sz, "http://%s:%d%s%s", host_fmt, cur->port, base_path, location);
        }
        return (n > 0 && (size_t)n < dst_sz) ? 0 : -1;
    }
}

static int open_http_response_ex(const char *method, const ParsedUrl *u,
                                 const char *extra_headers, uint64_t range_start,
                                 const char *body, const char *content_type,
                                 int use_keepalive, int accept_gzip,
                                 int *fd_out, uint8_t **hdr_buf_out,
                                 size_t *hdr_cap_out,
                                 size_t *hdr_len_out, size_t *hdr_end_out,
                                 size_t *sep_len_out, ParsedHeaders *ph_out,
                                 char *err_out, size_t err_sz)
{
    int fd;
    char *req_buf = NULL;
    size_t req_cap;
    size_t req_len = 0;
    size_t body_len = body ? strlen(body) : 0;
    int n;

    uint8_t *hdr_buf = NULL;
    size_t hdr_cap = 4096;
    size_t hdr_len = 0;
    size_t hdr_end = 0;
    size_t sep_len = 0;
    char ebuf[128];

    if (has_bad_url_chars(method) || has_crlf(content_type)) {
        snprintf(err_out, err_sz, "Invalid HTTP method or header");
        return -1;
    }

    req_cap = 1024 + strlen(u->path) + strlen(u->host) +
              (extra_headers ? strlen(extra_headers) : 0) +
              (content_type ? strlen(content_type) : 0);
    req_buf = (char *)malloc(req_cap);
    if (!req_buf) {
        snprintf(err_out, err_sz, "Out of memory");
        return -1;
    }

    char host_hdr[264];
    if (strchr(u->host, ':') != NULL) {
        snprintf(host_hdr, sizeof(host_hdr), "[%s]", u->host);
    } else {
        snprintf(host_hdr, sizeof(host_hdr), "%s", u->host);
    }

    const char *conn_hdr = use_keepalive ? "keep-alive" : "close";
    const char *ae_line = accept_gzip ? "Accept-Encoding: gzip\r\n" : "";

    if (u->port == 80) {
        n = snprintf(req_buf, req_cap,
                     "%s %s HTTP/1.1\r\n"
                     "Host: %s\r\n"
                     "User-Agent: JellyfinBrick/1.0\r\n"
                     "Accept: */*\r\n"
                     "%s"
                     "Connection: %s\r\n",
                     method, u->path, host_hdr, ae_line, conn_hdr);
    } else {
        n = snprintf(req_buf, req_cap,
                     "%s %s HTTP/1.1\r\n"
                     "Host: %s:%d\r\n"
                     "User-Agent: JellyfinBrick/1.0\r\n"
                     "Accept: */*\r\n"
                     "%s"
                     "Connection: %s\r\n",
                     method, u->path, host_hdr, u->port, ae_line, conn_hdr);
    }
    if (n < 0 || (size_t)n >= req_cap) {
        free(req_buf);
        snprintf(err_out, err_sz, "Request header too large");
        return -1;
    }
    req_len = (size_t)n;

    if (extra_headers && extra_headers[0] != '\0') {
        size_t eh_len = strlen(extra_headers);
        int needs_crlf = !(eh_len >= 2 && extra_headers[eh_len - 2] == '\r' && extra_headers[eh_len - 1] == '\n');
        n = snprintf(req_buf + req_len, req_cap - req_len,
                     needs_crlf ? "%s\r\n" : "%s", extra_headers);
        if (n < 0 || (size_t)n >= req_cap - req_len) {
            free(req_buf);
            snprintf(err_out, err_sz, "Extra headers too large");
            return -1;
        }
        req_len += (size_t)n;
    }

    if (range_start > 0) {
        n = snprintf(req_buf + req_len, req_cap - req_len,
                     "Range: bytes=%llu-\r\n", (unsigned long long)range_start);
        if (n < 0 || (size_t)n >= req_cap - req_len) {
            free(req_buf);
            snprintf(err_out, err_sz, "Range header too large");
            return -1;
        }
        req_len += (size_t)n;
    }

    if (body != NULL) {
        if (content_type && content_type[0] != '\0') {
            n = snprintf(req_buf + req_len, req_cap - req_len,
                         "Content-Type: %s\r\n", content_type);
            if (n < 0 || (size_t)n >= req_cap - req_len) {
                free(req_buf);
                snprintf(err_out, err_sz, "Content-Type header too large");
                return -1;
            }
            req_len += (size_t)n;
        }
        n = snprintf(req_buf + req_len, req_cap - req_len,
                     "Content-Length: %zu\r\n", body_len);
        if (n < 0 || (size_t)n >= req_cap - req_len) {
            free(req_buf);
            snprintf(err_out, err_sz, "Content-Length header too large");
            return -1;
        }
        req_len += (size_t)n;
    }

    if (req_len + 2 >= req_cap) {
        free(req_buf);
        snprintf(err_out, err_sz, "Request buffer overflow");
        return -1;
    }
    req_buf[req_len++] = '\r';
    req_buf[req_len++] = '\n';

    hdr_buf = (uint8_t *)malloc(hdr_cap);
    if (!hdr_buf) {
        free(req_buf);
        snprintf(err_out, err_sz, "Out of memory");
        return -1;
    }

    for (int conn_try = 0; conn_try < 2; conn_try++) {
        int reused = 0;
        fd = -1;
        if (use_keepalive && conn_try == 0) {
            fd = pool_take(u->host, u->port);
            if (fd >= 0) reused = 1;
        }
        if (fd < 0) {
            fd = dial_host(u->host, u->port, err_out, err_sz);
            if (fd < 0) {
                free(req_buf);
                free(hdr_buf);
                return -1;
            }
        }

        if (send_all(fd, req_buf, req_len) < 0) {
            int saved = errno;
            close(fd);
            if (reused) continue;
            fmt_errno(saved, ebuf, sizeof(ebuf));
            snprintf(err_out, err_sz, "send() failed: %s", ebuf);
            free(req_buf);
            free(hdr_buf);
            return -1;
        }

        if (body != NULL && body_len > 0) {
            if (send_all(fd, body, body_len) < 0) {
                int saved = errno;
                close(fd);
                if (reused) continue;
                fmt_errno(saved, ebuf, sizeof(ebuf));
                snprintf(err_out, err_sz, "send() body failed: %s", ebuf);
                free(req_buf);
                free(hdr_buf);
                return -1;
            }
        }

        hdr_len = 0;
        hdr_end = 0;
        sep_len = 0;
        int retry_stale = 0;
        int got_final_hdr = 0;
        int64_t hdr_deadline = mono_ms() + HTTP_TIMEOUT_MS;
        for (int interim = 0; interim < 8; interim++) {
            int found_hdr = 0;
            size_t scan_from = 0;
            if (find_header_end(hdr_buf, hdr_len, 0, &hdr_end, &sep_len)) {
                found_hdr = 1;
            }
            while (!found_hdr) {
                if (mono_ms() > hdr_deadline) {
                    snprintf(err_out, err_sz, "HTTP header timeout");
                    free(req_buf);
                    free(hdr_buf);
                    close(fd);
                    return -1;
                }
                if (hdr_len >= hdr_cap) {
                    if (hdr_cap >= HTTP_MAX_HDR_BYTES) {
                        snprintf(err_out, err_sz, "Response headers too large");
                        free(req_buf);
                        free(hdr_buf);
                        close(fd);
                        return -1;
                    }
                    size_t new_cap = hdr_cap * 2;
                    if (new_cap > HTTP_MAX_HDR_BYTES) new_cap = HTTP_MAX_HDR_BYTES;
                    uint8_t *nbuf = (uint8_t *)realloc(hdr_buf, new_cap);
                    if (!nbuf) {
                        snprintf(err_out, err_sz, "Out of memory");
                        free(req_buf);
                        free(hdr_buf);
                        close(fd);
                        return -1;
                    }
                    hdr_buf = nbuf;
                    hdr_cap = new_cap;
                }

                size_t prev_len = hdr_len;
                ssize_t r = recv_raw(fd, hdr_buf + hdr_len, hdr_cap - hdr_len);
                if (r < 0) {
                    if (reused && hdr_len == 0 && !http_is_aborted()) {
                        retry_stale = 1;
                        break;
                    }
                    fmt_errno(errno, ebuf, sizeof(ebuf));
                    snprintf(err_out, err_sz, "recv() failed: %s", ebuf);
                    free(req_buf);
                    free(hdr_buf);
                    close(fd);
                    return -1;
                }
                if (r == 0) {
                    if (reused && hdr_len == 0) retry_stale = 1;
                    break;
                }
                hdr_len += (size_t)r;
                scan_from = (prev_len >= 3) ? (prev_len - 3) : 0;
                if (find_header_end(hdr_buf, hdr_len, scan_from, &hdr_end, &sep_len)) {
                    found_hdr = 1;
                    break;
                }
            }

            if (retry_stale) break;

            if (!found_hdr) {
                snprintf(err_out, err_sz, "Incomplete HTTP response headers");
                free(req_buf);
                free(hdr_buf);
                close(fd);
                return -1;
            }

            if (parse_headers((const char *)hdr_buf, hdr_end, ph_out) < 0) {
                snprintf(err_out, err_sz, "Malformed HTTP headers");
                free(req_buf);
                free(hdr_buf);
                close(fd);
                return -1;
            }

            if (ph_out->status >= 100 && ph_out->status < 200 && ph_out->status != 101) {
                size_t adv = hdr_end + sep_len;
                size_t rem = hdr_len - adv;
                if (rem > 0) memmove(hdr_buf, hdr_buf + adv, rem);
                hdr_len = rem;
                continue;
            }
            got_final_hdr = 1;
            break;
        }

        if (retry_stale) {
            close(fd);
            continue;
        }

        if (!got_final_hdr) {
            snprintf(err_out, err_sz, "Too many interim 1xx HTTP responses");
            free(req_buf);
            free(hdr_buf);
            close(fd);
            return -1;
        }

        free(req_buf);
        *fd_out = fd;
        *hdr_buf_out = hdr_buf;
        if (hdr_cap_out) *hdr_cap_out = hdr_cap;
        *hdr_len_out = hdr_len;
        *hdr_end_out = hdr_end;
        *sep_len_out = sep_len;
        return 0;
    }

    free(req_buf);
    free(hdr_buf);
    return -1;
}

static int open_http_response(const char *method, const ParsedUrl *u,
                              const char *extra_headers, uint64_t range_start,
                              const char *body, const char *content_type,
                              int *fd_out, uint8_t **hdr_buf_out,
                              size_t *hdr_cap_out,
                              size_t *hdr_len_out, size_t *hdr_end_out,
                              size_t *sep_len_out, ParsedHeaders *ph_out,
                              char *err_out, size_t err_sz)
{
    return open_http_response_ex(method, u, extra_headers, range_start, body, content_type,
                                 0, 0, fd_out, hdr_buf_out, hdr_cap_out, hdr_len_out,
                                 hdr_end_out, sep_len_out, ph_out, err_out, err_sz);
}

static int perform_single_http(const char *method, const ParsedUrl *u,
                               const char *extra_headers, const char *body,
                               const char *content_type, int allow_redirect_skip,
                               HttpResponse *out, ParsedHeaders *ph_out)
{
    int fd = -1;
    uint8_t *hdr_buf = NULL;
    size_t hdr_cap = 0;
    size_t hdr_len = 0;
    size_t hdr_end = 0;
    size_t sep_len = 0;
    SockReader sr;

    if (open_http_response_ex(method, u, extra_headers, 0, body, content_type,
                              1, 1,
                              &fd, &hdr_buf, &hdr_cap, &hdr_len, &hdr_end, &sep_len,
                              ph_out, out->error, sizeof(out->error)) < 0) {
        return -1;
    }

    out->status = ph_out->status;

    if (allow_redirect_skip &&
        (ph_out->status == 301 || ph_out->status == 302 || ph_out->status == 303 ||
         ph_out->status == 307 || ph_out->status == 308) &&
        ph_out->location[0] != '\0') {
        free(hdr_buf);
        close(fd);
        return 0;
    }

    int can_keepalive = (!ph_out->is_http10 && !ph_out->conn_close);

    if (ph_out->status == 204 || ph_out->status == 304 || strcasecmp(method, "HEAD") == 0) {
        out->body = (uint8_t *)malloc(1);
        if (!out->body) {
            set_error(out, "Out of memory");
            free(hdr_buf);
            close(fd);
            return -1;
        }
        out->body[0] = '\0';
        out->len = 0;
        if (can_keepalive && hdr_len == hdr_end + sep_len) pool_put(u->host, u->port, fd);
        else close(fd);
        free(hdr_buf);
        return 0;
    }

    memset(&sr, 0, sizeof(sr));
    sr.fd = fd;
    sr.buf = hdr_buf;
    sr.cap = hdr_cap;
    sr.len = hdr_len;
    sr.pos = hdr_end + sep_len;
    sr.deadline_ms = mono_ms() + 60000;

    int body_rc;
    int framed = 0;
    if (ph_out->is_chunked) {
        body_rc = read_body_chunked(&sr, &out->body, &out->len);
        framed = 1;
    } else if (ph_out->has_content_length) {
        body_rc = read_body_content_length(&sr, ph_out->content_length, &out->body, &out->len);
        framed = 1;
    } else {
        body_rc = read_body_until_eof(&sr, &out->body, &out->len);
    }

    if (body_rc == 0 && can_keepalive && framed && sr.pos == sr.len && !sr.eof && !sr.err) {
        pool_put(u->host, u->port, fd);
    } else {
        close(fd);
    }
    free(sr.buf);

    if (body_rc < 0) {
        set_error(out, "Failed to read HTTP response body");
        out->status = 0;
        out->body = NULL;
        out->len = 0;
        return -1;
    }

    if (ph_out->is_gzip && out->body != NULL) {
        uint8_t *unz = NULL;
        size_t unz_len = 0;
        if (gunzip_body(out->body, out->len, &unz, &unz_len) < 0) {
            free(out->body);
            out->body = NULL;
            out->len = 0;
            out->status = 0;
            set_error(out, "Failed to decompress gzip response");
            return -1;
        }
        free(out->body);
        out->body = unz;
        out->len = unz_len;
    }

    return 0;
}

int http_request_ex(const char *method, const char *url, const char *extra_headers,
                    const char *body, const char *content_type, HttpResponse *out)
{
    char cur_url[2304];
    char cur_method[16];
    char stripped_hdrs[2048];
    const char *orig_headers = extra_headers;
    const char *cur_headers = extra_headers;
    const char *cur_body = body;
    const char *cur_ctype = content_type;
    ParsedUrl orig_pu;
    int has_orig_pu = 0;

    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    memset(&orig_pu, 0, sizeof(orig_pu));

    if (!method || !method[0] || !url || !url[0]) {
        set_error(out, "Invalid method or URL");
        return -1;
    }

    if (snprintf(cur_method, sizeof(cur_method), "%s", method) >= (int)sizeof(cur_method) ||
        snprintf(cur_url, sizeof(cur_url), "%s", url) >= (int)sizeof(cur_url)) {
        set_error(out, "Method or URL too long");
        return -1;
    }

    for (int hop = 0; hop <= HTTP_MAX_REDIRECTS; hop++) {
        ParsedUrl pu;
        ParsedHeaders ph;

        if (parse_url(cur_url, &pu, out->error, sizeof(out->error)) < 0) {
            return -1;
        }
        if (!has_orig_pu) {
            orig_pu = pu;
            has_orig_pu = 1;
        }

        memset(&ph, 0, sizeof(ph));
        if (perform_single_http(cur_method, &pu, cur_headers, cur_body, cur_ctype,
                                hop < HTTP_MAX_REDIRECTS, out, &ph) < 0) {
            return -1;
        }

        if ((ph.status == 301 || ph.status == 302 || ph.status == 303 ||
             ph.status == 307 || ph.status == 308) &&
            ph.location[0] != '\0') {
            if (hop >= HTTP_MAX_REDIRECTS) {
                set_error(out, "Too many redirects");
                http_response_free(out);
                return -1;
            }
            char next_url[2304];
            if (build_redirect_url(&pu, ph.location, next_url, sizeof(next_url)) < 0) {
                set_error(out, "Redirect URL too long");
                http_response_free(out);
                return -1;
            }
            ParsedUrl next_pu;
            if (parse_url(next_url, &next_pu, out->error, sizeof(out->error)) < 0) {
                http_response_free(out);
                return -1;
            }
            int same_orig = is_same_origin(&orig_pu, &next_pu);
            if (same_orig) {
                cur_headers = orig_headers;
            } else {
                strip_auth_headers(orig_headers, stripped_hdrs, sizeof(stripped_hdrs));
                cur_headers = stripped_hdrs[0] ? stripped_hdrs : NULL;
                if ((ph.status == 307 || ph.status == 308) && cur_body != NULL) {
                    set_error(out, "Cross-origin redirect with body blocked");
                    http_response_free(out);
                    return -1;
                }
            }
            if (ph.status == 303 ||
                ((ph.status == 301 || ph.status == 302) && strcasecmp(cur_method, "POST") == 0)) {
                if (strcasecmp(cur_method, "HEAD") != 0) {
                    snprintf(cur_method, sizeof(cur_method), "GET");
                }
                cur_body = NULL;
                cur_ctype = NULL;
            }
            snprintf(cur_url, sizeof(cur_url), "%s", next_url);
            memset(out, 0, sizeof(*out));
            continue;
        }

        return 0;
    }

    set_error(out, "Too many redirects");
    http_response_free(out);
    return -1;
}

int http_request(const char *method, const char *url, const char *bearer_token,
                 const char *body, const char *content_type, HttpResponse *out)
{
    char hdr[1024];
    const char *extra = NULL;
    if (bearer_token && bearer_token[0]) {
        if (has_crlf(bearer_token)) {
            if (out) {
                memset(out, 0, sizeof(*out));
                set_error(out, "Invalid bearer token");
            }
            return -1;
        }
        if (snprintf(hdr, sizeof(hdr), "Authorization: Bearer %s\r\n", bearer_token) >= (int)sizeof(hdr)) {
            if (out) {
                memset(out, 0, sizeof(*out));
                set_error(out, "Bearer token too long");
            }
            return -1;
        }
        extra = hdr;
    }
    return http_request_ex(method, url, extra, body, content_type, out);
}

#define DL_CHUNK_BUF 65536

static ssize_t recv_poll_cancel(int fd, void *buf, size_t cap,
                                HttpProgressFn cb, uint64_t downloaded,
                                uint64_t total, void *ud, int *aborted_out,
                                int64_t *last_cb_ms)
{
    int idle_ms = 0;
    for (;;) {
        struct pollfd pfd;
        int prc;
        int64_t now = mono_ms();
        if (http_is_aborted()) {
            errno = ECANCELED;
            return -1;
        }
        if (cb && (!last_cb_ms || (now - *last_cb_ms) >= 200)) {
            if (last_cb_ms) *last_cb_ms = now;
            if (cb(downloaded, total, ud) != 0) {
                if (aborted_out) *aborted_out = 1;
                return -2;
            }
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        prc = poll(&pfd, 1, 250);
        if (prc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (prc == 0) {
            idle_ms += 250;
            if (idle_ms >= 30000) {
                errno = ETIMEDOUT;
                return -1;
            }
            now = mono_ms();
            if (cb && (!last_cb_ms || (now - *last_cb_ms) >= 200)) {
                if (last_cb_ms) *last_cb_ms = now;
                if (cb(downloaded, total, ud) != 0) {
                    if (aborted_out) *aborted_out = 1;
                    return -2;
                }
            }
            continue;
        }
        ssize_t n = recv(fd, buf, cap, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return -1;
        }
        return n;
    }
}

static int write_file_chunk(FILE *fp, const uint8_t *buf, size_t n,
                            char *err_out, size_t err_sz)
{
    if (n == 0) return 0;
    if (fwrite(buf, 1, n, fp) != n) {
        if (errno == ENOSPC) snprintf(err_out, err_sz, "SD卡空间不足");
        else {
            char ebuf[128];
            fmt_errno(errno, ebuf, sizeof(ebuf));
            snprintf(err_out, err_sz, "Write failed: %s", ebuf);
        }
        return -1;
    }
    return 0;
}

typedef struct {
    int fd;
    uint8_t *buf;
    size_t cap;
    size_t len;
    size_t pos;
    HttpProgressFn cb;
    void *ud;
    uint64_t downloaded;
    uint64_t total_hint;
    int aborted;
    int64_t last_cb_ms;
} DlStreamReader;

static int dsr_read_byte(DlStreamReader *dr, char *err_out, size_t err_sz)
{
    if (dr->pos >= dr->len) {
        ssize_t n = recv_poll_cancel(dr->fd, dr->buf, dr->cap,
                                     dr->cb, dr->downloaded, dr->total_hint,
                                     dr->ud, &dr->aborted, &dr->last_cb_ms);
        if (n == -2) {
            snprintf(err_out, err_sz, "Cancelled");
            return -2;
        }
        if (n < 0) {
            char ebuf[128];
            fmt_errno(errno, ebuf, sizeof(ebuf));
            snprintf(err_out, err_sz, "recv() failed: %s", ebuf);
            return -1;
        }
        if (n == 0) {
            snprintf(err_out, err_sz, "Unexpected EOF");
            return -1;
        }
        dr->pos = 0;
        dr->len = (size_t)n;
    }
    return (int)dr->buf[dr->pos++];
}

static int dsr_read_line(DlStreamReader *dr, char *line, size_t cap,
                         char *err_out, size_t err_sz)
{
    size_t i = 0;
    for (;;) {
        int c = dsr_read_byte(dr, err_out, err_sz);
        if (c < 0) return c;
        if (c == '\n') {
            if (i > 0 && line[i - 1] == '\r') i--;
            line[i] = '\0';
            return 0;
        }
        if (i + 1 < cap) line[i++] = (char)c;
        else {
            snprintf(err_out, err_sz, "Chunk line too long");
            return -1;
        }
    }
}

static int stream_to_file_chunked(int fd, uint8_t *hdr_buf, size_t hdr_cap,
                                  size_t hdr_len, size_t hdr_pos, FILE *fp, uint64_t base_offset,
                                  HttpProgressFn cb, void *ud,
                                  char *err_out, size_t err_sz)
{
    uint8_t *io_buf = (uint8_t *)malloc(DL_CHUNK_BUF);
    if (!io_buf) {
        snprintf(err_out, err_sz, "Out of memory");
        return -1;
    }

    DlStreamReader dr;
    dr.fd = fd;
    dr.buf = hdr_buf;
    dr.cap = hdr_cap;
    dr.len = hdr_len;
    dr.pos = hdr_pos;
    dr.cb = cb;
    dr.ud = ud;
    dr.downloaded = base_offset;
    dr.total_hint = 0;
    dr.aborted = 0;
    dr.last_cb_ms = mono_ms();

    for (;;) {
        char line[256];
        char *endp = NULL;
        unsigned long long chunk_sz;
        int lrc = dsr_read_line(&dr, line, sizeof(line), err_out, err_sz);
        if (lrc < 0) {
            free(io_buf);
            return lrc;
        }
        if (!isxdigit((unsigned char)line[0])) {
            free(io_buf);
            snprintf(err_out, err_sz, "Malformed chunk header");
            return -1;
        }
        errno = 0;
        chunk_sz = strtoull(line, &endp, 16);
        if (errno != 0 || endp == line) {
            free(io_buf);
            snprintf(err_out, err_sz, "Invalid chunk size");
            return -1;
        }
        while (*endp == ' ' || *endp == '\t') endp++;
        if (*endp != '\0' && *endp != ';') {
            free(io_buf);
            snprintf(err_out, err_sz, "Invalid chunk trailer");
            return -1;
        }
        if (chunk_sz == 0) break;

        uint64_t rem = (uint64_t)chunk_sz;
        if (dr.pos < dr.len && rem > 0) {
            size_t avail = dr.len - dr.pos;
            size_t take = (rem < (uint64_t)avail) ? (size_t)rem : avail;
            if (write_file_chunk(fp, dr.buf + dr.pos, take, err_out, err_sz) < 0) {
                free(io_buf);
                return -1;
            }
            dr.pos += take;
            rem -= (uint64_t)take;
            dr.downloaded += (uint64_t)take;
            if (cb && cb(dr.downloaded, 0, ud) != 0) {
                free(io_buf);
                snprintf(err_out, err_sz, "Cancelled");
                return -2;
            }
        }

        while (rem > 0) {
            size_t want = (rem < DL_CHUNK_BUF) ? (size_t)rem : DL_CHUNK_BUF;
            int ab = 0;
            ssize_t n = recv_poll_cancel(fd, io_buf, want, cb, dr.downloaded, 0, ud, &ab, &dr.last_cb_ms);
            if (n == -2 || ab) {
                free(io_buf);
                snprintf(err_out, err_sz, "Cancelled");
                return -2;
            }
            if (n < 0) {
                char ebuf[128];
                fmt_errno(errno, ebuf, sizeof(ebuf));
                free(io_buf);
                snprintf(err_out, err_sz, "recv() failed: %s", ebuf);
                return -1;
            }
            if (n == 0) {
                free(io_buf);
                snprintf(err_out, err_sz, "Unexpected EOF in chunk");
                return -1;
            }
            if (write_file_chunk(fp, io_buf, (size_t)n, err_out, err_sz) < 0) {
                free(io_buf);
                return -1;
            }
            rem -= (uint64_t)n;
            dr.downloaded += (uint64_t)n;
            if (cb && cb(dr.downloaded, 0, ud) != 0) {
                free(io_buf);
                snprintf(err_out, err_sz, "Cancelled");
                return -2;
            }
        }

        lrc = dsr_read_line(&dr, line, sizeof(line), err_out, err_sz);
        if (lrc < 0) {
            free(io_buf);
            return lrc;
        }
        if (line[0] != '\0') {
            free(io_buf);
            snprintf(err_out, err_sz, "Malformed chunk terminator");
            return -1;
        }
    }

    free(io_buf);
    return 0;
}

static int stream_to_file_len_or_eof(int fd, const uint8_t *pre, size_t pre_len,
                                     int has_len, uint64_t content_len, FILE *fp,
                                     uint64_t base_offset,
                                     HttpProgressFn cb, void *ud,
                                     char *err_out, size_t err_sz)
{
    uint8_t *io_buf = (uint8_t *)malloc(DL_CHUNK_BUF);
    if (!io_buf) {
        snprintf(err_out, err_sz, "Out of memory");
        return -1;
    }

    uint64_t total_hint = 0;
    if (has_len) {
        total_hint = (content_len > UINT64_MAX - base_offset)
                     ? UINT64_MAX : (base_offset + content_len);
    }
    uint64_t body_read = 0;
    int64_t last_cb_ms = mono_ms();

    if (cb && cb(base_offset, total_hint, ud) != 0) {
        free(io_buf);
        snprintf(err_out, err_sz, "Cancelled");
        return -2;
    }

    if (pre_len > 0) {
        size_t take = pre_len;
        if (has_len && (uint64_t)take > content_len) {
            take = (size_t)content_len;
        }
        if (write_file_chunk(fp, pre, take, err_out, err_sz) < 0) {
            free(io_buf);
            return -1;
        }
        body_read += (uint64_t)take;
        if (cb && cb(base_offset + body_read, total_hint, ud) != 0) {
            free(io_buf);
            snprintf(err_out, err_sz, "Cancelled");
            return -2;
        }
    }

    while (!has_len || body_read < content_len) {
        size_t want = DL_CHUNK_BUF;
        if (has_len) {
            uint64_t rem = content_len - body_read;
            if (rem < want) want = (size_t)rem;
        }
        int ab = 0;
        ssize_t n = recv_poll_cancel(fd, io_buf, want, cb, base_offset + body_read,
                                     total_hint, ud, &ab, &last_cb_ms);
        if (n == -2 || ab) {
            free(io_buf);
            snprintf(err_out, err_sz, "Cancelled");
            return -2;
        }
        if (n < 0) {
            char ebuf[128];
            fmt_errno(errno, ebuf, sizeof(ebuf));
            free(io_buf);
            snprintf(err_out, err_sz, "recv() failed: %s", ebuf);
            return -1;
        }
        if (n == 0) {
            if (has_len && body_read < content_len) {
                free(io_buf);
                snprintf(err_out, err_sz, "Unexpected EOF (%llu/%llu)",
                         (unsigned long long)body_read, (unsigned long long)content_len);
                return -1;
            }
            break;
        }
        if (write_file_chunk(fp, io_buf, (size_t)n, err_out, err_sz) < 0) {
            free(io_buf);
            return -1;
        }
        body_read += (uint64_t)n;
        if (cb && cb(base_offset + body_read, total_hint, ud) != 0) {
            free(io_buf);
            snprintf(err_out, err_sz, "Cancelled");
            return -2;
        }
    }

    free(io_buf);
    return 0;
}

int http_download_file_ex(const char *url, const char *extra_headers,
                          const char *dst_path, uint64_t resume_offset, int keep_partial,
                          HttpProgressFn progress_cb, void *userdata,
                          int *http_status_out, char *err_out, size_t err_sz)
{
    char cur_url[2304];
    char fallback_err[128];
    char *ebuf = (err_out && err_sz > 0) ? err_out : fallback_err;
    size_t esz = (err_out && err_sz > 0) ? err_sz : sizeof(fallback_err);

    ebuf[0] = '\0';
    if (http_status_out) *http_status_out = 0;

    if (!url || !url[0] || !dst_path || !dst_path[0]) {
        snprintf(ebuf, esz, "Invalid URL or destination path");
        return -1;
    }

    if (snprintf(cur_url, sizeof(cur_url), "%s", url) >= (int)sizeof(cur_url)) {
        snprintf(ebuf, esz, "URL too long");
        return -1;
    }

    char stripped_hdrs[2048];
    const char *orig_headers = extra_headers;
    const char *cur_headers = extra_headers;
    ParsedUrl orig_pu;
    int has_orig_pu = 0;
    memset(&orig_pu, 0, sizeof(orig_pu));

    for (int hop = 0; hop <= HTTP_MAX_REDIRECTS; hop++) {
        ParsedUrl pu;
        ParsedHeaders ph;
        int fd = -1;
        uint8_t *hdr_buf = NULL;
        size_t hdr_cap = 0;
        size_t hdr_len = 0;
        size_t hdr_end = 0;
        size_t sep_len = 0;

        if (parse_url(cur_url, &pu, ebuf, esz) < 0) return -1;
        if (!has_orig_pu) {
            orig_pu = pu;
            has_orig_pu = 1;
        }

        memset(&ph, 0, sizeof(ph));
        if (open_http_response("GET", &pu, cur_headers, resume_offset, NULL, NULL,
                               &fd, &hdr_buf, &hdr_cap, &hdr_len, &hdr_end, &sep_len,
                               &ph, ebuf, esz) < 0) {
            return -1;
        }

        if (http_status_out) *http_status_out = ph.status;

        if ((ph.status == 301 || ph.status == 302 || ph.status == 303 ||
             ph.status == 307 || ph.status == 308) &&
            ph.location[0] != '\0') {
            free(hdr_buf);
            close(fd);
            if (hop >= HTTP_MAX_REDIRECTS) {
                snprintf(ebuf, esz, "Too many redirects");
                return -1;
            }
            char next_url[2304];
            if (build_redirect_url(&pu, ph.location, next_url, sizeof(next_url)) < 0) {
                snprintf(ebuf, esz, "Redirect URL too long");
                return -1;
            }
            ParsedUrl next_pu;
            if (parse_url(next_url, &next_pu, ebuf, esz) < 0) {
                return -1;
            }
            if (is_same_origin(&orig_pu, &next_pu)) {
                cur_headers = orig_headers;
            } else {
                strip_auth_headers(orig_headers, stripped_hdrs, sizeof(stripped_hdrs));
                cur_headers = stripped_hdrs[0] ? stripped_hdrs : NULL;
            }
            snprintf(cur_url, sizeof(cur_url), "%s", next_url);
            continue;
        }

        if (ph.status != 200 && !(resume_offset > 0 && ph.status == 206)) {
            free(hdr_buf);
            close(fd);
            snprintf(ebuf, esz, "HTTP %d", ph.status);
            return -1;
        }

        int is_partial = (resume_offset > 0 && ph.status == 206);
        if (is_partial && (!ph.has_content_range || ph.content_range_start != resume_offset)) {
            free(hdr_buf);
            close(fd);
            snprintf(ebuf, esz, "Invalid Content-Range on 206");
            return -1;
        }

        uint64_t base_offset = is_partial ? resume_offset : 0;
        FILE *fp = NULL;
        if (is_partial) {
            struct stat st;
            if (stat(dst_path, &st) != 0 || (uint64_t)st.st_size < resume_offset) {
                free(hdr_buf);
                close(fd);
                snprintf(ebuf, esz, "Resume file size mismatch");
                return -1;
            }
            fp = fopen(dst_path, "r+b");
            if (fp) {
                if (fseeko(fp, (off_t)resume_offset, SEEK_SET) != 0 ||
                    ftruncate(fileno(fp), (off_t)resume_offset) != 0) {
                    fclose(fp);
                    fp = NULL;
                }
            }
        } else {
            fp = fopen(dst_path, "wb");
        }
        if (!fp) {
            int saved_err = errno;
            free(hdr_buf);
            close(fd);
            if (saved_err == ENOSPC) snprintf(ebuf, esz, "SD卡空间不足");
            else {
                char errstr[128];
                fmt_errno(saved_err, errstr, sizeof(errstr));
                snprintf(ebuf, esz, "fopen failed: %s", errstr);
            }
            return -1;
        }
        setvbuf(fp, NULL, _IOFBF, 256 * 1024);

        int rc;
        size_t body_off = hdr_end + sep_len;
        if (ph.is_chunked) {
            rc = stream_to_file_chunked(fd, hdr_buf, hdr_cap, hdr_len, body_off, fp, base_offset,
                                        progress_cb, userdata, ebuf, esz);
        } else {
            const uint8_t *pre = (body_off < hdr_len) ? (hdr_buf + body_off) : NULL;
            size_t pre_len = (body_off < hdr_len) ? (hdr_len - body_off) : 0;
            rc = stream_to_file_len_or_eof(fd, pre, pre_len,
                                           ph.has_content_length, ph.content_length,
                                           fp, base_offset, progress_cb, userdata, ebuf, esz);
        }

        free(hdr_buf);
        close(fd);

        if (rc == 0) {
            if (fflush(fp) != 0) {
                if (errno == ENOSPC) snprintf(ebuf, esz, "SD卡空间不足");
                else {
                    char errstr[128];
                    fmt_errno(errno, errstr, sizeof(errstr));
                    snprintf(ebuf, esz, "fflush failed: %s", errstr);
                }
                rc = -1;
            }
        }
        if (fclose(fp) != 0 && rc == 0) {
            if (errno == ENOSPC) snprintf(ebuf, esz, "SD卡空间不足");
            else {
                char errstr[128];
                fmt_errno(errno, errstr, sizeof(errstr));
                snprintf(ebuf, esz, "fclose failed: %s", errstr);
            }
            rc = -1;
        }

        if (rc != 0 && !keep_partial && resume_offset == 0) {
            unlink(dst_path);
        }
        return rc;
    }

    snprintf(ebuf, esz, "Too many redirects");
    return -1;
}

int http_download_file(const char *url, const char *bearer_token,
                       const char *dst_path,
                       HttpProgressFn progress_cb, void *userdata,
                       int *http_status_out, char *err_out, size_t err_sz)
{
    char hdr[1024];
    const char *extra = NULL;
    if (bearer_token && bearer_token[0]) {
        if (has_crlf(bearer_token)) {
            if (err_out && err_sz > 0) snprintf(err_out, err_sz, "Invalid bearer token");
            return -1;
        }
        if (snprintf(hdr, sizeof(hdr), "Authorization: Bearer %s\r\n", bearer_token) >= (int)sizeof(hdr)) {
            if (err_out && err_sz > 0) snprintf(err_out, err_sz, "Bearer token too long");
            return -1;
        }
        extra = hdr;
    }

    uint64_t existing_bytes = 0;
    if (dst_path && dst_path[0]) {
        struct stat st;
        if (stat(dst_path, &st) == 0 && st.st_size > 0) {
            existing_bytes = (uint64_t)st.st_size;
        }
    }

    int local_status = 0;
    int *st_ptr = http_status_out ? http_status_out : &local_status;
    int rc = http_download_file_ex(url, extra, dst_path, existing_bytes, 1,
                                   progress_cb, userdata, st_ptr, err_out, err_sz);
    if (rc == -1 && existing_bytes > 0 && *st_ptr == 416) {
        rc = http_download_file_ex(url, extra, dst_path, 0, 1,
                                   progress_cb, userdata, st_ptr, err_out, err_sz);
    }
    return rc;
}

void http_response_free(HttpResponse *r)
{
    if (!r) return;
    free(r->body);
    r->body = NULL;
    r->len = 0;
    r->status = 0;
}

void http_url_encode(const char *src, char *dst, size_t dst_sz)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t di = 0;

    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }

    for (size_t si = 0; src[si] != '\0'; si++) {
        unsigned char c = (unsigned char)src[si];
        if ((c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            if (di + 1 >= dst_sz) break;
            dst[di++] = (char)c;
        } else {
            if (di + 3 >= dst_sz) break;
            dst[di++] = '%';
            dst[di++] = hex[(c >> 4) & 0x0F];
            dst[di++] = hex[c & 0x0F];
        }
    }
    dst[di] = '\0';
}

int http_resolve_cacert(char *out, size_t out_sz)
{
    const char *env_ca;
    if (!out || out_sz == 0) return -1;
    out[0] = '\0';

    if (bi_resolve_asset_path(BI_ASSET_CACERT,
                              "/mnt/SDCARD/System/certs/cacert.pem",
                              out, out_sz) == 0 && out[0]) {
        return 0;
    }

    env_ca = getenv("SSL_CERT_FILE");
    if (env_ca && env_ca[0] && access(env_ca, R_OK) == 0) {
        snprintf(out, out_sz, "%s", env_ca);
        return 0;
    }

    out[0] = '\0';
    return -1;
}

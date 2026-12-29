#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    int status;
    uint8_t *body;
    size_t len;
    char error[128];
} HttpResponse;

/* Performs an HTTP/1.1 request (GET/POST/etc). Caller must call http_response_free(out). Returns 0 on network/parse success, -1 on transport failure. */
int  http_request(const char *method, const char *url, const char *bearer_token,
                  const char *body, const char *content_type, HttpResponse *out);

typedef int (*HttpProgressFn)(uint64_t downloaded, uint64_t total, void *userdata);

/* Streams HTTP GET directly to dst_path using a small fixed buffer (no 64MB RAM cap).
 * Supports redirects (301/302/303/307/308), interim 1xx, Bearer auth, Content-Length (uint64_t),
 * Content-Range validation on 206 resume, chunked transfer encoding, and EOF-framed bodies.
 * Returns 0 on HTTP 200/206 & complete write; -2 if aborted by progress_cb;
 * -1 on network/HTTP/IO error (populating err_out and http_status_out).
 * dst_path is left in place on failure and abort; deleting it is the caller's decision. */
int  http_download_file(const char *url, const char *bearer_token,
                        const char *dst_path,
                        HttpProgressFn progress_cb, void *userdata,
                        int *http_status_out, char *err_out, size_t err_sz);

void http_response_free(HttpResponse *r);
void http_url_encode(const char *src, char *dst, size_t dst_sz);
void http_set_abort(int abort_flag);
void http_set_thread_abort_ptr(const volatile int *flag_ptr);
int  http_is_aborted(void);

#endif

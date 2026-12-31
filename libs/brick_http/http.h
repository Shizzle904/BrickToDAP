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

/* Performs an HTTP/1.1 request (GET/POST/DELETE/etc).
 * extra_headers: optional raw header lines (each terminated with \r\n).
 * Caller must call http_response_free(out). Returns 0 on network/parse success, -1 on transport failure. */
int http_request_ex(const char *method, const char *url, const char *extra_headers,
                    const char *body, const char *content_type, HttpResponse *out);

int http_request(const char *method, const char *url, const char *bearer_token,
                 const char *body, const char *content_type, HttpResponse *out);

typedef int (*HttpProgressFn)(uint64_t downloaded, uint64_t total, void *userdata);

/* Streams HTTP GET directly to dst_path with optional Range resume_offset.
 * When resume_offset > 0, sends Range: bytes=<offset>-; appends on 206, rewrites on 200.
 * Preserves dst_path on abort/error when resume_offset > 0 or keep_partial != 0.
 * Returns 0 on complete write; -2 if aborted by progress_cb; -1 on network/HTTP/IO error. */
int http_download_file_ex(const char *url, const char *extra_headers,
                          const char *dst_path, uint64_t resume_offset, int keep_partial,
                          HttpProgressFn progress_cb, void *userdata,
                          int *http_status_out, char *err_out, size_t err_sz);

/* Convenience wrapper used by Kikoeru: automatically resumes existing dst_path bytes,
 * retries once from byte 0 on HTTP 416, and preserves partial files on error/abort. */
int http_download_file(const char *url, const char *bearer_token,
                       const char *dst_path,
                       HttpProgressFn progress_cb, void *userdata,
                       int *http_status_out, char *err_out, size_t err_sz);

void http_response_free(HttpResponse *r);
void http_url_encode(const char *src, char *dst, size_t dst_sz);
int  http_resolve_cacert(char *out, size_t out_sz);
void http_set_abort(int abort_flag);
void http_set_thread_abort_ptr(const volatile int *flag_ptr);
int  http_is_aborted(void);

#endif

#ifndef JELLYFIN_VPLAYER_ERR_H
#define JELLYFIN_VPLAYER_ERR_H

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static inline int vpe_ci_has(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nlen) == 0) return 1;
    }
    return 0;
}

/* Extracts the most informative HTTP/network/codec status code from ffmpeg stderr
 * instead of only returning the trailing generic "Error opening input files" line. */
static inline void vplayer_parse_ffmpeg_err_text(const char *text, char *out, size_t out_sz)
{
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    if (!text || !text[0]) return;

    int http_code = 0;
    int net_unreach = 0;
    int net_timeout = 0;
    int bad_codec = 0;
    char best_line[160] = "";

    const char *p = text;
    while (*p) {
        while (*p == '\r' || *p == '\n') p++;
        if (!*p) break;
        const char *eol = strpbrk(p, "\r\n");
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len > 0) {
            char line[256];
            size_t clen = len < sizeof(line) - 1 ? len : sizeof(line) - 1;
            memcpy(line, p, clen);
            line[clen] = '\0';

            /* Match "Server returned 5XX" / "HTTP error 500" */
            const char *hp = line;
            while ((hp = strstr(hp, "HTTP")) != NULL || (hp = strstr(line, "returned ")) != NULL) {
                const char *q = hp;
                while (*q && (*q < '0' || *q > '9')) {
                    if (q - hp > 20) break;
                    q++;
                }
                if (q[0] >= '4' && q[0] <= '5' && q[1] >= '0' && q[1] <= '9' && q[2] >= '0' && q[2] <= '9') {
                    int code = (q[0] - '0') * 100 + (q[1] - '0') * 10 + (q[2] - '0');
                    if (code >= 400 && code < 600) {
                        if (code >= 500 || http_code == 0) http_code = code;
                        break;
                    }
                }
                if (strncmp(hp, "returned ", 9) == 0) break;
                hp += 4;
            }
            if (http_code == 0) {
                if (vpe_ci_has(line, "Server returned 5") || vpe_ci_has(line, "HTTP error 5")) http_code = 500;
                else if (vpe_ci_has(line, "401 Unauthorized")) http_code = 401;
                else if (vpe_ci_has(line, "403 Forbidden")) http_code = 403;
                else if (vpe_ci_has(line, "404 Not Found")) http_code = 404;
            }
            if (vpe_ci_has(line, "Connection refused") ||
                vpe_ci_has(line, "No route to host") ||
                vpe_ci_has(line, "Network is unreachable") ||
                vpe_ci_has(line, "Name or service not known")) {
                net_unreach = 1;
            }
            if (vpe_ci_has(line, "timed out") ||
                vpe_ci_has(line, "Operation timed out") ||
                vpe_ci_has(line, "I/O error")) {
                net_timeout = 1;
            }
            if (vpe_ci_has(line, "Invalid data found") ||
                vpe_ci_has(line, "Unsupported") ||
                vpe_ci_has(line, "Decoder") ||
                vpe_ci_has(line, "Could not find codec")) {
                bad_codec = 1;
            }
            if (!vpe_ci_has(line, "Error opening input")) {
                snprintf(best_line, sizeof(best_line), "%s", line);
            }
        }
        if (!eol) break;
        p = eol;
    }

    if (http_code >= 500) {
        snprintf(out, out_sz, "服务器转码失败 (HTTP %d，可能显存不足)", http_code);
    } else if (http_code == 401 || http_code == 403) {
        snprintf(out, out_sz, "认证失效或无权访问 (HTTP %d)", http_code);
    } else if (http_code == 404) {
        snprintf(out, out_sz, "媒体文件不存在 (HTTP 404)");
    } else if (http_code >= 400) {
        snprintf(out, out_sz, "服务器拒绝请求 (HTTP %d)", http_code);
    } else if (net_unreach) {
        snprintf(out, out_sz, "无法连接服务器 (网络不可达)");
    } else if (net_timeout) {
        snprintf(out, out_sz, "拉流超时或网络中断");
    } else if (bad_codec) {
        snprintf(out, out_sz, "不支持的编码或流损坏");
    } else if (best_line[0]) {
        snprintf(out, out_sz, "%.*s", (int)(out_sz - 1), best_line);
    } else {
        /* Fallback to last non-empty line */
        const char *end = text + strlen(text);
        while (end > text && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ')) end--;
        const char *start = end;
        while (start > text && start[-1] != '\r' && start[-1] != '\n') start--;
        if (end > start) {
            size_t l = (size_t)(end - start);
            if (l >= out_sz) l = out_sz - 1;
            memcpy(out, start, l);
            out[l] = '\0';
        }
    }
}

#endif

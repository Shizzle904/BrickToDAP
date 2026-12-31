#define _POSIX_C_SOURCE 200809L

#include "jellyfin.h"
#include "http.h"
#include "cJSON.h"

#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define JF_MAX_PAGE_ITEMS 2048

static void sanitize_line_copy(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    size_t j = 0;
    if (src) {
        for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c == '\r' || c == '\n') continue;
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void sanitize_header_val(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    size_t j = 0;
    if (src) {
        for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c < 0x20 || c == 0x7F || c == '"' || c == '\\') continue;
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static void trim_inplace(char *s) {
    if (!s) return;
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\n' || s[len - 1] == '\r' ||
                       s[len - 1] == ' '  || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') start++;
    if (start > 0) memmove(s, s + start, len - start + 1);
}

static void strip_trailing_slash(char *s) {
    size_t len = strlen(s);
    while (len > 0 && s[len - 1] == '/') s[--len] = '\0';
}

static const char *jstr(const cJSON *obj, const char *key) {
    if (!obj || !key) return NULL;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v) && v->valuestring) return v->valuestring;
    return NULL;
}

static double jnum(const cJSON *obj, const char *key, double def) {
    if (!obj || !key) return def;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(v) && isfinite(v->valuedouble)) return v->valuedouble;
    return def;
}

static int jint(const cJSON *obj, const char *key, int def) {
    double d = jnum(obj, key, (double)def);
    if (!isfinite(d)) return def;
    if (d > (double)INT_MAX) return INT_MAX;
    if (d < (double)INT_MIN) return INT_MIN;
    return (int)d;
}

static uint64_t ju64(const cJSON *obj, const char *key, uint64_t def) {
    double d = jnum(obj, key, (double)def);
    if (!isfinite(d) || d < 0.0) return 0;
    if (d >= 18446744073709551616.0) return UINT64_MAX;
    return (uint64_t)d;
}

static int jbool(const cJSON *obj, const char *key, int def) {
    if (!obj || !key) return def;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsBool(v)) return cJSON_IsTrue(v) ? 1 : 0;
    return def;
}

void jf_config_init_defaults(JfConfig *cfg) {
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->download_dir, sizeof(cfg->download_dir), "./downloads");
    cfg->quality = JF_QUAL_540P;
    cfg->download_mode = JF_DL_TRANSCODE;
    snprintf(cfg->sub_lang, sizeof(cfg->sub_lang), "zho");
}

int jf_config_add_server(JfConfig *cfg, const char *url) {
    if (!cfg || !url) return -1;
    char clean[256];
    sanitize_line_copy(clean, sizeof(clean), url);
    trim_inplace(clean);
    strip_trailing_slash(clean);
    if (!clean[0]) return -1;
    for (int i = 0; i < cfg->server_count; i++) {
        if (strcasecmp(cfg->servers[i], clean) == 0) {
            return i;
        }
    }
    if (cfg->server_count >= JF_MAX_SERVERS) return -1;
    int idx = cfg->server_count++;
    snprintf(cfg->servers[idx], sizeof(cfg->servers[idx]), "%s", clean);
    if (idx == 0 && !cfg->server[0]) {
        cfg->active_server = 0;
        snprintf(cfg->server, sizeof(cfg->server), "%s", clean);
    }
    return idx;
}

int jf_config_select_server(JfConfig *cfg, int idx) {
    if (!cfg || idx < 0 || idx >= cfg->server_count) return -1;
    cfg->active_server = idx;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s", cfg->servers[idx]);
    memcpy(cfg->server, tmp, sizeof(cfg->server));
    return idx;
}

int jf_config_cycle_server(JfConfig *cfg, int dir) {
    if (!cfg || cfg->server_count <= 0) return -1;
    int step = (dir < 0) ? -1 : 1;
    int next = (cfg->active_server + step + cfg->server_count) % cfg->server_count;
    return jf_config_select_server(cfg, next);
}

int jf_load_config(const char *path, JfConfig *cfg) {
    if (!path || !cfg) return -1;
    jf_config_init_defaults(cfg);

    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        size_t ll = strlen(line);
        if (ll > 0 && line[ll - 1] != '\n') {
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {}
        }
        trim_inplace(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);

        if (strcmp(k, "server") == 0 && v[0]) {
            int idx = jf_config_add_server(cfg, v);
            if (idx >= 0) jf_config_select_server(cfg, idx);
        } else if ((strncmp(k, "server", 6) == 0 && k[6] >= '2' && k[6] <= '9' && k[7] == '\0') ||
                   strcmp(k, "alt_server") == 0) {
            (void)jf_config_add_server(cfg, v);
        } else if (strcmp(k, "username") == 0) {
            snprintf(cfg->username, sizeof(cfg->username), "%s", v);
        } else if (strcmp(k, "password") == 0) {
            snprintf(cfg->password, sizeof(cfg->password), "%s", v);
        } else if (strcmp(k, "download_dir") == 0 && v[0]) {
            snprintf(cfg->download_dir, sizeof(cfg->download_dir), "%s", v);
            strip_trailing_slash(cfg->download_dir);
        } else if (strcmp(k, "quality") == 0) {
            char *ep = NULL;
            long q = strtol(v, &ep, 10);
            if (ep && ep != v && *ep == '\0' && q >= 0 && q < JF_QUAL_COUNT) cfg->quality = (int)q;
        } else if (strcmp(k, "download_mode") == 0) {
            if (strcasecmp(v, "direct") == 0 || strcmp(v, "1") == 0) {
                cfg->download_mode = JF_DL_DIRECT;
            } else {
                cfg->download_mode = JF_DL_TRANSCODE;
            }
        } else if (strcmp(k, "sub_lang") == 0 && v[0]) {
            snprintf(cfg->sub_lang, sizeof(cfg->sub_lang), "%s", v);
        }
    }
    fclose(f);
    if (cfg->server_count > 0) {
        if (cfg->active_server < 0 || cfg->active_server >= cfg->server_count) cfg->active_server = 0;
        char tmp[256];
        snprintf(tmp, sizeof(tmp), "%s", cfg->servers[cfg->active_server]);
        memcpy(cfg->server, tmp, sizeof(cfg->server));
    }
    return (cfg->server[0] != '\0') ? 0 : -1;
}

static int write_file_atomic_0600(const char *path, const char *content, size_t len) {
    if (!path || !content) return -1;
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    int ok = 1;
    if (len > 0 && fwrite(content, 1, len, f) != len) ok = 0;
    if (ok && fflush(f) != 0) ok = 0;
    if (ok) (void)fsync(fileno(f));
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

int jf_save_config(const char *path, const JfConfig *cfg) {
    if (!path || !cfg) return -1;
    char server[256], user[128], pass[128], dldir[256], sub[32];
    sanitize_line_copy(server, sizeof(server), cfg->server);
    strip_trailing_slash(server);
    sanitize_line_copy(user, sizeof(user), cfg->username);
    sanitize_line_copy(pass, sizeof(pass), cfg->password);
    sanitize_line_copy(dldir, sizeof(dldir), cfg->download_dir[0] ? cfg->download_dir : "./downloads");
    strip_trailing_slash(dldir);
    sanitize_line_copy(sub, sizeof(sub), cfg->sub_lang[0] ? cfg->sub_lang : "zho");

    int q = (cfg->quality >= 0 && cfg->quality < JF_QUAL_COUNT) ? cfg->quality : JF_QUAL_540P;
    const char *dlm = (cfg->download_mode == JF_DL_DIRECT) ? "direct" : "transcode";

    char buf[2816];
    int len = snprintf(buf, sizeof(buf),
                       "server=%s\n"
                       "username=%s\n"
                       "password=%s\n"
                       "download_dir=%s\n"
                       "quality=%d\n"
                       "download_mode=%s\n"
                       "sub_lang=%s\n",
                       server, user, pass, dldir, q, dlm, sub);
    if (len <= 0 || (size_t)len >= sizeof(buf)) return -1;
    int slot = 2;
    for (int i = 0; i < cfg->server_count && slot <= JF_MAX_SERVERS; i++) {
        char alt[256];
        sanitize_line_copy(alt, sizeof(alt), cfg->servers[i]);
        strip_trailing_slash(alt);
        if (!alt[0] || strcasecmp(alt, server) == 0) continue;
        int w = snprintf(buf + len, sizeof(buf) - (size_t)len, "server%d=%s\n", slot++, alt);
        if (w <= 0 || (size_t)w >= sizeof(buf) - (size_t)len) break;
        len += w;
    }
    return write_file_atomic_0600(path, buf, (size_t)len);
}

void jf_app_settings_init(JfAppSettings *s) {
    if (!s) return;
    memset(s, 0, sizeof(*s));
    s->quality = JF_QUAL_540P;
    s->download_mode = JF_DL_TRANSCODE;
    s->sort_mode = JF_SORT_DATE_ADDED;
    s->scale_mode = 0;
    s->audio_delay_ms = 0;
    s->theme_override = 0;
    s->hw_decode = 0;
    s->shader[0] = '\0';
}

int jf_clamp_audio_delay_ms(int ms) {
    if (ms < -300) return -300;
    if (ms > 0) return 0;
    return ms;
}

int jf_load_app_cfg(const char *path, JfAppSettings *s) {
    if (!path || !s) return -1;
    jf_app_settings_init(s);

    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t ll = strlen(line);
        if (ll > 0 && line[ll - 1] != '\n') {
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {}
        }
        trim_inplace(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;

        int v = 0;
        if (sscanf(line, "quality=%d", &v) == 1 && v >= 0 && v < JF_QUAL_COUNT) {
            s->quality = v;
        } else if (sscanf(line, "download_mode=%d", &v) == 1 && (v == 0 || v == 1)) {
            s->download_mode = v;
        } else if (sscanf(line, "sort_mode=%d", &v) == 1 && v >= 0 && v < JF_SORT_COUNT) {
            s->sort_mode = v;
        } else if (sscanf(line, "scale_mode=%d", &v) == 1 && v >= 0 && v < 3) {
            s->scale_mode = v;
        } else if (sscanf(line, "audio_delay_ms=%d", &v) == 1) {
            s->audio_delay_ms = jf_clamp_audio_delay_ms(v);
        } else if (sscanf(line, "theme_override=%d", &v) == 1) {
            s->theme_override = (v != 0) ? 1 : 0;
        } else if (sscanf(line, "hw_decode=%d", &v) == 1) {
            s->hw_decode = (v == 1) ? 1 : 0;
        } else if (strncmp(line, "shader=", 7) == 0) {
            sanitize_line_copy(s->shader, sizeof(s->shader), line + 7);
        }
    }
    fclose(f);
    return 0;
}

int jf_save_app_cfg(const char *path, const JfAppSettings *s) {
    if (!path || !s) return -1;
    char sh[128];
    sanitize_line_copy(sh, sizeof(sh), s->shader);
    int q = (s->quality >= 0 && s->quality < JF_QUAL_COUNT) ? s->quality : JF_QUAL_540P;
    int dm = (s->download_mode == JF_DL_DIRECT) ? 1 : 0;
    int sm = (s->sort_mode >= 0 && s->sort_mode < JF_SORT_COUNT) ? s->sort_mode : 0;
    int sc = (s->scale_mode >= 0 && s->scale_mode < 3) ? s->scale_mode : 0;
    int ad = jf_clamp_audio_delay_ms(s->audio_delay_ms);
    int to = (s->theme_override != 0) ? 1 : 0;
    int hw = (s->hw_decode == 1) ? 1 : 0;

    char buf[512];
    int len = snprintf(buf, sizeof(buf),
                       "quality=%d\n"
                       "download_mode=%d\n"
                       "sort_mode=%d\n"
                       "scale_mode=%d\n"
                       "audio_delay_ms=%d\n"
                       "theme_override=%d\n"
                       "hw_decode=%d\n"
                       "shader=%s\n",
                       q, dm, sm, sc, ad, to, hw, sh);
    if (len <= 0 || (size_t)len >= sizeof(buf)) return -1;
    return write_file_atomic_0600(path, buf, (size_t)len);
}

void jf_redact_url(const char *url, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (!url) {
        out[0] = '\0';
        return;
    }
    size_t di = 0;
    const char *p = url;
    const char *scheme_end = strstr(p, "://");
    if (scheme_end) {
        size_t slen = (size_t)(scheme_end + 3 - p);
        while (slen-- > 0 && di + 1 < out_sz) out[di++] = *p++;
        const char *slash = strchr(p, '/');
        const char *at = strchr(p, '@');
        if (at && (!slash || at < slash)) {
            const char *colon = memchr(p, ':', (size_t)(at - p));
            if (colon) {
                while (p <= colon && di + 1 < out_sz) out[di++] = *p++;
                const char *red = "***";
                while (*red && di + 1 < out_sz) out[di++] = *red++;
                p = at;
            }
        }
    }

    static const char *const k_secret_keys[] = {
        "api_key=", "token=", "x-emby-token=", "password=", "pw=", "secret="
    };

    while (*p && di + 1 < out_sz) {
        int matched = 0;
        if (p == url || p[-1] == '?' || p[-1] == '&') {
            for (size_t k = 0; k < sizeof(k_secret_keys) / sizeof(k_secret_keys[0]); k++) {
                size_t kl = strlen(k_secret_keys[k]);
                if (strncasecmp(p, k_secret_keys[k], kl) == 0) {
                    for (size_t j = 0; j < kl && di + 1 < out_sz; j++) out[di++] = p[j];
                    const char *red = "***";
                    while (*red && di + 1 < out_sz) out[di++] = *red++;
                    p += kl;
                    while (*p && *p != '&' && *p != '#') p++;
                    matched = 1;
                    break;
                }
            }
        }
        if (!matched) out[di++] = *p++;
    }
    out[di] = '\0';
}

void jf_session_init(JfSession *sess) {
    if (!sess) return;
    memset(sess, 0, sizeof(*sess));
    snprintf(sess->device_id, sizeof(sess->device_id), "trimui-brick-%lx",
             (unsigned long)time(NULL));
}

int jf_load_session(const char *path, JfSession *sess) {
    if (!path || !sess) return -1;
    jf_session_init(sess);

    FILE *f = fopen(path, "r");
    if (!f) return -1;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        trim_inplace(line);
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);
        if (strcmp(k, "token") == 0) snprintf(sess->token, sizeof(sess->token), "%s", v);
        else if (strcmp(k, "user_id") == 0) snprintf(sess->user_id, sizeof(sess->user_id), "%s", v);
        else if (strcmp(k, "user_name") == 0) snprintf(sess->user_name, sizeof(sess->user_name), "%s", v);
        else if (strcmp(k, "server_name") == 0) snprintf(sess->server_name, sizeof(sess->server_name), "%s", v);
        else if (strcmp(k, "device_id") == 0 && v[0]) snprintf(sess->device_id, sizeof(sess->device_id), "%s", v);
    }
    fclose(f);
    return (sess->token[0] && sess->user_id[0]) ? 0 : -1;
}

int jf_save_session(const char *path, const JfSession *sess) {
    if (!path || !path[0] || !sess) return -1;
    char tmp[512];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return -1;

    char tok[256], uid[64], uname[64], sname[128], did[64];
    sanitize_line_copy(tok, sizeof(tok), sess->token);
    sanitize_line_copy(uid, sizeof(uid), sess->user_id);
    sanitize_line_copy(uname, sizeof(uname), sess->user_name);
    sanitize_line_copy(sname, sizeof(sname), sess->server_name);
    sanitize_line_copy(did, sizeof(did), sess->device_id);

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    int ok = 1;
    if (fprintf(f, "token=%s\nuser_id=%s\nuser_name=%s\nserver_name=%s\ndevice_id=%s\n",
                tok, uid, uname, sname, did) < 0) {
        ok = 0;
    }
    if (ok && fflush(f) != 0) ok = 0;
    if (ok) (void)fsync(fileno(f));
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

void jf_clear_session(const char *path, JfSession *sess) {
    if (sess) {
        char did[64];
        snprintf(did, sizeof(did), "%s", sess->device_id);
        memset(sess, 0, sizeof(*sess));
        snprintf(sess->device_id, sizeof(sess->device_id), "%s", did[0] ? did : "trimui-brick");
    }
    if (path) remove(path);
}

void jf_build_auth_header(const JfSession *sess, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    char did[64], tok[256];
    sanitize_header_val(did, sizeof(did), (sess && sess->device_id[0]) ? sess->device_id : "trimui-brick");
    if (!did[0]) snprintf(did, sizeof(did), "trimui-brick");
    if (sess && sess->token[0]) {
        sanitize_header_val(tok, sizeof(tok), sess->token);
        snprintf(out, out_sz,
                 "X-Emby-Authorization: MediaBrowser Client=\"JellyfinBrick\", "
                 "Device=\"TrimuiBrick\", DeviceId=\"%s\", Version=\"1.0.0\", Token=\"%s\"\r\n",
                 did, tok);
    } else {
        snprintf(out, out_sz,
                 "X-Emby-Authorization: MediaBrowser Client=\"JellyfinBrick\", "
                 "Device=\"TrimuiBrick\", DeviceId=\"%s\", Version=\"1.0.0\"\r\n",
                 did);
    }
}

static int jf_http_json(const char *method, const char *url, const JfSession *sess,
                        const char *req_body, cJSON **json_out,
                        int *status_out, char *err, size_t err_sz) {
    char hdr[512];
    jf_build_auth_header(sess, hdr, sizeof(hdr));
    HttpResponse resp;
    if (http_request_ex(method, url, hdr, req_body,
                        req_body ? "application/json" : NULL, &resp) < 0) {
        if (err && err_sz) snprintf(err, err_sz, "%s", resp.error[0] ? resp.error : "网络请求失败");
        if (status_out) *status_out = 0;
        return -1;
    }
    if (status_out) *status_out = resp.status;
    if (resp.status < 200 || resp.status >= 300) {
        if (err && err_sz) snprintf(err, err_sz, "HTTP %d", resp.status);
        http_response_free(&resp);
        return -1;
    }
    if (json_out) {
        if (resp.len == 0 || !resp.body) {
            if (err && err_sz) snprintf(err, err_sz, "服务器返回空响应");
            *json_out = NULL;
            http_response_free(&resp);
            return -1;
        }
        *json_out = cJSON_ParseWithLength((const char *)resp.body, resp.len);
        if (!*json_out) {
            if (err && err_sz) snprintf(err, err_sz, "JSON 解析失败");
            http_response_free(&resp);
            return -1;
        }
    }
    http_response_free(&resp);
    return 0;
}

int jf_check_public_info(const JfConfig *cfg, JfSession *sess, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess) {
        if (err && err_sz) snprintf(err, err_sz, "未配置服务器地址");
        return -1;
    }
    char url[512];
    snprintf(url, sizeof(url), "%s/System/Info/Public", cfg->server);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    if (root) {
        const char *sn = jstr(root, "ServerName");
        const char *sv = jstr(root, "Version");
        if (sn) snprintf(sess->server_name, sizeof(sess->server_name), "%s", sn);
        if (sv) snprintf(sess->server_version, sizeof(sess->server_version), "%s", sv);
        cJSON_Delete(root);
    }

    snprintf(url, sizeof(url), "%s/QuickConnect/Enabled", cfg->server);
    char hdr[512];
    jf_build_auth_header(sess, hdr, sizeof(hdr));
    HttpResponse resp;
    sess->quick_connect_enabled = 0;
    if (http_request_ex("GET", url, hdr, NULL, NULL, &resp) == 0) {
        if (resp.status == 200 && resp.body && strncasecmp((const char *)resp.body, "true", 4) == 0) {
            sess->quick_connect_enabled = 1;
        }
        http_response_free(&resp);
    }
    return 0;
}

static int parse_auth_result(const cJSON *root, JfSession *sess, char *err, size_t err_sz) {
    const char *tok = jstr(root, "AccessToken");
    const cJSON *usr = cJSON_GetObjectItemCaseSensitive(root, "User");
    const char *uid = jstr(usr, "Id");
    const char *uname = jstr(usr, "Name");
    if (!tok || !tok[0] || !uid || !uid[0]) {
        if (err && err_sz) snprintf(err, err_sz, "登录响应缺少 Token");
        return -1;
    }
    snprintf(sess->token, sizeof(sess->token), "%s", tok);
    snprintf(sess->user_id, sizeof(sess->user_id), "%s", uid);
    if (uname) snprintf(sess->user_name, sizeof(sess->user_name), "%s", uname);
    return 0;
}

int jf_auth_password(const JfConfig *cfg, JfSession *sess, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !cfg->username[0] || !sess) {
        if (err && err_sz) snprintf(err, err_sz, "请先配置服务器与账号");
        return -1;
    }
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "Username", cfg->username);
    cJSON_AddStringToObject(body, "Pw", cfg->password);
    char *body_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_str) return -1;

    char url[512];
    snprintf(url, sizeof(url), "%s/Users/AuthenticateByName", cfg->server);
    cJSON *root = NULL;
    int status = 0;
    int rc = jf_http_json("POST", url, sess, body_str, &root, &status, err, err_sz);
    free(body_str);
    if (rc < 0) {
        if (status == 401 && err && err_sz) snprintf(err, err_sz, "账号或密码错误 (401)");
        return -1;
    }
    rc = parse_auth_result(root, sess, err, err_sz);
    cJSON_Delete(root);
    return rc;
}

int jf_qc_initiate(const JfConfig *cfg, const JfSession *sess, char *code_out, size_t code_sz,
                   char *secret_out, size_t secret_sz, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !code_out || code_sz == 0 || !secret_out || secret_sz == 0) return -1;
    char url[512];
    snprintf(url, sizeof(url), "%s/QuickConnect/Initiate", cfg->server);
    cJSON *root = NULL;
    if (jf_http_json("POST", url, sess, "", &root, NULL, err, err_sz) < 0) return -1;
    const char *code = jstr(root, "Code");
    const char *secret = jstr(root, "Secret");
    if (!code || !secret) {
        if (err && err_sz) snprintf(err, err_sz, "Quick Connect 未返回授权码");
        cJSON_Delete(root);
        return -1;
    }
    snprintf(code_out, code_sz, "%s", code);
    snprintf(secret_out, secret_sz, "%s", secret);
    cJSON_Delete(root);
    return 0;
}

int jf_qc_poll(const JfConfig *cfg, const JfSession *sess, const char *secret,
               int *authenticated_out, char *err, size_t err_sz) {
    if (authenticated_out) *authenticated_out = 0;
    if (!cfg || !secret || !secret[0]) return -1;
    char enc[256];
    http_url_encode(secret, enc, sizeof(enc));
    char url[768];
    snprintf(url, sizeof(url), "%s/QuickConnect/Connect?secret=%s", cfg->server, enc);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    if (authenticated_out) *authenticated_out = jbool(root, "Authenticated", 0);
    cJSON_Delete(root);
    return 0;
}

int jf_qc_authenticate(const JfConfig *cfg, JfSession *sess, const char *secret,
                       char *err, size_t err_sz) {
    if (!cfg || !sess || !secret || !secret[0]) return -1;
    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "Secret", secret);
    char *body_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_str) return -1;

    char url[512];
    snprintf(url, sizeof(url), "%s/Users/AuthenticateWithQuickConnect", cfg->server);
    cJSON *root = NULL;
    int rc = jf_http_json("POST", url, sess, body_str, &root, NULL, err, err_sz);
    free(body_str);
    if (rc < 0) return -1;
    rc = parse_auth_result(root, sess, err, err_sz);
    cJSON_Delete(root);
    return rc;
}

int jf_validate_session(const JfConfig *cfg, JfSession *sess, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->token[0] || !sess->user_id[0]) return -1;
    char uid_enc[160];
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    char url[512];
    snprintf(url, sizeof(url), "%s/Users/%s", cfg->server, uid_enc);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    const char *uname = jstr(root, "Name");
    if (uname) snprintf(sess->user_name, sizeof(sess->user_name), "%s", uname);
    cJSON_Delete(root);
    return 0;
}

static void parse_item_json(const cJSON *obj, JfItem *it) {
    memset(it, 0, sizeof(*it));
    const char *id = jstr(obj, "Id");
    const char *name = jstr(obj, "Name");
    const char *type = jstr(obj, "Type");
    const char *sid = jstr(obj, "SeriesId");
    const char *sname = jstr(obj, "SeriesName");
    const char *seid = jstr(obj, "SeasonId");
    const char *ov = jstr(obj, "Overview");

    if (id) snprintf(it->id, sizeof(it->id), "%s", id);
    if (name) snprintf(it->name, sizeof(it->name), "%s", name);
    if (type) snprintf(it->type, sizeof(it->type), "%s", type);
    if (sid) snprintf(it->series_id, sizeof(it->series_id), "%s", sid);
    if (sname) snprintf(it->series_name, sizeof(it->series_name), "%s", sname);
    if (seid) snprintf(it->season_id, sizeof(it->season_id), "%s", seid);
    if (ov) snprintf(it->overview, sizeof(it->overview), "%s", ov);

    it->season_num = jint(obj, "ParentIndexNumber", 0);
    it->episode_num = jint(obj, "IndexNumber", 0);
    it->year = jint(obj, "ProductionYear", 0);
    it->is_folder = jbool(obj, "IsFolder", 0);
    it->rating = jnum(obj, "CommunityRating", 0.0);
    double rt = jnum(obj, "RunTimeTicks", 0.0);
    it->duration_sec = (rt > 0.0) ? (rt / 10000000.0) : 0.0;

    const cJSON *ud = cJSON_GetObjectItemCaseSensitive(obj, "UserData");
    if (ud) {
        double pt = jnum(ud, "PlaybackPositionTicks", 0.0);
        it->resume_sec = (pt > 0.0) ? (pt / 10000000.0) : 0.0;
        it->played = jbool(ud, "Played", 0);
        it->unplayed_count = jint(ud, "UnplayedItemCount", 0);
    }

    const cJSON *itags = cJSON_GetObjectItemCaseSensitive(obj, "ImageTags");
    int has_own_primary = (itags && jstr(itags, "Primary") != NULL);
    const char *sp_tag = jstr(obj, "SeriesPrimaryImageTag");
    if (strcmp(it->type, "Episode") == 0 && it->series_id[0] && sp_tag) {
        snprintf(it->image_id, sizeof(it->image_id), "%s", it->series_id);
        it->has_image = 1;
    } else if (has_own_primary) {
        snprintf(it->image_id, sizeof(it->image_id), "%s", it->id);
        it->has_image = 1;
    } else if (it->series_id[0] && sp_tag) {
        snprintf(it->image_id, sizeof(it->image_id), "%s", it->series_id);
        it->has_image = 1;
    } else {
        snprintf(it->image_id, sizeof(it->image_id), "%s", it->id);
        it->has_image = has_own_primary;
    }

    const cJSON *sources = cJSON_GetObjectItemCaseSensitive(obj, "MediaSources");
    if (cJSON_IsArray(sources) && cJSON_GetArraySize(sources) > 0) {
        const cJSON *ms = cJSON_GetArrayItem(sources, 0);
        const char *msid = jstr(ms, "Id");
        const char *cont = jstr(ms, "Container");
        if (msid) snprintf(it->media_source_id, sizeof(it->media_source_id), "%s", msid);
        if (cont) snprintf(it->container, sizeof(it->container), "%s", cont);
        it->size_bytes = ju64(ms, "Size", 0);
        it->bitrate = jint(ms, "Bitrate", 0);
        if (it->duration_sec <= 0.0) {
            double ms_rt = jnum(ms, "RunTimeTicks", 0.0);
            if (ms_rt > 0.0) it->duration_sec = ms_rt / 10000000.0;
        }

        const cJSON *streams = cJSON_GetObjectItemCaseSensitive(ms, "MediaStreams");
        if (cJSON_IsArray(streams)) {
            int n = cJSON_GetArraySize(streams);
            for (int i = 0; i < n; i++) {
                const cJSON *st = cJSON_GetArrayItem(streams, i);
                const char *stype = jstr(st, "Type");
                if (!stype) continue;
                JfStreamInfo si;
                memset(&si, 0, sizeof(si));
                si.index = jint(st, "Index", -1);
                const char *codec = jstr(st, "Codec");
                const char *lang = jstr(st, "Language");
                const char *dt = jstr(st, "DisplayTitle");
                const char *tt = jstr(st, "Title");
                if (codec) snprintf(si.codec, sizeof(si.codec), "%s", codec);
                if (lang) snprintf(si.lang, sizeof(si.lang), "%s", lang);
                if (dt && dt[0]) snprintf(si.title, sizeof(si.title), "%s", dt);
                else if (tt && tt[0]) snprintf(si.title, sizeof(si.title), "%s", tt);
                else snprintf(si.title, sizeof(si.title), "%s #%d", stype, si.index);
                si.is_default = jbool(st, "IsDefault", 0);
                si.is_external = jbool(st, "IsExternal", 0);

                if (strcmp(stype, "Video") == 0 && it->video_w == 0) {
                    it->video_w = jint(st, "Width", 0);
                    it->video_h = jint(st, "Height", 0);
                    const char *vp = jstr(st, "Profile");
                    const char *pf = jstr(st, "PixelFormat");
                    const char *vr = jstr(st, "VideoRange");
                    if (codec) snprintf(it->video_codec, sizeof(it->video_codec), "%s", codec);
                    if (vp)    snprintf(it->video_profile, sizeof(it->video_profile), "%s", vp);
                    if (pf)    snprintf(it->video_pix_fmt, sizeof(it->video_pix_fmt), "%s", pf);
                    if (vr)    snprintf(it->video_range, sizeof(it->video_range), "%s", vr);
                    it->video_bit_depth = jint(st, "BitDepth", 0);
                    double afps = jnum(st, "AverageFrameRate", 0.0);
                    if (afps <= 0.0) afps = jnum(st, "RealFrameRate", 0.0);
                    it->video_fps = (afps > 1.0 && afps <= 120.0) ? afps : 0.0;
                    const char *ar = jstr(st, "AspectRatio");
                    if (ar && ar[0]) {
                        double aw = 0.0, ah = 0.0;
                        if (sscanf(ar, "%lf:%lf", &aw, &ah) == 2 && aw > 0.0 && ah > 0.0) {
                            it->video_dar = aw / ah;
                        }
                    }
                    if (it->video_dar <= 0.0 && it->video_w > 0 && it->video_h > 0) {
                        it->video_dar = (double)it->video_w / (double)it->video_h;
                    }
                } else if (strcmp(stype, "Audio") == 0 && it->audio_count < JF_MAX_STREAMS) {
                    it->audios[it->audio_count++] = si;
                } else if (strcmp(stype, "Subtitle") == 0 && it->sub_count < JF_MAX_STREAMS) {
                    it->subs[it->sub_count++] = si;
                }
            }
        }
    }
    if (!it->media_source_id[0]) {
        snprintf(it->media_source_id, sizeof(it->media_source_id), "%s", it->id);
    }
}

static int parse_items_array(const cJSON *arr, int total, JfItemList *out) {
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsArray(arr)) return 0;
    int n = cJSON_GetArraySize(arr);
    if (n > JF_MAX_PAGE_ITEMS) n = JF_MAX_PAGE_ITEMS;
    if (n <= 0) {
        out->total = total;
        return 0;
    }
    out->items = (JfItem *)calloc((size_t)n, sizeof(JfItem));
    if (!out->items) return -1;
    for (int i = 0; i < n; i++) {
        parse_item_json(cJSON_GetArrayItem(arr, i), &out->items[i]);
    }
    out->count = n;
    out->total = (total > 0) ? total : n;
    return 0;
}

void jf_item_list_free(JfItemList *list) {
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->total = 0;
}

int jf_get_libraries(const JfConfig *cfg, const JfSession *sess,
                     JfLibrary *out, int max_count, int *out_count, char *err, size_t err_sz) {
    if (out_count) *out_count = 0;
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !out || max_count <= 0) return -1;
    char uid_enc[160];
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    char url[512];
    snprintf(url, sizeof(url), "%s/Users/%s/Views", cfg->server, uid_enc);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "Items");
    int cnt = 0;
    if (cJSON_IsArray(arr)) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n && cnt < max_count; i++) {
            const cJSON *v = cJSON_GetArrayItem(arr, i);
            const char *ctype = jstr(v, "CollectionType");
            if (ctype && (strcmp(ctype, "books") == 0 || strcmp(ctype, "music") == 0 ||
                          strcmp(ctype, "photos") == 0)) {
                continue;
            }
            const char *id = jstr(v, "Id");
            const char *name = jstr(v, "Name");
            if (!id || !name) continue;
            memset(&out[cnt], 0, sizeof(JfLibrary));
            snprintf(out[cnt].id, sizeof(out[cnt].id), "%s", id);
            snprintf(out[cnt].name, sizeof(out[cnt].name), "%s", name);
            if (ctype) snprintf(out[cnt].collection_type, sizeof(out[cnt].collection_type), "%s", ctype);
            cnt++;
        }
    }
    if (out_count) *out_count = cnt;
    cJSON_Delete(root);
    return 0;
}

int jf_get_resume(const JfConfig *cfg, const JfSession *sess, int limit,
                  JfItemList *out, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !out) return -1;
    char uid_enc[160];
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    char url[640];
    snprintf(url, sizeof(url),
             "%s/Users/%s/Items/Resume?Limit=%d&MediaTypes=Video&Fields=Overview,MediaSources,UserData",
             cfg->server, uid_enc, limit > 0 ? limit : 24);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    int total = jint(root, "TotalRecordCount", 0);
    int rc = parse_items_array(cJSON_GetObjectItemCaseSensitive(root, "Items"), total, out);
    cJSON_Delete(root);
    return rc;
}

int jf_get_latest(const JfConfig *cfg, const JfSession *sess, int limit,
                  JfItemList *out, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !out) return -1;
    char uid_enc[160];
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    char url[640];
    snprintf(url, sizeof(url),
             "%s/Users/%s/Items/Latest?Limit=%d&IncludeItemTypes=Movie,Series,Episode,Video&Fields=Overview,MediaSources,UserData",
             cfg->server, uid_enc, limit > 0 ? limit : 24);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    int rc = parse_items_array(root, 0, out);
    cJSON_Delete(root);
    return rc;
}

const char *jf_sort_label(int sort_mode) {
    switch (sort_mode) {
        case JF_SORT_NAME_ASC:   return "名称 A-Z";
        case JF_SORT_NAME_DESC:  return "名称 Z-A";
        case JF_SORT_YEAR_DESC:  return "发行年份";
        case JF_SORT_RATING:     return "评分最高";
        case JF_SORT_RANDOM:     return "随机排序";
        case JF_SORT_DATE_ADDED:
        default:                 return "最新添加";
    }
}

static const char *sort_query_for(int sort_mode) {
    switch (sort_mode) {
        case JF_SORT_NAME_ASC:   return "SortBy=SortName&SortOrder=Ascending";
        case JF_SORT_NAME_DESC:  return "SortBy=SortName&SortOrder=Descending";
        case JF_SORT_YEAR_DESC:  return "SortBy=ProductionYear,PremiereDate,SortName&SortOrder=Descending";
        case JF_SORT_RATING:     return "SortBy=CommunityRating,SortName&SortOrder=Descending";
        case JF_SORT_RANDOM:     return "SortBy=Random";
        case JF_SORT_DATE_ADDED:
        default:                 return "SortBy=DateCreated,SortName&SortOrder=Descending";
    }
}

int jf_get_library_items(const JfConfig *cfg, const JfSession *sess, const char *parent_id,
                         int start_index, int limit, int sort_mode, const char *search_term,
                         JfItemList *out, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !out) return -1;
    if (start_index < 0) start_index = 0;
    char uid_enc[160], pid_part[200] = "";
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    if (parent_id && parent_id[0]) {
        char pid_enc[160];
        http_url_encode(parent_id, pid_enc, sizeof(pid_enc));
        snprintf(pid_part, sizeof(pid_part), "ParentId=%s&", pid_enc);
    }

    char url[1536];
    char qpart[640] = "";
    if (search_term && search_term[0]) {
        char enc[512];
        http_url_encode(search_term, enc, sizeof(enc));
        snprintf(qpart, sizeof(qpart), "&Recursive=true&IncludeItemTypes=Movie,Series,Video,BoxSet,Folder&SearchTerm=%s", enc);
    }
    snprintf(url, sizeof(url),
             "%s/Users/%s/Items?%sStartIndex=%d&Limit=%d&%s&ExcludeItemTypes=Book,Audio,Photo&Fields=Overview,MediaSources,UserData%s",
             cfg->server, uid_enc, pid_part,
             start_index, limit > 0 ? limit : 24, sort_query_for(sort_mode), qpart);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    int total = jint(root, "TotalRecordCount", 0);
    int rc = parse_items_array(cJSON_GetObjectItemCaseSensitive(root, "Items"), total, out);
    cJSON_Delete(root);
    return rc;
}

int jf_get_seasons(const JfConfig *cfg, const JfSession *sess, const char *series_id,
                   JfItemList *out, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !series_id || !series_id[0] || !out) return -1;
    char sid_enc[160], uid_enc[160];
    http_url_encode(series_id, sid_enc, sizeof(sid_enc));
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    char url[640];
    snprintf(url, sizeof(url), "%s/Shows/%s/Seasons?UserId=%s&Fields=Overview,UserData",
             cfg->server, sid_enc, uid_enc);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    int total = jint(root, "TotalRecordCount", 0);
    int rc = parse_items_array(cJSON_GetObjectItemCaseSensitive(root, "Items"), total, out);
    cJSON_Delete(root);
    return rc;
}

int jf_get_episodes(const JfConfig *cfg, const JfSession *sess, const char *series_id,
                    const char *season_id, JfItemList *out, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !series_id || !series_id[0] || !out) return -1;
    char sid_enc[160], uid_enc[160];
    http_url_encode(series_id, sid_enc, sizeof(sid_enc));
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    char url[896];
    if (season_id && season_id[0]) {
        char seid_enc[160];
        http_url_encode(season_id, seid_enc, sizeof(seid_enc));
        snprintf(url, sizeof(url),
                 "%s/Shows/%s/Episodes?UserId=%s&SeasonId=%s&Fields=Overview,MediaSources,UserData",
                 cfg->server, sid_enc, uid_enc, seid_enc);
    } else {
        snprintf(url, sizeof(url),
                 "%s/Shows/%s/Episodes?UserId=%s&Fields=Overview,MediaSources,UserData",
                 cfg->server, sid_enc, uid_enc);
    }
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    int total = jint(root, "TotalRecordCount", 0);
    int rc = parse_items_array(cJSON_GetObjectItemCaseSensitive(root, "Items"), total, out);
    cJSON_Delete(root);
    return rc;
}

int jf_get_item_detail(const JfConfig *cfg, const JfSession *sess, const char *item_id,
                       JfItem *out, char *err, size_t err_sz) {
    if (!cfg || !cfg->server[0] || !sess || !sess->user_id[0] || !item_id || !item_id[0] || !out) return -1;
    char uid_enc[160], iid_enc[160];
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    http_url_encode(item_id, iid_enc, sizeof(iid_enc));
    char url[640];
    snprintf(url, sizeof(url), "%s/Users/%s/Items/%s", cfg->server, uid_enc, iid_enc);
    cJSON *root = NULL;
    if (jf_http_json("GET", url, sess, NULL, &root, NULL, err, err_sz) < 0) return -1;
    parse_item_json(root, out);
    cJSON_Delete(root);
    return 0;
}

int jf_fetch_poster(const JfConfig *cfg, const JfSession *sess, const char *item_id,
                    int max_w, uint8_t **out_data, size_t *out_len) {
    if (out_data) *out_data = NULL;
    if (out_len) *out_len = 0;
    if (!cfg || !cfg->server[0] || !item_id || !item_id[0] || !out_data || !out_len) return -1;

    char iid_enc[160];
    http_url_encode(item_id, iid_enc, sizeof(iid_enc));
    char url[640];
    snprintf(url, sizeof(url),
             "%s/Items/%s/Images/Primary?maxWidth=%d&quality=85&format=jpg",
             cfg->server, iid_enc, max_w > 0 ? max_w : 260);
    char hdr[512];
    jf_build_auth_header(sess, hdr, sizeof(hdr));
    HttpResponse resp;
    if (http_request_ex("GET", url, hdr, NULL, NULL, &resp) < 0) return -1;
    if (resp.status != 200 || !resp.body || resp.len == 0) {
        http_response_free(&resp);
        return -1;
    }
    *out_data = resp.body;
    *out_len = resp.len;
    return 0;
}

void jf_quality_params(int quality, int *out_max_w, int *out_max_h,
                       int *out_dec_w, int *out_dec_h, int *out_vbitrate, int *out_fps) {
    int mw = 960, mh = 540, dw = 960, dh = 540, vb = 2000000, fps = 24;
    switch (quality) {
        case JF_QUAL_480P:
            mw = 854; mh = 480; dw = 856; dh = 480; vb = 1200000; fps = 24;
            break;
        case JF_QUAL_540P:
            mw = 960; mh = 540; dw = 960; dh = 540; vb = 2000000; fps = 24;
            break;
        case JF_QUAL_720P:
            mw = 1024; mh = 768; dw = 1024; dh = 576; vb = 3200000; fps = 24;
            break;
        case JF_QUAL_DIRECT:
        default:
            mw = 1024; mh = 768; dw = 960; dh = 540; vb = 4000000; fps = 24;
            break;
    }
    if (out_max_w) *out_max_w = mw;
    if (out_max_h) *out_max_h = mh;
    if (out_dec_w) *out_dec_w = dw;
    if (out_dec_h) *out_dec_h = dh;
    if (out_vbitrate) *out_vbitrate = vb;
    if (out_fps) *out_fps = fps;
}

void jf_effective_transcode_bitrates(const JfItem *item, int quality,
                                     int *out_vbitrate, int *out_abitrate) {
    int vb = 2000000;
    int ab = 128000;
    jf_quality_params(quality, NULL, NULL, NULL, NULL, &vb, NULL);

    if (item) {
        double size_bps = (item->size_bytes > 0 && item->duration_sec > 1.0)
                          ? ((double)item->size_bytes * 8.0 / item->duration_sec) : 0.0;
        double meta_bps = (item->bitrate > 0) ? (double)item->bitrate : 0.0;
        double src_total_bps = 0.0;
        if (size_bps > 0.0 && meta_bps > 0.0) {
            src_total_bps = (size_bps < meta_bps) ? size_bps : meta_bps;
        } else if (size_bps > 0.0) {
            src_total_bps = size_bps;
        } else if (meta_bps > 0.0) {
            src_total_bps = meta_bps;
        }

        if (src_total_bps > 0.0) {
            if (src_total_bps < 500000.0) ab = 96000;
            int max_total = (int)(src_total_bps * 0.85);
            int max_vb = max_total - ab;
            if (max_vb < 250000) {
                max_vb = (src_total_bps > (double)(ab + 150000))
                         ? ((int)src_total_bps - ab) : 200000;
            }
            if (max_vb < 200000) max_vb = 200000;
            if (vb > max_vb) vb = max_vb;
        }
    }

    if (out_vbitrate) *out_vbitrate = vb;
    if (out_abitrate) *out_abitrate = ab;
}

const char *jf_quality_label(int quality) {
    switch (quality) {
        case JF_QUAL_480P:   return "480p (1.2M)";
        case JF_QUAL_540P:   return "540p (2.0M)";
        case JF_QUAL_720P:   return "高清 (3.2M)";
        case JF_QUAL_DIRECT: return "原画直连";
        default:             return "540p (2.0M)";
    }
}

int jf_pick_default_audio(const JfItem *item) {
    if (!item || item->audio_count <= 0) return -1;
    for (int i = 0; i < item->audio_count; i++) {
        if (item->audios[i].is_default) return item->audios[i].index;
    }
    return item->audios[0].index;
}

static int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, nlen) == 0) return 1;
    }
    return 0;
}

int jf_pick_default_sub(const JfItem *item, const char *pref_lang) {
    if (!item || item->sub_count <= 0) return -1;
    const char *pl = (pref_lang && pref_lang[0]) ? pref_lang : "zho";
    int want_zh = (strcasecmp(pl, "zho") == 0 || strcasecmp(pl, "chi") == 0 || strcasecmp(pl, "zh") == 0);
    for (int i = 0; i < item->sub_count; i++) {
        const JfStreamInfo *s = &item->subs[i];
        if (strcasecmp(s->lang, pl) == 0) return s->index;
        if (want_zh &&
            (strcasecmp(s->lang, "chi") == 0 ||
             strcasecmp(s->lang, "zh") == 0 ||
             strstr(s->title, "\xe7\xae\x80") != NULL ||
             strstr(s->title, "\xe4\xb8\xad") != NULL ||
             str_contains_ci(s->title, "CHS") ||
             str_contains_ci(s->title, "CHT"))) {
            return s->index;
        }
    }
    for (int i = 0; i < item->sub_count; i++) {
        if (item->subs[i].is_default) return item->subs[i].index;
    }
    return item->subs[0].index;
}

static int append_fmt(char *out, size_t out_sz, size_t *pos, const char *fmt, ...) {
    if (*pos >= out_sz) return -1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *pos, out_sz - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= out_sz - *pos) return -1;
    *pos += (size_t)n;
    return 0;
}

static void build_transcode_url(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                                const char *ext, int audio_idx, int sub_idx, int quality,
                                double start_sec, const char *play_session_id,
                                char *out, size_t out_sz) {
    if (!cfg || !sess || !item || !out || out_sz == 0) return;
    out[0] = '\0';
    const char *msid = item->media_source_id[0] ? item->media_source_id : item->id;
    const char *fmt = (ext && ext[0]) ? ext : "ts";
    const char *did = sess->device_id[0] ? sess->device_id : "trimui-brick";
    char id_enc[160], msid_enc[192], did_enc[192], tok_enc[512];
    http_url_encode(item->id, id_enc, sizeof(id_enc));
    http_url_encode(msid, msid_enc, sizeof(msid_enc));
    http_url_encode(did, did_enc, sizeof(did_enc));
    http_url_encode(sess->token, tok_enc, sizeof(tok_enc));

    int mw = 960, mh = 540, vb = 2000000, ab = 128000;
    jf_quality_params(quality, &mw, &mh, NULL, NULL, NULL, NULL);
    jf_effective_transcode_bitrates(item, quality, &vb, &ab);

    size_t pos = 0;
    if (append_fmt(out, out_sz, &pos,
                   "%s/Videos/%s/stream.%s?Static=false&MediaSourceId=%s&DeviceId=%s"
                   "&VideoCodec=h264&AudioCodec=aac&MaxWidth=%d&MaxHeight=%d"
                   "&VideoBitRate=%d&AudioBitRate=%d&AudioChannels=2"
                   "&TranscodingMaxAudioChannels=2",
                   cfg->server, id_enc, fmt, msid_enc, did_enc, mw, mh, vb, ab) < 0) {
        out[0] = '\0';
        return;
    }

    if (play_session_id && play_session_id[0]) {
        char ps_enc[192];
        http_url_encode(play_session_id, ps_enc, sizeof(ps_enc));
        if (append_fmt(out, out_sz, &pos, "&PlaySessionId=%s", ps_enc) < 0) { out[0] = '\0'; return; }
    }
    if (start_sec > 1.0 && isfinite(start_sec)) {
        long long ticks = (long long)(start_sec * 10000000.0);
        if (append_fmt(out, out_sz, &pos, "&StartTimeTicks=%lld", ticks) < 0) { out[0] = '\0'; return; }
    }
    if (audio_idx >= 0) {
        if (append_fmt(out, out_sz, &pos, "&AudioStreamIndex=%d", audio_idx) < 0) { out[0] = '\0'; return; }
    }
    if (sub_idx >= 0) {
        if (append_fmt(out, out_sz, &pos, "&SubtitleStreamIndex=%d&SubtitleMethod=Encode", sub_idx) < 0) {
            out[0] = '\0';
            return;
        }
    }
    if (append_fmt(out, out_sz, &pos, "&api_key=%s", tok_enc) < 0) {
        out[0] = '\0';
    }
}

static char *jf_dup_slice(const char *s, size_t len) {
    char *p = (char *)malloc(len + 1);
    if (!p) return NULL;
    if (len > 0) memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

void jf_build_stream_url(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                         int audio_idx, int sub_idx, int quality, double start_sec,
                         const char *play_session_id, char *out, size_t out_sz) {
    (void)start_sec;
    if (!cfg || !sess || !item || !out || out_sz == 0) return;
    out[0] = '\0';
    const char *msid = item->media_source_id[0] ? item->media_source_id : item->id;
    char id_enc[160], msid_enc[192], tok_enc[512];
    http_url_encode(item->id, id_enc, sizeof(id_enc));
    http_url_encode(msid, msid_enc, sizeof(msid_enc));
    http_url_encode(sess->token, tok_enc, sizeof(tok_enc));

    if (quality == JF_QUAL_DIRECT) {
        if (snprintf(out, out_sz,
                     "%s/Videos/%s/stream?Static=true&MediaSourceId=%s&api_key=%s",
                     cfg->server, id_enc, msid_enc, tok_enc) >= (int)out_sz) {
            out[0] = '\0';
        }
        return;
    }

    const char *did = sess->device_id[0] ? sess->device_id : "trimui-brick";
    char did_enc[192];
    http_url_encode(did, did_enc, sizeof(did_enc));
    int mw = 960, mh = 540, vb = 2000000, ab = 128000;
    jf_quality_params(quality, &mw, &mh, NULL, NULL, NULL, NULL);
    jf_effective_transcode_bitrates(item, quality, &vb, &ab);

    size_t pos = 0;
    if (append_fmt(out, out_sz, &pos,
                   "%s/Videos/%s/main.m3u8?MediaSourceId=%s&DeviceId=%s"
                   "&VideoCodec=h264&AudioCodec=aac&MaxWidth=%d&MaxHeight=%d"
                   "&VideoBitRate=%d&AudioBitRate=%d&AudioChannels=2"
                   "&TranscodingMaxAudioChannels=2&SegmentContainer=ts"
                   "&MinSegments=1&BreakOnNonKeyFrames=True",
                   cfg->server, id_enc, msid_enc, did_enc, mw, mh, vb, ab) < 0) {
        out[0] = '\0';
        return;
    }

    if (play_session_id && play_session_id[0]) {
        char ps_enc[192];
        http_url_encode(play_session_id, ps_enc, sizeof(ps_enc));
        if (append_fmt(out, out_sz, &pos, "&PlaySessionId=%s", ps_enc) < 0) { out[0] = '\0'; return; }
    }
    if (audio_idx >= 0) {
        if (append_fmt(out, out_sz, &pos, "&AudioStreamIndex=%d", audio_idx) < 0) { out[0] = '\0'; return; }
    }
    if (sub_idx >= 0) {
        if (append_fmt(out, out_sz, &pos, "&SubtitleStreamIndex=%d&SubtitleMethod=Encode", sub_idx) < 0) {
            out[0] = '\0';
            return;
        }
    }
    if (append_fmt(out, out_sz, &pos, "&api_key=%s", tok_enc) < 0) {
        out[0] = '\0';
    }
}

typedef struct {
    double dur;
    char  *extinf;
    char  *uri;
} HlsSeg;

static int hls_tag_has_unsafe_uri(const char *tag) {
    const char *u = strstr(tag, "URI=\"");
    if (!u) return 0;
    u += 5;
    if (strncasecmp(u, "http://", 7) == 0 || strncasecmp(u, "https://", 8) == 0) return 0;
    return 1;
}

int jf_prepare_hls_playlist(const char *m3u8_url, double start_sec,
                            const char *out_m3u8_path, double *rem_sec_out,
                            char *err, size_t err_sz) {
    if (rem_sec_out) *rem_sec_out = 0.0;
    if (err && err_sz > 0) err[0] = '\0';
    if (!m3u8_url || !m3u8_url[0] || !out_m3u8_path || !out_m3u8_path[0]) {
        if (err && err_sz) snprintf(err, err_sz, "无效播放列表参数");
        return -1;
    }

    HttpResponse resp;
    if (http_request("GET", m3u8_url, NULL, NULL, NULL, &resp) < 0) {
        if (err && err_sz) snprintf(err, err_sz, "获取播放列表失败: %s", resp.error);
        http_response_free(&resp);
        return -1;
    }
    if (resp.status != 200 || !resp.body || resp.len == 0) {
        if (err && err_sz) snprintf(err, err_sz, "播放列表 HTTP %d", resp.status);
        http_response_free(&resp);
        return -1;
    }

    char *buf = (char *)resp.body;
    size_t buf_len = resp.len;
    resp.body = NULL;
    http_response_free(&resp);
    for (size_t i = 0; i < buf_len; i++) {
        if (buf[i] == '\0') buf[i] = '\n';
    }
    buf[buf_len] = '\0';

    const char *qmark = strchr(m3u8_url, '?');
    size_t path_end = qmark ? (size_t)(qmark - m3u8_url) : strlen(m3u8_url);
    size_t slash_pos = 0;
    for (size_t i = 0; i < path_end; i++) {
        if (m3u8_url[i] == '/') slash_pos = i + 1;
    }
    char *base_prefix = jf_dup_slice(m3u8_url, slash_pos);

    const char *scheme_end = strstr(m3u8_url, "://");
    size_t origin_len = 0;
    if (scheme_end && (size_t)(scheme_end + 3 - m3u8_url) < path_end) {
        const char *host_slash = memchr(scheme_end + 3, '/', path_end - (size_t)(scheme_end + 3 - m3u8_url));
        origin_len = host_slash ? (size_t)(host_slash - m3u8_url) : path_end;
    }
    char *origin = jf_dup_slice(m3u8_url, origin_len);

    char **hdrs = NULL;
    size_t hdr_cnt = 0, hdr_cap = 0;
    HlsSeg *segs = NULL;
    size_t seg_cnt = 0, seg_cap = 0;
    size_t media_seq_base = 0;
    int rc = -1;

    if (!base_prefix || !origin) {
        if (err && err_sz) snprintf(err, err_sz, "内存不足");
        goto cleanup;
    }

    char *pending_extinf = NULL;
    double pending_dur = 3.0;
    char *p = buf;
    while (*p) {
        char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }
        while (len > 0 && (*p == ' ' || *p == '\t')) {
            p++;
            len--;
        }
        p[len] = '\0';

        if (len > 0) {
            if (strncmp(p, "#EXTINF:", 8) == 0) {
                double d = atof(p + 8);
                pending_dur = (d > 0.05) ? d : 3.0;
                free(pending_extinf);
                pending_extinf = jf_dup_slice(p, len);
                if (!pending_extinf) goto cleanup;
            } else if (strcmp(p, "#EXT-X-ENDLIST") == 0) {
                /* Rewritten at end */
            } else if (strncmp(p, "#EXT-X-MEDIA-SEQUENCE:", 22) == 0) {
                unsigned long long ms = strtoull(p + 22, NULL, 10);
                media_seq_base = (size_t)ms;
            } else if (p[0] == '#') {
                if (!hls_tag_has_unsafe_uri(p)) {
                    if (hdr_cnt == hdr_cap) {
                        size_t ncap = hdr_cap ? hdr_cap * 2 : 16;
                        char **nh = (char **)realloc(hdrs, ncap * sizeof(char *));
                        if (!nh) { free(pending_extinf); goto cleanup; }
                        hdrs = nh;
                        hdr_cap = ncap;
                    }
                    hdrs[hdr_cnt] = jf_dup_slice(p, len);
                    if (!hdrs[hdr_cnt]) { free(pending_extinf); goto cleanup; }
                    hdr_cnt++;
                }
            } else if (pending_extinf) {
                if (seg_cnt == seg_cap) {
                    size_t ncap = seg_cap ? seg_cap * 2 : 64;
                    HlsSeg *ns = (HlsSeg *)realloc(segs, ncap * sizeof(HlsSeg));
                    if (!ns) { free(pending_extinf); goto cleanup; }
                    segs = ns;
                    seg_cap = ncap;
                }
                segs[seg_cnt].dur = pending_dur;
                segs[seg_cnt].extinf = pending_extinf;
                segs[seg_cnt].uri = jf_dup_slice(p, len);
                pending_extinf = NULL;
                if (!segs[seg_cnt].uri) {
                    free(segs[seg_cnt].extinf);
                    goto cleanup;
                }
                seg_cnt++;
            }
        }

        if (!eol) break;
        p = eol + 1;
    }
    free(pending_extinf);

    if (seg_cnt == 0) {
        if (err && err_sz) snprintf(err, err_sz, "播放列表无有效分片");
        goto cleanup;
    }

    double seek = (start_sec > 0.0) ? start_sec : 0.0;
    double acc = 0.0;
    size_t start_idx = seg_cnt - 1;
    int found = 0;
    for (size_t i = 0; i < seg_cnt; i++) {
        if (acc + segs[i].dur > seek) {
            start_idx = i;
            found = 1;
            break;
        }
        acc += segs[i].dur;
    }
    double rem = found ? (seek - acc) : 0.0;
    if (rem < 0.0) rem = 0.0;

    char tmp_path[512];
    if (snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", out_m3u8_path) >= (int)sizeof(tmp_path)) {
        if (err && err_sz) snprintf(err, err_sz, "播放列表路径过长");
        goto cleanup;
    }
    int mfd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (mfd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "无法写入播放列表文件");
        goto cleanup;
    }
    FILE *fp = fdopen(mfd, "wb");
    if (!fp) {
        close(mfd);
        unlink(tmp_path);
        if (err && err_sz) snprintf(err, err_sz, "无法写入播放列表文件");
        goto cleanup;
    }
    for (size_t i = 0; i < hdr_cnt; i++) {
        fprintf(fp, "%s\n", hdrs[i]);
    }
    fprintf(fp, "#EXT-X-MEDIA-SEQUENCE:%zu\n", media_seq_base + start_idx);
    for (size_t i = start_idx; i < seg_cnt; i++) {
        const char *u = segs[i].uri;
        fprintf(fp, "%s\n", segs[i].extinf);
        if (strncmp(u, "http://", 7) == 0 || strncmp(u, "https://", 8) == 0) {
            fprintf(fp, "%s\n", u);
        } else if (u[0] == '/' && origin[0]) {
            fprintf(fp, "%s%s\n", origin, u);
        } else {
            fprintf(fp, "%s%s\n", base_prefix, u);
        }
    }
    fprintf(fp, "#EXT-X-ENDLIST\n");
    int wok = !ferror(fp);
    if (fflush(fp) != 0) wok = 0;
    if (fclose(fp) != 0) wok = 0;
    if (!wok || rename(tmp_path, out_m3u8_path) != 0) {
        unlink(tmp_path);
        if (err && err_sz) snprintf(err, err_sz, "写入播放列表失败");
        goto cleanup;
    }

    if (rem_sec_out) *rem_sec_out = rem;
    rc = 0;

cleanup:
    free(buf);
    free(base_prefix);
    free(origin);
    for (size_t i = 0; i < hdr_cnt; i++) free(hdrs[i]);
    free(hdrs);
    for (size_t i = 0; i < seg_cnt; i++) {
        free(segs[i].extinf);
        free(segs[i].uri);
    }
    free(segs);
    return rc;
}

void jf_build_download_url_ex(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                              int audio_idx, int sub_idx, int quality, int dl_mode,
                              const char *play_session_id, char *out, size_t out_sz) {
    if (!cfg || !sess || !item || !out || out_sz == 0) return;
    out[0] = '\0';
    if (dl_mode == JF_DL_DIRECT || quality == JF_QUAL_DIRECT) {
        char id_enc[160], tok_enc[512];
        http_url_encode(item->id, id_enc, sizeof(id_enc));
        http_url_encode(sess->token, tok_enc, sizeof(tok_enc));
        if (snprintf(out, out_sz, "%s/Items/%s/Download?api_key=%s",
                     cfg->server, id_enc, tok_enc) >= (int)out_sz) {
            out[0] = '\0';
        }
    } else {
        build_transcode_url(cfg, sess, item, "mp4", audio_idx, sub_idx, quality,
                            0.0, play_session_id, out, out_sz);
    }
}

void jf_build_download_url(const JfConfig *cfg, const JfSession *sess, const JfItem *item,
                           int audio_idx, int sub_idx, int quality, int dl_mode,
                           char *out, size_t out_sz) {
    jf_build_download_url_ex(cfg, sess, item, audio_idx, sub_idx, quality, dl_mode,
                             NULL, out, out_sz);
}

int jf_report_playing(const JfConfig *cfg, const JfSession *sess, const char *action,
                      const JfItem *item, double pos_sec, int paused, int is_direct,
                      const char *play_session_id) {
    if (!cfg || !sess || !sess->token[0] || !item || !item->id[0]) return -1;
    const char *path = "/Sessions/Playing";
    if (action && strcmp(action, "progress") == 0) path = "/Sessions/Playing/Progress";
    else if (action && strcmp(action, "stopped") == 0) path = "/Sessions/Playing/Stopped";

    cJSON *body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "ItemId", item->id);
    cJSON_AddStringToObject(body, "MediaSourceId",
                            item->media_source_id[0] ? item->media_source_id : item->id);
    if (play_session_id && play_session_id[0]) {
        cJSON_AddStringToObject(body, "PlaySessionId", play_session_id);
    }
    long long ticks = (isfinite(pos_sec) && pos_sec > 0.0) ? (long long)(pos_sec * 10000000.0) : 0;
    cJSON_AddNumberToObject(body, "PositionTicks", (double)ticks);
    cJSON_AddBoolToObject(body, "IsPaused", paused ? 1 : 0);
    cJSON_AddStringToObject(body, "PlayMethod", is_direct ? "DirectPlay" : "Transcode");
    char *body_str = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!body_str) return -1;

    char url[512];
    snprintf(url, sizeof(url), "%s%s", cfg->server, path);
    int rc = jf_http_json("POST", url, sess, body_str, NULL, NULL, NULL, 0);
    free(body_str);
    return rc;
}

int jf_stop_active_encoding(const JfConfig *cfg, const JfSession *sess, const char *play_session_id) {
    if (!cfg || !cfg->server[0] || !sess || !sess->token[0] ||
        !play_session_id || !play_session_id[0]) {
        return 0;
    }
    const char *did = sess->device_id[0] ? sess->device_id : "trimui-brick";
    char did_enc[192], ps_enc[192];
    http_url_encode(did, did_enc, sizeof(did_enc));
    http_url_encode(play_session_id, ps_enc, sizeof(ps_enc));
    char url[1024];
    snprintf(url, sizeof(url),
             "%s/Videos/ActiveEncodings?deviceId=%s&playSessionId=%s",
             cfg->server, did_enc, ps_enc);
    return jf_http_json("DELETE", url, sess, NULL, NULL, NULL, NULL, 0);
}

int jf_set_played(const JfConfig *cfg, const JfSession *sess, const char *item_id, int played) {
    if (!cfg || !cfg->server[0] || !sess || !sess->token[0] || !sess->user_id[0] || !item_id || !item_id[0]) return -1;
    char uid_enc[160], iid_enc[160];
    http_url_encode(sess->user_id, uid_enc, sizeof(uid_enc));
    http_url_encode(item_id, iid_enc, sizeof(iid_enc));
    char url[768];
    snprintf(url, sizeof(url), "%s/Users/%s/PlayedItems/%s", cfg->server, uid_enc, iid_enc);
    return jf_http_json(played ? "POST" : "DELETE", url, sess, played ? "" : NULL, NULL, NULL, NULL, 0);
}

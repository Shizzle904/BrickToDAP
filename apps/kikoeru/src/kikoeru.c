#include "kikoeru.h"
#include "cJSON.h"
#include "http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void safe_copy(char *dst, size_t dst_sz, const char *src)
{
    size_t len;
    if (!dst || dst_sz == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    len = strlen(src);
    if (len >= dst_sz) {
        len = dst_sz - 1;
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void safe_append(char *dst, size_t dst_sz, const char *src)
{
    size_t cur;
    size_t add;
    if (!dst || dst_sz == 0 || !src) {
        return;
    }
    cur = strlen(dst);
    if (cur >= dst_sz - 1) {
        return;
    }
    add = strlen(src);
    if (add > (dst_sz - 1) - cur) {
        add = (dst_sz - 1) - cur;
    }
    memcpy(dst + cur, src, add);
    dst[cur + add] = '\0';
}

static char *xstrdup(const char *s)
{
    size_t len;
    char *p;
    if (!s) {
        s = "";
    }
    len = strlen(s);
    p = (char *)malloc(len + 1);
    if (!p) {
        return NULL;
    }
    memcpy(p, s, len + 1);
    return p;
}

static char *trim_inplace(char *s)
{
    size_t len;
    while (*s && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) {
        s++;
    }
    len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    return s;
}

static void strip_trailing_slashes(char *s)
{
    size_t len;
    if (!s) {
        return;
    }
    len = strlen(s);
    while (len > 0 && s[len - 1] == '/') {
        s[--len] = '\0';
    }
}

static void set_cli_error(KikoeruClient *cli, const char *msg)
{
    if (cli) {
        cli->last_http_status = 0;
        safe_copy(cli->last_error, sizeof(cli->last_error), msg ? msg : "unknown error");
    }
}

static void set_http_error(KikoeruClient *cli, const char *prefix, int rc, const HttpResponse *resp)
{
    if (!cli) {
        return;
    }
    cli->last_http_status = (rc == 0 && resp) ? resp->status : 0;
    if (rc != 0) {
        snprintf(cli->last_error, sizeof(cli->last_error), "%s: %s",
                 prefix, resp && resp->error[0] ? resp->error : "transport error");
        return;
    }
    if (resp && resp->body) {
        cJSON *err_json = cJSON_Parse((const char *)resp->body);
        if (err_json) {
            cJSON *msg = cJSON_GetObjectItemCaseSensitive(err_json, "error");
            if (!cJSON_IsString(msg)) {
                msg = cJSON_GetObjectItemCaseSensitive(err_json, "message");
            }
            if (cJSON_IsString(msg) && msg->valuestring && msg->valuestring[0]) {
                snprintf(cli->last_error, sizeof(cli->last_error),
                         "%s: HTTP %d (%s)", prefix, resp->status, msg->valuestring);
                cJSON_Delete(err_json);
                return;
            }
            cJSON_Delete(err_json);
        }
    }
    snprintf(cli->last_error, sizeof(cli->last_error), "%s: HTTP %d",
             prefix, resp ? resp->status : 0);
}

int kikoeru_load_config(const char *path, KikoeruConfig *cfg)
{
    FILE *fp;
    char line[1024];

    if (!path || !cfg) {
        return -1;
    }
    memset(cfg, 0, sizeof(*cfg));
    safe_copy(cfg->download_dir, sizeof(cfg->download_dir), "./downloads");

    fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        char *trimmed = trim_inplace(line);
        char *eq;
        char *key;
        char *val;

        if (*trimmed == '\0' || *trimmed == '#' || *trimmed == ';') {
            continue;
        }
        eq = strchr(trimmed, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        key = trim_inplace(trimmed);
        val = trim_inplace(eq + 1);

        if (strcmp(key, "server") == 0) {
            safe_copy(cfg->server, sizeof(cfg->server), val);
            strip_trailing_slashes(cfg->server);
        } else if (strcmp(key, "username") == 0) {
            safe_copy(cfg->username, sizeof(cfg->username), val);
        } else if (strcmp(key, "password") == 0) {
            safe_copy(cfg->password, sizeof(cfg->password), val);
        } else if (strcmp(key, "download_dir") == 0) {
            if (val[0] != '\0') {
                safe_copy(cfg->download_dir, sizeof(cfg->download_dir), val);
                strip_trailing_slashes(cfg->download_dir);
                if (cfg->download_dir[0] == '\0') {
                    safe_copy(cfg->download_dir, sizeof(cfg->download_dir), "./downloads");
                }
            }
        }
    }

    fclose(fp);
    return (cfg->server[0] != '\0') ? 0 : -1;
}

void kikoeru_init(KikoeruClient *cli, const KikoeruConfig *cfg)
{
    if (!cli) {
        return;
    }
    memset(cli, 0, sizeof(*cli));
    if (cfg) {
        cli->cfg = *cfg;
        strip_trailing_slashes(cli->cfg.server);
        strip_trailing_slashes(cli->cfg.download_dir);
    }
    if (cli->cfg.download_dir[0] == '\0') {
        safe_copy(cli->cfg.download_dir, sizeof(cli->cfg.download_dir), "./downloads");
    }
}

int kikoeru_login(KikoeruClient *cli)
{
    char url[512];
    cJSON *req_json;
    char *req_body;
    HttpResponse resp;
    cJSON *root;
    cJSON *tok;
    int rc;

    if (!cli || cli->cfg.server[0] == '\0') {
        set_cli_error(cli, "Server URL not configured");
        return -1;
    }
    cli->last_error[0] = '\0';
    cli->token[0] = '\0';

    snprintf(url, sizeof(url), "%s/api/auth/me", cli->cfg.server);

    req_json = cJSON_CreateObject();
    if (!req_json) {
        set_cli_error(cli, "Out of memory");
        return -1;
    }
    cJSON_AddStringToObject(req_json, "name", cli->cfg.username);
    cJSON_AddStringToObject(req_json, "password", cli->cfg.password);
    req_body = cJSON_PrintUnformatted(req_json);
    cJSON_Delete(req_json);
    if (!req_body) {
        set_cli_error(cli, "Failed to encode login JSON");
        return -1;
    }

    rc = http_request("POST", url, NULL, req_body, "application/json", &resp);
    free(req_body);

    if (rc != 0 || resp.status != 200) {
        set_http_error(cli, "Login failed", rc, &resp);
        http_response_free(&resp);
        return -1;
    }

    root = cJSON_Parse((const char *)resp.body);
    http_response_free(&resp);
    if (!root) {
        set_cli_error(cli, "Login failed: invalid JSON response");
        return -1;
    }

    tok = cJSON_GetObjectItemCaseSensitive(root, "token");
    if (!cJSON_IsString(tok) || !tok->valuestring || tok->valuestring[0] == '\0') {
        cJSON_Delete(root);
        set_cli_error(cli, "Login failed: missing token");
        return -1;
    }

    safe_copy(cli->token, sizeof(cli->token), tok->valuestring);
    cJSON_Delete(root);
    return 0;
}

static void parse_work_item(const cJSON *w, WorkItem *item)
{
    cJSON *f;
    cJSON *circle;
    cJSON *vas;
    cJSON *memo;

    memset(item, 0, sizeof(*item));
    if (!cJSON_IsObject(w)) {
        return;
    }

    f = cJSON_GetObjectItemCaseSensitive(w, "id");
    if (cJSON_IsNumber(f)) {
        item->id = (int)f->valuedouble;
    }

    f = cJSON_GetObjectItemCaseSensitive(w, "title");
    if (cJSON_IsString(f) && f->valuestring) {
        safe_copy(item->title, sizeof(item->title), f->valuestring);
    }

    circle = cJSON_GetObjectItemCaseSensitive(w, "circle");
    if (cJSON_IsObject(circle)) {
        f = cJSON_GetObjectItemCaseSensitive(circle, "id");
        if (cJSON_IsNumber(f)) {
            item->circle_id = (int)f->valuedouble;
        }
        f = cJSON_GetObjectItemCaseSensitive(circle, "name");
        if (cJSON_IsString(f) && f->valuestring) {
            safe_copy(item->circle, sizeof(item->circle), f->valuestring);
        }
    }
    if (item->circle_id <= 0) {
        f = cJSON_GetObjectItemCaseSensitive(w, "circle_id");
        if (cJSON_IsNumber(f)) {
            item->circle_id = (int)f->valuedouble;
        }
    }
    if (item->circle[0] == '\0') {
        f = cJSON_GetObjectItemCaseSensitive(w, "name");
        if (cJSON_IsString(f) && f->valuestring) {
            safe_copy(item->circle, sizeof(item->circle), f->valuestring);
        }
    }

    vas = cJSON_GetObjectItemCaseSensitive(w, "vas");
    if (cJSON_IsArray(vas)) {
        int n = cJSON_GetArraySize(vas);
        for (int i = 0; i < n; i++) {
            cJSON *el = cJSON_GetArrayItem(vas, i);
            const char *va_name = NULL;
            if (cJSON_IsObject(el)) {
                cJSON *vn = cJSON_GetObjectItemCaseSensitive(el, "name");
                cJSON *vid = cJSON_GetObjectItemCaseSensitive(el, "id");
                if (cJSON_IsString(vn) && vn->valuestring) {
                    va_name = vn->valuestring;
                }
                if (item->first_va_id[0] == '\0' && cJSON_IsString(vid) && vid->valuestring && vid->valuestring[0]) {
                    safe_copy(item->first_va_id, sizeof(item->first_va_id), vid->valuestring);
                    if (va_name) safe_copy(item->first_va_name, sizeof(item->first_va_name), va_name);
                }
            } else if (cJSON_IsString(el) && el->valuestring) {
                va_name = el->valuestring;
            }
            if (va_name && va_name[0] != '\0') {
                if (item->vas[0] != '\0') {
                    safe_append(item->vas, sizeof(item->vas), ", ");
                }
                safe_append(item->vas, sizeof(item->vas), va_name);
            }
        }
    }
    if (item->vas[0] == '\0') {
        cJSON *vn = cJSON_GetObjectItemCaseSensitive(w, "vaNames");
        if (cJSON_IsArray(vn)) {
            int n = cJSON_GetArraySize(vn);
            for (int i = 0; i < n; i++) {
                cJSON *el = cJSON_GetArrayItem(vn, i);
                if (cJSON_IsString(el) && el->valuestring && el->valuestring[0] != '\0') {
                    if (item->vas[0] != '\0') {
                        safe_append(item->vas, sizeof(item->vas), ", ");
                    }
                    safe_append(item->vas, sizeof(item->vas), el->valuestring);
                }
            }
        } else if (cJSON_IsString(vn) && vn->valuestring) {
            safe_copy(item->vas, sizeof(item->vas), vn->valuestring);
        }
    }

    f = cJSON_GetObjectItemCaseSensitive(w, "release");
    if (cJSON_IsString(f) && f->valuestring) {
        safe_copy(item->release, sizeof(item->release), f->valuestring);
    }

    f = cJSON_GetObjectItemCaseSensitive(w, "lyric_status");
    if (cJSON_IsString(f) && f->valuestring && f->valuestring[0] != '\0') {
        item->has_lyric = 1;
    } else if (cJSON_IsTrue(f)) {
        item->has_lyric = 1;
    }
    if (!item->has_lyric) {
        f = cJSON_GetObjectItemCaseSensitive(w, "has_subtitle");
        if (cJSON_IsTrue(f) || (cJSON_IsNumber(f) && f->valuedouble != 0.0)) {
            item->has_lyric = 1;
        }
    }

    memo = cJSON_GetObjectItemCaseSensitive(w, "memo");
    if (cJSON_IsObject(memo)) {
        f = cJSON_GetObjectItemCaseSensitive(memo, "totalDuration");
        if (cJSON_IsNumber(f)) {
            item->total_duration = f->valuedouble;
        }
    }
    if (item->total_duration <= 0.0) {
        f = cJSON_GetObjectItemCaseSensitive(w, "duration");
        if (cJSON_IsNumber(f)) {
            item->total_duration = f->valuedouble;
        }
    }
}

static int fetch_works_from_url(KikoeruClient *cli, const char *url, int page, WorkPage *out)
{
    HttpResponse resp;
    cJSON *root;
    cJSON *pag;
    cJSON *works;
    int rc;
    int n;

    memset(out, 0, sizeof(*out));
    cli->last_error[0] = '\0';
    cli->last_http_status = 0;

    rc = http_request("GET", url, cli->token, NULL, NULL, &resp);
    if (rc != 0 || resp.status != 200) {
        set_http_error(cli, "Fetch works failed", rc, &resp);
        http_response_free(&resp);
        return -1;
    }

    root = cJSON_Parse((const char *)resp.body);
    http_response_free(&resp);
    if (!root) {
        set_cli_error(cli, "Fetch works failed: invalid JSON");
        return -1;
    }

    out->current_page = page;
    pag = cJSON_GetObjectItemCaseSensitive(root, "pagination");
    if (cJSON_IsObject(pag)) {
        cJSON *cp = cJSON_GetObjectItemCaseSensitive(pag, "currentPage");
        cJSON *ps = cJSON_GetObjectItemCaseSensitive(pag, "pageSize");
        cJSON *tc = cJSON_GetObjectItemCaseSensitive(pag, "totalCount");
        if (cJSON_IsNumber(cp)) out->current_page = (int)cp->valuedouble;
        if (cJSON_IsNumber(ps)) out->page_size = (int)ps->valuedouble;
        if (cJSON_IsNumber(tc)) out->total_count = (int)tc->valuedouble;
    }

    works = cJSON_GetObjectItemCaseSensitive(root, "works");
    if (!cJSON_IsArray(works) && cJSON_IsArray(root)) {
        works = root;
    }
    if (!cJSON_IsArray(works)) {
        cJSON_Delete(root);
        set_cli_error(cli, "Fetch works failed: missing works array");
        return -1;
    }

    n = cJSON_GetArraySize(works);
    if (n > 0) {
        out->items = (WorkItem *)calloc((size_t)n, sizeof(WorkItem));
        if (!out->items) {
            cJSON_Delete(root);
            set_cli_error(cli, "Out of memory");
            return -1;
        }
        for (int i = 0; i < n; i++) {
            cJSON *w = cJSON_GetArrayItem(works, i);
            parse_work_item(w, &out->items[i]);
        }
        out->count = n;
    }

    cJSON_Delete(root);
    return 0;
}

int kikoeru_fetch_works_seed(KikoeruClient *cli, KikoeruTab tab, int page, int seed, WorkPage *out)
{
    char url[512];
    const char *fmt = NULL;

    if (!cli || !out) return -1;
    if (page < 1) page = 1;

    switch (tab) {
    case TAB_LATEST:  fmt = "%s/api/works?order=created_at&sort=desc&page=%d"; break;
    case TAB_RELEASE: fmt = "%s/api/works?order=release&sort=desc&page=%d"; break;
    case TAB_RANDOM:
        if (seed > 0) {
            snprintf(url, sizeof(url), "%s/api/works?order=random&page=%d&seed=%d",
                     cli->cfg.server, page, seed);
            return fetch_works_from_url(cli, url, page, out);
        }
        fmt = "%s/api/works?order=random&page=%d";
        break;
    case TAB_HISTORY: fmt = "%s/api/histroy?page=%d&sort=desc"; break;
    case TAB_REVIEW:  fmt = "%s/api/review?page=%d"; break;
    default:
        set_cli_error(cli, "Invalid tab");
        return -1;
    }

    snprintf(url, sizeof(url), fmt, cli->cfg.server, page);
    return fetch_works_from_url(cli, url, page, out);
}

int kikoeru_fetch_works(KikoeruClient *cli, KikoeruTab tab, int page, WorkPage *out)
{
    return kikoeru_fetch_works_seed(cli, tab, page, 0, out);
}

int kikoeru_build_search_query(const char *raw, char *out_query, size_t out_sz, int *out_rj_id)
{
    if (out_rj_id) *out_rj_id = 0;
    if (!out_query || out_sz == 0) return -1;
    out_query[0] = '\0';
    if (!raw) return -1;

    while (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n') raw++;
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t' || raw[len - 1] == '\r' || raw[len - 1] == '\n')) {
        len--;
    }
    if (len == 0) return -1;
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out_query, raw, len);
    out_query[len] = '\0';

    /* Detect RJxxxxxx / rjxxxxxx or bare numeric ID (>= 5 digits) */
    const char *p = out_query;
    int has_rj = 0;
    if ((p[0] == 'R' || p[0] == 'r') && (p[1] == 'J' || p[1] == 'j')) {
        p += 2;
        has_rj = 1;
    }
    int digits = 0;
    int all_digits = (*p != '\0');
    for (const char *q = p; *q; q++) {
        if (*q >= '0' && *q <= '9') digits++;
        else { all_digits = 0; break; }
    }
    if (all_digits && ((has_rj && digits >= 1 && digits <= 10) || (!has_rj && digits >= 5 && digits <= 10))) {
        int id = atoi(p);
        if (id > 0 && out_rj_id) *out_rj_id = id;
    }
    return 0;
}

static int fetch_single_work_as_page(KikoeruClient *cli, int work_id, WorkPage *out)
{
    char url[512];
    HttpResponse resp;
    memset(out, 0, sizeof(*out));
    if (!cli || work_id <= 0) return -1;
    snprintf(url, sizeof(url), "%s/api/work/%d", cli->cfg.server, work_id);
    int rc = http_request("GET", url, cli->token, NULL, NULL, &resp);
    if (rc != 0 || resp.status != 200) {
        http_response_free(&resp);
        return -1;
    }
    cJSON *root = cJSON_Parse((const char *)resp.body);
    http_response_free(&resp);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    WorkItem *item = (WorkItem *)calloc(1, sizeof(WorkItem));
    if (!item) { cJSON_Delete(root); return -1; }
    parse_work_item(root, item);
    cJSON_Delete(root);
    if (item->id <= 0) { free(item); return -1; }
    out->items = item;
    out->count = 1;
    out->current_page = 1;
    out->page_size = 1;
    out->total_count = 1;
    return 0;
}

int kikoeru_fetch_works_search(KikoeruClient *cli, const char *keyword, int page, WorkPage *out)
{
    char clean[256];
    char enc_kw[768];
    char url[1280];
    int rj_id = 0;

    if (!cli || !out) return -1;
    if (page < 1) page = 1;
    if (kikoeru_build_search_query(keyword, clean, sizeof(clean), &rj_id) != 0) {
        set_cli_error(cli, "Empty search query");
        return -1;
    }

    http_url_encode(clean, enc_kw, sizeof(enc_kw));
    snprintf(url, sizeof(url), "%s/api/search/%s?page=%d&order=release&sort=desc",
             cli->cfg.server, enc_kw, page);
    int rc = fetch_works_from_url(cli, url, page, out);
    if ((rc != 0 || out->count == 0) && rj_id > 0 && page == 1) {
        kikoeru_work_page_free(out);
        if (fetch_single_work_as_page(cli, rj_id, out) == 0) return 0;
    }
    return rc;
}

int kikoeru_fetch_works_filtered(KikoeruClient *cli, WorkFilterKind fkind,
                                 const char *filter_id, int page, WorkPage *out)
{
    char url[512];
    char enc_id[192];

    if (!cli || !out || !filter_id || !filter_id[0]) return -1;
    if (page < 1) page = 1;

    if (fkind == WORK_FILTER_SEARCH) {
        return kikoeru_fetch_works_search(cli, filter_id, page, out);
    }

    http_url_encode(filter_id, enc_id, sizeof(enc_id));
    if (fkind == WORK_FILTER_CIRCLE) {
        snprintf(url, sizeof(url), "%s/api/circles/%s/works?page=%d&order=release&sort=desc",
                 cli->cfg.server, enc_id, page);
    } else if (fkind == WORK_FILTER_VA) {
        snprintf(url, sizeof(url), "%s/api/vas/%s/works?page=%d&order=release&sort=desc",
                 cli->cfg.server, enc_id, page);
    } else {
        set_cli_error(cli, "Invalid filter kind");
        return -1;
    }

    return fetch_works_from_url(cli, url, page, out);
}

void kikoeru_work_page_free(WorkPage *p)
{
    if (!p) {
        return;
    }
    free(p->items);
    memset(p, 0, sizeof(*p));
}

static int ensure_track_cap(TrackTree *t, int needed)
{
    TrackNode *new_nodes;
    int new_cap;

    if (t->cap >= needed) {
        return 0;
    }
    new_cap = t->cap > 0 ? t->cap : 32;
    while (new_cap < needed) {
        new_cap *= 2;
    }
    new_nodes = (TrackNode *)realloc(t->nodes, (size_t)new_cap * sizeof(TrackNode));
    if (!new_nodes) {
        return -1;
    }
    t->nodes = new_nodes;
    t->cap = new_cap;
    return 0;
}

static int parse_track_index_from_hash(const char *hash)
{
    const char *slash;
    if (!hash || hash[0] == '\0') {
        return 0;
    }
    slash = strrchr(hash, '/');
    if (slash && slash[1] != '\0') {
        return atoi(slash + 1);
    }
    return atoi(hash);
}

static void build_stream_url(const KikoeruClient *cli, int work_id, int track_index,
                             const char *media_stream_url, char *dst, size_t dst_sz)
{
    char idx_buf[32];

    dst[0] = '\0';
    if (media_stream_url && media_stream_url[0] == '/') {
        safe_copy(dst, dst_sz, cli->cfg.server);
        safe_append(dst, dst_sz, media_stream_url);
        if (cli->token[0] != '\0') {
            safe_append(dst, dst_sz, strchr(media_stream_url, '?') ? "&token=" : "?token=");
            safe_append(dst, dst_sz, cli->token);
        }
        return;
    }

    if (media_stream_url &&
        (strncmp(media_stream_url, "http://", 7) == 0 ||
         strncmp(media_stream_url, "https://", 8) == 0)) {
        safe_copy(dst, dst_sz, media_stream_url);
        if (cli->token[0] != '\0' && strstr(media_stream_url, "token=") == NULL) {
            safe_append(dst, dst_sz, strchr(media_stream_url, '?') ? "&token=" : "?token=");
            safe_append(dst, dst_sz, cli->token);
        }
        return;
    }

    snprintf(idx_buf, sizeof(idx_buf), "%d/%d", work_id, track_index);
    safe_copy(dst, dst_sz, cli->cfg.server);
    safe_append(dst, dst_sz, "/api/media/stream/");
    safe_append(dst, dst_sz, idx_buf);
    if (cli->token[0] != '\0') {
        safe_append(dst, dst_sz, "?token=");
        safe_append(dst, dst_sz, cli->token);
    }
}

static int flatten_tracks_level(const KikoeruClient *cli, int work_id,
                                const cJSON *arr, int parent_idx, TrackTree *out)
{
    int n;
    int start_idx;

    if (!cJSON_IsArray(arr)) {
        return 0;
    }

    n = cJSON_GetArraySize(arr);
    if (n <= 0) {
        return 0;
    }

    if (ensure_track_cap(out, out->count + n) < 0) {
        return -1;
    }

    start_idx = out->count;
    if (parent_idx >= 0) {
        out->nodes[parent_idx].first_child = start_idx;
        out->nodes[parent_idx].child_count = n;
    }

    /* First add all sibling nodes at this level contiguously */
    for (int i = 0; i < n; i++) {
        const cJSON *item = cJSON_GetArrayItem(arr, i);
        TrackNode *node = &out->nodes[start_idx + i];
        cJSON *f;

        memset(node, 0, sizeof(*node));
        node->parent_idx = parent_idx;
        node->first_child = -1;
        node->child_count = 0;
        node->type = NODE_OTHER;

        if (!cJSON_IsObject(item)) {
            continue;
        }

        f = cJSON_GetObjectItemCaseSensitive(item, "type");
        if (cJSON_IsString(f) && f->valuestring) {
            if (strcmp(f->valuestring, "folder") == 0) {
                node->type = NODE_FOLDER;
            } else if (strcmp(f->valuestring, "audio") == 0) {
                node->type = NODE_AUDIO;
            } else {
                node->type = NODE_OTHER;
            }
        }

        f = cJSON_GetObjectItemCaseSensitive(item, "title");
        if (cJSON_IsString(f) && f->valuestring) {
            safe_copy(node->title, sizeof(node->title), f->valuestring);
        }

        f = cJSON_GetObjectItemCaseSensitive(item, "hash");
        if (cJSON_IsString(f) && f->valuestring) {
            safe_copy(node->hash, sizeof(node->hash), f->valuestring);
        }

        if (node->type == NODE_AUDIO) {
            cJSON *dur = cJSON_GetObjectItemCaseSensitive(item, "duration");
            cJSON *msu = cJSON_GetObjectItemCaseSensitive(item, "mediaStreamUrl");

            node->track_index = parse_track_index_from_hash(node->hash);
            if (cJSON_IsNumber(dur)) {
                node->duration = dur->valuedouble;
            }
            build_stream_url(cli, work_id, node->track_index,
                             (cJSON_IsString(msu) ? msu->valuestring : NULL),
                             node->stream_url, sizeof(node->stream_url));
        }
    }
    out->count += n;

    /* Then recurse into subfolders (index-based access because realloc may move out->nodes) */
    for (int i = 0; i < n; i++) {
        int node_idx = start_idx + i;
        if (out->nodes[node_idx].type == NODE_FOLDER) {
            const cJSON *item = cJSON_GetArrayItem(arr, i);
            cJSON *children = cJSON_GetObjectItemCaseSensitive(item, "children");
            if (cJSON_IsArray(children) && cJSON_GetArraySize(children) > 0) {
                if (flatten_tracks_level(cli, work_id, children, node_idx, out) < 0) {
                    return -1;
                }
            }
        }
    }

    return 0;
}

int kikoeru_fetch_tracks(KikoeruClient *cli, int work_id, TrackTree *out)
{
    char url[512];
    HttpResponse resp;
    cJSON *root;
    int rc;

    if (!cli || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->work_id = work_id;
    cli->last_error[0] = '\0';

    snprintf(url, sizeof(url), "%s/api/tracks/%d", cli->cfg.server, work_id);

    rc = http_request("GET", url, cli->token, NULL, NULL, &resp);
    if (rc != 0 || resp.status != 200) {
        set_http_error(cli, "Fetch tracks failed", rc, &resp);
        http_response_free(&resp);
        return -1;
    }

    root = cJSON_Parse((const char *)resp.body);
    http_response_free(&resp);
    if (!root) {
        set_cli_error(cli, "Fetch tracks failed: invalid JSON");
        return -1;
    }

    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        set_cli_error(cli, "Fetch tracks failed: expected JSON array");
        return -1;
    }

    if (flatten_tracks_level(cli, work_id, root, -1, out) < 0) {
        cJSON_Delete(root);
        kikoeru_track_tree_free(out);
        set_cli_error(cli, "Out of memory while flattening tracks");
        return -1;
    }

    cJSON_Delete(root);
    return 0;
}

void kikoeru_track_tree_free(TrackTree *t)
{
    if (!t) {
        return;
    }
    free(t->nodes);
    memset(t, 0, sizeof(*t));
}

int kikoeru_fetch_lrc(KikoeruClient *cli, int work_id, int track_index, LyricList *out)
{
    char url[512];
    HttpResponse resp;
    cJSON *root;
    cJSON *res_flag;
    cJSON *lrc_arr;
    cJSON *ext_arr;
    int rc;
    int n;

    if (!cli || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    cli->last_error[0] = '\0';

    snprintf(url, sizeof(url), "%s/api/media/check-lrc/%d/%d",
             cli->cfg.server, work_id, track_index);

    rc = http_request("GET", url, cli->token, NULL, NULL, &resp);
    if (rc != 0 || resp.status != 200) {
        set_http_error(cli, "Fetch LRC failed", rc, &resp);
        http_response_free(&resp);
        return -1;
    }

    root = cJSON_Parse((const char *)resp.body);
    http_response_free(&resp);
    if (!root) {
        set_cli_error(cli, "Fetch LRC failed: invalid JSON");
        return -1;
    }

    res_flag = cJSON_GetObjectItemCaseSensitive(root, "result");
    lrc_arr = cJSON_GetObjectItemCaseSensitive(root, "lrc");
    if (!cJSON_IsTrue(res_flag) || !cJSON_IsArray(lrc_arr)) {
        cJSON_Delete(root);
        return 0;
    }

    ext_arr = cJSON_GetObjectItemCaseSensitive(root, "extLrc");
    n = cJSON_GetArraySize(lrc_arr);
    if (n <= 0) {
        cJSON_Delete(root);
        return 0;
    }

    out->lines = (LyricLine *)calloc((size_t)n, sizeof(LyricLine));
    if (!out->lines) {
        cJSON_Delete(root);
        set_cli_error(cli, "Out of memory");
        return -1;
    }

    for (int i = 0; i < n; i++) {
        cJSON *item = cJSON_GetArrayItem(lrc_arr, i);
        cJSON *t_item;
        cJSON *txt_item;
        const char *main_txt = "";
        const char *ext_txt = NULL;

        if (!cJSON_IsObject(item)) {
            continue;
        }
        t_item = cJSON_GetObjectItemCaseSensitive(item, "time");
        txt_item = cJSON_GetObjectItemCaseSensitive(item, "text");

        out->lines[out->count].time_ms = cJSON_IsNumber(t_item) ? (int)t_item->valuedouble : 0;
        if (cJSON_IsString(txt_item) && txt_item->valuestring) {
            main_txt = txt_item->valuestring;
        }

        if (cJSON_IsArray(ext_arr) && i < cJSON_GetArraySize(ext_arr)) {
            cJSON *ext_item = cJSON_GetArrayItem(ext_arr, i);
            if (cJSON_IsString(ext_item) && ext_item->valuestring && ext_item->valuestring[0]) {
                ext_txt = ext_item->valuestring;
            } else if (cJSON_IsObject(ext_item)) {
                cJSON *et = cJSON_GetObjectItemCaseSensitive(ext_item, "text");
                if (cJSON_IsString(et) && et->valuestring && et->valuestring[0]) {
                    ext_txt = et->valuestring;
                }
            }
        }

        out->lines[out->count].text = xstrdup(main_txt);
        if (!out->lines[out->count].text) {
            kikoeru_lyric_list_free(out);
            cJSON_Delete(root);
            set_cli_error(cli, "Out of memory");
            return -1;
        }
        if (ext_txt) {
            out->lines[out->count].trans = xstrdup(ext_txt);
            if (!out->lines[out->count].trans) {
                kikoeru_lyric_list_free(out);
                cJSON_Delete(root);
                set_cli_error(cli, "Out of memory");
                return -1;
            }
        }
        out->count++;
    }

    cJSON_Delete(root);

    /* Stable insertion sort by time_ms to guarantee chronological order */
    for (int i = 1; i < out->count; i++) {
        LyricLine key = out->lines[i];
        int j = i - 1;
        while (j >= 0 && out->lines[j].time_ms > key.time_ms) {
            out->lines[j + 1] = out->lines[j];
            j--;
        }
        out->lines[j + 1] = key;
    }

    return 0;
}

static void sub_trim_ws(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void strip_subtitle_tags(const char *src, char *dst, size_t dst_sz)
{
    size_t di = 0;
    for (const char *p = src; *p && di + 1 < dst_sz; ) {
        if (*p == '<') {
            const char *gt = strchr(p + 1, '>');
            if (gt && (gt - p) <= 48) { p = gt + 1; continue; }
        }
        dst[di++] = *p++;
    }
    dst[di] = '\0';
    sub_trim_ws(dst);
}

static int parse_lrc_ts_ms(const char *p, int *out_ms)
{
    if (!p || *p != '[' || p[1] < '0' || p[1] > '9') return 0;
    char *end = NULL;
    long mins = strtol(p + 1, &end, 10);
    if (!end || *end != ':' || mins < 0 || mins > 9999) return 0;
    const char *q = end + 1;
    if (*q < '0' || *q > '9') return 0;
    long secs = strtol(q, &end, 10);
    if (!end || secs < 0 || secs > 59) return 0;
    q = end;
    double frac = 0.0;
    if (*q == '.' || *q == ':') {
        q++;
        if (*q < '0' || *q > '9') return 0;
        long f = 0;
        double div = 1.0;
        while (*q >= '0' && *q <= '9') {
            if (div < 1000000.0) { f = f * 10 + (*q - '0'); div *= 10.0; }
            q++;
        }
        frac = (double)f / div;
    }
    if (*q != ']') return 0;
    *out_ms = (int)((mins * 60L + secs) * 1000L + (long)(frac * 1000.0 + 0.5));
    return (int)((q + 1) - p);
}

static int parse_vtt_ts_ms(const char *s, int *out_ms)
{
    long a = 0, b = 0, c = 0, ms = 0;
    if (sscanf(s, "%ld:%ld:%ld.%ld", &a, &b, &c, &ms) == 4) {
        if (b < 0 || b > 59 || c < 0 || c > 59 || ms < 0) return -1;
        *out_ms = (int)((a * 3600L + b * 60L + c) * 1000L + ms);
        return 0;
    }
    if (sscanf(s, "%ld:%ld.%ld", &b, &c, &ms) == 3) {
        if (b < 0 || c < 0 || c > 59 || ms < 0) return -1;
        *out_ms = (int)((b * 60L + c) * 1000L + ms);
        return 0;
    }
    if (sscanf(s, "%ld:%ld:%ld,%ld", &a, &b, &c, &ms) == 4) {
        if (b < 0 || b > 59 || c < 0 || c > 59 || ms < 0) return -1;
        *out_ms = (int)((a * 3600L + b * 60L + c) * 1000L + ms);
        return 0;
    }
    return -1;
}

static int push_lyric_line(LyricList *out, int *cap, int time_ms, const char *text, const char *trans)
{
    if (out->count >= 4096) return 0;
    if (out->count == *cap) {
        int nc = (*cap > 0) ? (*cap * 2) : 64;
        LyricLine *nl = (LyricLine *)realloc(out->lines, (size_t)nc * sizeof(LyricLine));
        if (!nl) return -1;
        out->lines = nl;
        *cap = nc;
    }
    LyricLine *ln = &out->lines[out->count];
    ln->time_ms = time_ms;
    ln->text = xstrdup(text ? text : "");
    ln->trans = (trans && trans[0]) ? xstrdup(trans) : NULL;
    if (!ln->text) return -1;
    out->count++;
    return 0;
}

int kikoeru_parse_subtitle_text(const char *text, size_t len, int is_vtt, LyricList *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!text || len == 0) return -1;

    char *buf = (char *)malloc(len + 1);
    if (!buf) return -1;
    memcpy(buf, text, len);
    buf[len] = '\0';

    const char *p = buf;
    if (len >= 3 && (unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }

    int cap = 0;
    if (is_vtt) {
        int in_cue = 0;
        int cue_ms = 0;
        char line1[1024] = "";
        char line2[1024] = "";
        while (*p) {
            const char *eol = p;
            while (*eol && *eol != '\n' && *eol != '\r') eol++;
            size_t llen = (size_t)(eol - p);
            char line[1024];
            if (llen >= sizeof(line)) llen = sizeof(line) - 1;
            memcpy(line, p, llen);
            line[llen] = '\0';
            p = eol;
            if (*p == '\r') p++;
            if (*p == '\n') p++;
            sub_trim_ws(line);

            if (!line[0]) {
                if (in_cue && line1[0]) {
                    (void)push_lyric_line(out, &cap, cue_ms, line1, line2[0] ? line2 : NULL);
                }
                in_cue = 0;
                line1[0] = line2[0] = '\0';
                continue;
            }
            if (strstr(line, "-->") != NULL) {
                int ms = 0;
                if (parse_vtt_ts_ms(line, &ms) == 0) {
                    if (in_cue && line1[0]) {
                        (void)push_lyric_line(out, &cap, cue_ms, line1, line2[0] ? line2 : NULL);
                    }
                    in_cue = 1;
                    cue_ms = ms;
                    line1[0] = line2[0] = '\0';
                }
                continue;
            }
            if (!in_cue) continue;
            char clean[1024];
            strip_subtitle_tags(line, clean, sizeof(clean));
            if (!clean[0]) continue;
            if (!line1[0]) safe_copy(line1, sizeof(line1), clean);
            else if (!line2[0]) safe_copy(line2, sizeof(line2), clean);
            else {
                safe_append(line2, sizeof(line2), " ");
                safe_append(line2, sizeof(line2), clean);
            }
        }
        if (in_cue && line1[0]) {
            (void)push_lyric_line(out, &cap, cue_ms, line1, line2[0] ? line2 : NULL);
        }
    } else {
        int offset_ms = 0;
        while (*p) {
            const char *eol = p;
            while (*eol && *eol != '\n' && *eol != '\r') eol++;
            size_t llen = (size_t)(eol - p);
            char line[1024];
            if (llen >= sizeof(line)) llen = sizeof(line) - 1;
            memcpy(line, p, llen);
            line[llen] = '\0';
            p = eol;
            if (*p == '\r') p++;
            if (*p == '\n') p++;
            sub_trim_ws(line);
            if (!line[0]) continue;
            if (strncasecmp(line, "[offset:", 8) == 0) {
                offset_ms = (int)strtol(line + 8, NULL, 10);
                continue;
            }
            int ts[16];
            int nts = 0;
            const char *q = line;
            while (*q == '[' && nts < 16) {
                int ms = 0;
                int used = parse_lrc_ts_ms(q, &ms);
                if (used <= 0) break;
                ts[nts++] = ms;
                q += used;
                while (*q == ' ' || *q == '\t') q++;
            }
            if (nts <= 0) continue;
            char clean[1024];
            strip_subtitle_tags(q, clean, sizeof(clean));
            for (int i = 0; i < nts; i++) {
                int tms = ts[i] - offset_ms;
                if (tms < 0) tms = 0;
                (void)push_lyric_line(out, &cap, tms, clean, NULL);
            }
        }
    }

    free(buf);
    if (out->count <= 0) {
        kikoeru_lyric_list_free(out);
        return -1;
    }

    /* Stable insertion sort by time_ms */
    for (int i = 1; i < out->count; i++) {
        LyricLine key = out->lines[i];
        int j = i - 1;
        while (j >= 0 && out->lines[j].time_ms > key.time_ms) {
            out->lines[j + 1] = out->lines[j];
            j--;
        }
        out->lines[j + 1] = key;
    }

    /* Merge adjacent bilingual lines sharing the same timestamp in LRC */
    if (!is_vtt && out->count > 1) {
        int w = 0;
        for (int i = 0; i < out->count; i++) {
            if (w > 0 && !out->lines[w - 1].trans &&
                out->lines[w - 1].text && out->lines[w - 1].text[0] &&
                out->lines[i].text && out->lines[i].text[0] &&
                abs(out->lines[i].time_ms - out->lines[w - 1].time_ms) <= 60 &&
                strcmp(out->lines[i].text, out->lines[w - 1].text) != 0) {
                out->lines[w - 1].trans = out->lines[i].text;
                out->lines[i].text = NULL;
                free(out->lines[i].trans);
            } else {
                out->lines[w++] = out->lines[i];
            }
        }
        out->count = w;
    }
    return 0;
}

void kikoeru_lyric_list_free(LyricList *l)
{
    if (!l) {
        return;
    }
    for (int i = 0; i < l->count; i++) {
        free(l->lines[i].text);
        free(l->lines[i].trans);
    }
    free(l->lines);
    memset(l, 0, sizeof(*l));
}

int kikoeru_fetch_cover(KikoeruClient *cli, int work_id, const char *type,
                        uint8_t **data, size_t *len)
{
    char enc_type[128];
    char id_buf[32];
    char url[2048];
    HttpResponse resp;
    int rc;

    if (!cli || !data || !len) {
        return -1;
    }
    *data = NULL;
    *len = 0;
    cli->last_error[0] = '\0';

    if (!type || type[0] == '\0') {
        type = "main";
    }
    http_url_encode(type, enc_type, sizeof(enc_type));
    snprintf(id_buf, sizeof(id_buf), "%d", work_id);

    safe_copy(url, sizeof(url), cli->cfg.server);
    safe_append(url, sizeof(url), "/api/cover/");
    safe_append(url, sizeof(url), id_buf);
    safe_append(url, sizeof(url), "?type=");
    safe_append(url, sizeof(url), enc_type);
    if (cli->token[0] != '\0') {
        safe_append(url, sizeof(url), "&token=");
        safe_append(url, sizeof(url), cli->token);
    }

    rc = http_request("GET", url, cli->token, NULL, NULL, &resp);
    if (rc != 0 || resp.status != 200 || resp.len == 0 || !resp.body) {
        if (rc == 0 && resp.status == 200 && resp.len == 0) {
            set_cli_error(cli, "Fetch cover failed: empty body");
        } else {
            set_http_error(cli, "Fetch cover failed", rc, &resp);
        }
        http_response_free(&resp);
        return -1;
    }

    *data = resp.body;
    *len = resp.len;
    return 0;
}

int kikoeru_update_history(KikoeruClient *cli, const HistorySyncPayload *p)
{
    char url[512];
    char hash_buf[64];
    char stream_buf[128];
    cJSON *root;
    cJSON *st;
    cJSON *qarr;
    cJSON *qitem;
    char *req_body;
    HttpResponse resp;
    int rc;

    if (!cli || !p || cli->cfg.server[0] == '\0' || cli->token[0] == '\0' || p->work_id <= 0) {
        return -1;
    }
    cli->last_error[0] = '\0';
    cli->last_http_status = 0;

    snprintf(url, sizeof(url), "%s/api/histroy", cli->cfg.server);
    snprintf(hash_buf, sizeof(hash_buf), "%d/%d", p->work_id, p->track_index);
    snprintf(stream_buf, sizeof(stream_buf), "/api/media/stream/%d/%d", p->work_id, p->track_index);

    root = cJSON_CreateObject();
    if (!root) return -1;

    cJSON_AddNumberToObject(root, "work_id", p->work_id);
    cJSON_AddNumberToObject(root, "file_index", p->queue_index >= 0 ? p->queue_index : 0);
    cJSON_AddStringToObject(root, "file_name", p->file_name);
    cJSON_AddNumberToObject(root, "play_time", p->play_time >= 0.0 ? p->play_time : 0.0);
    cJSON_AddNumberToObject(root, "total_time", p->total_time >= 0.0 ? p->total_time : 0.0);

    st = cJSON_CreateObject();
    qarr = cJSON_CreateArray();
    qitem = cJSON_CreateObject();
    cJSON_AddStringToObject(qitem, "type", "audio");
    cJSON_AddStringToObject(qitem, "hash", hash_buf);
    cJSON_AddStringToObject(qitem, "title", p->file_name);
    cJSON_AddNumberToObject(qitem, "duration", p->total_time >= 0.0 ? p->total_time : 0.0);
    cJSON_AddStringToObject(qitem, "workTitle", p->work_title);
    cJSON_AddStringToObject(qitem, "mediaStreamUrl", stream_buf);
    cJSON_AddItemToArray(qarr, qitem);

    cJSON_AddItemToObject(st, "queue", qarr);
    cJSON_AddNumberToObject(st, "index", 0);
    cJSON_AddNumberToObject(st, "seconds", p->play_time >= 0.0 ? p->play_time : 0.0);
    cJSON_AddItemToObject(root, "state", st);

    req_body = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!req_body) return -1;

    rc = http_request("PUT", url, cli->token, req_body, "application/json", &resp);
    free(req_body);

    if (rc != 0 || (resp.status != 200 && resp.status != 201 && resp.status != 204)) {
        set_http_error(cli, "Update history failed", rc, &resp);
        http_response_free(&resp);
        return -1;
    }
    http_response_free(&resp);
    return 0;
}

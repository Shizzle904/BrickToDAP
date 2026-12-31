#define _POSIX_C_SOURCE 200809L

#include "download.h"
#include "brick_json_file.h"
#include "brick_platform.h"
#include "http.h"
#include "cJSON.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_DL_ITEMS 512
#define MAX_DL_JOBS  256

typedef struct {
    int        job_id;
    DlJobState state;
    JfItem     item;
    int        audio_idx;
    int        sub_idx;
    int        quality;
    int        dl_mode;
    uint64_t   cur_bytes;
    uint64_t   est_total_bytes;
    int        total_is_est;
    double     speed_bps;
    char       error[160];
    int        cancel_req;
} DlJob;

static pthread_mutex_t mu      = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cv_jobs = PTHREAD_COND_INITIALIZER;
static pthread_t       worker_thr;
static int             thr_up  = 0;
static int             stop_worker = 0;

static JfConfig  g_cfg;
static JfSession g_sess;
static char      g_dl_dir[256] = "./downloads";

static DlLocalEntry g_items[MAX_DL_ITEMS];
static int          g_item_cnt = 0;
static uint32_t     g_gen      = 1;

static DlJob g_jobs[MAX_DL_JOBS];
static int   g_job_cnt  = 0;
static int   g_next_jid = 1;

static void ensure_dir_p(const char *path) {
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

static int is_valid_item_id(const char *id) {
    if (!id || !id[0]) return 0;
    size_t n = 0;
    for (; id[n]; n++) {
        unsigned char c = (unsigned char)id[n];
        int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (!ok) return 0;
    }
    return n > 0 && n < 48;
}

static void get_dl_dir(char *out, size_t sz) {
    pthread_mutex_lock(&mu);
    snprintf(out, sz, "%s", g_dl_dir);
    pthread_mutex_unlock(&mu);
}

static int item_dir_path_base(const char *base, const char *item_id, char *out, size_t sz) {
    if (!out || sz == 0 || !base || !base[0] || !is_valid_item_id(item_id)) {
        if (out && sz > 0) out[0] = '\0';
        return -1;
    }
    int n = snprintf(out, sz, "%s/JF_%s", base, item_id);
    if (n < 0 || (size_t)n >= sz) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int find_job_by_id_locked(int job_id) {
    for (int i = 0; i < g_job_cnt; i++) {
        if (g_jobs[i].job_id == job_id) return i;
    }
    return -1;
}

static int read_entire_file(const char *path, uint8_t **out_data, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 32 * 1024 * 1024L) {
        fclose(f);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) {
        free(buf);
        return -1;
    }
    buf[rd] = '\0';
    *out_data = buf;
    *out_len = rd;
    return 0;
}

static int save_meta_json_ex(const char *dir, const JfItem *it, uint64_t fbytes, int pos_dirty, int do_fsync) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    cJSON_AddStringToObject(root, "id", it->id);
    cJSON_AddStringToObject(root, "name", it->name);
    cJSON_AddStringToObject(root, "type", it->type);
    cJSON_AddStringToObject(root, "series_id", it->series_id);
    cJSON_AddStringToObject(root, "series_name", it->series_name);
    cJSON_AddStringToObject(root, "image_id", it->image_id);
    cJSON_AddStringToObject(root, "media_source_id", it->media_source_id);
    cJSON_AddStringToObject(root, "overview", it->overview);
    cJSON_AddNumberToObject(root, "season_num", it->season_num);
    cJSON_AddNumberToObject(root, "episode_num", it->episode_num);
    cJSON_AddNumberToObject(root, "year", it->year);
    cJSON_AddNumberToObject(root, "duration_sec", it->duration_sec);
    cJSON_AddNumberToObject(root, "resume_sec", it->resume_sec);
    cJSON_AddNumberToObject(root, "played", it->played);
    cJSON_AddNumberToObject(root, "video_w", it->video_w);
    cJSON_AddNumberToObject(root, "video_h", it->video_h);
    cJSON_AddNumberToObject(root, "video_dar", it->video_dar);
    if (it->video_codec[0])   cJSON_AddStringToObject(root, "video_codec", it->video_codec);
    if (it->video_profile[0]) cJSON_AddStringToObject(root, "video_profile", it->video_profile);
    if (it->video_pix_fmt[0]) cJSON_AddStringToObject(root, "video_pix_fmt", it->video_pix_fmt);
    if (it->video_range[0])   cJSON_AddStringToObject(root, "video_range", it->video_range);
    if (it->video_bit_depth > 0) cJSON_AddNumberToObject(root, "video_bit_depth", it->video_bit_depth);
    if (it->video_fps > 0.0)  cJSON_AddNumberToObject(root, "video_fps", it->video_fps);
    cJSON_AddNumberToObject(root, "pos_dirty", pos_dirty);
    cJSON_AddNumberToObject(root, "file_bytes", (double)fbytes);
    cJSON_AddNumberToObject(root, "updated_at", (double)time(NULL));

    char *s = cJSON_Print(root);
    cJSON_Delete(root);
    if (!s) return -1;

    static uint32_t s_meta_seq = 0;
    uint32_t seq = __atomic_add_fetch(&s_meta_seq, 1, __ATOMIC_RELAXED);
    char tmp[720], dst[700];
    if (snprintf(tmp, sizeof(tmp), "%s/meta.json.tmp.%ld.%u", dir, (long)getpid(), (unsigned)seq) >= (int)sizeof(tmp) ||
        snprintf(dst, sizeof(dst), "%s/meta.json", dir) >= (int)sizeof(dst)) {
        free(s);
        return -1;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
    if (fd < 0) { free(s); return -1; }
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); free(s); return -1; }
    size_t slen = strlen(s);
    int ok = (fwrite(s, 1, slen, f) == slen);
    free(s);
    if (ok && fflush(f) != 0) ok = 0;
    if (ok && do_fsync) (void)fsync(fileno(f));
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, dst) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int save_meta_json(const char *dir, const JfItem *it, uint64_t fbytes, int pos_dirty) {
    return save_meta_json_ex(dir, it, fbytes, pos_dirty, 1);
}

static int load_meta_json(const char *dir, DlLocalEntry *ent) {
    char mpath[700];
    if (snprintf(mpath, sizeof(mpath), "%s/meta.json", dir) >= (int)sizeof(mpath)) return -1;
    uint8_t *raw = NULL;
    size_t len = 0;
    if (read_entire_file(mpath, &raw, &len) < 0) return -1;
    cJSON *root = cJSON_ParseWithLength((const char *)raw, len);
    free(raw);
    if (!root) return -1;

    memset(ent, 0, sizeof(*ent));
    const cJSON *v;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "id")) && cJSON_IsString(v))
        snprintf(ent->item.id, sizeof(ent->item.id), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "name")) && cJSON_IsString(v))
        snprintf(ent->item.name, sizeof(ent->item.name), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "type")) && cJSON_IsString(v))
        snprintf(ent->item.type, sizeof(ent->item.type), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "series_id")) && cJSON_IsString(v))
        snprintf(ent->item.series_id, sizeof(ent->item.series_id), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "series_name")) && cJSON_IsString(v))
        snprintf(ent->item.series_name, sizeof(ent->item.series_name), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "image_id")) && cJSON_IsString(v))
        snprintf(ent->item.image_id, sizeof(ent->item.image_id), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "media_source_id")) && cJSON_IsString(v))
        snprintf(ent->item.media_source_id, sizeof(ent->item.media_source_id), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "overview")) && cJSON_IsString(v))
        snprintf(ent->item.overview, sizeof(ent->item.overview), "%s", v->valuestring);

    if ((v = cJSON_GetObjectItemCaseSensitive(root, "season_num")) && cJSON_IsNumber(v))
        ent->item.season_num = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "episode_num")) && cJSON_IsNumber(v))
        ent->item.episode_num = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "year")) && cJSON_IsNumber(v))
        ent->item.year = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "duration_sec")) && cJSON_IsNumber(v))
        ent->item.duration_sec = v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "resume_sec")) && cJSON_IsNumber(v))
        ent->item.resume_sec = v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "played")) && cJSON_IsNumber(v))
        ent->item.played = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_w")) && cJSON_IsNumber(v))
        ent->item.video_w = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_h")) && cJSON_IsNumber(v))
        ent->item.video_h = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_dar")) && cJSON_IsNumber(v))
        ent->item.video_dar = v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_codec")) && cJSON_IsString(v))
        snprintf(ent->item.video_codec, sizeof(ent->item.video_codec), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_profile")) && cJSON_IsString(v))
        snprintf(ent->item.video_profile, sizeof(ent->item.video_profile), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_pix_fmt")) && cJSON_IsString(v))
        snprintf(ent->item.video_pix_fmt, sizeof(ent->item.video_pix_fmt), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_range")) && cJSON_IsString(v))
        snprintf(ent->item.video_range, sizeof(ent->item.video_range), "%s", v->valuestring);
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_bit_depth")) && cJSON_IsNumber(v))
        ent->item.video_bit_depth = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "video_fps")) && cJSON_IsNumber(v))
        ent->item.video_fps = v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "pos_dirty")) && cJSON_IsNumber(v))
        ent->pos_dirty = (int)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "file_bytes")) && cJSON_IsNumber(v) && v->valuedouble >= 0.0)
        ent->file_bytes = (uint64_t)v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(root, "updated_at")) && cJSON_IsNumber(v))
        ent->updated_at = (int64_t)v->valuedouble;

    cJSON_Delete(root);
    return ent->item.id[0] ? 0 : -1;
}

static int cmp_entries(const void *a, const void *b) {
    const DlLocalEntry *ea = (const DlLocalEntry *)a;
    const DlLocalEntry *eb = (const DlLocalEntry *)b;
    if (eb->updated_at != ea->updated_at) return (eb->updated_at > ea->updated_at) ? 1 : -1;
    return strcmp(ea->item.id, eb->item.id);
}

static void scan_library_locked(void) {
    g_item_cnt = 0;
    DIR *dp = opendir(g_dl_dir);
    if (!dp) {
        g_gen++;
        return;
    }
    struct dirent *de;
    while ((de = readdir(dp)) != NULL && g_item_cnt < MAX_DL_ITEMS) {
        if (strncmp(de->d_name, "JF_", 3) != 0) continue;
        if (!is_valid_item_id(de->d_name + 3)) continue;
        char dir[600], vpath[640];
        if (snprintf(dir, sizeof(dir), "%s/%s", g_dl_dir, de->d_name) >= (int)sizeof(dir)) continue;
        if (snprintf(vpath, sizeof(vpath), "%s/video.mp4", dir) >= (int)sizeof(vpath)) continue;
        struct stat st;
        if (stat(vpath, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0) continue;

        DlLocalEntry ent;
        if (load_meta_json(dir, &ent) < 0 || strcmp(ent.item.id, de->d_name + 3) != 0) {
            if (ent.item.id[0] && strcmp(ent.item.id, de->d_name + 3) != 0) {
                snprintf(ent.item.id, sizeof(ent.item.id), "%s", de->d_name + 3);
            } else if (!ent.item.id[0]) {
                memset(&ent, 0, sizeof(ent));
                snprintf(ent.item.id, sizeof(ent.item.id), "%s", de->d_name + 3);
                snprintf(ent.item.name, sizeof(ent.item.name), "%s", de->d_name + 3);
                snprintf(ent.item.type, sizeof(ent.item.type), "Video");
            }
        }
        ent.file_bytes = (uint64_t)st.st_size;
        g_items[g_item_cnt++] = ent;
    }
    closedir(dp);
    if (g_item_cnt > 1) qsort(g_items, (size_t)g_item_cnt, sizeof(DlLocalEntry), cmp_entries);
    g_gen++;
}

typedef struct {
    int      job_id;
    uint64_t last_bytes;
    double   last_t;
} ProgCtx;

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int dl_progress_cb(uint64_t downloaded, uint64_t total, void *userdata) {
    ProgCtx *ctx = (ProgCtx *)userdata;
    double now = mono_sec();

    pthread_mutex_lock(&mu);
    int jidx = find_job_by_id_locked(ctx->job_id);
    if (jidx < 0) {
        pthread_mutex_unlock(&mu);
        return 1;
    }
    DlJob *j = &g_jobs[jidx];
    int abort_it = stop_worker || j->cancel_req;
    j->cur_bytes = downloaded;
    if (total > 0) {
        j->est_total_bytes = total;
        j->total_is_est = 0;
    }
    double dt = now - ctx->last_t;
    if (dt >= 0.4) {
        if (downloaded >= ctx->last_bytes) {
            j->speed_bps = (double)(downloaded - ctx->last_bytes) / dt;
        } else {
            j->speed_bps = 0.0;
        }
        ctx->last_bytes = downloaded;
        ctx->last_t = now;
    }
    pthread_mutex_unlock(&mu);
    return abort_it ? 1 : 0;
}

static void queue_json_path_locked(char *out, size_t sz) {
    snprintf(out, sz, "%s/queue.json", g_dl_dir);
}

/* Persist active/queued (RUNNING stored as QUEUED) and up to 16 recent FAILED jobs.
 * Never store session tokens, passwords, or authenticated URLs. */
static void queue_save_locked(void) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddNumberToObject(root, "schema_version", 1);
    cJSON_AddNumberToObject(root, "saved_at", (double)time(NULL));
    cJSON *arr = cJSON_AddArrayToObject(root, "jobs");
    if (!arr) {
        cJSON_Delete(root);
        return;
    }
    int failed_kept = 0;
    for (int i = 0; i < g_job_cnt; i++) {
        const DlJob *j = &g_jobs[i];
        int save_state = -1;
        if (j->state == DL_ST_QUEUED || j->state == DL_ST_RUNNING) {
            save_state = (int)DL_ST_QUEUED;
        } else if (j->state == DL_ST_FAILED && failed_kept < 16) {
            save_state = (int)DL_ST_FAILED;
            failed_kept++;
        } else {
            continue;
        }
        cJSON *o = cJSON_CreateObject();
        if (!o) continue;
        cJSON_AddStringToObject(o, "item_id", j->item.id);
        cJSON_AddStringToObject(o, "name", j->item.name);
        cJSON_AddStringToObject(o, "series_name", j->item.series_name);
        cJSON_AddStringToObject(o, "type", j->item.type);
        cJSON_AddStringToObject(o, "image_id", j->item.image_id);
        cJSON_AddNumberToObject(o, "season_num", j->item.season_num);
        cJSON_AddNumberToObject(o, "ep_num", j->item.episode_num);
        cJSON_AddNumberToObject(o, "duration_sec", j->item.duration_sec);
        cJSON_AddNumberToObject(o, "expected_bytes", (double)j->item.size_bytes);
        cJSON_AddNumberToObject(o, "audio_idx", j->audio_idx);
        cJSON_AddNumberToObject(o, "sub_idx", j->sub_idx);
        cJSON_AddNumberToObject(o, "quality", j->quality);
        cJSON_AddNumberToObject(o, "dl_mode", j->dl_mode);
        cJSON_AddNumberToObject(o, "state", save_state);
        cJSON_AddStringToObject(o, "error", j->error);
        cJSON_AddItemToArray(arr, o);
    }
    char qpath[512];
    queue_json_path_locked(qpath, sizeof(qpath));
    (void)bi_json_file_save_atomic(qpath, root);
    cJSON_Delete(root);
}

static void queue_load_locked(void) {
    char qpath[512];
    queue_json_path_locked(qpath, sizeof(qpath));
    cJSON *root = NULL;
    if (bi_json_file_load_checked(qpath, 512u * 1024u, &root, NULL) != 1 || !root) return;
    cJSON *jver = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "jobs");
    if (!cJSON_IsNumber(jver) || jver->valueint != 1 || !cJSON_IsArray(arr)) {
        cJSON_Delete(root);
        bi_json_file_quarantine(qpath, NULL);
        return;
    }
    cJSON *el = NULL;
    cJSON_ArrayForEach(el, arr) {
        if (g_job_cnt >= MAX_DL_JOBS) break;
        if (!cJSON_IsObject(el)) continue;
        cJSON *jid = cJSON_GetObjectItemCaseSensitive(el, "item_id");
        if (!cJSON_IsString(jid) || !is_valid_item_id(jid->valuestring)) continue;
        cJSON *jst = cJSON_GetObjectItemCaseSensitive(el, "state");
        int st = cJSON_IsNumber(jst) ? jst->valueint : (int)DL_ST_QUEUED;
        if (st == (int)DL_ST_RUNNING) st = (int)DL_ST_QUEUED;
        if (st != (int)DL_ST_QUEUED && st != (int)DL_ST_FAILED) continue;

        int dup = 0;
        for (int i = 0; i < g_job_cnt; i++) {
            if (strcmp(g_jobs[i].item.id, jid->valuestring) == 0 &&
                g_jobs[i].state == DL_ST_QUEUED && st == (int)DL_ST_QUEUED) {
                dup = 1;
                break;
            }
        }
        if (dup) continue;

        DlJob *j = &g_jobs[g_job_cnt++];
        memset(j, 0, sizeof(*j));
        j->job_id = g_next_jid++;
        j->state = (DlJobState)st;
        snprintf(j->item.id, sizeof(j->item.id), "%s", jid->valuestring);

        cJSON *v;
        if (cJSON_IsString((v = cJSON_GetObjectItemCaseSensitive(el, "name"))))
            snprintf(j->item.name, sizeof(j->item.name), "%s", v->valuestring);
        if (cJSON_IsString((v = cJSON_GetObjectItemCaseSensitive(el, "series_name"))))
            snprintf(j->item.series_name, sizeof(j->item.series_name), "%s", v->valuestring);
        if (cJSON_IsString((v = cJSON_GetObjectItemCaseSensitive(el, "type"))))
            snprintf(j->item.type, sizeof(j->item.type), "%s", v->valuestring);
        if (cJSON_IsString((v = cJSON_GetObjectItemCaseSensitive(el, "image_id"))))
            snprintf(j->item.image_id, sizeof(j->item.image_id), "%s", v->valuestring);
        if (cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "season_num"))))
            j->item.season_num = v->valueint;
        if (cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "ep_num"))))
            j->item.episode_num = v->valueint;
        if (cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "duration_sec"))))
            j->item.duration_sec = v->valuedouble;
        if (cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "expected_bytes"))) && v->valuedouble > 0.0)
            j->item.size_bytes = (uint64_t)v->valuedouble;
        j->audio_idx = cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "audio_idx"))) ? v->valueint : -1;
        j->sub_idx   = cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "sub_idx"))) ? v->valueint : -1;
        j->quality   = cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "quality"))) ? v->valueint : JF_QUAL_480P;
        j->dl_mode   = cJSON_IsNumber((v = cJSON_GetObjectItemCaseSensitive(el, "dl_mode"))) ? v->valueint : JF_DL_TRANSCODE;
        if (cJSON_IsString((v = cJSON_GetObjectItemCaseSensitive(el, "error"))))
            snprintf(j->error, sizeof(j->error), "%s", v->valuestring);
    }
    cJSON_Delete(root);
}

static void *worker_fn(void *arg) {
    (void)arg;
    for (;;) {
        int jidx = -1;
        pthread_mutex_lock(&mu);
        while (!stop_worker) {
            if (g_sess.token[0] && g_cfg.server[0]) {
                for (int i = 0; i < g_job_cnt; i++) {
                    if (g_jobs[i].state == DL_ST_QUEUED) {
                        jidx = i;
                        g_jobs[i].state = DL_ST_RUNNING;
                        g_jobs[i].error[0] = '\0';
                        g_jobs[i].speed_bps = 0.0;
                        break;
                    }
                }
            }
            if (jidx >= 0) break;
            pthread_cond_wait(&cv_jobs, &mu);
        }
        if (stop_worker) {
            pthread_mutex_unlock(&mu);
            break;
        }

        int jid = g_jobs[jidx].job_id;
        JfConfig cfg = g_cfg;
        JfSession sess = g_sess;
        char dl_dir[256];
        snprintf(dl_dir, sizeof(dl_dir), "%s", g_dl_dir);
        JfItem item = g_jobs[jidx].item;
        int audio_idx = g_jobs[jidx].audio_idx;
        int sub_idx = g_jobs[jidx].sub_idx;
        int quality = g_jobs[jidx].quality;
        int dl_mode = g_jobs[jidx].dl_mode;
        pthread_mutex_unlock(&mu);

        /* Ensure item has media source details (including size/bitrate for accurate caps) */
        if (!item.media_source_id[0] || strcmp(item.media_source_id, item.id) == 0 ||
            item.size_bytes == 0 || item.bitrate <= 0) {
            JfItem full;
            char derr[128];
            if (jf_get_item_detail(&cfg, &sess, item.id, &full, derr, sizeof(derr)) == 0) {
                item = full;
                if (audio_idx < 0) audio_idx = jf_pick_default_audio(&item);
                if (sub_idx < 0) sub_idx = jf_pick_default_sub(&item, cfg.sub_lang);
            }
        }

        char dir[512], part[640], mp4[640], poster[640];
        if (item_dir_path_base(dl_dir, item.id, dir, sizeof(dir)) < 0) {
            pthread_mutex_lock(&mu);
            int cur_i = find_job_by_id_locked(jid);
            if (cur_i >= 0) {
                g_jobs[cur_i].state = DL_ST_FAILED;
                snprintf(g_jobs[cur_i].error, sizeof(g_jobs[cur_i].error), "无效媒体 ID");
                g_jobs[cur_i].speed_bps = 0.0;
                queue_save_locked();
            }
            pthread_mutex_unlock(&mu);
            continue;
        }
        ensure_dir_p(dir);
        /* Direct downloads keep ".part" to resume from; a transcode can't be resumed, so its
         * ".tpart" is rubbish after a crash and dl_init removes it. */
        int is_direct = (dl_mode == JF_DL_DIRECT || quality == JF_QUAL_DIRECT);
        snprintf(part, sizeof(part), "%s/video.mp4.%s", dir, is_direct ? "part" : "tpart");
        snprintf(mp4, sizeof(mp4), "%s/video.mp4", dir);
        snprintf(poster, sizeof(poster), "%s/poster.jpg", dir);

        /* Download poster atomically best-effort */
        const char *img_id = item.image_id[0] ? item.image_id : item.id;
        uint8_t *pbuf = NULL;
        size_t plen = 0;
        if (jf_fetch_poster(&cfg, &sess, img_id, 260, &pbuf, &plen) == 0 && pbuf) {
            char ptmp[660];
            if (snprintf(ptmp, sizeof(ptmp), "%s.tmp", poster) < (int)sizeof(ptmp)) {
                FILE *pf = fopen(ptmp, "wb");
                if (pf) {
                    int pok = (fwrite(pbuf, 1, plen, pf) == plen);
                    if (fflush(pf) != 0) pok = 0;
                    if (fclose(pf) != 0) pok = 0;
                    if (!pok || rename(ptmp, poster) != 0) unlink(ptmp);
                }
            }
            free(pbuf);
        }

        char dl_psid[64] = "";
        if (!is_direct) {
            snprintf(dl_psid, sizeof(dl_psid), "jfb-dl-%ld-%d-%lu",
                     (long)getpid(), jid, (unsigned long)time(NULL));
        }

        char url[1536];
        jf_build_download_url_ex(&cfg, &sess, &item, audio_idx, sub_idx, quality, dl_mode,
                                 dl_psid[0] ? dl_psid : NULL, url, sizeof(url));

        uint64_t resume_off = 0;
        int keep_partial = 0;
        if (is_direct) {
            struct stat pst;
            if (stat(part, &pst) == 0 && pst.st_size > 0) resume_off = (uint64_t)pst.st_size;
            keep_partial = 1;
        }

        /* Estimate size when transcode stream uses chunked encoding */
        uint64_t est = 0;
        int is_est = 0;
        if (is_direct && item.size_bytes > 0) {
            est = item.size_bytes;
            is_est = 0;
        } else if (!is_direct && item.duration_sec > 0.0) {
            int vb = 2000000, ab = 128000;
            jf_effective_transcode_bitrates(&item, quality, &vb, &ab);
            est = (uint64_t)(item.duration_sec * (double)(vb + ab) / 8.0);
            if (item.size_bytes > 0) {
                uint64_t cap = (uint64_t)((double)item.size_bytes * 0.90);
                if (est > cap) est = cap;
            }
            is_est = 1;
        }

        /* Pre-flight disk space check */
        {
            struct statvfs sv;
            if (statvfs(dl_dir, &sv) == 0) {
                uint64_t free_b = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
                uint64_t need_b = 16ULL * 1024ULL * 1024ULL;
                if (est > 0) {
                    uint64_t rem_est = (est > resume_off) ? (est - resume_off) : 0;
                    need_b += rem_est;
                }
                if (free_b < need_b) {
                    pthread_mutex_lock(&mu);
                    int cur_i = find_job_by_id_locked(jid);
                    if (cur_i >= 0) {
                        g_jobs[cur_i].state = DL_ST_FAILED;
                        snprintf(g_jobs[cur_i].error, sizeof(g_jobs[cur_i].error), "SD卡空间不足");
                        g_jobs[cur_i].speed_bps = 0.0;
                        queue_save_locked();
                    }
                    pthread_mutex_unlock(&mu);
                    continue;
                }
            }
        }

        pthread_mutex_lock(&mu);
        int cur_i = find_job_by_id_locked(jid);
        if (cur_i >= 0) {
            g_jobs[cur_i].est_total_bytes = est;
            g_jobs[cur_i].total_is_est = is_est;
            g_jobs[cur_i].cur_bytes = resume_off;
        }
        pthread_mutex_unlock(&mu);

        char hdr[512];
        jf_build_auth_header(&sess, hdr, sizeof(hdr));
        ProgCtx pctx = { jid, resume_off, mono_sec() };
        int hstatus = 0;
        char herr[160] = "";
        bp_keep_awake_acquire("jellyfin-dl");          /* brick_idle: no deep sleep mid-download */
        int rc = http_download_file_ex(url, hdr, part, resume_off, keep_partial,
                                       dl_progress_cb, &pctx, &hstatus, herr, sizeof(herr));
        if (rc != 0 && hstatus == 416 && is_direct && resume_off > 0) {
            unlink(part);
            resume_off = 0;
            pctx.last_bytes = 0;
            pctx.last_t = mono_sec();
            herr[0] = '\0';
            rc = http_download_file_ex(url, hdr, part, 0, keep_partial,
                                           dl_progress_cb, &pctx, &hstatus, herr, sizeof(herr));
        }
        bp_keep_awake_release("jellyfin-dl");

        if (!is_direct && dl_psid[0]) {
            jf_stop_active_encoding(&cfg, &sess, dl_psid);
        }

        if (rc == 0) {
            /* Stream NAS-transcoded fMP4 / direct file straight to final video.mp4 without slow SD remux */
            int file_ok = (rename(part, mp4) == 0);
            struct stat fst;
            uint64_t fsz = (file_ok && stat(mp4, &fst) == 0) ? (uint64_t)fst.st_size : 0;
            if (file_ok && fsz > 0) {
                save_meta_json(dir, &item, fsz, 0);

                pthread_mutex_lock(&mu);
                cur_i = find_job_by_id_locked(jid);
                if (cur_i >= 0) {
                    g_jobs[cur_i].state = DL_ST_DONE;
                    g_jobs[cur_i].cur_bytes = fsz;
                    g_jobs[cur_i].est_total_bytes = fsz;
                    g_jobs[cur_i].total_is_est = 0;
                    g_jobs[cur_i].speed_bps = 0.0;
                    queue_save_locked();
                }
                scan_library_locked();
                pthread_mutex_unlock(&mu);
            } else {
                if (!is_direct) unlink(part);
                pthread_mutex_lock(&mu);
                cur_i = find_job_by_id_locked(jid);
                if (cur_i >= 0) {
                    if (stop_worker) {
                        g_jobs[cur_i].state = DL_ST_QUEUED;
                        g_jobs[cur_i].cancel_req = 0;
                        g_jobs[cur_i].error[0] = '\0';
                    } else if (g_jobs[cur_i].cancel_req) {
                        g_jobs[cur_i].state = DL_ST_CANCELLED;
                        snprintf(g_jobs[cur_i].error, sizeof(g_jobs[cur_i].error), "已取消");
                    } else {
                        g_jobs[cur_i].state = DL_ST_FAILED;
                        snprintf(g_jobs[cur_i].error, sizeof(g_jobs[cur_i].error), "文件写入失败");
                    }
                    g_jobs[cur_i].speed_bps = 0.0;
                    queue_save_locked();
                }
                pthread_mutex_unlock(&mu);
            }
        } else {
            if (!is_direct) unlink(part);
            pthread_mutex_lock(&mu);
            cur_i = find_job_by_id_locked(jid);
            if (cur_i >= 0) {
                if (stop_worker) {
                    /* Graceful exit: restore job to QUEUED so next start resumes Direct .part */
                    g_jobs[cur_i].state = DL_ST_QUEUED;
                    g_jobs[cur_i].cancel_req = 0;
                    g_jobs[cur_i].error[0] = '\0';
                } else if (rc == -2 || g_jobs[cur_i].cancel_req) {
                    g_jobs[cur_i].state = DL_ST_CANCELLED;
                    snprintf(g_jobs[cur_i].error, sizeof(g_jobs[cur_i].error), "已取消");
                } else {
                    g_jobs[cur_i].state = DL_ST_FAILED;
                    snprintf(g_jobs[cur_i].error, sizeof(g_jobs[cur_i].error), "%s",
                             herr[0] ? herr : "下载失败");
                }
                g_jobs[cur_i].speed_bps = 0.0;
                queue_save_locked();
            }
            pthread_mutex_unlock(&mu);
        }
    }
    return NULL;
}

/* Half-written transcodes left by a crash or power cut. Only call while no worker runs. */
static void remove_stale_transcodes_locked(void) {
    DIR *dp = opendir(g_dl_dir);
    if (!dp) return;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (strncmp(de->d_name, "JF_", 3) != 0 || !is_valid_item_id(de->d_name + 3)) continue;
        char path[640];
        if (snprintf(path, sizeof(path), "%s/%s/video.mp4.tpart", g_dl_dir, de->d_name) < (int)sizeof(path))
            unlink(path);
    }
    closedir(dp);
}

int dl_init(const JfConfig *cfg, const JfSession *sess, const char *download_dir) {
    pthread_mutex_lock(&mu);
    if (cfg) g_cfg = *cfg;
    if (sess) g_sess = *sess;
    if (download_dir && download_dir[0]) snprintf(g_dl_dir, sizeof(g_dl_dir), "%s", download_dir);
    ensure_dir_p(g_dl_dir);
    if (!thr_up) {
        g_job_cnt = 0;
        g_next_jid = 1;
        remove_stale_transcodes_locked();
        queue_load_locked();
    }
    scan_library_locked();
    stop_worker = 0;
    int rc = 0;
    if (!thr_up) {
        if (pthread_create(&worker_thr, NULL, worker_fn, NULL) == 0) thr_up = 1;
        else rc = -1;
    }
    pthread_mutex_unlock(&mu);
    return rc;
}

void dl_shutdown(void) {
    pthread_mutex_lock(&mu);
    stop_worker = 1;
    for (int i = 0; i < g_job_cnt; i++) {
        if (g_jobs[i].state == DL_ST_RUNNING) g_jobs[i].cancel_req = 1;
    }
    pthread_cond_broadcast(&cv_jobs);
    int up = thr_up;
    thr_up = 0;
    pthread_mutex_unlock(&mu);
    if (up) pthread_join(worker_thr, NULL);
    pthread_mutex_lock(&mu);
    queue_save_locked();
    pthread_mutex_unlock(&mu);
}

void dl_update_session(const JfConfig *cfg, const JfSession *sess) {
    pthread_mutex_lock(&mu);
    if (cfg) g_cfg = *cfg;
    if (sess) g_sess = *sess;
    pthread_cond_broadcast(&cv_jobs);
    pthread_mutex_unlock(&mu);
}

void dl_rescan(void) {
    pthread_mutex_lock(&mu);
    scan_library_locked();
    pthread_mutex_unlock(&mu);
}

uint32_t dl_index_generation(void) {
    pthread_mutex_lock(&mu);
    uint32_t g = g_gen;
    pthread_mutex_unlock(&mu);
    return g;
}

static int enqueue_locked(const JfItem *item, int audio_idx, int sub_idx, int quality, int dl_mode) {
    if (!item || !is_valid_item_id(item->id)) return -1;
    for (int i = 0; i < g_job_cnt; i++) {
        if (strcmp(g_jobs[i].item.id, item->id) == 0 &&
            (g_jobs[i].state == DL_ST_QUEUED || g_jobs[i].state == DL_ST_RUNNING)) {
            return 0;
        }
    }
    if (g_job_cnt >= MAX_DL_JOBS) {
        int evict = -1;
        for (int i = 0; i < g_job_cnt; i++) {
            if (g_jobs[i].state != DL_ST_QUEUED && g_jobs[i].state != DL_ST_RUNNING) {
                evict = i;
                break;
            }
        }
        if (evict < 0) return -1;
        for (int i = evict; i + 1 < g_job_cnt; i++) {
            g_jobs[i] = g_jobs[i + 1];
        }
        g_job_cnt--;
    }
    DlJob *j = &g_jobs[g_job_cnt++];
    memset(j, 0, sizeof(*j));
    j->job_id = g_next_jid++;
    j->state = DL_ST_QUEUED;
    j->item = *item;
    j->audio_idx = audio_idx;
    j->sub_idx = sub_idx;
    j->quality = quality;
    j->dl_mode = dl_mode;
    pthread_cond_signal(&cv_jobs);
    return j->job_id;
}

int dl_enqueue_item(const JfItem *item, int audio_idx, int sub_idx, int quality, int dl_mode) {
    pthread_mutex_lock(&mu);
    int rc = enqueue_locked(item, audio_idx, sub_idx, quality, dl_mode);
    if (rc > 0) queue_save_locked();
    pthread_mutex_unlock(&mu);
    return rc;
}

int dl_enqueue_season(const JfItemList *episodes, int quality, int dl_mode, const char *pref_sub_lang) {
    if (!episodes || episodes->count <= 0) return -1;
    int added = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < episodes->count; i++) {
        const JfItem *ep = &episodes->items[i];
        int aidx = jf_pick_default_audio(ep);
        int sidx = jf_pick_default_sub(ep, pref_sub_lang);
        if (enqueue_locked(ep, aidx, sidx, quality, dl_mode) > 0) added++;
    }
    /* Single atomic save for the whole batch to minimize FAT32 flash writes. */
    if (added > 0) queue_save_locked();
    pthread_mutex_unlock(&mu);
    return added;
}

int dl_cancel_job(int job_id) {
    pthread_mutex_lock(&mu);
    for (int i = 0; i < g_job_cnt; i++) {
        if (g_jobs[i].job_id == job_id) {
            if (g_jobs[i].state == DL_ST_QUEUED) {
                g_jobs[i].state = DL_ST_CANCELLED;
                snprintf(g_jobs[i].error, sizeof(g_jobs[i].error), "已取消");
                queue_save_locked();
            } else if (g_jobs[i].state == DL_ST_RUNNING) {
                g_jobs[i].cancel_req = 1;
            }
            pthread_mutex_unlock(&mu);
            return 0;
        }
    }
    pthread_mutex_unlock(&mu);
    return -1;
}

int dl_retry_job(int job_id) {
    pthread_mutex_lock(&mu);
    for (int i = 0; i < g_job_cnt; i++) {
        if (g_jobs[i].job_id == job_id &&
            (g_jobs[i].state == DL_ST_FAILED || g_jobs[i].state == DL_ST_CANCELLED)) {
            for (int k = 0; k < g_job_cnt; k++) {
                if (k != i && strcmp(g_jobs[k].item.id, g_jobs[i].item.id) == 0 &&
                    (g_jobs[k].state == DL_ST_QUEUED || g_jobs[k].state == DL_ST_RUNNING)) {
                    pthread_mutex_unlock(&mu);
                    return 0;
                }
            }
            g_jobs[i].state = DL_ST_QUEUED;
            g_jobs[i].cancel_req = 0;
            g_jobs[i].error[0] = '\0';
            g_jobs[i].cur_bytes = 0;
            g_jobs[i].speed_bps = 0.0;
            g_jobs[i].total_is_est = 0;
            queue_save_locked();
            pthread_cond_signal(&cv_jobs);
            pthread_mutex_unlock(&mu);
            return 0;
        }
    }
    pthread_mutex_unlock(&mu);
    return -1;
}

void dl_clear_finished_jobs(void) {
    pthread_mutex_lock(&mu);
    int w = 0;
    for (int i = 0; i < g_job_cnt; i++) {
        if (g_jobs[i].state == DL_ST_QUEUED || g_jobs[i].state == DL_ST_RUNNING) {
            if (w != i) g_jobs[w] = g_jobs[i];
            w++;
        }
    }
    g_job_cnt = w;
    queue_save_locked();
    pthread_mutex_unlock(&mu);
}

static void job_to_snap(const DlJob *j, DlJobSnap *s) {
    memset(s, 0, sizeof(*s));
    s->job_id = j->job_id;
    s->state = j->state;
    snprintf(s->item_id, sizeof(s->item_id), "%s", j->item.id);
    if (j->item.series_name[0]) {
        snprintf(s->title, sizeof(s->title), "%.120s - %.120s", j->item.series_name, j->item.name);
    } else {
        snprintf(s->title, sizeof(s->title), "%s", j->item.name);
    }
    snprintf(s->subtitle, sizeof(s->subtitle), "%s",
             (j->dl_mode == JF_DL_DIRECT || j->quality == JF_QUAL_DIRECT) ? "原画直下" : jf_quality_label(j->quality));
    s->audio_idx = j->audio_idx;
    s->sub_idx = j->sub_idx;
    s->quality = j->quality;
    s->dl_mode = j->dl_mode;
    s->cur_bytes = j->cur_bytes;
    s->est_total_bytes = j->est_total_bytes;
    s->total_is_est = j->total_is_est;
    s->speed_bps = j->speed_bps;
    snprintf(s->error, sizeof(s->error), "%s", j->error);
}

int dl_get_jobs(DlJobSnap *out, int max_count) {
    if (!out || max_count <= 0) return 0;
    pthread_mutex_lock(&mu);
    int n = g_job_cnt < max_count ? g_job_cnt : max_count;
    for (int i = 0; i < n; i++) job_to_snap(&g_jobs[i], &out[i]);
    pthread_mutex_unlock(&mu);
    return n;
}

void dl_get_stats(DlStats *out) {
    static uint64_t cached_free = 0;
    static double cached_free_t = -100.0;
    static char cached_dir[256] = "";
    if (!out) return;
    memset(out, 0, sizeof(*out));
    char dl_dir[256];
    pthread_mutex_lock(&mu);
    snprintf(dl_dir, sizeof(dl_dir), "%s", g_dl_dir);
    out->item_count = g_item_cnt;
    for (int i = 0; i < g_item_cnt; i++) out->used_bytes += g_items[i].file_bytes;
    for (int i = 0; i < g_job_cnt; i++) {
        if (g_jobs[i].state == DL_ST_RUNNING) {
            out->active_jobs++;
            if (!out->has_active) {
                out->has_active = 1;
                job_to_snap(&g_jobs[i], &out->active_snap);
            }
        } else if (g_jobs[i].state == DL_ST_QUEUED) {
            out->queued_jobs++;
        }
    }
    pthread_mutex_unlock(&mu);

    double now = mono_sec();
    if (strcmp(cached_dir, dl_dir) != 0 || (now - cached_free_t) >= 5.0) {
        struct statvfs sv;
        if (statvfs(dl_dir, &sv) == 0) {
            cached_free = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
            cached_free_t = now;
            snprintf(cached_dir, sizeof(cached_dir), "%s", dl_dir);
        }
    }
    out->free_bytes = cached_free;
}

int dl_list_items(DlLocalEntry *out, int max_count) {
    if (!out || max_count <= 0) return 0;
    pthread_mutex_lock(&mu);
    int n = g_item_cnt < max_count ? g_item_cnt : max_count;
    for (int i = 0; i < n; i++) {
        out[i] = g_items[i];
        out[i].is_downloading = 0;
        for (int j = 0; j < g_job_cnt; j++) {
            if (strcmp(g_jobs[j].item.id, out[i].item.id) == 0 &&
                (g_jobs[j].state == DL_ST_RUNNING || g_jobs[j].state == DL_ST_QUEUED)) {
                out[i].is_downloading = 1;
                break;
            }
        }
    }
    pthread_mutex_unlock(&mu);
    return n;
}

int dl_has_local_video(const char *item_id) {
    if (!is_valid_item_id(item_id)) return 0;
    pthread_mutex_lock(&mu);
    int found = 0;
    for (int i = 0; i < g_item_cnt; i++) {
        if (strcmp(g_items[i].item.id, item_id) == 0) {
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&mu);
    return found;
}

int dl_get_local_video_path(const char *item_id, char *path_out, size_t path_sz) {
    if (!item_id || !item_id[0] || !path_out || path_sz == 0) return -1;
    char dl_dir[256], dir[512], vpath[640];
    get_dl_dir(dl_dir, sizeof(dl_dir));
    if (item_dir_path_base(dl_dir, item_id, dir, sizeof(dir)) < 0) return -1;
    if (snprintf(vpath, sizeof(vpath), "%s/video.mp4", dir) >= (int)sizeof(vpath)) return -1;
    struct stat st;
    if (stat(vpath, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0) {
        snprintf(path_out, path_sz, "%s", vpath);
        return 0;
    }
    return -1;
}

int dl_read_local_poster(const char *item_id, uint8_t **data, size_t *len) {
    if (!item_id || !item_id[0] || !data || !len) return -1;
    char dl_dir[256], dir[512], p[640];
    get_dl_dir(dl_dir, sizeof(dl_dir));
    if (item_dir_path_base(dl_dir, item_id, dir, sizeof(dir)) == 0 &&
        snprintf(p, sizeof(p), "%s/poster.jpg", dir) < (int)sizeof(p) &&
        read_entire_file(p, data, len) == 0) {
        return 0;
    }

    char alt_id[48] = "";
    pthread_mutex_lock(&mu);
    for (int i = 0; i < g_item_cnt; i++) {
        if (strcmp(g_items[i].item.image_id, item_id) == 0 ||
            strcmp(g_items[i].item.series_id, item_id) == 0) {
            snprintf(alt_id, sizeof(alt_id), "%s", g_items[i].item.id);
            break;
        }
    }
    pthread_mutex_unlock(&mu);

    if (alt_id[0] &&
        item_dir_path_base(dl_dir, alt_id, dir, sizeof(dir)) == 0 &&
        snprintf(p, sizeof(p), "%s/poster.jpg", dir) < (int)sizeof(p)) {
        return read_entire_file(p, data, len);
    }
    return -1;
}

int dl_is_item_downloading(const char *item_id) {
    if (!item_id || !item_id[0]) return 0;
    pthread_mutex_lock(&mu);
    int res = 0;
    for (int i = 0; i < g_job_cnt; i++) {
        if (strcmp(g_jobs[i].item.id, item_id) == 0 &&
            (g_jobs[i].state == DL_ST_QUEUED || g_jobs[i].state == DL_ST_RUNNING)) {
            res = 1;
            break;
        }
    }
    pthread_mutex_unlock(&mu);
    return res;
}

int dl_delete_item(const char *item_id) {
    if (!is_valid_item_id(item_id)) return -1;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < g_job_cnt; i++) {
        if (strcmp(g_jobs[i].item.id, item_id) == 0 &&
            (g_jobs[i].state == DL_ST_QUEUED || g_jobs[i].state == DL_ST_RUNNING)) {
            pthread_mutex_unlock(&mu);
            return -2;
        }
    }
    char dir[512];
    if (item_dir_path_base(g_dl_dir, item_id, dir, sizeof(dir)) < 0) {
        pthread_mutex_unlock(&mu);
        return -1;
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    if (dfd >= 0) {
        DIR *dp = fdopendir(dfd);
        if (dp) {
            struct dirent *de;
            while ((de = readdir(dp)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                unlinkat(dfd, de->d_name, 0);
            }
            closedir(dp);
        } else {
            close(dfd);
        }
    }
    rmdir(dir);
    scan_library_locked();
    pthread_mutex_unlock(&mu);
    return 0;
}

int dl_update_local_pos(const char *item_id, double pos_sec, int played) {
    if (!is_valid_item_id(item_id)) return -1;
    double np = pos_sec > 0.0 ? pos_sec : 0.0;
    char dl_dir[256], dir[512];
    DlLocalEntry ent;
    int have_mem = 0;

    pthread_mutex_lock(&mu);
    snprintf(dl_dir, sizeof(dl_dir), "%s", g_dl_dir);
    for (int i = 0; i < g_item_cnt; i++) {
        if (strcmp(g_items[i].item.id, item_id) == 0) {
            g_items[i].item.resume_sec = np;
            if (played >= 0) g_items[i].item.played = played;
            g_items[i].pos_dirty = 1;
            ent = g_items[i];
            have_mem = 1;
            break;
        }
    }
    pthread_mutex_unlock(&mu);

    if (item_dir_path_base(dl_dir, item_id, dir, sizeof(dir)) < 0) return -1;
    if (!have_mem) {
        if (load_meta_json(dir, &ent) < 0) return -1;
        ent.item.resume_sec = np;
        if (played >= 0) ent.item.played = played;
    }
    return save_meta_json_ex(dir, &ent.item, ent.file_bytes, 1, (played >= 0) ? 1 : 0);
}

typedef struct {
    char     id[48];
    char     media_source_id[64];
    double   resume_sec;
    int      played;
    uint64_t file_bytes;
} SyncPendingItem;

int dl_sync_pending_progress(const JfConfig *cfg, const JfSession *sess) {
    if (!cfg || !sess || !sess->token[0]) return 0;

    pthread_mutex_lock(&mu);
    char dl_dir[256];
    snprintf(dl_dir, sizeof(dl_dir), "%s", g_dl_dir);
    int dirty_cnt = 0;
    for (int i = 0; i < g_item_cnt; i++) {
        if (g_items[i].pos_dirty && is_valid_item_id(g_items[i].item.id)) dirty_cnt++;
    }
    if (dirty_cnt == 0) {
        pthread_mutex_unlock(&mu);
        return 0;
    }
    SyncPendingItem *pending = (SyncPendingItem *)calloc((size_t)dirty_cnt, sizeof(SyncPendingItem));
    if (!pending) {
        pthread_mutex_unlock(&mu);
        return 0;
    }
    int pc = 0;
    for (int i = 0; i < g_item_cnt && pc < dirty_cnt; i++) {
        if (!g_items[i].pos_dirty || !is_valid_item_id(g_items[i].item.id)) continue;
        snprintf(pending[pc].id, sizeof(pending[pc].id), "%s", g_items[i].item.id);
        snprintf(pending[pc].media_source_id, sizeof(pending[pc].media_source_id),
                 "%s", g_items[i].item.media_source_id);
        pending[pc].resume_sec = g_items[i].item.resume_sec;
        pending[pc].played = g_items[i].item.played;
        pending[pc].file_bytes = g_items[i].file_bytes;
        pc++;
    }
    pthread_mutex_unlock(&mu);

    int synced = 0;
    JfItem *tmp_it = (JfItem *)calloc(1, sizeof(JfItem));
    if (tmp_it) {
        for (int i = 0; i < pc; i++) {
            memset(tmp_it, 0, sizeof(*tmp_it));
            snprintf(tmp_it->id, sizeof(tmp_it->id), "%s", pending[i].id);
            snprintf(tmp_it->media_source_id, sizeof(tmp_it->media_source_id), "%s", pending[i].media_source_id);
            if (jf_report_playing(cfg, sess, "stopped", tmp_it,
                                  pending[i].resume_sec, 1, 0, NULL) == 0) {
                if (pending[i].played && jf_set_played(cfg, sess, pending[i].id, 1) != 0) {
                    continue;
                }
                char dir[512];
                if (item_dir_path_base(dl_dir, pending[i].id, dir, sizeof(dir)) == 0) {
                    pthread_mutex_lock(&mu);
                    int changed = 0;
                    for (int k = 0; k < g_item_cnt; k++) {
                        if (strcmp(g_items[k].item.id, pending[i].id) == 0) {
                            if (g_items[k].item.resume_sec != pending[i].resume_sec ||
                                g_items[k].item.played != pending[i].played) {
                                changed = 1;
                            }
                            break;
                        }
                    }
                    if (!changed) {
                        DlLocalEntry ent;
                        if (load_meta_json(dir, &ent) == 0) {
                            save_meta_json_ex(dir, &ent.item, ent.file_bytes, 0, 0);
                        }
                    }
                    pthread_mutex_unlock(&mu);
                }
                synced++;
            }
        }
        free(tmp_it);
    }
    free(pending);
    if (synced > 0) dl_rescan();
    return synced;
}

void dl_fmt_bytes(uint64_t bytes, char *buf, size_t sz) {
    if (!buf || sz == 0) return;
    if (bytes >= (1024ULL * 1024ULL * 1024ULL)) {
        snprintf(buf, sz, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= (1024ULL * 1024ULL)) {
        snprintf(buf, sz, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        snprintf(buf, sz, "%.0f KB", (double)bytes / 1024.0);
    } else {
        snprintf(buf, sz, "%llu B", (unsigned long long)bytes);
    }
}

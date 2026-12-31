#define _POSIX_C_SOURCE 200809L
#include "brick_platform.h"
#include "brick_ui.h"
#include "bu_dim.h"
#include "brick_ipc.h"
#include "jellyfin.h"
#include "vplayer.h"
#include "cedar_dec.h"
#include "shader.h"
#include "download.h"
#include "cache_mgr.h"
#include "http.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WIN_W BU_SCREEN_W
#define WIN_H BU_SCREEN_H
#define SHADERS_DIR "./shaders"

typedef enum {
    SCR_LOGIN = 0,
    SCR_BROWSE,
    SCR_FOLDER,
    SCR_SEASONS,
    SCR_EPISODES,
    SCR_DETAIL,
    SCR_PLAYER
} ScreenMode;

typedef enum {
    TAB_RESUME = 0,
    TAB_LATEST,
    TAB_LIBRARIES,
    TAB_OFFLINE,
    TAB_DOWNLOADS,
    TAB_COUNT
} UiTab;

static const char *tab_label(int t) {
    switch (t) {
        case TAB_RESUME:    return bu_tr("继续观看", "Continue");
        case TAB_LATEST:    return bu_tr("最新", "Latest");
        case TAB_LIBRARIES: return bu_tr("媒体库", "Libraries");
        case TAB_OFFLINE:   return bu_tr("离线", "Offline");
        case TAB_DOWNLOADS: return bu_tr("下载", "Downloads");
        default:            return "";
    }
}

static JfAppSettings   g_app_cfg;
static BuTheme         g_dark_theme;
static int             g_dark_theme_ok = 0;

static BuColor app_col(BuColorToken tok) {
    if (g_app_cfg.theme_override == 1 && g_dark_theme_ok) {
        return g_dark_theme.colors[tok];
    }
    return bu_theme_color(tok);
}

static const BuTheme *app_theme(void) {
    if (g_app_cfg.theme_override == 1 && g_dark_theme_ok) {
        return &g_dark_theme;
    }
    return bu_theme_get_active();
}

#define COL_BG       app_col(BU_COL_BG)
#define COL_BAR      app_col(BU_COL_BAR)
#define COL_CARD     app_col(BU_COL_CARD)
#define COL_CARD_SEL app_col(BU_COL_CARD_SEL)
#define COL_BORDER   app_col(BU_COL_CARD_BORDER)
#define COL_RING     app_col(BU_COL_FOCUS_RING)
#define COL_PANEL    app_col(BU_COL_MODAL_BG)
#define COL_SCRIM    app_col(BU_COL_MODAL_SCRIM)
#define COL_WHITE    app_col(BU_COL_TEXT)
#define COL_GRAY     app_col(BU_COL_TEXT_SUB)
#define COL_DIM      app_col(BU_COL_TEXT_MUTED)
#define COL_ACCENT   app_col(BU_COL_ACCENT)
#define COL_PURPLE   app_col(BU_COL_ACCENT_2)
#define COL_GREEN    app_col(BU_COL_OK)
#define COL_WARN     app_col(BU_COL_WARN)
#define COL_ERR      app_col(BU_COL_DANGER)
#define COL_PILL     app_col(BU_COL_PILL_BG)
#define COL_TRACK    app_col(BU_COL_PROG_TRACK)
#define COL_FILL     app_col(BU_COL_PROG_FILL)
#define COL_BADGE    app_col(BU_COL_PILL_BG)
#define COL_ERR_BG   app_col(BU_COL_MODAL_BG)

static JfConfig        g_cfg;
static JfSession       g_sess;
static int             g_online = 0;
static pthread_mutex_t g_auth_mu = PTHREAD_MUTEX_INITIALIZER;

static void auth_snapshot(JfConfig *cfg_out, JfSession *sess_out, int *online_out) {
    pthread_mutex_lock(&g_auth_mu);
    if (cfg_out) *cfg_out = g_cfg;
    if (sess_out) *sess_out = g_sess;
    if (online_out) *online_out = g_online;
    pthread_mutex_unlock(&g_auth_mu);
}

static void auth_set_online(int online) {
    pthread_mutex_lock(&g_auth_mu);
    g_online = online;
    pthread_mutex_unlock(&g_auth_mu);
}

static uint32_t g_toast_redraw_until = 0;

static void show_toast_tone(const char *msg, BuToastTone tone) {
    if (!msg || !msg[0]) return;
    bu_toast_show(msg, tone, 2600);
    g_toast_redraw_until = bp_now_ms() + 2750;
}

static void show_toast(const char *msg) {
    show_toast_tone(msg, BU_TOAST_INFO);
}

static void fmt_time(double sec, char *buf, size_t sz) {
    if (!buf || sz == 0) return;
    if (!isfinite(sec) || sec < 0.0) sec = 0.0;
    if (sec > 35999999.0) sec = 35999999.0;
    long long s = (long long)(sec + 0.5);
    if (s < 0) s = 0;
    long long h = s / 3600;
    if (h > 9999) h = 9999;
    long long m = (s % 3600) / 60;
    long long r = s % 60;
    if (h > 0) snprintf(buf, sz, "%lld:%02lld:%02lld", h, m, r);
    else       snprintf(buf, sz, "%02lld:%02lld", m, r);
}

/* ---------------- Persistent App Settings ---------------- */
static int         g_sort_mode  = JF_SORT_DATE_ADDED;
static int         g_scale_mode = VP_SCALE_FIT;
static ShaderEntry g_shaders[RA_MAX_SHADERS];
static int         g_shader_cnt = 0;
static int         g_shader_idx = 0;
static char        g_shader_file[128] = "";

static void settings_load(void) {
    jf_app_settings_init(&g_app_cfg);
    if (jf_load_app_cfg("jellyfin.cfg", &g_app_cfg) == 0) {
        pthread_mutex_lock(&g_auth_mu);
        g_cfg.quality = g_app_cfg.quality;
        g_cfg.download_mode = g_app_cfg.download_mode;
        pthread_mutex_unlock(&g_auth_mu);
        g_sort_mode = g_app_cfg.sort_mode;
        g_scale_mode = g_app_cfg.scale_mode;
        snprintf(g_shader_file, sizeof(g_shader_file), "%s", g_app_cfg.shader);
        vplayer_set_audio_delay_ms(g_app_cfg.audio_delay_ms);
    }
}

static void settings_save(void) {
    JfConfig cfg;
    auth_snapshot(&cfg, NULL, NULL);
    g_app_cfg.quality = cfg.quality;
    g_app_cfg.download_mode = cfg.download_mode;
    g_app_cfg.sort_mode = g_sort_mode;
    g_app_cfg.scale_mode = g_scale_mode;
    g_app_cfg.audio_delay_ms = vplayer_get_audio_delay_ms();
    snprintf(g_app_cfg.shader, sizeof(g_app_cfg.shader), "%s", g_shader_file);
    jf_save_app_cfg("jellyfin.cfg", &g_app_cfg);
}

static void refresh_shader_list(void) {
    g_shader_cnt = shader_scan_dir(SHADERS_DIR, g_shaders, RA_MAX_SHADERS);
    g_shader_idx = 0;
    if (g_shader_file[0]) {
        for (int i = 1; i < g_shader_cnt; i++) {
            if (strcmp(g_shaders[i].file, g_shader_file) == 0) {
                g_shader_idx = i;
                break;
            }
        }
    }
}

static void apply_selected_shader(int show_msg) {
    if (g_shader_cnt <= 0 || g_shader_idx < 0 || g_shader_idx >= g_shader_cnt) {
        g_shader_idx = 0;
    }
    const ShaderEntry *se = &g_shaders[g_shader_idx];
    snprintf(g_shader_file, sizeof(g_shader_file), "%s", se->file);
    char err[192] = "";
    if (vplayer_set_shader(se->path, err, sizeof(err)) < 0) {
        g_shader_idx = 0;
        g_shader_file[0] = '\0';
        show_toast(err[0] ? err : "着色器加载失败");
    } else if (show_msg) {
        char m[128];
        snprintf(m, sizeof(m), "画面滤镜: %s", se->name);
        show_toast(m);
    }
    settings_save();
}

/* ---------------- Poster LRU Cache & Background Loader ---------------- */
#define POSTER_CACHE_N 28
#define POSTER_QUEUE_N 24
#define POSTER_WORKERS 2

typedef struct {
    char         id[48];
    int          valid;
    int          in_flight;
    int          failed;
    Uint32       last_used;
    uint8_t     *rgba;
    int          w, h;
    SDL_Texture *tex;
} PosterSlot;

static PosterSlot      g_pcache[POSTER_CACHE_N];
static char            g_pqueue[POSTER_QUEUE_N][48];
static int             g_pq_head = 0, g_pq_tail = 0, g_pq_cnt = 0;
static pthread_mutex_t g_pmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_pcv = PTHREAD_COND_INITIALIZER;
static pthread_t       g_pthrs[POSTER_WORKERS];
static int             g_pthr_cnt = 0;
static int             g_pstop = 0;
static uint32_t        g_poster_rev = 0;
static unsigned        g_poster_tmp_seq = 0;

static int poster_disk_path(const char *id, char *out, size_t out_sz) {
    if (!id || !id[0] || !out || out_sz < 32) return -1;
    char safe[48];
    size_t j = 0;
    for (size_t i = 0; id[i] && j + 1 < sizeof(safe) && j < 40; i++) {
        unsigned char c = (unsigned char)id[i];
        safe[j++] = (isalnum(c) || c == '_' || c == '-') ? (char)c : '_';
    }
    safe[j] = '\0';
    if (!safe[0]) return -1;
    snprintf(out, out_sz, "cache/posters/%s.img", safe);
    return 0;
}

static int poster_disk_read(const char *id, uint8_t **out_buf, size_t *out_len) {
    if (!out_buf || !out_len) return -1;
    *out_buf = NULL;
    *out_len = 0;
    char path[128];
    if (poster_disk_path(id, path, sizeof(path)) < 0) return -1;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > (4L * 1024L * 1024L) || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return -1; }
    size_t nr = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (nr != (size_t)sz) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_len = nr;
    return 0;
}

typedef struct {
    char   name[64];
    time_t mt;
    off_t  sz;
} PosterDiskEnt;

static int cmp_poster_disk(const void *a, const void *b) {
    const PosterDiskEnt *ea = (const PosterDiskEnt *)a;
    const PosterDiskEnt *eb = (const PosterDiskEnt *)b;
    if (ea->mt < eb->mt) return -1;
    if (ea->mt > eb->mt) return 1;
    return 0;
}

static void poster_disk_prune(int force) {
    static uint32_t s_pprune = 0;
    if (!force && (__sync_add_and_fetch(&s_pprune, 1u) % 24u) != 0u) return;

    DIR *d = opendir("cache/posters");
    if (!d) return;
    PosterDiskEnt *ents = (PosterDiskEnt *)malloc(512 * sizeof(PosterDiskEnt));
    int n = 0;
    off_t total_sz = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strstr(de->d_name, ".tmp.") != NULL) {
            if (force) {
                char tp[192];
                snprintf(tp, sizeof(tp), "cache/posters/%.128s", de->d_name);
                unlink(tp);
            }
            continue;
        }
        char p[192];
        snprintf(p, sizeof(p), "cache/posters/%.128s", de->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISREG(st.st_mode)) {
            total_sz += st.st_size;
            if (ents && n < 512) {
                snprintf(ents[n].name, sizeof(ents[n].name), "%.63s", de->d_name);
                ents[n].mt = st.st_mtime;
                ents[n].sz = st.st_size;
                n++;
            }
        }
    }
    closedir(d);

    const off_t max_bytes = 16LL * 1024LL * 1024LL;
    if (ents && (n > 200 || total_sz > max_bytes)) {
        qsort(ents, (size_t)n, sizeof(PosterDiskEnt), cmp_poster_disk);
        int i = 0;
        while (i < n && ((n - i) > 160 || total_sz > (12LL * 1024LL * 1024LL))) {
            char dp[192];
            snprintf(dp, sizeof(dp), "cache/posters/%.63s", ents[i].name);
            if (unlink(dp) == 0) total_sz -= ents[i].sz;
            i++;
        }
    }
    free(ents);
}

static void poster_disk_write(const char *id, const uint8_t *buf, size_t len) {
    if (!buf || len == 0 || len > (4u * 1024u * 1024u)) return;
    char path[128], tmp[160];
    if (poster_disk_path(id, path, sizeof(path)) < 0) return;
    unsigned seq = __sync_fetch_and_add(&g_poster_tmp_seq, 1u);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%u", path, seq);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return;
    size_t nw = fwrite(buf, 1, len, fp);
    int frc = fclose(fp);
    if (nw == len && frc == 0) {
        if (rename(tmp, path) != 0) unlink(tmp);
        else poster_disk_prune(0);
    } else {
        unlink(tmp);
    }
}

static void *poster_worker(void *arg) {
    (void)arg;
    for (;;) {
        char id[48] = "";
        pthread_mutex_lock(&g_pmu);
        while (!g_pstop && g_pq_cnt == 0) {
            pthread_cond_wait(&g_pcv, &g_pmu);
        }
        if (g_pstop) {
            pthread_mutex_unlock(&g_pmu);
            break;
        }
        snprintf(id, sizeof(id), "%s", g_pqueue[g_pq_head]);
        g_pq_head = (g_pq_head + 1) % POSTER_QUEUE_N;
        g_pq_cnt--;
        pthread_mutex_unlock(&g_pmu);

        JfConfig cfg;
        JfSession sess;
        int online = 0;
        auth_snapshot(&cfg, &sess, &online);

        uint8_t *raw = NULL;
        size_t len = 0;
        if (dl_read_local_poster(id, &raw, &len) != 0 &&
            poster_disk_read(id, &raw, &len) != 0 &&
            online) {
            if (jf_fetch_poster(&cfg, &sess, id, 220, &raw, &len) == 0 && raw && len > 0) {
                poster_disk_write(id, raw, len);
            }
        }

        int w = 0, h = 0;
        uint8_t *rgba = NULL;
        if (raw && len > 0) {
            rgba = bu_decode_image_rgba(raw, len, 0, 10, &w, &h, NULL);
        }
        free(raw);

        pthread_mutex_lock(&g_pmu);
        for (int i = 0; i < POSTER_CACHE_N; i++) {
            if (g_pcache[i].valid && strcmp(g_pcache[i].id, id) == 0) {
                g_pcache[i].in_flight = 0;
                if (rgba && w > 0 && h > 0) {
                    free(g_pcache[i].rgba);
                    g_pcache[i].rgba = rgba;
                    g_pcache[i].w = w;
                    g_pcache[i].h = h;
                    g_pcache[i].failed = 0;
                    g_poster_rev++;
                    rgba = NULL;
                } else {
                    g_pcache[i].failed = 1;
                }
                break;
            }
        }
        free(rgba);
        pthread_mutex_unlock(&g_pmu);
    }
    return NULL;
}

static uint32_t poster_rev_get(void) {
    pthread_mutex_lock(&g_pmu);
    uint32_t r = g_poster_rev;
    pthread_mutex_unlock(&g_pmu);
    return r;
}

static void poster_clear_failed(void) {
    pthread_mutex_lock(&g_pmu);
    for (int i = 0; i < POSTER_CACHE_N; i++) {
        if (g_pcache[i].valid && g_pcache[i].failed) {
            memset(&g_pcache[i], 0, sizeof(PosterSlot));
        }
    }
    g_poster_rev++;
    pthread_mutex_unlock(&g_pmu);
}

static void poster_clear_queue(void) {
    pthread_mutex_lock(&g_pmu);
    g_pq_head = g_pq_tail = g_pq_cnt = 0;
    pthread_mutex_unlock(&g_pmu);
}

static void poster_init(void) {
    mkdir("cache", 0755);
    mkdir("cache/posters", 0755);
    poster_disk_prune(1);
    memset(g_pcache, 0, sizeof(g_pcache));
    g_pstop = 0;
    g_pthr_cnt = 0;
    for (int i = 0; i < POSTER_WORKERS; i++) {
        if (pthread_create(&g_pthrs[i], NULL, poster_worker, NULL) == 0) {
            g_pthr_cnt++;
        } else {
            break;
        }
    }
}

static void poster_shutdown(void) {
    pthread_mutex_lock(&g_pmu);
    g_pstop = 1;
    pthread_cond_broadcast(&g_pcv);
    pthread_mutex_unlock(&g_pmu);
    for (int i = 0; i < g_pthr_cnt; i++) pthread_join(g_pthrs[i], NULL);
    g_pthr_cnt = 0;
    for (int i = 0; i < POSTER_CACHE_N; i++) {
        if (g_pcache[i].tex) SDL_DestroyTexture(g_pcache[i].tex);
        free(g_pcache[i].rgba);
    }
    memset(g_pcache, 0, sizeof(g_pcache));
}

static void poster_clear_all(void) {
    SDL_Texture *to_destroy[POSTER_CACHE_N];
    int dcnt = 0;
    pthread_mutex_lock(&g_pmu);
    g_pq_head = g_pq_tail = g_pq_cnt = 0;
    for (int i = 0; i < POSTER_CACHE_N; i++) {
        if (g_pcache[i].tex) to_destroy[dcnt++] = g_pcache[i].tex;
        free(g_pcache[i].rgba);
    }
    memset(g_pcache, 0, sizeof(g_pcache));
    pthread_mutex_unlock(&g_pmu);
    for (int i = 0; i < dcnt; i++) SDL_DestroyTexture(to_destroy[i]);
}

static SDL_Texture *poster_get(const char *id, int *out_w, int *out_h) {
    if (!id || !id[0]) return NULL;
    Uint32 now = SDL_GetTicks();
    pthread_mutex_lock(&g_pmu);
    int hit = -1, first_free = -1, lru = -1, lru_any = 0;
    for (int i = 0; i < POSTER_CACHE_N; i++) {
        if (g_pcache[i].valid && strcmp(g_pcache[i].id, id) == 0) {
            hit = i;
            break;
        }
        if (!g_pcache[i].valid) {
            if (first_free < 0) first_free = i;
            continue;
        }
        if (!g_pcache[i].in_flight &&
            (lru < 0 || (Sint32)(g_pcache[i].last_used - g_pcache[lru].last_used) < 0)) {
            lru = i;
        }
        if ((Sint32)(g_pcache[i].last_used - g_pcache[lru_any].last_used) < 0) {
            lru_any = i;
        }
    }
    if (first_free >= 0) lru = first_free;
    else if (lru < 0) lru = lru_any;

    if (hit >= 0) {
        g_pcache[hit].last_used = now;
        if (!g_pcache[hit].tex && g_pcache[hit].rgba) {
            uint8_t *rgba = g_pcache[hit].rgba;
            int w = g_pcache[hit].w;
            int h = g_pcache[hit].h;
            g_pcache[hit].rgba = NULL;
            pthread_mutex_unlock(&g_pmu);

            SDL_Texture *new_tex = bu_tex_from_rgba(rgba, w, h);
            free(rgba);

            pthread_mutex_lock(&g_pmu);
            if (g_pcache[hit].valid && strcmp(g_pcache[hit].id, id) == 0) {
                g_pcache[hit].tex = new_tex;
                new_tex = NULL;
                if (out_w) *out_w = g_pcache[hit].w;
                if (out_h) *out_h = g_pcache[hit].h;
                SDL_Texture *t = g_pcache[hit].tex;
                pthread_mutex_unlock(&g_pmu);
                return t;
            }
            pthread_mutex_unlock(&g_pmu);
            if (new_tex) bu_tex_defer_destroy(new_tex);
            return NULL;
        }
        if (out_w) *out_w = g_pcache[hit].w;
        if (out_h) *out_h = g_pcache[hit].h;
        SDL_Texture *t = g_pcache[hit].tex;
        pthread_mutex_unlock(&g_pmu);
        return t;
    }

    if (g_pq_cnt >= POSTER_QUEUE_N) {
        pthread_mutex_unlock(&g_pmu);
        return NULL;
    }

    SDL_Texture *evict_tex = g_pcache[lru].tex;
    free(g_pcache[lru].rgba);
    memset(&g_pcache[lru], 0, sizeof(PosterSlot));
    snprintf(g_pcache[lru].id, sizeof(g_pcache[lru].id), "%s", id);
    g_pcache[lru].valid = 1;
    g_pcache[lru].in_flight = 1;
    g_pcache[lru].last_used = now;

    snprintf(g_pqueue[g_pq_tail], sizeof(g_pqueue[g_pq_tail]), "%s", id);
    g_pq_tail = (g_pq_tail + 1) % POSTER_QUEUE_N;
    g_pq_cnt++;
    pthread_cond_signal(&g_pcv);
    pthread_mutex_unlock(&g_pmu);

    if (evict_tex) bu_tex_defer_destroy(evict_tex);
    return NULL;
}

/* ---------------- Async Progress Reporter Thread ---------------- */
typedef struct {
    char      action[16];
    JfConfig  cfg;
    JfSession sess;
    JfItem    item;
    double    pos_sec;
    int       paused;
    int       is_direct;
    char      play_session_id[64];
} RepTask;

#define REP_Q_SIZE 8
static RepTask         g_rep_q[REP_Q_SIZE];
static int             g_rq_head = 0, g_rq_tail = 0, g_rq_cnt = 0;
static pthread_mutex_t g_rmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_rcv = PTHREAD_COND_INITIALIZER;
static pthread_t       g_rthr;
static int             g_rstop = 0;
static int             g_rthr_up = 0;

static void *reporter_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_rmu);
        while (!g_rstop && g_rq_cnt == 0) {
            pthread_cond_wait(&g_rcv, &g_rmu);
        }
        if (g_rstop && g_rq_cnt == 0) {
            pthread_mutex_unlock(&g_rmu);
            break;
        }
        RepTask t = g_rep_q[g_rq_head];
        g_rq_head = (g_rq_head + 1) % REP_Q_SIZE;
        g_rq_cnt--;
        pthread_mutex_unlock(&g_rmu);

        if (strcmp(t.action, "stop_enc") == 0) {
            jf_stop_active_encoding(&t.cfg, &t.sess, t.play_session_id);
        } else if (strcmp(t.action, "set_played") == 0) {
            jf_set_played(&t.cfg, &t.sess, t.item.id, t.paused);
        } else {
            jf_report_playing(&t.cfg, &t.sess, t.action, &t.item,
                              t.pos_sec, t.paused, t.is_direct, t.play_session_id);
        }
    }
    return NULL;
}

static void reporter_init(void) {
    g_rstop = 0;
    g_rq_head = g_rq_tail = g_rq_cnt = 0;
    if (pthread_create(&g_rthr, NULL, reporter_worker, NULL) == 0) g_rthr_up = 1;
}

static void reporter_shutdown(void) {
    pthread_mutex_lock(&g_rmu);
    g_rstop = 1;
    /* Drop intermediate progress updates on exit; keep only critical stop/played tasks */
    RepTask kept[REP_Q_SIZE];
    int kcnt = 0;
    for (int i = 0; i < g_rq_cnt; i++) {
        int idx = (g_rq_head + i) % REP_Q_SIZE;
        if (strcmp(g_rep_q[idx].action, "progress") != 0 &&
            strcmp(g_rep_q[idx].action, "start") != 0) {
            kept[kcnt++] = g_rep_q[idx];
        }
    }
    for (int i = 0; i < kcnt; i++) g_rep_q[i] = kept[i];
    g_rq_head = 0;
    g_rq_tail = kcnt % REP_Q_SIZE;
    g_rq_cnt = kcnt;
    pthread_cond_broadcast(&g_rcv);
    pthread_mutex_unlock(&g_rmu);
    if (g_rthr_up) pthread_join(g_rthr, NULL);
    g_rthr_up = 0;
}

static void push_rep_task(const RepTask *t) {
    pthread_mutex_lock(&g_rmu);
    if (g_rq_cnt >= REP_Q_SIZE) {
        /* Drop oldest queued task to keep newer stop/start tasks */
        g_rq_head = (g_rq_head + 1) % REP_Q_SIZE;
        g_rq_cnt--;
    }
    g_rep_q[g_rq_tail] = *t;
    g_rq_tail = (g_rq_tail + 1) % REP_Q_SIZE;
    g_rq_cnt++;
    pthread_cond_signal(&g_rcv);
    pthread_mutex_unlock(&g_rmu);
}

static void report_async(const char *action, const JfItem *item, double pos_sec,
                         int paused, int is_direct, const char *psid) {
    if (!item || !item->id[0]) return;
    RepTask t;
    memset(&t, 0, sizeof(t));
    int online = 0;
    auth_snapshot(&t.cfg, &t.sess, &online);
    if (!online) return;
    snprintf(t.action, sizeof(t.action), "%s", action);
    t.item = *item;
    t.pos_sec = pos_sec;
    t.paused = paused;
    t.is_direct = is_direct;
    if (psid && psid[0]) snprintf(t.play_session_id, sizeof(t.play_session_id), "%s", psid);
    push_rep_task(&t);
}

static void stop_encoding_async(const char *psid) {
    if (!psid || !psid[0]) return;
    RepTask t;
    memset(&t, 0, sizeof(t));
    int online = 0;
    auth_snapshot(&t.cfg, &t.sess, &online);
    if (!online) return;
    snprintf(t.action, sizeof(t.action), "stop_enc");
    snprintf(t.play_session_id, sizeof(t.play_session_id), "%s", psid);
    push_rep_task(&t);
}

static void set_played_async(const char *item_id, int played) {
    if (!item_id || !item_id[0]) return;
    RepTask t;
    memset(&t, 0, sizeof(t));
    int online = 0;
    auth_snapshot(&t.cfg, &t.sess, &online);
    if (!online) return;
    snprintf(t.action, sizeof(t.action), "set_played");
    snprintf(t.item.id, sizeof(t.item.id), "%s", item_id);
    t.paused = played;
    push_rep_task(&t);
}

/* ---------------- App State ---------------- */
#define NAV_STACK_MAX 8
static ScreenMode g_scr = SCR_LOGIN;
static ScreenMode g_nav_stack[NAV_STACK_MAX];
static int        g_nav_sp = 0;
static UiTab      g_tab = TAB_RESUME;

static void nav_reset(ScreenMode root) {
    g_nav_sp = 0;
    g_scr = root;
}

static void nav_push(ScreenMode next) {
    if (next == g_scr) return;
    if (g_nav_sp < NAV_STACK_MAX) g_nav_stack[g_nav_sp++] = g_scr;
    g_scr = next;
}

static void nav_pop(void) {
    if (g_nav_sp > 0) g_scr = g_nav_stack[--g_nav_sp];
    else g_scr = SCR_BROWSE;
}

/* Login / Quick Connect */
static char   g_login_err[200] = "";
static char   g_qc_code[16] = "";
static char   g_qc_secret[128] = "";
static Uint32 g_qc_last_poll = 0;

/* Browse lists & Nested Folder Stack */
#define FOLDER_STACK_MAX 8
#define LIB_PAGE_SIZE    24
typedef struct {
    char parent_id[48];
    char title[160];
    int  page;
    int  sel;
} FolderLevel;

static JfItemList  g_resume_list = { 0 };
static JfItemList  g_latest_list = { 0 };
static JfLibrary   g_libs[JF_MAX_LIBS];
static int         g_lib_cnt = 0;
static int         g_lib_sel = 0;
static int         g_lib_scroll = 0;
static FolderLevel g_folders[FOLDER_STACK_MAX];
static int         g_folder_depth = 0;
static JfItemList  g_folder_items = { 0 };

static int g_grid_sel[TAB_COUNT];
static int g_dl_sel = 0;
static int g_dl_scroll = 0;
typedef struct {
    JfItem   item; /* Must stay first for draw_poster_grid_strided() */
    int      is_series_group;
    int      ep_count;
    uint64_t total_bytes;
    int64_t  updated_at;
} OfflineCard;

static DlLocalEntry g_offline_items[256];
static int          g_offline_cnt = 0;
static OfflineCard  g_offline_cards[256];
static int          g_offline_card_cnt = 0;
static uint32_t     g_offline_gen = 0;

/* Series -> Seasons -> Episodes */
static JfItem     g_cur_series;
static JfItemList g_seasons = { 0 };
static int        g_season_sel = 0;
static int        g_season_scroll = 0;
static JfItem     g_cur_season;
static JfItemList g_episodes = { 0 };
static int        g_ep_sel = 0;
static int        g_ep_scroll = 0;
static int        g_ep_is_offline = 0;
static char       g_offline_series_key[256] = "";
static int        g_offline_series_by_id = 0;

/* Detail View */
static JfItem g_detail_item;
static int    g_detail_audio_pos = 0; /* index into g_detail_item.audios */
static int    g_detail_sub_pos   = 0; /* -1 = none, 0..sub_count-1 */
static int    g_detail_quality   = JF_QUAL_540P;
static int    g_detail_row       = 0;

/* Player View */
static JfItem   g_play_item;
static int      g_play_audio_idx   = -1;
static int      g_play_sub_idx     = -1;
static int      g_play_force_sw    = 0;
static int      g_play_quality     = JF_QUAL_540P;
static int      g_play_is_local    = 0;
static int      g_play_from_eps    = 0;
static int      g_play_ep_idx      = -1;
static double   g_play_base_sec    = 0.0;
static char     g_play_session_id[64] = "";
static unsigned g_ps_seq           = 0;
static Uint32   g_osd_until        = 0;
static Uint32   g_last_rep_tick    = 0;
static int      g_seek_pending     = 0;
static int      g_seek_was_paused  = 0;
static double   g_seek_target      = 0.0;
static uint32_t g_seek_deadline    = 0;
static int      g_next_countdown   = 0;
static uint32_t g_next_deadline    = 0;
static int      g_play_menu_quality = JF_QUAL_540P;
static char     g_hls_path[128]    = "";

static int      g_login_row        = 0; /* 0:QC, 1:PwdLogin, 2:Server, 3:User, 4:Pass, 5:Offline */
static int      g_search_active    = 0;
static char     g_search_term[128] = "";

/* Unified BrickPlatform / BrickIPC / BrickUI State */
static BpSysStatus       g_sys_status;
static BiAudioRouteState g_route_st;
static BiBtState         g_bt_st;
static BiUsbAudioState   g_usb_st;
static BiTailscaleState  g_ts_st;
static BiFileCache       g_route_cache = { 0 };
static BiFileCache       g_bt_cache    = { 0 };
static BiFileCache       g_usb_cache   = { 0 };
static BiFileCache       g_ts_cache    = { 0 };

typedef enum {
    MENU_NONE = 0,
    MENU_GLOBAL,
    MENU_PLAYER,
    MENU_SUB_EQ,
    MENU_SUB_BT,
    MENU_SUB_ROUTE,
    MENU_SUB_POWER,
    MENU_SUB_CACHE
} MenuKind;

typedef enum {
    MI_RETURN_DESKTOP = 1,
    MI_SORT,
    MI_QUALITY,
    MI_SCALE,
    MI_SHADER,
    MI_DL_MODE,
    MI_HW_DECODE,
    MI_AV_DELAY,
    MI_THEME,
    MI_LANG,
    MI_EQ_SUB,
    MI_BT_SUB,
    MI_ROUTE_SUB,
    MI_POWER_SUB,
    MI_REFRESH,
    MI_SYNC_PROG,
    MI_CACHE_SUB,
    MI_SERVER,
    MI_SWITCH_ACCT,
    MI_EXIT_APP,
    /* Player menu */
    MI_PL_PAUSE,
    MI_PL_QUALITY,
    MI_PL_DIM,
    MI_PL_EXIT,
    /* EQ submenu */
    MI_EQ_TOGGLE,
    MI_EQ_PRESET,
    MI_EQ_SETTINGS_UI,
    /* BT submenu */
    MI_BT_CONN_TOGGLE,
    MI_BT_CODEC,
    MI_BT_SETTINGS_UI,
    MI_BT_PAIRED_BASE = 200, /* + index 0..BI_BT_MAX_PAIRED-1 */
    /* Route submenu */
    MI_ROUTE_MODE = 300,
    MI_ROUTE_SETTINGS_UI,
    /* Power submenu */
    MI_PWR_TUNE,
    MI_PWR_ECO,
    MI_PWR_DIM,
    MI_PWR_SETTINGS_UI,
    /* Cache submenu */
    MI_CACHE_CLEAR_POSTERS,
    MI_CACHE_CLEAR_TEMPS
} MenuItemId;

typedef enum {
    KBD_NONE = 0,
    KBD_LOGIN_SERVER,
    KBD_LOGIN_USER,
    KBD_LOGIN_PASS,
    KBD_SEARCH
} KbdTarget;

typedef enum {
    MODAL_NONE = 0,
    MODAL_POWEROFF,
    MODAL_DEL_OFFLINE_SERIES
} ModalTarget;

static BuMenu      g_menu;
static MenuKind    g_menu_kind   = MENU_NONE;
static MenuKind    g_menu_parent = MENU_NONE;
static BuKeyboard  g_kbd;
static KbdTarget   g_kbd_target  = KBD_NONE;
static BuModal     g_modal;
static ModalTarget g_modal_target = MODAL_NONE;
static OfflineCard g_modal_offline_card;
static int         g_want_quit = 0;

static BiEqPresetSummary g_eq_presets[BI_EQ_MAX_PRESETS];
static int               g_eq_preset_cnt = 0;
static BiBtCodecPreset   g_bt_codecs[BI_BT_CODEC_PRESET_COUNT];
static int               g_bt_codec_cnt = 0;

static void close_all_menus(void) {
    g_menu.open = 0;
    g_menu.sub_open = 0;
    g_menu_kind = MENU_NONE;
    g_menu_parent = MENU_NONE;
}

static int poll_ipc_telemetry(void) {
    BpSysStatus       prev_sys   = g_sys_status;
    BiAudioRouteState prev_route = g_route_st;
    BiBtState         prev_bt    = g_bt_st;
    BiUsbAudioState   prev_usb   = g_usb_st;
    BiTailscaleState  prev_ts    = g_ts_st;

    static uint32_t last_sys_poll_ms = 0;
    uint32_t now = bp_now_ms();
    if (last_sys_poll_ms == 0 || (uint32_t)(now - last_sys_poll_ms) >= 4000u) {
        bp_poll_sys_status(&g_sys_status);
        last_sys_poll_ms = now;
    }
    if (bi_audio_route_read(&g_route_st, &g_route_cache) < 0) {
        g_route_st.effective = BI_ROUTE_BUILTIN;
        g_route_st.manual_override = 0;
        g_route_st.manual_route = BI_ROUTE_BUILTIN;
    }
    bi_bt_state_read(&g_bt_st, &g_bt_cache);
    bi_usbaudio_state_read(&g_usb_st, &g_usb_cache);
    bi_tailscale_state_read(&g_ts_st, &g_ts_cache);

    return (memcmp(&prev_sys, &g_sys_status, sizeof(prev_sys)) != 0 ||
            memcmp(&prev_route, &g_route_st, sizeof(prev_route)) != 0 ||
            memcmp(&prev_bt, &g_bt_st, sizeof(prev_bt)) != 0 ||
            memcmp(&prev_usb, &g_usb_st, sizeof(prev_usb)) != 0 ||
            memcmp(&prev_ts, &g_ts_st, sizeof(prev_ts)) != 0) ? 1 : 0;
}

static const char *route_short_label(void) {
    switch (g_route_st.effective) {
        case BI_ROUTE_USB: return "USB";
        case BI_ROUTE_BT:  return "BT";
        case BI_ROUTE_BUILTIN:
        default:           return "SPK";
    }
}

static void fill_topbar_model(BuTopbarModel *m, const char *title, const char *subtitle) {
    memset(m, 0, sizeof(*m));
    m->title        = title;
    m->subtitle     = subtitle;
    m->bat_pct      = g_sys_status.bat_pct;
    m->charging     = g_sys_status.charging;
    m->wifi_up      = g_sys_status.wifi_up;
    m->bt_connected = g_bt_st.connected;
    m->bt_codec     = g_bt_st.active_codec;
    m->usb_dac      = g_usb_st.connected;
    m->route_label  = route_short_label();
    m->tailscale_up = (g_ts_st.daemon_running && g_ts_st.self_ip[0] != '\0');
    m->clock_str    = g_sys_status.clock_str;
    m->hold_active  = bp_input_is_hold_active();
}

static void fmt_av_delay(int ms, char *out, size_t n) {
    snprintf(out, n, "%d ms", ms);
}

static void step_av_delay(int dir) {
    int cur = vplayer_get_audio_delay_ms();
    int nv = cur + dir * 25;
    if (nv < -300) nv = 0;
    else if (nv > 0) nv = -300;
    vplayer_set_audio_delay_ms(nv);
    settings_save();
    char val[32];
    fmt_av_delay(nv, val, sizeof(val));
    bu_menu_set_item_value(&g_menu, MI_AV_DELAY, val);
}

/* ---------------- Container & Sorting Helpers ---------------- */
static int is_container_item(const JfItem *it) {
    if (!it) return 0;
    if (strcmp(it->type, "Series") == 0) return 0; /* handled by open_series */
    if (it->is_folder) return 1;
    return (strcmp(it->type, "BoxSet") == 0 ||
            strcmp(it->type, "Folder") == 0 ||
            strcmp(it->type, "CollectionFolder") == 0 ||
            strcmp(it->type, "Playlist") == 0 ||
            strcmp(it->type, "ManualPlaylistsFolder") == 0 ||
            strcmp(it->type, "UserView") == 0);
}

static int cmp_jf_items(const void *a, const void *b) {
    const JfItem *ia = (const JfItem *)a;
    const JfItem *ib = (const JfItem *)b;
    if (g_sort_mode == JF_SORT_NAME_ASC) {
        return strcasecmp(ia->name, ib->name);
    } else if (g_sort_mode == JF_SORT_NAME_DESC) {
        return strcasecmp(ib->name, ia->name);
    } else if (g_sort_mode == JF_SORT_YEAR_DESC) {
        if (ib->year != ia->year) return (ib->year > ia->year) ? 1 : -1;
        return strcasecmp(ia->name, ib->name);
    } else if (g_sort_mode == JF_SORT_RATING) {
        if (ib->rating != ia->rating) return (ib->rating > ia->rating) ? 1 : -1;
        return strcasecmp(ia->name, ib->name);
    }
    return 0;
}

static void apply_sort_to_items(JfItem *items, int count, int mode) {
    if (!items || count <= 1 || mode == JF_SORT_DATE_ADDED) return;
    if (mode == JF_SORT_RANDOM) {
        for (int i = count - 1; i > 0; i--) {
            int j = rand() % (i + 1);
            JfItem tmp = items[i];
            items[i] = items[j];
            items[j] = tmp;
        }
    } else {
        qsort(items, (size_t)count, sizeof(JfItem), cmp_jf_items);
    }
}

static int cmp_offline_cards(const void *a, const void *b) {
    const OfflineCard *ca = (const OfflineCard *)a;
    const OfflineCard *cb = (const OfflineCard *)b;
    if (g_sort_mode == JF_SORT_DATE_ADDED) {
        if (cb->updated_at != ca->updated_at) return (cb->updated_at > ca->updated_at) ? 1 : -1;
        return strcasecmp(ca->item.name, cb->item.name);
    }
    return cmp_jf_items(&ca->item, &cb->item);
}

static void sort_offline_cards(void) {
    if (g_offline_card_cnt <= 1) return;
    if (g_sort_mode == JF_SORT_RANDOM) {
        for (int i = g_offline_card_cnt - 1; i > 0; i--) {
            int j = rand() % (i + 1);
            OfflineCard tmp = g_offline_cards[i];
            g_offline_cards[i] = g_offline_cards[j];
            g_offline_cards[j] = tmp;
        }
    } else {
        qsort(g_offline_cards, (size_t)g_offline_card_cnt, sizeof(OfflineCard), cmp_offline_cards);
    }
}

static void rebuild_offline_groups(void) {
    g_offline_card_cnt = 0;
    for (int i = 0; i < g_offline_cnt && g_offline_card_cnt < 256; i++) {
        const DlLocalEntry *e = &g_offline_items[i];
        int is_ep = (strcmp(e->item.type, "Episode") == 0) &&
                    (e->item.series_id[0] || e->item.series_name[0]);
        if (is_ep) {
            int found = -1;
            for (int k = 0; k < g_offline_card_cnt; k++) {
                if (!g_offline_cards[k].is_series_group) continue;
                if (e->item.series_id[0] && g_offline_cards[k].item.series_id[0]) {
                    if (strcmp(g_offline_cards[k].item.series_id, e->item.series_id) == 0) {
                        found = k;
                        break;
                    }
                } else if (e->item.series_name[0] && g_offline_cards[k].item.series_name[0]) {
                    if (strcmp(g_offline_cards[k].item.series_name, e->item.series_name) == 0) {
                        found = k;
                        break;
                    }
                }
            }
            if (found >= 0) {
                OfflineCard *c = &g_offline_cards[found];
                c->ep_count++;
                c->total_bytes += e->file_bytes;
                if (e->updated_at > c->updated_at) c->updated_at = e->updated_at;
                if (!e->item.played) c->item.unplayed_count++;
                if (c->item.year <= 0 && e->item.year > 0) c->item.year = e->item.year;
                c->item.episode_num = c->ep_count;
                c->item.size_bytes = c->total_bytes;
            } else {
                OfflineCard *c = &g_offline_cards[g_offline_card_cnt++];
                memset(c, 0, sizeof(*c));
                c->is_series_group = 1;
                c->ep_count = 1;
                c->total_bytes = e->file_bytes;
                c->updated_at = e->updated_at;
                snprintf(c->item.id, sizeof(c->item.id), "%s",
                         e->item.series_id[0] ? e->item.series_id : e->item.id);
                snprintf(c->item.type, sizeof(c->item.type), "Series");
                snprintf(c->item.series_id, sizeof(c->item.series_id), "%s", e->item.series_id);
                snprintf(c->item.series_name, sizeof(c->item.series_name), "%s", e->item.series_name);
                snprintf(c->item.name, sizeof(c->item.name), "%s",
                         e->item.series_name[0] ? e->item.series_name : e->item.name);
                if (e->item.image_id[0]) {
                    snprintf(c->item.image_id, sizeof(c->item.image_id), "%s", e->item.image_id);
                } else if (e->item.series_id[0]) {
                    snprintf(c->item.image_id, sizeof(c->item.image_id), "%s", e->item.series_id);
                } else {
                    snprintf(c->item.image_id, sizeof(c->item.image_id), "%s", e->item.id);
                }
                c->item.year = e->item.year;
                c->item.unplayed_count = e->item.played ? 0 : 1;
                c->item.episode_num = 1;
                c->item.size_bytes = e->file_bytes;
            }
        } else {
            OfflineCard *c = &g_offline_cards[g_offline_card_cnt++];
            memset(c, 0, sizeof(*c));
            c->is_series_group = 0;
            c->ep_count = 1;
            c->total_bytes = e->file_bytes;
            c->updated_at = e->updated_at;
            c->item = e->item;
        }
    }
    sort_offline_cards();
    if (g_offline_card_cnt <= 0) g_grid_sel[TAB_OFFLINE] = 0;
    else if (g_grid_sel[TAB_OFFLINE] >= g_offline_card_cnt) g_grid_sel[TAB_OFFLINE] = g_offline_card_cnt - 1;
}

static int cmp_offline_ep(const void *a, const void *b) {
    const JfItem *ia = (const JfItem *)a;
    const JfItem *ib = (const JfItem *)b;
    if (ia->season_num != ib->season_num) return (ia->season_num < ib->season_num) ? -1 : 1;
    if (ia->episode_num != ib->episode_num) return (ia->episode_num < ib->episode_num) ? -1 : 1;
    return strcasecmp(ia->name, ib->name);
}

static int offline_entry_matches_series(const DlLocalEntry *e, const char *key, int by_id) {
    if (!e || !key || !key[0]) return 0;
    if (strcmp(e->item.type, "Episode") != 0) return 0;
    if (by_id) return strcmp(e->item.series_id, key) == 0;
    return strcmp(e->item.series_name, key) == 0;
}

static void populate_offline_episodes(const char *key, int by_id) {
    jf_item_list_free(&g_episodes);
    int cnt = 0;
    for (int i = 0; i < g_offline_cnt; i++) {
        if (offline_entry_matches_series(&g_offline_items[i], key, by_id)) cnt++;
    }
    if (cnt <= 0) return;
    JfItem *arr = (JfItem *)calloc((size_t)cnt, sizeof(JfItem));
    if (!arr) return;
    int w = 0;
    for (int i = 0; i < g_offline_cnt && w < cnt; i++) {
        if (offline_entry_matches_series(&g_offline_items[i], key, by_id)) {
            arr[w] = g_offline_items[i].item;
            arr[w].size_bytes = g_offline_items[i].file_bytes;
            w++;
        }
    }
    if (w > 1) qsort(arr, (size_t)w, sizeof(JfItem), cmp_offline_ep);
    g_episodes.items = arr;
    g_episodes.count = w;
    g_episodes.total = w;
}

static void open_offline_series(const OfflineCard *card) {
    if (!card) return;
    g_cur_series = card->item;
    memset(&g_cur_season, 0, sizeof(g_cur_season));
    snprintf(g_cur_season.name, sizeof(g_cur_season.name), "离线缓存");
    g_ep_is_offline = 1;
    if (card->item.series_id[0]) {
        g_offline_series_by_id = 1;
        snprintf(g_offline_series_key, sizeof(g_offline_series_key), "%s", card->item.series_id);
    } else {
        g_offline_series_by_id = 0;
        snprintf(g_offline_series_key, sizeof(g_offline_series_key), "%s", card->item.series_name);
    }
    populate_offline_episodes(g_offline_series_key, g_offline_series_by_id);
    g_ep_sel = 0;
    g_ep_scroll = 0;
    nav_push(SCR_EPISODES);
}

static int delete_offline_series(const OfflineCard *card) {
    if (!card || !card->is_series_group) return 0;
    int by_id = card->item.series_id[0] ? 1 : 0;
    const char *key = by_id ? card->item.series_id : card->item.series_name;
    char ids[256][48];
    int n = 0;
    for (int i = 0; i < g_offline_cnt && n < 256; i++) {
        if (offline_entry_matches_series(&g_offline_items[i], key, by_id)) {
            snprintf(ids[n++], sizeof(ids[0]), "%s", g_offline_items[i].item.id);
        }
    }
    int del_cnt = 0;
    for (int i = 0; i < n; i++) {
        if (dl_delete_item(ids[i]) == 0) del_cnt++;
    }
    return del_cnt;
}

/* ---------------- Async Browse/Navigation API Worker ---------------- */
typedef enum {
    JF_JOB_NONE = 0,
    JF_JOB_AUTO_LOGIN,
    JF_JOB_TAB,
    JF_JOB_FOLDER,
    JF_JOB_SERIES,
    JF_JOB_EPISODES,
    JF_JOB_DETAIL,
    JF_JOB_QC_INIT,
    JF_JOB_QC_POLL
} JfApiJobKind;

typedef struct {
    JfApiJobKind kind;
    uint32_t     gen;
    int          startup_fallback;
    UiTab        tab;
    int          sort_mode;
    char         parent_id[48];
    int          page;
    char         search[128];
    char         series_id[48];
    char         season_id[48];
    char         item_id[48];
    char         qc_secret[128];
} JfApiReq;

static pthread_mutex_t g_api_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_api_cv = PTHREAD_COND_INITIALIZER;
static pthread_t       g_api_thr;
static int             g_api_thr_up = 0;
static int             g_api_stop = 0;
static int             g_api_pend = 0;
static int             g_api_ready = 0;
static volatile int    g_api_busy = 0;
static uint32_t        g_api_gen = 0;
static JfApiReq        g_api_req = {0};
static JfApiReq        g_api_res_req = {0};
static JfItemList      g_api_res_items = {0};
static JfItemList      g_api_res_items2 = {0};
static JfLibrary       g_api_res_libs[JF_MAX_LIBS];
static int             g_api_res_lib_cnt = 0;
static JfSession       g_api_res_sess = {0};
static JfItem          g_api_res_detail = {0};
static char            g_api_res_qc_code[16] = "";
static char            g_api_res_qc_secret[128] = "";
static int             g_api_res_qc_fallback_login = 0;
static int             g_api_res_qc_authed = 0;
static int             g_api_res_rc = 0;
static int             g_api_res_rc2 = 0;
static char            g_api_res_err[128] = "";

static int             g_tab_loaded[TAB_COUNT] = {0};
static int             g_initial_home_fallback = 0;
static JfApiJobKind    g_ui_busy_kind = JF_JOB_NONE;
static UiTab           g_ui_busy_tab  = TAB_RESUME;

static const char *jf_loading_text(void) {
    static const char *const zh[3] = { "加载中.", "加载中..", "加载中..." };
    static const char *const en[3] = { "Loading.", "Loading..", "Loading..." };
    int idx = (int)((bp_now_ms() / 350u) % 3u);
    return (bu_lang_get() == BU_LANG_ZH) ? zh[idx] : en[idx];
}

static void *jf_api_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_api_mu);
        while (!g_api_stop && !g_api_pend) {
            pthread_cond_wait(&g_api_cv, &g_api_mu);
        }
        if (g_api_stop) {
            pthread_mutex_unlock(&g_api_mu);
            break;
        }
        JfApiReq req = g_api_req;
        g_api_pend = 0;
        pthread_mutex_unlock(&g_api_mu);

        JfConfig cfg;
        JfSession sess;
        int online = 0;
        auth_snapshot(&cfg, &sess, &online);

        JfItemList items = {0};
        JfItemList items2 = {0};
        JfLibrary libs[JF_MAX_LIBS];
        JfSession login_sess = sess;
        JfItem detail_item;
        char qc_code[16] = "";
        char qc_secret[128] = "";
        int qc_fallback_login = 0;
        int qc_authed = 0;
        int lib_cnt = 0;
        int rc = 0, rc2 = 0;
        char err[128] = "";
        memset(&detail_item, 0, sizeof(detail_item));

        if (req.kind == JF_JOB_AUTO_LOGIN) {
            if (!cfg.server[0]) {
                snprintf(err, sizeof(err), "未找到 config.ini 中的 server 配置");
                rc = -1;
            } else if (jf_check_public_info(&cfg, &login_sess, err, sizeof(err)) < 0) {
                char lerr[128];
                snprintf(lerr, sizeof(lerr), "连接失败: %.110s", err);
                snprintf(err, sizeof(err), "%s", lerr);
                rc = -1;
            } else if (login_sess.token[0] && jf_validate_session(&cfg, &login_sess, err, sizeof(err)) == 0) {
                rc = 0;
            } else if (cfg.username[0]) {
                if (jf_auth_password(&cfg, &login_sess, err, sizeof(err)) == 0) {
                    jf_save_session("session.ini", &login_sess);
                    rc = 0;
                } else {
                    rc = -1;
                }
            } else {
                snprintf(err, sizeof(err), "请使用 Quick Connect 授权或填写 config.ini");
                rc = -1;
            }
        } else if (req.kind == JF_JOB_QC_INIT) {
            if (jf_check_public_info(&cfg, &login_sess, err, sizeof(err)) < 0) {
                rc = -1;
            } else if (login_sess.quick_connect_enabled) {
                if (jf_qc_initiate(&cfg, &login_sess, qc_code, sizeof(qc_code),
                                   qc_secret, sizeof(qc_secret), err, sizeof(err)) < 0) {
                    rc = -1;
                }
            } else {
                qc_fallback_login = 1;
            }
        } else if (req.kind == JF_JOB_QC_POLL) {
            int authed = 0;
            int qrc = jf_qc_poll(&cfg, &login_sess, req.qc_secret, &authed, err, sizeof(err));
            if (qrc < 0) {
                rc = -1;
            } else if (authed) {
                if (jf_qc_authenticate(&cfg, &login_sess, req.qc_secret, err, sizeof(err)) == 0) {
                    jf_save_session("session.ini", &login_sess);
                    qc_authed = 1;
                } else {
                    rc = -1;
                }
            }
        } else if (!online) {
            rc = -1;
        } else {
            if (req.kind == JF_JOB_TAB) {
                if (req.tab == TAB_RESUME) {
                    rc = jf_get_resume(&cfg, &sess, 24, &items, err, sizeof(err));
                } else if (req.tab == TAB_LATEST) {
                    rc = jf_get_latest(&cfg, &sess, 24, &items, err, sizeof(err));
                } else if (req.tab == TAB_LIBRARIES) {
                    memset(libs, 0, sizeof(libs));
                    rc = jf_get_libraries(&cfg, &sess, libs, JF_MAX_LIBS, &lib_cnt, err, sizeof(err));
                }
            } else if (req.kind == JF_JOB_FOLDER) {
                rc = jf_get_library_items(&cfg, &sess, req.parent_id,
                                          req.page * LIB_PAGE_SIZE, LIB_PAGE_SIZE, req.sort_mode,
                                          req.search[0] ? req.search : NULL,
                                          &items, err, sizeof(err));
            } else if (req.kind == JF_JOB_SERIES) {
                rc = jf_get_seasons(&cfg, &sess, req.series_id, &items, err, sizeof(err));
                if (rc == 0 && items.count == 1) {
                    rc2 = jf_get_episodes(&cfg, &sess, req.series_id, items.items[0].id,
                                          &items2, err, sizeof(err));
                }
            } else if (req.kind == JF_JOB_EPISODES) {
                rc = jf_get_episodes(&cfg, &sess, req.series_id, req.season_id,
                                     &items, err, sizeof(err));
            } else if (req.kind == JF_JOB_DETAIL) {
                rc = jf_get_item_detail(&cfg, &sess, req.item_id, &detail_item, err, sizeof(err));
            }
        }

        pthread_mutex_lock(&g_api_mu);
        if (req.gen == g_api_gen) {
            jf_item_list_free(&g_api_res_items);
            jf_item_list_free(&g_api_res_items2);
            g_api_res_req = req;
            g_api_res_items = items;
            g_api_res_items2 = items2;
            if (req.kind == JF_JOB_AUTO_LOGIN || req.kind == JF_JOB_QC_INIT || req.kind == JF_JOB_QC_POLL) {
                g_api_res_sess = login_sess;
            }
            if (req.kind == JF_JOB_DETAIL) {
                g_api_res_detail = detail_item;
            }
            snprintf(g_api_res_qc_code, sizeof(g_api_res_qc_code), "%s", qc_code);
            snprintf(g_api_res_qc_secret, sizeof(g_api_res_qc_secret), "%s", qc_secret);
            g_api_res_qc_fallback_login = qc_fallback_login;
            g_api_res_qc_authed = qc_authed;
            if (req.kind == JF_JOB_TAB && req.tab == TAB_LIBRARIES) {
                memcpy(g_api_res_libs, libs, sizeof(g_api_res_libs));
                g_api_res_lib_cnt = lib_cnt;
            } else {
                g_api_res_lib_cnt = 0;
            }
            g_api_res_rc = rc;
            g_api_res_rc2 = rc2;
            snprintf(g_api_res_err, sizeof(g_api_res_err), "%s", err);
            g_api_ready = 1;
            if (!g_api_pend) g_api_busy = 0;
        } else {
            jf_item_list_free(&items);
            jf_item_list_free(&items2);
        }
        pthread_mutex_unlock(&g_api_mu);
    }
    return NULL;
}

static void jf_api_init(void) {
    g_api_stop = 0;
    if (pthread_create(&g_api_thr, NULL, jf_api_worker, NULL) == 0) g_api_thr_up = 1;
}

static void jf_api_shutdown(void) {
    pthread_mutex_lock(&g_api_mu);
    g_api_stop = 1;
    pthread_cond_broadcast(&g_api_cv);
    pthread_mutex_unlock(&g_api_mu);
    if (g_api_thr_up) pthread_join(g_api_thr, NULL);
    g_api_thr_up = 0;
    jf_item_list_free(&g_api_res_items);
    jf_item_list_free(&g_api_res_items2);
}

static void jf_api_cancel_pending(void) {
    pthread_mutex_lock(&g_api_mu);
    g_api_gen++;
    g_api_pend = 0;
    g_api_ready = 0;
    g_api_busy = 0;
    jf_item_list_free(&g_api_res_items);
    jf_item_list_free(&g_api_res_items2);
    pthread_mutex_unlock(&g_api_mu);
    g_ui_busy_kind = JF_JOB_NONE;
}

static void jf_api_post_req(const JfApiReq *r) {
    pthread_mutex_lock(&g_api_mu);
    g_api_gen++;
    g_api_req = *r;
    g_api_req.gen = g_api_gen;
    g_api_pend = 1;
    g_api_ready = 0;
    g_api_busy = 1;
    jf_item_list_free(&g_api_res_items);
    jf_item_list_free(&g_api_res_items2);
    pthread_cond_signal(&g_api_cv);
    pthread_mutex_unlock(&g_api_mu);
    g_ui_busy_kind = r->kind;
    g_ui_busy_tab  = r->tab;
}

/* ---------------- Data Loading Helpers ---------------- */
static void load_current_folder(void) {
    if (g_folder_depth <= 0) return;
    FolderLevel *cur = &g_folders[g_folder_depth - 1];
    jf_item_list_free(&g_folder_items);
    poster_clear_queue();
    JfApiReq r;
    memset(&r, 0, sizeof(r));
    r.kind = JF_JOB_FOLDER;
    r.sort_mode = g_sort_mode;
    r.page = cur->page;
    snprintf(r.parent_id, sizeof(r.parent_id), "%s", cur->parent_id);
    if (g_search_active && g_search_term[0]) {
        snprintf(r.search, sizeof(r.search), "%s", g_search_term);
    }
    jf_api_post_req(&r);
}

static void open_folder(const char *parent_id, const char *title) {
    if (!parent_id || !parent_id[0]) return;
    if (g_folder_depth >= FOLDER_STACK_MAX) {
        show_toast(bu_tr("目录层级过深", "Folder depth limit reached"));
        return;
    }
    g_search_active = 0;
    g_search_term[0] = '\0';
    FolderLevel *lv = &g_folders[g_folder_depth++];
    memset(lv, 0, sizeof(*lv));
    snprintf(lv->parent_id, sizeof(lv->parent_id), "%s", parent_id);
    snprintf(lv->title, sizeof(lv->title), "%s", (title && title[0]) ? title : bu_tr("目录", "Folder"));
    lv->page = 0;
    lv->sel = 0;
    load_current_folder();
    if (g_scr != SCR_FOLDER) nav_push(SCR_FOLDER);
}

static void load_tab_data_ex(UiTab t, int force) {
    if (t == TAB_OFFLINE) {
        jf_api_cancel_pending();
        g_offline_cnt = dl_list_items(g_offline_items, 256);
        g_offline_gen = dl_index_generation();
        rebuild_offline_groups();
        g_tab_loaded[TAB_OFFLINE] = 1;
        return;
    }
    if (t == TAB_DOWNLOADS) {
        jf_api_cancel_pending();
        g_tab_loaded[TAB_DOWNLOADS] = 1;
        return;
    }
    if (!g_online) return;
    if (!force && g_tab_loaded[t]) return;
    if (!force && g_ui_busy_kind == JF_JOB_TAB && g_ui_busy_tab == t && g_api_busy) return;

    g_tab_loaded[t] = 0;
    if (t == TAB_RESUME) {
        jf_item_list_free(&g_resume_list);
        g_grid_sel[TAB_RESUME] = 0;
    } else if (t == TAB_LATEST) {
        jf_item_list_free(&g_latest_list);
        g_grid_sel[TAB_LATEST] = 0;
    } else if (t == TAB_LIBRARIES) {
        memset(g_libs, 0, sizeof(g_libs));
        g_lib_cnt = 0;
        g_lib_sel = 0;
        g_lib_scroll = 0;
    }
    poster_clear_queue();
    JfApiReq r;
    memset(&r, 0, sizeof(r));
    r.kind = JF_JOB_TAB;
    r.tab = t;
    jf_api_post_req(&r);
}

static void enter_online_home(void);
static void try_auto_login_async(int startup_fallback);

static void load_tab_data(UiTab t) {
    load_tab_data_ex(t, 1);
}

static int jf_api_poll_results(void) {
    pthread_mutex_lock(&g_api_mu);
    if (!g_api_ready) {
        pthread_mutex_unlock(&g_api_mu);
        return 0;
    }
    JfApiReq   req     = g_api_res_req;
    JfItemList items   = g_api_res_items;
    JfItemList items2  = g_api_res_items2;
    JfLibrary  libs[JF_MAX_LIBS];
    int        lib_cnt = g_api_res_lib_cnt;
    JfSession  login_sess = g_api_res_sess;
    JfItem     detail_item = g_api_res_detail;
    char       qc_code[16];
    char       qc_secret[128];
    int        qc_fallback_login = g_api_res_qc_fallback_login;
    int        qc_authed = g_api_res_qc_authed;
    int        rc      = g_api_res_rc;
    int        rc2     = g_api_res_rc2;
    char       err[128];
    snprintf(qc_code, sizeof(qc_code), "%s", g_api_res_qc_code);
    snprintf(qc_secret, sizeof(qc_secret), "%s", g_api_res_qc_secret);
    snprintf(err, sizeof(err), "%s", g_api_res_err);
    memset(&g_api_res_items, 0, sizeof(g_api_res_items));
    memset(&g_api_res_items2, 0, sizeof(g_api_res_items2));
    if (req.kind == JF_JOB_TAB && req.tab == TAB_LIBRARIES && lib_cnt > 0) {
        memcpy(libs, g_api_res_libs, sizeof(libs));
    }
    g_api_ready = 0;
    uint32_t cur_gen = g_api_gen;
    pthread_mutex_unlock(&g_api_mu);

    if (req.gen != cur_gen) {
        jf_item_list_free(&items);
        jf_item_list_free(&items2);
        return 0;
    }
    g_ui_busy_kind = JF_JOB_NONE;

    if (req.kind == JF_JOB_AUTO_LOGIN) {
        jf_item_list_free(&items);
        jf_item_list_free(&items2);
        if (rc == 0) {
            pthread_mutex_lock(&g_auth_mu);
            g_sess = login_sess;
            pthread_mutex_unlock(&g_auth_mu);
            g_login_err[0] = '\0';
            enter_online_home();
        } else {
            if (g_cfg.server_count > 1) {
                snprintf(g_login_err, sizeof(g_login_err),
                         bu_tr("%s（按 L1/R1 切换备用服务器）", "%s (L1/R1 to switch server)"),
                         err[0] ? err : "连接失败");
            } else {
                snprintf(g_login_err, sizeof(g_login_err), "%s", err[0] ? err : "连接失败");
            }
            if (req.startup_fallback && g_offline_card_cnt > 0) {
                auth_set_online(0);
                g_tab = TAB_OFFLINE;
                nav_reset(SCR_BROWSE);
                show_toast(bu_tr("未连上服务器，已进入离线模式", "Server unreachable; entered offline mode"));
            }
        }
        return 1;
    }

    if (req.kind == JF_JOB_TAB) {
        if (req.tab == TAB_RESUME) {
            jf_item_list_free(&g_resume_list);
            if (rc < 0) {
                jf_item_list_free(&items);
                if (err[0]) show_toast(err);
            } else {
                g_resume_list = items;
                apply_sort_to_items(g_resume_list.items, g_resume_list.count, g_sort_mode);
                g_tab_loaded[TAB_RESUME] = 1;
                if (g_grid_sel[TAB_RESUME] >= g_resume_list.count) {
                    g_grid_sel[TAB_RESUME] = (g_resume_list.count > 0) ? (g_resume_list.count - 1) : 0;
                }
                if (g_initial_home_fallback && g_scr == SCR_BROWSE && g_tab == TAB_RESUME) {
                    g_initial_home_fallback = 0;
                    if (g_resume_list.count == 0) {
                        g_tab = TAB_LATEST;
                        load_tab_data_ex(TAB_LATEST, 1);
                    }
                }
            }
            jf_item_list_free(&items2);
        } else if (req.tab == TAB_LATEST) {
            jf_item_list_free(&g_latest_list);
            if (rc < 0) {
                jf_item_list_free(&items);
                if (err[0]) show_toast(err);
            } else {
                g_latest_list = items;
                apply_sort_to_items(g_latest_list.items, g_latest_list.count, g_sort_mode);
                g_tab_loaded[TAB_LATEST] = 1;
                if (g_grid_sel[TAB_LATEST] >= g_latest_list.count) {
                    g_grid_sel[TAB_LATEST] = (g_latest_list.count > 0) ? (g_latest_list.count - 1) : 0;
                }
            }
            jf_item_list_free(&items2);
        } else if (req.tab == TAB_LIBRARIES) {
            jf_item_list_free(&items);
            jf_item_list_free(&items2);
            if (rc < 0) {
                if (err[0]) show_toast(err);
            } else {
                memcpy(g_libs, libs, sizeof(g_libs));
                g_lib_cnt = lib_cnt;
                g_tab_loaded[TAB_LIBRARIES] = 1;
                if (g_lib_sel >= g_lib_cnt) g_lib_sel = (g_lib_cnt > 0) ? (g_lib_cnt - 1) : 0;
                g_lib_scroll = 0;
            }
        } else {
            jf_item_list_free(&items);
            jf_item_list_free(&items2);
        }
    } else if (req.kind == JF_JOB_FOLDER) {
        jf_item_list_free(&items2);
        jf_item_list_free(&g_folder_items);
        if (rc < 0) {
            jf_item_list_free(&items);
            if (err[0]) show_toast(err);
        } else {
            g_folder_items = items;
            if (g_folder_depth > 0) {
                FolderLevel *cur = &g_folders[g_folder_depth - 1];
                if (cur->sel >= g_folder_items.count) {
                    cur->sel = (g_folder_items.count > 0) ? (g_folder_items.count - 1) : 0;
                }
                if (cur->sel < 0) cur->sel = 0;
            }
        }
    } else if (req.kind == JF_JOB_SERIES) {
        jf_item_list_free(&g_seasons);
        if (rc < 0) {
            jf_item_list_free(&items);
            jf_item_list_free(&items2);
            if (err[0]) show_toast(err);
            if (g_scr == SCR_SEASONS) nav_pop();
        } else if (items.count == 1) {
            g_cur_season = items.items[0];
            g_seasons = items;
            jf_item_list_free(&g_episodes);
            if (rc2 < 0) {
                jf_item_list_free(&items2);
                if (err[0]) show_toast(err);
                if (g_scr == SCR_SEASONS) nav_pop();
            } else {
                g_episodes = items2;
                g_ep_is_offline = 0;
                g_ep_sel = 0;
                g_ep_scroll = 0;
                if (g_scr == SCR_SEASONS) g_scr = SCR_EPISODES;
            }
        } else if (items.count > 1) {
            jf_item_list_free(&items2);
            g_seasons = items;
            g_season_sel = 0;
            g_season_scroll = 0;
        } else {
            jf_item_list_free(&items);
            jf_item_list_free(&items2);
            show_toast(bu_tr("该剧集暂无季目录", "No seasons available"));
            if (g_scr == SCR_SEASONS) nav_pop();
        }
    } else if (req.kind == JF_JOB_EPISODES) {
        jf_item_list_free(&items2);
        jf_item_list_free(&g_episodes);
        if (rc < 0) {
            jf_item_list_free(&items);
            if (err[0]) show_toast(err);
            if (g_scr == SCR_EPISODES && !g_ep_is_offline) nav_pop();
        } else {
            g_episodes = items;
            g_ep_is_offline = 0;
            g_ep_sel = 0;
            g_ep_scroll = 0;
        }
    } else if (req.kind == JF_JOB_DETAIL) {
        jf_item_list_free(&items);
        jf_item_list_free(&items2);
        if (rc == 0 && g_scr == SCR_DETAIL && detail_item.id[0] &&
            strcmp(g_detail_item.id, detail_item.id) == 0) {
            g_detail_item = detail_item;
            g_detail_audio_pos = 0;
            int def_a = jf_pick_default_audio(&g_detail_item);
            for (int i = 0; i < g_detail_item.audio_count; i++) {
                if (g_detail_item.audios[i].index == def_a) { g_detail_audio_pos = i; break; }
            }
            g_detail_sub_pos = -1;
            int def_s = jf_pick_default_sub(&g_detail_item, g_cfg.sub_lang);
            for (int i = 0; i < g_detail_item.sub_count; i++) {
                if (g_detail_item.subs[i].index == def_s) { g_detail_sub_pos = i; break; }
            }
        }
    } else if (req.kind == JF_JOB_QC_INIT) {
        jf_item_list_free(&items);
        jf_item_list_free(&items2);
        if (rc < 0) {
            snprintf(g_login_err, sizeof(g_login_err), "%s", err[0] ? err : "Quick Connect error");
        } else if (qc_fallback_login) {
            pthread_mutex_lock(&g_auth_mu);
            g_sess = login_sess;
            pthread_mutex_unlock(&g_auth_mu);
            try_auto_login_async(0);
        } else {
            pthread_mutex_lock(&g_auth_mu);
            g_sess = login_sess;
            pthread_mutex_unlock(&g_auth_mu);
            snprintf(g_qc_code, sizeof(g_qc_code), "%s", qc_code);
            snprintf(g_qc_secret, sizeof(g_qc_secret), "%s", qc_secret);
            g_qc_last_poll = bp_now_ms();
        }
    } else if (req.kind == JF_JOB_QC_POLL) {
        jf_item_list_free(&items);
        jf_item_list_free(&items2);
        if (rc < 0) {
            snprintf(g_login_err, sizeof(g_login_err), "%s", err[0] ? err : "Quick Connect error");
            g_qc_code[0] = '\0';
            g_qc_secret[0] = '\0';
        } else if (qc_authed) {
            pthread_mutex_lock(&g_auth_mu);
            g_sess = login_sess;
            pthread_mutex_unlock(&g_auth_mu);
            enter_online_home();
            show_toast_tone(bu_tr("Quick Connect 登录成功", "Quick Connect signed in"), BU_TOAST_OK);
        }
    } else {
        jf_item_list_free(&items);
        jf_item_list_free(&items2);
    }
    return 1;
}

static void on_sort_changed(int show_msg) {
    settings_save();
    if (g_scr == SCR_FOLDER && g_folder_depth > 0) {
        g_folders[g_folder_depth - 1].page = 0;
        g_folders[g_folder_depth - 1].sel = 0;
        load_current_folder();
    } else if (g_scr == SCR_BROWSE) {
        if (g_sort_mode == JF_SORT_DATE_ADDED) {
            load_tab_data(g_tab);
        } else if (g_tab == TAB_RESUME) {
            apply_sort_to_items(g_resume_list.items, g_resume_list.count, g_sort_mode);
            g_grid_sel[TAB_RESUME] = 0;
        } else if (g_tab == TAB_LATEST) {
            apply_sort_to_items(g_latest_list.items, g_latest_list.count, g_sort_mode);
            g_grid_sel[TAB_LATEST] = 0;
        } else if (g_tab == TAB_OFFLINE) {
            sort_offline_cards();
            g_grid_sel[TAB_OFFLINE] = 0;
        }
    }
    if (show_msg) {
        char m[64];
        snprintf(m, sizeof(m), "排序: %s", jf_sort_label(g_sort_mode));
        show_toast(m);
    }
}

static void enter_online_home(void) {
    JfConfig cfg;
    JfSession sess;
    auth_set_online(1);
    poster_clear_failed();
    auth_snapshot(&cfg, &sess, NULL);
    g_qc_code[0] = '\0';
    g_qc_secret[0] = '\0';
    dl_update_session(&cfg, &sess);
    int synced = dl_sync_pending_progress(&cfg, &sess);
    if (synced > 0) show_toast("已同步离线观看进度");
    memset(g_tab_loaded, 0, sizeof(g_tab_loaded));
    g_initial_home_fallback = 1;
    g_tab = TAB_RESUME;
    nav_reset(SCR_BROWSE);
    load_tab_data_ex(TAB_RESUME, 1);
}

static void try_auto_login_async(int startup_fallback) {
    g_login_err[0] = '\0';
    JfApiReq r;
    memset(&r, 0, sizeof(r));
    r.kind = JF_JOB_AUTO_LOGIN;
    r.startup_fallback = startup_fallback ? 1 : 0;
    jf_api_post_req(&r);
}

static void load_detail_item(const JfItem *src, int from_eps, int ep_idx) {
    g_detail_item = *src;
    g_detail_audio_pos = 0;
    int def_a = jf_pick_default_audio(&g_detail_item);
    for (int i = 0; i < g_detail_item.audio_count; i++) {
        if (g_detail_item.audios[i].index == def_a) { g_detail_audio_pos = i; break; }
    }
    g_detail_sub_pos = -1;
    int def_s = jf_pick_default_sub(&g_detail_item, g_cfg.sub_lang);
    for (int i = 0; i < g_detail_item.sub_count; i++) {
        if (g_detail_item.subs[i].index == def_s) { g_detail_sub_pos = i; break; }
    }
    g_detail_quality = g_cfg.quality;
    g_detail_row = 0;
    g_play_from_eps = from_eps;
    g_play_ep_idx = ep_idx;
    if (g_online && src->audio_count == 0 && !src->overview[0] && src->id[0]) {
        JfApiReq r;
        memset(&r, 0, sizeof(r));
        r.kind = JF_JOB_DETAIL;
        snprintf(r.item_id, sizeof(r.item_id), "%s", src->id);
        jf_api_post_req(&r);
    }
}

static void open_detail_for(const JfItem *src, int from_eps, int ep_idx) {
    load_detail_item(src, from_eps, ep_idx);
    nav_push(SCR_DETAIL);
}

static void open_series(const JfItem *series) {
    if (!series || !series->id[0]) return;
    g_cur_series = *series;
    jf_item_list_free(&g_seasons);
    g_season_sel = 0;
    g_season_scroll = 0;
    poster_clear_queue();
    nav_push(SCR_SEASONS);
    JfApiReq r;
    memset(&r, 0, sizeof(r));
    r.kind = JF_JOB_SERIES;
    snprintf(r.series_id, sizeof(r.series_id), "%s", series->id);
    jf_api_post_req(&r);
}

/* ---------------- Playback Control ---------------- */
static int start_video_at(double pos_sec) {
    char source[1536];
    char local_path[512];
    int mw = 960, mh = 540, dw = 960, dh = 540, fps = 24;
    jf_quality_params(g_play_quality, &mw, &mh, &dw, &dh, NULL, &fps);
    int exact_scale = 0;
    if (g_play_item.video_dar > 0.3 && g_play_item.video_dar < 5.0) {
        double dar = g_play_item.video_dar;
        double budget = (double)dw * (double)dh;
        double tw = sqrt(budget * dar);
        double th = tw / dar;
        if (tw > (double)mw) { tw = (double)mw; th = tw / dar; }
        if (th > (double)mh) { th = (double)mh; tw = th * dar; }
        dw = ((int)(tw + 0.5)) & ~1;
        dh = ((int)(th + 0.5)) & ~1;
        if (dw < 160) dw = 160;
        if (dh < 120) dh = 120;
        exact_scale = 1;
    }

    if (pos_sec < 0.0) pos_sec = 0.0;
    if (g_play_item.duration_sec > 5.0 && pos_sec > g_play_item.duration_sec - 2.0) {
        pos_sec = 0.0;
    }

    int is_http = 0;
    int client_seek = 0;
    double seek_sec = 0.0;
    double actual_start = pos_sec;
    int new_is_local = 0;
    char new_psid[64] = "";
    char new_hls[128] = "";

    if (dl_get_local_video_path(g_play_item.id, local_path, sizeof(local_path)) == 0) {
        new_is_local = 1;
        snprintf(source, sizeof(source), "%s", local_path);
        client_seek = (pos_sec > 1.0);
        seek_sec = pos_sec;
    } else {
        JfConfig cfg;
        JfSession sess;
        int online = 0;
        auth_snapshot(&cfg, &sess, &online);
        if (!online) {
            show_toast("离线模式下无本地缓存");
            return -1;
        }
        snprintf(new_psid, sizeof(new_psid),
                 "jfb-%lx-%u", (unsigned long)time(NULL), ++g_ps_seq);

        if (g_play_quality == JF_QUAL_DIRECT) {
            jf_build_stream_url(&cfg, &sess, &g_play_item,
                                g_play_audio_idx, g_play_sub_idx, g_play_quality,
                                pos_sec, new_psid, source, sizeof(source));
            is_http = 1;
            client_seek = (pos_sec > 1.0);
            seek_sec = pos_sec;
        } else {
            char m3u8_url[1536];
            char err[128] = "";
            double rem_sec = 0.0;
            jf_build_stream_url(&cfg, &sess, &g_play_item,
                                g_play_audio_idx, g_play_sub_idx, g_play_quality,
                                pos_sec, new_psid, m3u8_url, sizeof(m3u8_url));
            snprintf(new_hls, sizeof(new_hls), "/tmp/jf_hls_%ld_%u.m3u8",
                     (long)getpid(), g_ps_seq);
            if (jf_prepare_hls_playlist(m3u8_url, pos_sec, new_hls,
                                        &rem_sec, err, sizeof(err)) < 0) {
                remove(new_hls);
                show_toast(err[0] ? err : "无法加载视频流");
                return -1;
            }
            snprintf(source, sizeof(source), "%s", new_hls);
            is_http = 0;
            client_seek = (rem_sec > 0.25);
            seek_sec = client_seek ? rem_sec : 0.0;
            actual_start = client_seek ? pos_sec : (pos_sec - rem_sec);
            if (actual_start < 0.0) actual_start = 0.0;
        }
    }

    char old_psid[64];
    char old_hls[128];
    int old_is_local = g_play_is_local;
    snprintf(old_psid, sizeof(old_psid), "%s", g_play_session_id);
    snprintf(old_hls, sizeof(old_hls), "%s", g_hls_path);

    (void)bi_player_preempt_others(BI_PLAYER_NONE);

    VPlayerStartParams vp_params;
    memset(&vp_params, 0, sizeof(vp_params));
    vp_params.audio_map_idx = -1;
    if (new_is_local || g_play_quality == JF_QUAL_DIRECT) {
        for (int i = 0; i < g_play_item.audio_count; i++) {
            if (g_play_item.audios[i].index == g_play_audio_idx) {
                vp_params.audio_map_idx = i;
                break;
            }
        }
    }
    int use_hw_selected = 0;
    if (!g_play_force_sw && !g_app_cfg.hw_decode) {
        int is_hls = (!new_is_local && g_play_quality != JF_QUAL_DIRECT);
        CedarVideoMeta meta = {
            .codec = g_play_item.video_codec,
            .profile = g_play_item.video_profile,
            .pix_fmt = g_play_item.video_pix_fmt,
            .video_range = g_play_item.video_range,
            .bit_depth = g_play_item.video_bit_depth,
            .width = is_hls ? dw : (g_play_item.video_w > 0 ? g_play_item.video_w : dw),
            .height = is_hls ? dh : (g_play_item.video_h > 0 ? g_play_item.video_h : dh)
        };
        CedarPolicy pol;
        cedar_select_policy(&meta, is_hls, g_app_cfg.hw_decode, cedar_hw_available(), &pol);
        fprintf(stderr, "[jellyfin] dec policy: use_hw=%d codec=%d sd=%d (%s)\n",
                pol.use_hw, pol.codec_id, pol.scale_ratio, pol.reason);
        if (pol.use_hw) {
            use_hw_selected = 1;
            vp_params.hw_codec = pol.codec_id;
            vp_params.src_w = meta.width;
            vp_params.src_h = meta.height;
            vp_params.scale_ratio = pol.scale_ratio;
            int rf = (int)(g_play_item.video_fps + 0.5);
            if (rf >= 10 && rf <= 60) {
                fps = rf;
            }
        }
    }

    if (vplayer_start_ex(source, is_http, client_seek,
                         dw, dh, fps, exact_scale, actual_start, seek_sec,
                         g_play_item.duration_sec, &vp_params) < 0) {
        if (new_hls[0]) remove(new_hls);
        if (new_psid[0]) stop_encoding_async(new_psid);
        if (!old_is_local && old_psid[0]) stop_encoding_async(old_psid);
        if (old_hls[0]) remove(old_hls);
        g_play_session_id[0] = '\0';
        g_hls_path[0] = '\0';
        show_toast("无法启动播放器 (缺少 ffmpeg)");
        if (g_scr == SCR_PLAYER) nav_pop();
        return -1;
    }

    if (!old_is_local && old_psid[0]) stop_encoding_async(old_psid);
    if (old_hls[0] && strcmp(old_hls, new_hls) != 0) remove(old_hls);

    g_play_is_local = new_is_local;
    snprintf(g_play_session_id, sizeof(g_play_session_id), "%s", new_psid);
    snprintf(g_hls_path, sizeof(g_hls_path), "%s", new_hls);
    g_play_base_sec = actual_start;
    g_osd_until = bp_now_ms() + 3500;
    g_last_rep_tick = bp_now_ms();
    g_seek_pending = 0;
    g_next_countdown = 0;
    close_all_menus();
    if (g_scr != SCR_PLAYER) nav_push(SCR_PLAYER);
    if (!new_is_local && g_play_quality == JF_QUAL_DIRECT) {
        char warn[160];
        if (!use_hw_selected && g_play_item.video_w >= 1280) {
            snprintf(warn, sizeof(warn),
                     bu_tr("原画(%s %dbit)无硬解，建议切 720p 转码",
                           "DirectPlay (%s %dbit) has no HW decode; try 720p"),
                     g_play_item.video_codec[0] ? g_play_item.video_codec : "SW",
                     g_play_item.video_bit_depth > 0 ? g_play_item.video_bit_depth : 8);
            show_toast_tone(warn, BU_TOAST_WARN);
        } else if (g_play_item.bitrate > 22000000) {
            int mbps = (g_play_item.bitrate + 500000) / 1000000;
            snprintf(warn, sizeof(warn),
                     bu_tr("原画码率 %dM 超出 2.4G Wi-Fi，建议切 720p 转码",
                           "DirectPlay %d Mbps exceeds 2.4G Wi-Fi; try 720p"),
                     mbps);
            show_toast_tone(warn, BU_TOAST_WARN);
        }
    }
    report_async("start", &g_play_item, actual_start, 0, g_play_quality == JF_QUAL_DIRECT, g_play_session_id);
    return 0;
}

static int launch_detail_playback(void) {
    g_play_item = g_detail_item;
    g_play_force_sw = 0;
    g_play_audio_idx = (g_detail_audio_pos >= 0 && g_detail_audio_pos < g_detail_item.audio_count)
                       ? g_detail_item.audios[g_detail_audio_pos].index : -1;
    g_play_sub_idx = (g_detail_sub_pos >= 0 && g_detail_sub_pos < g_detail_item.sub_count)
                     ? g_detail_item.subs[g_detail_sub_pos].index : -1;
    g_play_quality = g_detail_quality;
    double resume = (g_detail_item.resume_sec > 5.0 &&
                     (g_detail_item.duration_sec <= 0.0 || g_detail_item.resume_sec < g_detail_item.duration_sec - 15.0))
                    ? g_detail_item.resume_sec : 0.0;
    return start_video_at(resume);
}

static void finish_current_playback(void) {
    VPlayerState vp;
    vplayer_get_state(&vp);
    double pos = vp.position_sec;
    int finished = !vp.has_error &&
                   ((vp.duration_sec > 10.0) ? (pos >= vp.duration_sec - 15.0) : vp.ended);
    vplayer_stop();
    if (g_hls_path[0]) {
        remove(g_hls_path);
        g_hls_path[0] = '\0';
    }
    g_seek_pending = 0;
    g_next_countdown = 0;
    close_all_menus();

    if (g_play_item.id[0]) {
        g_detail_item.resume_sec = finished ? 0.0 : pos;
        if (finished) g_detail_item.played = 1;
        if (g_play_from_eps && g_play_ep_idx >= 0 && g_play_ep_idx < g_episodes.count &&
            strcmp(g_episodes.items[g_play_ep_idx].id, g_play_item.id) == 0) {
            g_episodes.items[g_play_ep_idx].resume_sec = g_detail_item.resume_sec;
            if (finished) g_episodes.items[g_play_ep_idx].played = 1;
        }
        if (g_play_is_local) {
            dl_update_local_pos(g_play_item.id, finished ? 0.0 : pos, finished ? 1 : -1);
        }
        if (g_online) {
            report_async("stopped", &g_play_item, pos, 1,
                         g_play_quality == JF_QUAL_DIRECT, g_play_session_id);
            if (!g_play_is_local && g_play_session_id[0]) {
                stop_encoding_async(g_play_session_id);
            }
            if (finished) set_played_async(g_play_item.id, 1);
        }
    }
    g_play_session_id[0] = '\0';
}

static void stop_video_and_exit(int to_episodes) {
    finish_current_playback();
    nav_pop();
    if (to_episodes && g_play_from_eps && g_scr == SCR_DETAIL) {
        nav_pop();
    }
}

static void switch_episode_offset(int delta) {
    if (!g_play_from_eps || g_episodes.count <= 0) return;
    int ni = g_play_ep_idx + delta;
    if (ni < 0 || ni >= g_episodes.count) {
        show_toast(delta > 0 ? "已是最后一集" : "已是第一集");
        return;
    }
    finish_current_playback();
    g_ep_sel = ni;
    load_detail_item(&g_episodes.items[ni], 1, ni);
    if (launch_detail_playback() < 0 && g_scr == SCR_PLAYER) {
        nav_pop();
    }
}

/* ---------------- Drawing, Menus & R1 Submenus ---------------- */
static volatile sig_atomic_t g_sig_quit = 0;
static uint32_t g_last_theme_poll_ms = 0;
static uint32_t g_last_route_poll_ms = 0;

static char g_eq_choice_labels[BI_EQ_MAX_PRESETS][64];
static char g_bt_codec_labels[BI_BT_CODEC_PRESET_COUNT][48];
static char g_bt_paired_labels[BI_BT_MAX_PAIRED][96];

static int jf_topbar_h(void) {
    const BuTheme *th = app_theme();
    return (th && th->layout.topbar_h > 0) ? th->layout.topbar_h : 64;
}

static int jf_botbar_h(void) {
    const BuTheme *th = app_theme();
    return (th && th->layout.bottombar_h > 0) ? th->layout.bottombar_h : 48;
}

static void jf_text_box(BuFontSlot slot, const char *txt, int x, int y, int w, int h,
                        BuTextAlign align, BuColor col) {
    bu_draw_text_vcenter(slot, txt ? txt : "", x, y, h, w, align, col);
}

static void launch_settings_ui(const char *page) {
    char launch_path[256];
    if (!bi_settings_ui_available() ||
        bi_settings_ui_launch_path(launch_path, sizeof(launch_path)) != 0) {
        show_toast_tone(bu_tr("未找到 SettingsUI", "SettingsUI not found"), BU_TOAST_WARN);
        return;
    }

    bi_splash_cover(bu_tr("设", "S"), bu_tr("系统设置", "System Settings"), BI_SPLASH_HOLD_APP);
    int was_playing = (g_scr == SCR_PLAYER);
    int was_paused = 0;
    if (was_playing) {
        VPlayerState vp;
        vplayer_get_state(&vp);
        was_paused = vp.paused;
        if (!was_paused) vplayer_set_paused(1);
        vplayer_suspend_audio();
    }
    vplayer_gfx_reset();

    close_all_menus();
    poster_clear_all();
    bu_gfx_shutdown();
    bp_led_release_owner("jellyfin");
    bp_fg_leave();

    char page_arg[64] = "";
    if (page && page[0]) {
        snprintf(page_arg, sizeof(page_arg), "--page=%s", page);
    }

    pid_t pid = fork();
    if (pid == 0) {
        for (int fd = 3; fd < 256; fd++) close(fd);
        if (page_arg[0]) {
            execl("/bin/sh", "sh", launch_path, page_arg, (char *)NULL);
        } else {
            execl("/bin/sh", "sh", launch_path, (char *)NULL);
        }
        _exit(127);
    }
    if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }

    bp_fg_enter();
    bp_js0_drain();
    if (bu_gfx_init("Jellyfin") < 0) {
        g_sig_quit = 1;
        return;
    }
    bp_led_claim_owner("jellyfin", 30);
    bu_theme_reload_if_changed();
    bu_lang_reload();
    g_dark_theme_ok = (bu_theme_load_skin("hifi-dark", &g_dark_theme) == 0);
    if (!g_dark_theme_ok) {
        bu_theme_init_default(&g_dark_theme);
        g_dark_theme_ok = 1;
    }
    poll_ipc_telemetry();

    if (was_playing) {
        VPlayerState vp;
        vplayer_get_state(&vp);
        double cur_pos = vp.position_sec;
        int rc = vplayer_reopen_audio();
        if (rc > 0) {
            start_video_at(cur_pos);
            if (was_paused) vplayer_set_paused(1);
        } else if (!was_paused) {
            vplayer_set_paused(0);
        }
    }
    g_last_theme_poll_ms = 0;
    g_last_route_poll_ms = 0;
}

static void open_global_menu(void);
static void open_player_menu(void);

/* The CPU preset and screen-off eco live in powertuner_daemon (power.conf); this process's own
 * bp_*_get_*() start at Stock Auto / off and only matter when no daemon is running. */
static void current_power_modes(BpTunePreset *tune, BpEcoMode *eco) {
    int t = (int)bp_tune_get_preset();
    int e = (int)bp_eco_get_mode();
    (void)bi_powertuner_state_read(&t, &e);
    if (t < 0 || t > BP_TUNE_CUSTOM) t = BP_TUNE_STOCK;
    if (e < 0 || e >= BP_ECO_COUNT) e = BP_ECO_OFF;
    if (tune) *tune = (BpTunePreset)t;
    if (eco) *eco = (BpEcoMode)e;
}

static const char *current_tune_name(void) {
    BpTunePreset tune;
    current_power_modes(&tune, NULL);
    return bp_tune_preset_name(tune);
}

static void open_sub_menu(MenuKind kind, MenuKind parent) {
    poll_ipc_telemetry();
    g_menu_parent = parent;
    g_menu_kind = kind;

    if (kind == MENU_SUB_EQ) {
        bu_menu_init(&g_menu, bu_tr("均衡器设置 (EQ)", "Equalizer (EQ)"));
        BiEqTarget tgt = bi_common_eq_active_target();
        int eq_on = 0;
        char pid[32] = "", pname[64] = "";
        int is_zh = (bu_lang_get() == BU_LANG_ZH);
        bi_common_eq_get_summary(tgt, &eq_on, pid, sizeof(pid), pname, sizeof(pname), is_zh);
        const char *tgt_name = (tgt == BI_EQ_TGT_USB) ? "USB DAC"
                             : (tgt == BI_EQ_TGT_BT ? bu_tr("蓝牙", "Bluetooth")
                                                    : bu_tr("本机", "Builtin"));
        if (bu_menu_add_item(&g_menu, 0, 0, bu_tr("当前音频目标", "Active Target"), tgt_name) == 0 &&
            g_menu.count > 0) {
            g_menu.items[g_menu.count - 1].disabled = 1;
        }

        const char *on_off[2] = { bu_tr("关闭", "Off"), bu_tr("开启", "On") };
        bu_menu_add_choice(&g_menu, MI_EQ_TOGGLE, 0, bu_tr("均衡器开关", "EQ Enabled"),
                           on_off, 2, eq_on ? 1 : 0);

        g_eq_preset_cnt = bi_common_eq_list_presets(g_eq_presets, BI_EQ_MAX_PRESETS, is_zh);
        const char *ptrs[BI_EQ_MAX_PRESETS];
        int p_idx = 0;
        for (int i = 0; i < g_eq_preset_cnt && i < BU_MAX_MENU_CHOICES; i++) {
            const char *nm = is_zh ? g_eq_presets[i].name_zh : g_eq_presets[i].name_en;
            snprintf(g_eq_choice_labels[i], sizeof(g_eq_choice_labels[i]), "%s",
                     (nm && nm[0]) ? nm : g_eq_presets[i].id);
            ptrs[i] = g_eq_choice_labels[i];
            if (pid[0] && strcmp(g_eq_presets[i].id, pid) == 0) p_idx = i;
        }
        int p_n = (g_eq_preset_cnt > BU_MAX_MENU_CHOICES) ? BU_MAX_MENU_CHOICES : g_eq_preset_cnt;
        if (p_n > 0) {
            bu_menu_add_choice(&g_menu, MI_EQ_PRESET, 1, bu_tr("EQ 预设", "EQ Preset"),
                               ptrs, p_n, p_idx);
        }
        bu_menu_add_item(&g_menu, MI_EQ_SETTINGS_UI, 1,
                         bu_tr("打开 SettingsUI 均衡器", "Open SettingsUI EQ"), ">");
        g_menu.selected = (g_menu.count > 1) ? 1 : 0;
    } else if (kind == MENU_SUB_BT) {
        bu_menu_init(&g_menu, bu_tr("蓝牙音频", "Bluetooth Audio"));
        bu_menu_add_item(&g_menu, MI_BT_CONN_TOGGLE, 0,
                         g_bt_st.connected ? bu_tr("断开当前蓝牙", "Disconnect BT")
                                           : bu_tr("连接蓝牙设备", "Connect BT"),
                         g_bt_st.connected ? g_bt_st.dev_name : bu_tr("未连接", "Disconnected"));

        g_bt_codec_cnt = bi_common_bt_codec_presets(g_bt_codecs, BI_BT_CODEC_PRESET_COUNT);
        const char *cptrs[BI_BT_CODEC_PRESET_COUNT];
        int c_idx = 0;
        int is_zh = (bu_lang_get() == BU_LANG_ZH);
        for (int i = 0; i < g_bt_codec_cnt && i < BU_MAX_MENU_CHOICES; i++) {
            const char *lbl = is_zh ? g_bt_codecs[i].label_zh : g_bt_codecs[i].label_en;
            snprintf(g_bt_codec_labels[i], sizeof(g_bt_codec_labels[i]), "%s",
                     (lbl && lbl[0]) ? lbl : g_bt_codecs[i].token);
            cptrs[i] = g_bt_codec_labels[i];
            if (g_bt_st.active_codec[0] &&
                strcasecmp(g_bt_st.active_codec, g_bt_codecs[i].token) == 0) {
                c_idx = i;
            }
        }
        if (g_bt_codec_cnt > 0) {
            bu_menu_add_choice(&g_menu, MI_BT_CODEC, 0, bu_tr("编码预设", "BT Codec"),
                               cptrs, g_bt_codec_cnt, c_idx);
        }
        bu_menu_add_item(&g_menu, MI_BT_SETTINGS_UI, 0,
                         bu_tr("打开 SettingsUI 蓝牙", "Open SettingsUI BT"), ">");

        for (int i = 0; i < g_bt_st.paired_count && i < BI_BT_MAX_PAIRED; i++) {
            snprintf(g_bt_paired_labels[i], sizeof(g_bt_paired_labels[i]), "%s",
                     g_bt_st.paired[i].name[0] ? g_bt_st.paired[i].name : g_bt_st.paired[i].mac);
            bu_menu_add_item(&g_menu, MI_BT_PAIRED_BASE + i, 1,
                             g_bt_paired_labels[i],
                             g_bt_st.paired[i].connected ? bu_tr("已连接", "Active") : "");
        }
        if (g_bt_st.paired_count == 0) {
            if (bu_menu_add_item(&g_menu, 0, 1, bu_tr("无已配对设备", "No Paired Devices"), "") == 0 &&
                g_menu.count > 0) {
                g_menu.items[g_menu.count - 1].disabled = 1;
            }
        }
    } else if (kind == MENU_SUB_ROUTE) {
        bu_menu_init(&g_menu, bu_tr("音频路由 / DAC", "Audio Route / DAC"));
        const char *r_choices[4] = {
            bu_tr("自动路由", "Auto"),
            bu_tr("本机扬声器", "Builtin"),
            bu_tr("蓝牙音频", "Bluetooth"),
            "USB DAC"
        };
        int r_idx = 0;
        if (g_route_st.manual_override) {
            if (g_route_st.manual_route == BI_ROUTE_BUILTIN) r_idx = 1;
            else if (g_route_st.manual_route == BI_ROUTE_BT) r_idx = 2;
            else if (g_route_st.manual_route == BI_ROUTE_USB) r_idx = 3;
        }
        bu_menu_add_choice(&g_menu, MI_ROUTE_MODE, 0, bu_tr("输出路由", "Output Route"),
                           r_choices, 4, r_idx);
        char avd[32];
        fmt_av_delay(vplayer_get_audio_delay_ms(), avd, sizeof(avd));
        bu_menu_add_item(&g_menu, MI_AV_DELAY, 0, bu_tr("音画同步延迟", "A/V Sync Delay"), avd);

        if (bu_menu_add_item(&g_menu, 0, 1, bu_tr("当前生效链路", "Effective Sink"),
                             route_short_label()) == 0 && g_menu.count > 0) {
            g_menu.items[g_menu.count - 1].disabled = 1;
        }
        if (g_usb_st.connected) {
            if (bu_menu_add_item(&g_menu, 0, 1, "USB DAC",
                                 g_usb_st.card_name[0] ? g_usb_st.card_name : "UAC2") == 0 &&
                g_menu.count > 0) {
                g_menu.items[g_menu.count - 1].disabled = 1;
            }
        }
        bu_menu_add_item(&g_menu, MI_ROUTE_SETTINGS_UI, 1,
                         bu_tr("打开 SettingsUI 音频", "Open SettingsUI Audio"), ">");
    } else if (kind == MENU_SUB_POWER) {
        bu_menu_init(&g_menu, bu_tr("电源与性能", "Power & Performance"));
        BpTunePreset cur_tune;
        BpEcoMode cur_eco;
        current_power_modes(&cur_tune, &cur_eco);
        /* "Custom" (tuned by hand in SettingsUI) is listed only while it is the live state */
        const char *tune_opts[BP_TUNE_COUNT + 1];
        for (int i = 0; i <= BP_TUNE_CUSTOM; i++) tune_opts[i] = bp_tune_preset_name((BpTunePreset)i);
        bu_menu_add_choice(&g_menu, MI_PWR_TUNE, 0, bu_tr("性能预设", "CPU Tune"), tune_opts,
                           cur_tune == BP_TUNE_CUSTOM ? BP_TUNE_COUNT + 1 : BP_TUNE_COUNT, (int)cur_tune);

        const char *eco_opts[BP_ECO_COUNT];
        for (int i = 0; i < BP_ECO_COUNT; i++) eco_opts[i] = bp_eco_mode_name((BpEcoMode)i);
        bu_menu_add_choice(&g_menu, MI_PWR_ECO, 0, bu_tr("息屏省电", "Screen-Off Eco"),
                           eco_opts, BP_ECO_COUNT, (int)cur_eco);

        const char *dim_opts[2] = { bu_tr("关闭", "Off"), bu_tr("开启", "On") };
        bu_menu_add_choice(&g_menu, MI_PWR_DIM, 1, bu_tr("夜间遮罩", "Night Dim"),
                           dim_opts, 2, bp_dim_is_active() ? 1 : 0);
        bu_menu_add_item(&g_menu, MI_PWR_SETTINGS_UI, 1,
                         bu_tr("打开 SettingsUI 电源", "Open SettingsUI Power"), ">");
    } else if (kind == MENU_SUB_CACHE) {
        bu_menu_init(&g_menu, bu_tr("缓存与存储管理", "Cache & Storage"));
        JfConfig cfg;
        auth_snapshot(&cfg, NULL, NULL);
        JfCacheStats cs;
        jf_cache_scan_stats("cache/posters", cfg.download_dir, &cs);
        DlStats ds;
        dl_get_stats(&ds);
        int dl_busy = (ds.active_jobs > 0 || ds.queued_jobs > 0);

        static char s_pbuf[64], s_obuf[64], s_tbuf[64], s_free[64];
        char sz1[32], sz2[32], sz3[32], szf[32];
        jf_cache_fmt_size(cs.poster_bytes, sz1, sizeof(sz1));
        jf_cache_fmt_size(cs.offline_bytes, sz2, sizeof(sz2));
        jf_cache_fmt_size(cs.temp_bytes, sz3, sizeof(sz3));
        jf_cache_fmt_size(ds.free_bytes, szf, sizeof(szf));
        snprintf(s_pbuf, sizeof(s_pbuf), "%s (%d)", sz1, cs.poster_files);
        snprintf(s_obuf, sizeof(s_obuf), "%s (%d)", sz2, cs.offline_files);
        snprintf(s_tbuf, sizeof(s_tbuf), "%s (%d)", sz3, cs.temp_files);
        snprintf(s_free, sizeof(s_free), "%s", szf);

        if (bu_menu_add_item(&g_menu, 0, 0, bu_tr("海报缓存", "Poster Cache"), s_pbuf) == 0 && g_menu.count > 0)
            g_menu.items[g_menu.count - 1].disabled = 1;
        if (bu_menu_add_item(&g_menu, 0, 0, bu_tr("离线视频", "Offline Videos"), s_obuf) == 0 && g_menu.count > 0)
            g_menu.items[g_menu.count - 1].disabled = 1;
        if (bu_menu_add_item(&g_menu, 0, 0, bu_tr("临时/残留文件", "Temp Files"), s_tbuf) == 0 && g_menu.count > 0)
            g_menu.items[g_menu.count - 1].disabled = 1;
        if (bu_menu_add_item(&g_menu, 0, 0, bu_tr("存储卡剩余", "Free Space"), s_free) == 0 && g_menu.count > 0)
            g_menu.items[g_menu.count - 1].disabled = 1;

        bu_menu_add_item(&g_menu, MI_CACHE_CLEAR_POSTERS, 1,
                         bu_tr("清空海报缓存", "Clear Poster Cache"), sz1);
        bu_menu_add_item(&g_menu, MI_CACHE_CLEAR_TEMPS, 1,
                         bu_tr("清理临时/残留文件", "Clear Temp Files"),
                         dl_busy ? bu_tr("下载中", "Busy") : sz3);
        if (dl_busy && g_menu.count > 0)
            g_menu.items[g_menu.count - 1].disabled = 1;
        if (g_menu.count > 4) g_menu.selected = 4;
    }
    g_menu.open = 1;
}

static void open_global_menu(void) {
    refresh_shader_list();
    poll_ipc_telemetry();
    g_menu_kind = MENU_GLOBAL;
    g_menu_parent = MENU_NONE;
    bu_menu_init(&g_menu, bu_tr("Jellyfin 系统菜单", "Jellyfin System Menu"));

    /* Left column (col 0): Top = Return to Desktop, Middle = Playback/UI, Bottom = Exit App */
    bu_menu_add_item(&g_menu, MI_RETURN_DESKTOP, 0, bu_tr("返回桌面", "Return to Desktop"), "");

    const char *sort_opts[JF_SORT_COUNT];
    for (int i = 0; i < JF_SORT_COUNT; i++) sort_opts[i] = jf_sort_label(i);
    bu_menu_add_choice(&g_menu, MI_SORT, 0, bu_tr("排序方式", "Sort Order"),
                       sort_opts, JF_SORT_COUNT, g_sort_mode);

    const char *qual_opts[JF_QUAL_COUNT];
    for (int i = 0; i < JF_QUAL_COUNT; i++) qual_opts[i] = jf_quality_label(i);
    bu_menu_add_choice(&g_menu, MI_QUALITY, 0, bu_tr("默认画质", "Default Quality"),
                       qual_opts, JF_QUAL_COUNT, g_cfg.quality);

    const char *scale_opts[VP_SCALE_COUNT];
    for (int i = 0; i < VP_SCALE_COUNT; i++) scale_opts[i] = vplayer_scale_mode_label(i);
    bu_menu_add_choice(&g_menu, MI_SCALE, 0, bu_tr("画面缩放", "Aspect Scale"),
                       scale_opts, VP_SCALE_COUNT, g_scale_mode);

    if (g_shader_cnt > 0 && g_shader_cnt <= BU_MAX_MENU_CHOICES) {
        const char *sh_opts[BU_MAX_MENU_CHOICES];
        for (int i = 0; i < g_shader_cnt; i++) sh_opts[i] = g_shaders[i].name;
        bu_menu_add_choice(&g_menu, MI_SHADER, 0, bu_tr("画面滤镜", "Video Shader"),
                           sh_opts, g_shader_cnt, g_shader_idx);
    } else {
        const char *sh_name = (g_shader_cnt > 0 && g_shader_idx >= 0 && g_shader_idx < g_shader_cnt)
                              ? g_shaders[g_shader_idx].name : bu_tr("关闭", "Off");
        bu_menu_add_item(&g_menu, MI_SHADER, 0, bu_tr("画面滤镜", "Video Shader"), sh_name);
    }

    const char *dl_opts[2] = { bu_tr("转码含字幕", "Transcode+Sub"), bu_tr("原画直下", "Direct File") };
    bu_menu_add_choice(&g_menu, MI_DL_MODE, 0, bu_tr("下载模式", "Download Mode"),
                       dl_opts, 2, g_cfg.download_mode == JF_DL_DIRECT ? 1 : 0);

    const char *hw_opts[2] = { bu_tr("自动 (Cedar)", "Auto (Cedar)"), bu_tr("仅软解", "SW Only") };
    bu_menu_add_choice(&g_menu, MI_HW_DECODE, 0, bu_tr("硬件解码", "HW Decode"),
                       hw_opts, 2, g_app_cfg.hw_decode == 1 ? 1 : 0);

    char avd[32];
    fmt_av_delay(vplayer_get_audio_delay_ms(), avd, sizeof(avd));
    bu_menu_add_item(&g_menu, MI_AV_DELAY, 0, bu_tr("音画同步延迟", "A/V Sync Delay"), avd);

    const char *theme_opts[2] = { bu_tr("跟随系统", "Follow System"), bu_tr("暗色覆盖", "Dark Override") };
    bu_menu_add_choice(&g_menu, MI_THEME, 0, bu_tr("界面主题", "UI Theme"),
                       theme_opts, 2, g_app_cfg.theme_override ? 1 : 0);

    bu_menu_add_item(&g_menu, MI_EXIT_APP, 0, bu_tr("退出 Jellyfin", "Exit Jellyfin"), "");

    /* Right column (col 1): Audio / BT / Route / Power / Lang / Page Actions */
    bu_menu_add_item(&g_menu, MI_EQ_SUB, 1, bu_tr("均衡器 (EQ)", "Equalizer (EQ)"), ">");
    bu_menu_add_item(&g_menu, MI_BT_SUB, 1, bu_tr("蓝牙音频", "Bluetooth Audio"),
                     g_bt_st.connected ? g_bt_st.active_codec : bu_tr("未连", "Off"));
    bu_menu_add_item(&g_menu, MI_ROUTE_SUB, 1, bu_tr("音频路由 / DAC", "Audio Route / DAC"),
                     route_short_label());
    bu_menu_add_item(&g_menu, MI_POWER_SUB, 1, bu_tr("电源与性能", "Power & Performance"),
                     current_tune_name());
    const char *lang_opts[2] = { "简体中文", "English" };
    bu_menu_add_choice(&g_menu, MI_LANG, 1, bu_tr("界面语言", "Language"),
                       lang_opts, 2, bu_lang_get() == BU_LANG_EN ? 1 : 0);
    bu_menu_add_item(&g_menu, MI_REFRESH, 1, bu_tr("刷新当前页面", "Refresh Page"), "");
    bu_menu_add_item(&g_menu, MI_SYNC_PROG, 1, bu_tr("同步离线进度", "Sync Progress"), "");
    bu_menu_add_item(&g_menu, MI_CACHE_SUB, 1, bu_tr("缓存与存储管理", "Cache & Storage"), ">");
    if (g_cfg.server_count > 1) {
        char slbl[64];
        snprintf(slbl, sizeof(slbl), "%d/%d", g_cfg.active_server + 1, g_cfg.server_count);
        bu_menu_add_item(&g_menu, MI_SERVER, 1, bu_tr("切换服务器地址", "Switch Server"), slbl);
    }
    bu_menu_add_item(&g_menu, MI_SWITCH_ACCT, 1, bu_tr("切换账号 / 登录", "Switch Account"), "");
    g_menu.open = 1;
}

static void open_player_menu(void) {
    refresh_shader_list();
    poll_ipc_telemetry();
    VPlayerState vp;
    vplayer_get_state(&vp);
    g_play_menu_quality = g_play_quality;
    g_menu_kind = MENU_PLAYER;
    g_menu_parent = MENU_NONE;
    bu_menu_init(&g_menu, bu_tr("播放设置", "Playback Settings"));

    bu_menu_add_item(&g_menu, MI_RETURN_DESKTOP, 0, bu_tr("返回桌面", "Return to Desktop"), "");

    bu_menu_add_item(&g_menu, MI_PL_PAUSE, 0,
                     vp.paused ? bu_tr("继续播放", "Resume") : bu_tr("暂停播放", "Pause"), "");

    const char *qual_opts[JF_QUAL_COUNT];
    for (int i = 0; i < JF_QUAL_COUNT; i++) qual_opts[i] = jf_quality_label(i);
    int qidx = bu_menu_add_choice(&g_menu, MI_PL_QUALITY, 0, bu_tr("在线画质", "Stream Quality"),
                                  qual_opts, JF_QUAL_COUNT, g_play_menu_quality);
    if (qidx == 0 && g_play_is_local && g_menu.count > 0) g_menu.items[g_menu.count - 1].disabled = 1;

    const char *scale_opts[VP_SCALE_COUNT];
    for (int i = 0; i < VP_SCALE_COUNT; i++) scale_opts[i] = vplayer_scale_mode_label(i);
    bu_menu_add_choice(&g_menu, MI_SCALE, 0, bu_tr("画面缩放", "Aspect Scale"),
                       scale_opts, VP_SCALE_COUNT, g_scale_mode);

    if (g_shader_cnt > 0 && g_shader_cnt <= BU_MAX_MENU_CHOICES) {
        const char *sh_opts[BU_MAX_MENU_CHOICES];
        for (int i = 0; i < g_shader_cnt; i++) sh_opts[i] = g_shaders[i].name;
        bu_menu_add_choice(&g_menu, MI_SHADER, 0, bu_tr("画面滤镜", "Video Shader"),
                           sh_opts, g_shader_cnt, g_shader_idx);
    } else {
        const char *sh_name = (g_shader_cnt > 0 && g_shader_idx >= 0 && g_shader_idx < g_shader_cnt)
                              ? g_shaders[g_shader_idx].name : bu_tr("关闭", "Off");
        bu_menu_add_item(&g_menu, MI_SHADER, 0, bu_tr("画面滤镜", "Video Shader"), sh_name);
    }

    char avd[32];
    fmt_av_delay(vplayer_get_audio_delay_ms(), avd, sizeof(avd));
    bu_menu_add_item(&g_menu, MI_AV_DELAY, 0, bu_tr("音画同步延迟", "A/V Sync Delay"), avd);

    const char *hw_opts_p[2] = { bu_tr("自动 (Cedar)", "Auto (Cedar)"), bu_tr("仅软解", "SW Only") };
    bu_menu_add_choice(&g_menu, MI_HW_DECODE, 0, bu_tr("硬件解码", "HW Decode"),
                       hw_opts_p, 2, g_app_cfg.hw_decode == 1 ? 1 : 0);

    bu_menu_add_item(&g_menu, MI_EXIT_APP, 0, bu_tr("退出 Jellyfin", "Exit Jellyfin"), "");

    bu_menu_add_item(&g_menu, MI_ROUTE_SUB, 1, bu_tr("音频路由 / DAC", "Audio Route / DAC"),
                     route_short_label());
    bu_menu_add_item(&g_menu, MI_BT_SUB, 1, bu_tr("蓝牙音频", "Bluetooth Audio"),
                     g_bt_st.connected ? g_bt_st.active_codec : bu_tr("未连", "Off"));
    bu_menu_add_item(&g_menu, MI_EQ_SUB, 1, bu_tr("均衡器 (EQ)", "Equalizer (EQ)"), ">");
    bu_menu_add_item(&g_menu, MI_POWER_SUB, 1, bu_tr("电源与性能", "Power & Performance"),
                     current_tune_name());
    bu_menu_add_item(&g_menu, MI_PL_EXIT, 1, bu_tr("停止播放", "Stop Playback"), "");
    g_menu.open = 1;
}

static void handle_menu_activated(int id) {
    switch (id) {
        case MI_SORT:
            g_sort_mode = bu_menu_get_item_choice(&g_menu, MI_SORT);
            on_sort_changed(0);
            break;
        case MI_QUALITY:
            pthread_mutex_lock(&g_auth_mu);
            g_cfg.quality = bu_menu_get_item_choice(&g_menu, MI_QUALITY);
            pthread_mutex_unlock(&g_auth_mu);
            settings_save();
            break;
        case MI_SCALE:
            g_scale_mode = bu_menu_get_item_choice(&g_menu, MI_SCALE);
            vplayer_set_scale_mode(g_scale_mode);
            settings_save();
            break;
        case MI_SHADER:
            if (g_shader_cnt > 0) {
                if (g_shader_cnt <= BU_MAX_MENU_CHOICES) {
                    g_shader_idx = bu_menu_get_item_choice(&g_menu, MI_SHADER);
                } else {
                    g_shader_idx = (g_shader_idx + 1) % g_shader_cnt;
                    bu_menu_set_item_value(&g_menu, MI_SHADER, g_shaders[g_shader_idx].name);
                }
                apply_selected_shader(g_menu_kind == MENU_PLAYER);
            }
            break;
        case MI_DL_MODE:
            pthread_mutex_lock(&g_auth_mu);
            g_cfg.download_mode = (bu_menu_get_item_choice(&g_menu, MI_DL_MODE) == 1)
                                  ? JF_DL_DIRECT : JF_DL_TRANSCODE;
            pthread_mutex_unlock(&g_auth_mu);
            settings_save();
            break;
        case MI_HW_DECODE:
            g_app_cfg.hw_decode = (bu_menu_get_item_choice(&g_menu, MI_HW_DECODE) == 1) ? 1 : 0;
            settings_save();
            show_toast(g_app_cfg.hw_decode
                       ? bu_tr("已切换为仅软解 (下次起播/续播生效)", "SW decode only (next start)")
                       : bu_tr("已开启 Cedar 硬解自动加速", "Cedar HW decode enabled"));
            break;
        case MI_AV_DELAY:
            step_av_delay(-1);
            break;
        case MI_THEME:
            g_app_cfg.theme_override = bu_menu_get_item_choice(&g_menu, MI_THEME) ? 1 : 0;
            settings_save();
            show_toast(g_app_cfg.theme_override
                       ? bu_tr("已启用暗色主题覆盖", "Dark theme override enabled")
                       : bu_tr("已切换为跟随系统主题", "Following system theme"));
            break;
        case MI_LANG: {
            int ch = bu_menu_get_item_choice(&g_menu, MI_LANG);
            bu_lang_set(ch == 1 ? BU_LANG_EN : BU_LANG_ZH);
            open_global_menu();
            break;
        }
        case MI_EQ_SUB:
            open_sub_menu(MENU_SUB_EQ, g_menu_kind);
            break;
        case MI_BT_SUB:
            open_sub_menu(MENU_SUB_BT, g_menu_kind);
            break;
        case MI_ROUTE_SUB:
            open_sub_menu(MENU_SUB_ROUTE, g_menu_kind);
            break;
        case MI_POWER_SUB:
            open_sub_menu(MENU_SUB_POWER, g_menu_kind);
            break;
        case MI_CACHE_SUB:
            open_sub_menu(MENU_SUB_CACHE, g_menu_kind);
            break;
        case MI_CACHE_CLEAR_POSTERS: {
            uint64_t freed = 0;
            poster_clear_all();
            int n = jf_cache_clear_posters("cache/posters", &freed);
            char sz[32], msg[96];
            jf_cache_fmt_size(freed, sz, sizeof(sz));
            snprintf(msg, sizeof(msg), bu_tr("已清理 %d 个海报缓存 (%s)", "Cleared %d posters (%s)"), n, sz);
            show_toast_tone(msg, BU_TOAST_OK);
            open_sub_menu(MENU_SUB_CACHE, g_menu_parent);
            break;
        }
        case MI_CACHE_CLEAR_TEMPS: {
            DlStats ds;
            dl_get_stats(&ds);
            if (ds.active_jobs > 0 || ds.queued_jobs > 0) {
                show_toast_tone(bu_tr("下载任务进行中，暂不可清理临时文件", "Cannot clear temps while downloading"),
                                BU_TOAST_WARN);
                break;
            }
            JfConfig cfg;
            auth_snapshot(&cfg, NULL, NULL);
            uint64_t freed = 0;
            int n = jf_cache_clear_temps(cfg.download_dir, &freed);
            uint64_t pfreed = 0;
            n += jf_cache_clear_temps("cache/posters", &pfreed);
            freed += pfreed;
            char sz[32], msg[96];
            jf_cache_fmt_size(freed, sz, sizeof(sz));
            snprintf(msg, sizeof(msg), bu_tr("已清理 %d 个临时文件 (%s)", "Cleared %d temp files (%s)"), n, sz);
            show_toast_tone(msg, BU_TOAST_OK);
            open_sub_menu(MENU_SUB_CACHE, g_menu_parent);
            break;
        }
        case MI_REFRESH:
            if (g_scr == SCR_FOLDER) {
                load_current_folder();
            } else if (g_scr == SCR_SEASONS) {
                JfApiReq r;
                memset(&r, 0, sizeof(r));
                r.kind = JF_JOB_SERIES;
                snprintf(r.series_id, sizeof(r.series_id), "%s", g_cur_series.id);
                jf_api_post_req(&r);
            } else if (g_scr == SCR_EPISODES) {
                if (g_ep_is_offline) {
                    load_tab_data(TAB_OFFLINE);
                    populate_offline_episodes(g_offline_series_key, g_offline_series_by_id);
                } else {
                    JfApiReq r;
                    memset(&r, 0, sizeof(r));
                    r.kind = JF_JOB_EPISODES;
                    snprintf(r.series_id, sizeof(r.series_id), "%s", g_cur_series.id);
                    snprintf(r.season_id, sizeof(r.season_id), "%s", g_cur_season.id);
                    jf_api_post_req(&r);
                }
            } else {
                load_tab_data(g_tab);
            }
            close_all_menus();
            show_toast(bu_tr("已刷新", "Refreshed"));
            break;
        case MI_SYNC_PROG: {
            JfConfig cfg;
            JfSession sess;
            auth_snapshot(&cfg, &sess, NULL);
            int s = dl_sync_pending_progress(&cfg, &sess);
            char m[64];
            snprintf(m, sizeof(m), bu_tr("已同步 %d 条离线进度", "Synced %d offline items"), s);
            show_toast(m);
            close_all_menus();
            break;
        }
        case MI_SERVER: {
            pthread_mutex_lock(&g_auth_mu);
            jf_config_cycle_server(&g_cfg, 1);
            JfConfig cfg = g_cfg;
            pthread_mutex_unlock(&g_auth_mu);
            jf_save_config("config.ini", &cfg);
            close_all_menus();
            char sm[160];
            snprintf(sm, sizeof(sm), bu_tr("已切换至 %s", "Switched to %s"), cfg.server);
            show_toast(sm);
            try_auto_login_async(0);
            break;
        }
        case MI_SWITCH_ACCT: {
            JfConfig cfg;
            JfSession sess;
            pthread_mutex_lock(&g_auth_mu);
            jf_clear_session("session.ini", &g_sess);
            g_online = 0;
            cfg = g_cfg;
            sess = g_sess;
            pthread_mutex_unlock(&g_auth_mu);
            dl_update_session(&cfg, &sess);
            jf_item_list_free(&g_resume_list);
            jf_item_list_free(&g_latest_list);
            jf_item_list_free(&g_folder_items);
            jf_item_list_free(&g_seasons);
            jf_item_list_free(&g_episodes);
            memset(g_libs, 0, sizeof(g_libs));
            g_lib_cnt = 0;
            memset(&g_detail_item, 0, sizeof(g_detail_item));
            jf_api_cancel_pending();
            memset(g_tab_loaded, 0, sizeof(g_tab_loaded));
            g_initial_home_fallback = 0;
            poster_clear_all();
            g_qc_code[0] = '\0';
            g_qc_secret[0] = '\0';
            g_folder_depth = 0;
            close_all_menus();
            nav_reset(SCR_LOGIN);
            break;
        }
        case MI_RETURN_DESKTOP:
        case MI_EXIT_APP:
            close_all_menus();
            if (g_scr == SCR_PLAYER) stop_video_and_exit(0);
            g_want_quit = 1;
            break;

        /* Player menu items */
        case MI_PL_PAUSE:
            vplayer_toggle_pause();
            close_all_menus();
            break;
        case MI_PL_QUALITY:
            if (!g_play_is_local) {
                int nq = bu_menu_get_item_choice(&g_menu, MI_PL_QUALITY);
                g_play_menu_quality = nq;
                if (nq != g_play_quality) {
                    VPlayerState vp;
                    vplayer_get_state(&vp);
                    g_play_quality = nq;
                    close_all_menus();
                    start_video_at(vp.position_sec);
                }
            }
            break;
        case MI_PL_EXIT:
            close_all_menus();
            stop_video_and_exit(0);
            break;

        /* EQ submenu */
        case MI_EQ_TOGGLE: {
            BiEqTarget tgt = bi_common_eq_active_target();
            int en = bu_menu_get_item_choice(&g_menu, MI_EQ_TOGGLE);
            bi_common_eq_set_enabled(tgt, en);
            break;
        }
        case MI_EQ_PRESET: {
            int idx = bu_menu_get_item_choice(&g_menu, MI_EQ_PRESET);
            if (idx >= 0 && idx < g_eq_preset_cnt) {
                BiEqTarget tgt = bi_common_eq_active_target();
                bi_common_eq_set_preset(tgt, g_eq_presets[idx].id);
            }
            break;
        }
        case MI_EQ_SETTINGS_UI:
            launch_settings_ui("equalizer");
            break;

        /* BT submenu */
        case MI_BT_CONN_TOGGLE:
            bi_common_bt_toggle_connect();
            show_toast(bu_tr("已发送蓝牙连接指令", "Bluetooth command sent"));
            open_sub_menu(MENU_SUB_BT, g_menu_parent);
            break;
        case MI_BT_CODEC: {
            int idx = bu_menu_get_item_choice(&g_menu, MI_BT_CODEC);
            if (idx >= 0 && idx < g_bt_codec_cnt) {
                bi_common_bt_set_codec(idx);
                show_toast(g_bt_codec_labels[idx]);
            }
            break;
        }
        case MI_BT_SETTINGS_UI:
            launch_settings_ui("bluetooth");
            break;

        /* Route submenu */
        case MI_ROUTE_MODE: {
            int idx = bu_menu_get_item_choice(&g_menu, MI_ROUTE_MODE);
            if (idx == 0) bi_common_route_set(0, BI_ROUTE_BUILTIN);
            else if (idx == 1) bi_common_route_set(1, BI_ROUTE_BUILTIN);
            else if (idx == 2) bi_common_route_set(1, BI_ROUTE_BT);
            else bi_common_route_set(1, BI_ROUTE_USB);
            poll_ipc_telemetry();
            bu_menu_set_item_value(&g_menu, 0, route_short_label());
            if (g_scr == SCR_PLAYER) {
                VPlayerState vp;
                vplayer_get_state(&vp);
                int rate_changed = 0;
                if (vplayer_sync_audio_route(&rate_changed) > 0 && rate_changed) {
                    int was_paused = vp.paused;
                    start_video_at(vp.position_sec);
                    if (was_paused) vplayer_set_paused(1);
                }
            }
            break;
        }
        case MI_ROUTE_SETTINGS_UI:
            launch_settings_ui("equalizer");
            break;

        /* Power submenu */
        case MI_PWR_TUNE: {
            int idx = bu_menu_get_item_choice(&g_menu, MI_PWR_TUNE);
            if (idx >= 0 && idx < BP_TUNE_COUNT) {
                char cmd[32];
                snprintf(cmd, sizeof(cmd), "tune %d", idx);
                if (bi_powertuner_send_cmd(cmd) != 0) {
                    bp_tune_apply_preset((BpTunePreset)idx);
                }
            }
            break;
        }
        case MI_PWR_ECO: {
            int idx = bu_menu_get_item_choice(&g_menu, MI_PWR_ECO);
            if (idx >= 0 && idx < BP_ECO_COUNT) {
                char cmd[32];
                snprintf(cmd, sizeof(cmd), "eco %d", idx);
                if (bi_powertuner_send_cmd(cmd) != 0) {
                    bp_eco_set_mode((BpEcoMode)idx);
                }
            }
            break;
        }
        case MI_PWR_DIM: {
            int en = bu_menu_get_item_choice(&g_menu, MI_PWR_DIM);
            bp_dim_set(en ? 1 : 0, 20, 120);
            break;
        }
        case MI_PWR_SETTINGS_UI:
            launch_settings_ui("power");
            break;

        default:
            if (id >= MI_BT_PAIRED_BASE && id < MI_BT_PAIRED_BASE + BI_BT_MAX_PAIRED) {
                int pi = id - MI_BT_PAIRED_BASE;
                if (pi >= 0 && pi < g_bt_st.paired_count) {
                    bi_common_bt_switch_mac(g_bt_st.paired[pi].mac);
                    show_toast(g_bt_st.paired[pi].name[0] ? g_bt_st.paired[pi].name
                                                           : g_bt_st.paired[pi].mac);
                    open_sub_menu(MENU_SUB_BT, g_menu_parent);
                }
            }
            break;
    }
}

static int  jf_layout(void);
static int  jf_radius(int classic);

static void draw_header(void) {
    BuTopbarModel tb;
    fill_topbar_model(&tb, "Jellyfin",
                      g_online ? bu_tr("在线", "Online") : bu_tr("离线", "Offline"));
    bu_draw_topbar(&tb);

    if (g_scr == SCR_BROWSE) {
        int top_h = jf_topbar_h();
        bu_fill_rect(0, top_h, WIN_W, 44, COL_BAR);
        bu_fill_rect(0, top_h + 43, WIN_W, 1, COL_BORDER);
        int x = 24;
        for (int i = 0; i < TAB_COUNT; i++) {
            int sel = ((int)g_tab == i);
            const char *lbl = tab_label(i);
            int tw = bu_text_width(BU_FONT_S, lbl) + 28;
            int mag = (jf_layout() == BU_HOME_MAGAZINE);   /* text tabs with a rule */
            if (sel) bu_fill_round_rect(x, mag ? top_h + 37 : top_h + 5, tw, mag ? 4 : 34, mag ? 0 : jf_radius(9), COL_ACCENT);
            jf_text_box(BU_FONT_S, lbl, x, top_h + 5, tw, 34, BU_ALIGN_CENTER,
                        sel ? (mag ? COL_WHITE : COL_BG) : COL_GRAY);
            x += tw + 8;
        }

        DlStats st;
        dl_get_stats(&st);
        if (st.has_active) {
            char pill[64];
            int pct = (st.active_snap.est_total_bytes > 0)
                      ? (int)(st.active_snap.cur_bytes * 100ULL / st.active_snap.est_total_bytes) : 0;
            if (pct > 99) pct = 99;
            snprintf(pill, sizeof(pill), bu_tr("下载 %d%%", "DL %d%%"), pct);
            bu_fill_round_rect(WIN_W - 144, top_h + 6, 120, 32, 8, COL_PILL);
            jf_text_box(BU_FONT_XS, pill, WIN_W - 144, top_h + 6, 120, 32,
                        BU_ALIGN_CENTER, COL_GREEN);
        }
    }
}

static void draw_footer_hints(const BuHintItem *hints, int count, const char *right_info) {
    bu_draw_bottombar(hints, count);
    if (right_info && right_info[0]) {
        int bot_h = jf_botbar_h();
        jf_text_box(BU_FONT_XS, right_info, WIN_W - 280, WIN_H - bot_h, 252, bot_h,
                    BU_ALIGN_RIGHT, COL_ACCENT);
    }
}

static void draw_scrollbar(int x, int y, int h, int first_vis, int vis_cnt, int total_cnt) {
    if (total_cnt <= vis_cnt || vis_cnt <= 0 || h < 20) return;
    bu_fill_round_rect(x, y, 6, h, 3, COL_TRACK);
    int thumb_h = h * vis_cnt / total_cnt;
    if (thumb_h < 32) thumb_h = 32;
    if (thumb_h > h) thumb_h = h;
    int max_first = total_cnt - vis_cnt;
    if (first_vis < 0) first_vis = 0;
    if (first_vis > max_first) first_vis = max_first;
    int thumb_y = y + (max_first > 0 ? ((h - thumb_h) * first_vis / max_first) : 0);
    bu_fill_round_rect(x, thumb_y, 6, thumb_h, 3, COL_ACCENT);
}

#include "jf_skin.inc"

static void draw_poster_grid_strided(const void *base, size_t stride, int count, int sel_idx,
                                     int start_y, int card_h,
                                     int page_row_off, int total_rows_override, const char *empty_msg) {
    if (!base || stride == 0 || count <= 0) {
        jf_text_box(BU_FONT_L, empty_msg ? empty_msg : bu_tr("暂无内容", "No items"),
                    40, 320, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_DIM);
        return;
    }
    if (jf_skin_grid(base, stride, count, sel_idx, start_y)) return;
    const int cols = 4;
    const int card_w = 222;
    const int gap_x = 16;
    const int gap_y = 12;
    const int start_x = 40;
    const int box_h = card_h - 82;

    int row_sel = sel_idx / cols;
    int first_row = (row_sel >= 1) ? (row_sel - 1) : 0;
    int max_rows = (count + cols - 1) / cols;
    if (first_row > max_rows - 2 && max_rows >= 2) first_row = max_rows - 2;
    if (first_row < 0) first_row = 0;

    SDL_Renderer *ren = bu_gfx_renderer();
    for (int r = 0; r < 2; r++) {
        int gr = first_row + r;
        if (gr >= max_rows) break;
        for (int c = 0; c < cols; c++) {
            int idx = gr * cols + c;
            if (idx >= count) break;
            const JfItem *it = (const JfItem *)((const char *)base + (size_t)idx * stride);
            int cx = start_x + c * (card_w + gap_x);
            int cy = start_y + r * (card_h + gap_y);
            int is_sel = (idx == sel_idx);

            bu_fill_round_rect(cx, cy, card_w, card_h, 12, is_sel ? COL_CARD_SEL : COL_CARD);
            if (is_sel) bu_draw_round_outline(cx, cy, card_w, card_h, 12, 3, COL_RING);

            int pw = 0, ph = 0;
            const char *img_id = it->image_id[0] ? it->image_id : it->id;
            SDL_Texture *tex = poster_get(img_id, &pw, &ph);
            int box_w = card_w - 20;
            if (tex && ren && pw > 0 && ph > 0) {
                float sx = (float)box_w / (float)pw;
                float sy = (float)box_h / (float)ph;
                float s = (sx < sy) ? sx : sy;
                int dw = (int)((float)pw * s + 0.5f);
                int dh = (int)((float)ph * s + 0.5f);
                SDL_Rect dst = { cx + (card_w - dw) / 2, cy + 8 + (box_h - dh) / 2, dw, dh };
                SDL_RenderCopy(ren, tex, NULL, &dst);
            } else {
                bu_fill_round_rect(cx + 31, cy + 10, 160, box_h - 6, 10, COL_PILL);
                jf_text_box(BU_FONT_M, is_container_item(it) ? "DIR" : "JF",
                            cx + 31, cy + 10, 160, box_h - 6, BU_ALIGN_CENTER, COL_DIM);
            }

            if (strcmp(it->type, "Series") == 0 && it->episode_num > 0 && it->size_bytes > 0) {
                char btxt[24];
                snprintf(btxt, sizeof(btxt), bu_tr("%d集", "%d Ep"), it->episode_num);
                int bw = bu_text_width(BU_FONT_XS, btxt) + 18;
                if (bw < 52) bw = 52;
                bu_fill_round_rect(cx + 12, cy + 12, bw, 28, 7, COL_BADGE);
                jf_text_box(BU_FONT_XS, btxt, cx + 12, cy + 12, bw, 28, BU_ALIGN_CENTER, COL_GREEN);
            } else if (dl_has_local_video(it->id)) {
                const char *dlbl = bu_tr("已下", "DL");
                bu_fill_round_rect(cx + 12, cy + 12, 56, 28, 7, COL_BADGE);
                jf_text_box(BU_FONT_XS, dlbl, cx + 12, cy + 12, 56, 28, BU_ALIGN_CENTER, COL_GREEN);
            }
            if (it->played) {
                const char *plbl = bu_tr("已看", "Seen");
                bu_fill_round_rect(cx + card_w - 64, cy + 12, 52, 28, 7, COL_ACCENT);
                jf_text_box(BU_FONT_XS, plbl, cx + card_w - 64, cy + 12, 52, 28,
                            BU_ALIGN_CENTER, COL_BG);
            } else if (it->unplayed_count > 0) {
                char ucnt[16];
                snprintf(ucnt, sizeof(ucnt), "%d", it->unplayed_count);
                int bw = bu_text_width(BU_FONT_XS, ucnt) + 18;
                if (bw < 34) bw = 34;
                int bx = cx + card_w - 12 - bw;
                bu_fill_round_rect(bx, cy + 12, bw, 28, 7, COL_PURPLE);
                jf_text_box(BU_FONT_XS, ucnt, bx, cy + 12, bw, 28, BU_ALIGN_CENTER, COL_WHITE);
            }

            char title[384];
            if (strcmp(it->type, "Episode") == 0 && it->series_name[0]) {
                snprintf(title, sizeof(title), "%s E%d", it->series_name, it->episode_num);
            } else {
                snprintf(title, sizeof(title), "%s", it->name);
            }
            jf_text_box(BU_FONT_S, title, cx + 12, cy + card_h - 68, card_w - 24, 28,
                        BU_ALIGN_LEFT, is_sel ? COL_WHITE : COL_GRAY);

            char sub[280] = "";
            if (strcmp(it->type, "Episode") == 0) {
                snprintf(sub, sizeof(sub), "%s", it->name);
            } else if (strcmp(it->type, "Series") == 0) {
                if (it->episode_num > 0 && it->size_bytes > 0) {
                    char sb[32];
                    dl_fmt_bytes(it->size_bytes, sb, sizeof(sb));
                    snprintf(sub, sizeof(sub), bu_tr("已缓存 %d 集 · %s", "%d ep · %s"),
                             it->episode_num, sb);
                } else if (it->year > 0) {
                    snprintf(sub, sizeof(sub), bu_tr("剧集 · %d", "Series · %d"), it->year);
                } else {
                    snprintf(sub, sizeof(sub), "%s", bu_tr("剧集", "Series"));
                }
            } else if (strcmp(it->type, "BoxSet") == 0) {
                snprintf(sub, sizeof(sub), "%s", bu_tr("合集", "BoxSet"));
            } else if (is_container_item(it)) {
                snprintf(sub, sizeof(sub), "%s", bu_tr("文件夹", "Folder"));
            } else {
                char dt[24] = "";
                if (it->duration_sec > 0) fmt_time(it->duration_sec, dt, sizeof(dt));
                if (it->year > 0 && it->rating > 0.1 && dt[0]) {
                    snprintf(sub, sizeof(sub), "%d · %.1f · %s", it->year, it->rating, dt);
                } else if (it->year > 0 && dt[0]) {
                    snprintf(sub, sizeof(sub), "%d · %s", it->year, dt);
                } else if (it->rating > 0.1 && dt[0]) {
                    snprintf(sub, sizeof(sub), "%.1f · %s", it->rating, dt);
                } else if (dt[0]) {
                    snprintf(sub, sizeof(sub), "%s", dt);
                }
            }
            if (it->resume_sec > 5.0 && it->duration_sec > 0.0 &&
                isfinite(it->resume_sec) && isfinite(it->duration_sec)) {
                double pct_d = it->resume_sec * 100.0 / it->duration_sec;
                int pct = isfinite(pct_d) ? (int)pct_d : 0;
                if (pct < 0) pct = 0;
                if (pct > 100) pct = 100;
                bu_draw_progress_bar(cx + 12, cy + card_h - 8, card_w - 24, 4,
                                     (float)pct / 100.0f, COL_TRACK, COL_FILL);
            }
            jf_text_box(BU_FONT_XS, sub, cx + 12, cy + card_h - 38, card_w - 24, 24,
                        BU_ALIGN_LEFT, COL_DIM);
        }
    }

    int tot_rows = (total_rows_override > 0) ? total_rows_override : max_rows;
    draw_scrollbar(WIN_W - 18, start_y, card_h * 2 + gap_y, page_row_off + first_row, 2, tot_rows);
}

static void draw_poster_grid(const JfItem *items, int count, int sel_idx,
                             int start_y, int card_h,
                             int page_row_off, int total_rows_override, const char *empty_msg) {
    draw_poster_grid_strided(items, sizeof(JfItem), count, sel_idx,
                             start_y, card_h, page_row_off, total_rows_override, empty_msg);
}

static void render_login(void) {
    bu_gfx_clear(COL_BG);
    BuTopbarModel tb;
    fill_topbar_model(&tb, "Jellyfin", bu_tr("登录与服务器", "Sign In"));
    bu_draw_topbar(&tb);

    int top_h = jf_topbar_h();
    int py = top_h + 24;
    bu_fill_round_rect(120, py, 784, 590, 16, COL_CARD);
    bu_draw_round_outline(120, py, 784, 590, 16, 2, COL_BORDER);

    jf_text_box(BU_FONT_XL, "JellyfinBrick", 140, py + 18, 744, 48, BU_ALIGN_CENTER, COL_ACCENT);

    if (g_qc_code[0]) {
        jf_text_box(BU_FONT_M, bu_tr("请在手机/电脑 Jellyfin -> 快速连接 输入授权码:",
                                     "Enter code in Jellyfin -> Quick Connect:"),
                    160, py + 92, 704, 38, BU_ALIGN_CENTER, COL_WHITE);
        bu_fill_round_rect(340, py + 148, 344, 92, 14, COL_BAR);
        bu_draw_round_outline(340, py + 148, 344, 92, 14, 2, COL_PURPLE);
        jf_text_box(BU_FONT_XL, g_qc_code, 340, py + 148, 344, 92, BU_ALIGN_CENTER, COL_WHITE);
        jf_text_box(BU_FONT_S, bu_tr("正在等待服务器确认授权... (按 B 取消)",
                                     "Waiting for server approval... (B to cancel)"),
                    160, py + 260, 704, 36, BU_ALIGN_CENTER, COL_ACCENT);
    } else {
        if (g_login_err[0]) {
            bu_draw_text_wrap(BU_FONT_XS, g_login_err, 160, py + 72, 704, 48,
                              BU_ALIGN_CENTER, COL_ERR);
        } else if (g_api_busy && (g_ui_busy_kind == JF_JOB_AUTO_LOGIN || g_ui_busy_kind == JF_JOB_QC_INIT)) {
            jf_text_box(BU_FONT_XS, bu_tr("正在连接服务器...", "Connecting to server..."),
                        160, py + 76, 704, 32, BU_ALIGN_CENTER, COL_ACCENT);
        } else {
            jf_text_box(BU_FONT_XS, bu_tr("选择操作或使用虚拟键盘配置服务器凭据",
                                          "Select an action or edit server credentials"),
                        160, py + 76, 704, 32, BU_ALIGN_CENTER, COL_GRAY);
        }

        char srv_val[280], usr_val[160], pwd_val[64];
        if (g_cfg.server_count > 1) {
            snprintf(srv_val, sizeof(srv_val), "[%d/%d] %s",
                     g_cfg.active_server + 1, g_cfg.server_count, g_cfg.server);
        } else {
            snprintf(srv_val, sizeof(srv_val), "%s",
                     g_cfg.server[0] ? g_cfg.server : bu_tr("(点击输入 http://...)", "(Tap to enter)"));
        }
        snprintf(usr_val, sizeof(usr_val), "%s",
                 g_cfg.username[0] ? g_cfg.username : bu_tr("(未填写)", "(Empty)"));
        snprintf(pwd_val, sizeof(pwd_val), "%s",
                 g_cfg.password[0] ? "********" : bu_tr("(未填写)", "(Empty)"));

        const char *labels[6] = {
            bu_tr("Quick Connect 免密授权", "Quick Connect Sign-In"),
            bu_tr("密码登录", "Password Sign-In"),
            bu_tr("服务器地址", "Server URL"),
            bu_tr("用户名", "Username"),
            bu_tr("密码", "Password"),
            bu_tr("进入离线本地模式", "Offline Local Mode")
        };
        const char *vals[6] = { ">", ">", srv_val, usr_val, pwd_val, ">" };

        for (int i = 0; i < 6; i++) {
            int ry = py + 124 + i * 70;
            int sel = (i == g_login_row);
            bu_fill_round_rect(164, ry, 696, 56, 10, sel ? COL_CARD_SEL : COL_PILL);
            if (sel) bu_draw_round_outline(164, ry, 696, 56, 10, 2, COL_RING);
            jf_text_box(BU_FONT_S, labels[i], 184, ry, 280, 56, BU_ALIGN_LEFT,
                        sel ? COL_WHITE : COL_GRAY);
            jf_text_box(BU_FONT_S, vals[i], 464, ry, 376, 56, BU_ALIGN_RIGHT,
                        (i == 0 || i == 1) ? COL_ACCENT : COL_GRAY);
        }
    }

    const BuHintItem hints[5] = {
        { "A", bu_tr("确认 / 编辑", "Select / Edit") },
        { "X", bu_tr("密码登录", "Pwd Login") },
        { "Y", bu_tr("离线", "Offline") },
        { "B", bu_tr("退出", "Exit") },
        { "MENU", bu_tr("菜单", "Menu") }
    };
    draw_footer_hints(hints, 5, NULL);
}

static void render_browse(void) {
    bu_gfx_clear(COL_BG);
    draw_header();

    int top_h = jf_topbar_h();
    int content_y = top_h + 50;
    char rinfo[96] = "";

    if (g_tab == TAB_RESUME) {
        if (g_ui_busy_kind == JF_JOB_TAB && g_ui_busy_tab == TAB_RESUME) {
            jf_text_box(BU_FONT_L, jf_loading_text(), 40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_GRAY);
            snprintf(rinfo, sizeof(rinfo), "%s", bu_tr("加载中", "Loading"));
        } else {
            draw_poster_grid(g_resume_list.items, g_resume_list.count, g_grid_sel[TAB_RESUME],
                             content_y, 284, 0, 0, bu_tr("暂无继续观看记录", "Nothing to resume"));
            if (g_resume_list.count > 0) {
                snprintf(rinfo, sizeof(rinfo), "%d/%d · %s",
                         g_grid_sel[TAB_RESUME] + 1, g_resume_list.count, jf_sort_label(g_sort_mode));
            } else {
                snprintf(rinfo, sizeof(rinfo), "%s", jf_sort_label(g_sort_mode));
            }
        }
        const BuHintItem hints[6] = {
            { "A", bu_tr("打开", "Open") },
            { "X", bu_tr("搜索", "Search") },
            { "Y", bu_tr("排序", "Sort") },
            { "START", bu_tr("续播", "Resume") },
            { "B", bu_tr("退出", "Exit") },
            { "MENU", bu_tr("菜单", "Menu") }
        };
        draw_footer_hints(hints, 6, rinfo);
    } else if (g_tab == TAB_LATEST) {
        if (g_ui_busy_kind == JF_JOB_TAB && g_ui_busy_tab == TAB_LATEST) {
            jf_text_box(BU_FONT_L, jf_loading_text(), 40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_GRAY);
            snprintf(rinfo, sizeof(rinfo), "%s", bu_tr("加载中", "Loading"));
        } else {
            draw_poster_grid(g_latest_list.items, g_latest_list.count, g_grid_sel[TAB_LATEST],
                             content_y, 284, 0, 0, bu_tr("暂无最新内容", "No latest media"));
            if (g_latest_list.count > 0) {
                snprintf(rinfo, sizeof(rinfo), "%d/%d · %s",
                         g_grid_sel[TAB_LATEST] + 1, g_latest_list.count, jf_sort_label(g_sort_mode));
            } else {
                snprintf(rinfo, sizeof(rinfo), "%s", jf_sort_label(g_sort_mode));
            }
        }
        const BuHintItem hints[6] = {
            { "A", bu_tr("打开", "Open") },
            { "X", bu_tr("搜索", "Search") },
            { "Y", bu_tr("排序", "Sort") },
            { "START", bu_tr("续播", "Resume") },
            { "B", bu_tr("退出", "Exit") },
            { "MENU", bu_tr("菜单", "Menu") }
        };
        draw_footer_hints(hints, 6, rinfo);
    } else if (g_tab == TAB_LIBRARIES) {
        if (g_ui_busy_kind == JF_JOB_TAB && g_ui_busy_tab == TAB_LIBRARIES) {
            jf_text_box(BU_FONT_L, jf_loading_text(), 40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_GRAY);
            snprintf(rinfo, sizeof(rinfo), "%s", bu_tr("加载中", "Loading"));
        } else if (g_lib_cnt <= 0) {
            jf_text_box(BU_FONT_L, bu_tr("未发现视频媒体库", "No libraries found"),
                        40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_DIM);
        } else {
            if (g_lib_sel < g_lib_scroll) g_lib_scroll = g_lib_sel;
            if (g_lib_sel >= g_lib_scroll + 8) g_lib_scroll = g_lib_sel - 7;
            for (int r = 0; r < 8; r++) {
                int idx = g_lib_scroll + r;
                if (idx >= g_lib_cnt) break;
                int y = content_y + r * 72;
                int sel = (idx == g_lib_sel);
                bu_fill_round_rect(60, y, WIN_W - 120, 60, 12, sel ? COL_CARD_SEL : COL_CARD);
                if (sel) bu_draw_round_outline(60, y, WIN_W - 120, 60, 12, 2, COL_RING);
                jf_text_box(BU_FONT_M, g_libs[idx].name, 88, y, 600, 60, BU_ALIGN_LEFT,
                            sel ? COL_WHITE : COL_GRAY);
                jf_text_box(BU_FONT_S,
                            g_libs[idx].collection_type[0] ? g_libs[idx].collection_type : "media",
                            WIN_W - 260, y, 172, 60, BU_ALIGN_RIGHT, COL_DIM);
            }
            draw_scrollbar(WIN_W - 22, content_y, 564, g_lib_scroll, 8, g_lib_cnt);
            snprintf(rinfo, sizeof(rinfo), "%d/%d", g_lib_sel + 1, g_lib_cnt);
        }
        const BuHintItem hints[6] = {
            { "A", bu_tr("进入", "Enter") },
            { "X", bu_tr("搜索", "Search") },
            { "Y", bu_tr("刷新", "Refresh") },
            { "L1/R1", bu_tr("页签", "Tab") },
            { "B", bu_tr("退出", "Exit") },
            { "MENU", bu_tr("菜单", "Menu") }
        };
        draw_footer_hints(hints, 6, rinfo);
    } else if (g_tab == TAB_OFFLINE) {
        draw_poster_grid_strided(g_offline_cards, sizeof(OfflineCard), g_offline_card_cnt,
                                 g_grid_sel[TAB_OFFLINE], content_y, 284, 0, 0,
                                 bu_tr("暂无离线缓存视频（在详情或剧集按 X 下载）",
                                       "No offline media (press X in details to download)"));
        if (g_offline_card_cnt > 0) {
            snprintf(rinfo, sizeof(rinfo), "%d/%d · %s",
                     g_grid_sel[TAB_OFFLINE] + 1, g_offline_card_cnt, jf_sort_label(g_sort_mode));
        } else {
            snprintf(rinfo, sizeof(rinfo), "%s", jf_sort_label(g_sort_mode));
        }
        const BuHintItem hints[6] = {
            { "A", bu_tr("打开", "Open") },
            { "Y", bu_tr("排序", "Sort") },
            { "X", bu_tr("删除", "Delete") },
            { "L1/R1", bu_tr("页签", "Tab") },
            { "B", bu_tr("退出", "Exit") },
            { "MENU", bu_tr("菜单", "Menu") }
        };
        draw_footer_hints(hints, 6, rinfo);
    } else if (g_tab == TAB_DOWNLOADS) {
        DlStats st;
        dl_get_stats(&st);
        char ub[32], fb[32], info[160];
        dl_fmt_bytes(st.used_bytes, ub, sizeof(ub));
        dl_fmt_bytes(st.free_bytes, fb, sizeof(fb));
        snprintf(info, sizeof(info),
                 bu_tr("已缓存 %d 项 (%s)   TF卡剩余: %s   进行中: %d   排队: %d",
                       "Cached %d (%s)   Free: %s   Active: %d   Queued: %d"),
                 st.item_count, ub, fb, st.active_jobs, st.queued_jobs);
        bu_fill_round_rect(36, content_y, WIN_W - 72, 42, 10, COL_CARD);
        jf_text_box(BU_FONT_S, info, 54, content_y, WIN_W - 108, 42, BU_ALIGN_LEFT, COL_GRAY);

        DlJobSnap jobs[64];
        int jn = dl_get_jobs(jobs, 64);
        if (jn <= 0) {
            jf_text_box(BU_FONT_L, bu_tr("下载队列为空", "Download queue is empty"),
                        40, 360, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_DIM);
        } else {
            if (g_dl_sel >= jn) g_dl_sel = jn - 1;
            if (g_dl_sel < g_dl_scroll) g_dl_scroll = g_dl_sel;
            if (g_dl_sel >= g_dl_scroll + 6) g_dl_scroll = g_dl_sel - 5;
            for (int r = 0; r < 6; r++) {
                int idx = g_dl_scroll + r;
                if (idx >= jn) break;
                const DlJobSnap *j = &jobs[idx];
                int y = content_y + 54 + r * 88;
                int sel = (idx == g_dl_sel);
                bu_fill_round_rect(36, y, WIN_W - 72, 78, 12, sel ? COL_CARD_SEL : COL_CARD);
                if (sel) bu_draw_round_outline(36, y, WIN_W - 72, 78, 12, 2, COL_RING);

                jf_text_box(BU_FONT_S, j->title, 54, y + 6, WIN_W - 260, 28, BU_ALIGN_LEFT, COL_WHITE);
                const char *st_txt = bu_tr("排队中", "Queued");
                BuColor st_col = COL_GRAY;
                if (j->state == DL_ST_RUNNING) { st_txt = bu_tr("下载中", "Downloading"); st_col = COL_ACCENT; }
                else if (j->state == DL_ST_DONE) { st_txt = bu_tr("已完成", "Done"); st_col = COL_GREEN; }
                else if (j->state == DL_ST_FAILED) { st_txt = bu_tr("失败", "Failed"); st_col = COL_ERR; }
                else if (j->state == DL_ST_CANCELLED) { st_txt = bu_tr("已取消", "Cancelled"); st_col = COL_DIM; }
                jf_text_box(BU_FONT_S, st_txt, WIN_W - 210, y + 6, 156, 28, BU_ALIGN_RIGHT, st_col);

                char b1[32], b2[32], sp[32], sub[320];
                dl_fmt_bytes(j->cur_bytes, b1, sizeof(b1));
                dl_fmt_bytes(j->est_total_bytes, b2, sizeof(b2));
                dl_fmt_bytes((uint64_t)j->speed_bps, sp, sizeof(sp));
                if (j->state == DL_ST_FAILED && j->error[0]) {
                    snprintf(sub, sizeof(sub), "%s · %s", j->subtitle, j->error);
                } else if (j->state == DL_ST_RUNNING) {
                    if (j->total_is_est) {
                        if (j->est_total_bytes > 0 && j->cur_bytes <= j->est_total_bytes) {
                            snprintf(sub, sizeof(sub), "%s · %s / ~%s · %s/s",
                                     j->subtitle, b1, b2, sp);
                        } else {
                            snprintf(sub, sizeof(sub), "%s · %s · %s/s",
                                     j->subtitle, b1, sp);
                        }
                    } else {
                        snprintf(sub, sizeof(sub), "%s · %s / %s · %s/s",
                                 j->subtitle, b1, j->est_total_bytes ? b2 : "?", sp);
                    }
                } else {
                    snprintf(sub, sizeof(sub), "%s · %s", j->subtitle, b1);
                }
                jf_text_box(BU_FONT_XS, sub, 54, y + 36, WIN_W - 108, 22, BU_ALIGN_LEFT, COL_GRAY);

                int bar_w = WIN_W - 108;
                int pct = 0;
                if (j->state == DL_ST_DONE) pct = 100;
                else if (j->est_total_bytes > 0) {
                    pct = (int)(j->cur_bytes * 100ULL / j->est_total_bytes);
                    if (pct > 99) pct = 99;
                }
                bu_draw_progress_bar(54, y + 64, bar_w, 6, (float)pct / 100.0f, COL_TRACK, st_col);
            }
            draw_scrollbar(WIN_W - 18, content_y + 54, 518, g_dl_scroll, 6, jn);
            snprintf(rinfo, sizeof(rinfo), "%d/%d", g_dl_sel + 1, jn);
        }
        const BuHintItem hints[5] = {
            { "A", bu_tr("取消/重试", "Cancel/Retry") },
            { "X", bu_tr("清理完成", "Clear Done") },
            { "L1/R1", bu_tr("页签", "Tab") },
            { "B", bu_tr("退出", "Exit") },
            { "MENU", bu_tr("菜单", "Menu") }
        };
        draw_footer_hints(hints, 5, rinfo);
    }
}

static void render_folder(void) {
    bu_gfx_clear(COL_BG);
    draw_header();

    int top_h = jf_topbar_h();
    const FolderLevel *cur = (g_folder_depth > 0) ? &g_folders[g_folder_depth - 1] : NULL;
    int sel = cur ? cur->sel : 0;
    int page = cur ? cur->page : 0;
    int page_row_off = page * (LIB_PAGE_SIZE / 4);
    int total_rows = (g_folder_items.total > 0) ? ((g_folder_items.total + 3) / 4) : 0;

    if (g_ui_busy_kind == JF_JOB_FOLDER) {
        jf_text_box(BU_FONT_L, jf_loading_text(), 40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_GRAY);
    } else if (g_search_active && g_search_term[0]) {
        char hdr[192];
        snprintf(hdr, sizeof(hdr), bu_tr("%s · 搜索: %s", "%s · Search: %s"),
                 cur ? cur->title : "", g_search_term);
        jf_text_box(BU_FONT_S, hdr, 40, top_h + 6, WIN_W - 80, 32, BU_ALIGN_LEFT, COL_ACCENT);
        draw_poster_grid(g_folder_items.items, g_folder_items.count, sel,
                         top_h + 42, 286, page_row_off, total_rows,
                         bu_tr("无匹配结果", "No matches"));
    } else {
        draw_poster_grid(g_folder_items.items, g_folder_items.count, sel,
                         top_h + 12, 300, page_row_off, total_rows,
                         bu_tr("该目录为空", "Folder is empty"));
    }

    char fright[120];
    if (g_ui_busy_kind == JF_JOB_FOLDER) {
        snprintf(fright, sizeof(fright), "%s", bu_tr("加载中", "Loading"));
    } else {
        int total_pages = (g_folder_items.total + LIB_PAGE_SIZE - 1) / LIB_PAGE_SIZE;
        if (total_pages < 1) total_pages = 1;
        int cur_abs = (g_folder_items.count > 0) ? (page * LIB_PAGE_SIZE + sel + 1) : 0;
        int tot_cnt = (g_folder_items.total > 0) ? g_folder_items.total : g_folder_items.count;
        snprintf(fright, sizeof(fright), "%d/%d · %d/%d", cur_abs, tot_cnt, page + 1, total_pages);
    }

    const BuHintItem hints[6] = {
        { "A", bu_tr("打开", "Open") },
        { "B", bu_tr("返回", "Back") },
        { "X", bu_tr("搜索", "Search") },
        { "Y", bu_tr("排序", "Sort") },
        { "START", bu_tr("续播", "Resume") },
        { "L2/R2", bu_tr("翻页", "Page") }
    };
    draw_footer_hints(hints, 6, fright);
}

static void render_seasons(void) {
    bu_gfx_clear(COL_BG);
    draw_header();
    int top_h = jf_topbar_h();
    jf_text_box(BU_FONT_L, g_cur_series.name, 40, top_h + 6, WIN_W - 80, 44, BU_ALIGN_LEFT, COL_WHITE);
    if (g_ui_busy_kind == JF_JOB_SERIES) {
        jf_text_box(BU_FONT_L, jf_loading_text(), 40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_GRAY);
    } else {
        if (g_season_sel < g_season_scroll) g_season_scroll = g_season_sel;
        if (g_season_sel >= g_season_scroll + 8) g_season_scroll = g_season_sel - 7;
        for (int r = 0; r < 8; r++) {
            int idx = g_season_scroll + r;
            if (idx >= g_seasons.count) break;
            int y = top_h + 60 + r * 68;
            int sel = (idx == g_season_sel);
            bu_fill_round_rect(40, y, WIN_W - 80, 56, 12, sel ? COL_CARD_SEL : COL_CARD);
            if (sel) bu_draw_round_outline(40, y, WIN_W - 80, 56, 12, 2, COL_RING);
            jf_text_box(BU_FONT_M, g_seasons.items[idx].name, 64, y, WIN_W - 160, 56, BU_ALIGN_LEFT,
                        sel ? COL_WHITE : COL_GRAY);
        }
        draw_scrollbar(WIN_W - 18, top_h + 60, 532, g_season_scroll, 8, g_seasons.count);
    }
    char rinfo[48] = "";
    if (g_ui_busy_kind == JF_JOB_SERIES) snprintf(rinfo, sizeof(rinfo), "%s", bu_tr("加载中", "Loading"));
    else if (g_seasons.count > 0) snprintf(rinfo, sizeof(rinfo), "%d/%d", g_season_sel + 1, g_seasons.count);
    const BuHintItem hints[3] = {
        { "A", bu_tr("查看剧集", "Episodes") },
        { "B", bu_tr("返回", "Back") },
        { "MENU", bu_tr("菜单", "Menu") }
    };
    draw_footer_hints(hints, 3, rinfo);
}

static void render_episodes(void) {
    bu_gfx_clear(COL_BG);
    draw_header();
    int top_h = jf_topbar_h();
    char head[544];
    snprintf(head, sizeof(head), bu_tr("%s · %s (%d 集)", "%s · %s (%d ep)"),
             g_cur_series.name, g_cur_season.name, g_episodes.count);
    jf_text_box(BU_FONT_L, head, 40, top_h + 6, WIN_W - 80, 44, BU_ALIGN_LEFT, COL_WHITE);

    if (g_ui_busy_kind == JF_JOB_EPISODES || g_ui_busy_kind == JF_JOB_SERIES) {
        jf_text_box(BU_FONT_L, jf_loading_text(), 40, 340, WIN_W - 80, 60, BU_ALIGN_CENTER, COL_GRAY);
    } else if (g_episodes.count <= 0) {
        jf_text_box(BU_FONT_M, bu_tr("本季暂无剧集", "No episodes"),
                    40, 340, WIN_W - 80, 50, BU_ALIGN_CENTER, COL_DIM);
    } else {
        if (g_ep_sel < g_ep_scroll) g_ep_scroll = g_ep_sel;
        if (g_ep_sel >= g_ep_scroll + 8) g_ep_scroll = g_ep_sel - 7;
        for (int r = 0; r < 8; r++) {
            int idx = g_ep_scroll + r;
            if (idx >= g_episodes.count) break;
            const JfItem *ep = &g_episodes.items[idx];
            int y = top_h + 56 + r * 69;
            int sel = (idx == g_ep_sel);
            bu_fill_round_rect(36, y, WIN_W - 72, 60, 10, sel ? COL_CARD_SEL : COL_CARD);
            if (sel) bu_draw_round_outline(36, y, WIN_W - 72, 60, 10, 2, COL_RING);

            int rx = WIN_W - 54;
            if (ep->played) {
                rx -= 60;
                bu_fill_round_rect(rx, y + 15, 60, 30, 7, COL_ACCENT);
                jf_text_box(BU_FONT_XS, bu_tr("已看", "Seen"), rx, y + 15, 60, 30,
                            BU_ALIGN_CENTER, COL_BG);
                rx -= 10;
            }
            if (dl_has_local_video(ep->id)) {
                rx -= 60;
                bu_fill_round_rect(rx, y + 15, 60, 30, 7, COL_BADGE);
                jf_text_box(BU_FONT_XS, bu_tr("已下", "DL"), rx, y + 15, 60, 30,
                            BU_ALIGN_CENTER, COL_GREEN);
                rx -= 10;
            }

            int text_w = rx - 54 - 8;
            if (text_w < 200) text_w = 200;

            char title[320];
            if (g_ep_is_offline && ep->season_num > 0) {
                snprintf(title, sizeof(title), "S%02dE%02d · %s",
                         ep->season_num, ep->episode_num, ep->name);
            } else {
                snprintf(title, sizeof(title), "E%02d · %s", ep->episode_num, ep->name);
            }
            jf_text_box(BU_FONT_S, title, 54, y + 5, text_w, 28, BU_ALIGN_LEFT,
                        sel ? COL_WHITE : COL_GRAY);

            char rt[24], sb[32] = "", meta[120] = "";
            fmt_time(ep->duration_sec, rt, sizeof(rt));
            if (g_ep_is_offline && ep->size_bytes > 0) dl_fmt_bytes(ep->size_bytes, sb, sizeof(sb));
            if (ep->resume_sec > 5.0) {
                char pt[24];
                fmt_time(ep->resume_sec, pt, sizeof(pt));
                if (sb[0]) snprintf(meta, sizeof(meta), bu_tr("续播 %s / %s · %s", "Resume %s / %s · %s"), pt, rt, sb);
                else snprintf(meta, sizeof(meta), bu_tr("续播 %s / %s", "Resume %s / %s"), pt, rt);
            } else if (sb[0]) {
                snprintf(meta, sizeof(meta), "%s · %s", rt, sb);
            } else {
                snprintf(meta, sizeof(meta), "%s", rt);
            }
            jf_text_box(BU_FONT_XS, meta, 54, y + 34, text_w, 22, BU_ALIGN_LEFT, COL_DIM);
        }
        draw_scrollbar(WIN_W - 18, top_h + 56, 542, g_ep_scroll, 8, g_episodes.count);
    }

    char rinfo[48] = "";
    if (g_episodes.count > 0) snprintf(rinfo, sizeof(rinfo), "%d/%d", g_ep_sel + 1, g_episodes.count);
    if (g_ep_is_offline) {
        const BuHintItem hints[3] = {
            { "A", bu_tr("详情", "Detail") },
            { "X", bu_tr("删除", "Delete") },
            { "B", bu_tr("返回", "Back") }
        };
        draw_footer_hints(hints, 3, rinfo);
    } else {
        const BuHintItem hints[5] = {
            { "A", bu_tr("详情", "Detail") },
            { "X", bu_tr("下载本集", "DL Ep") },
            { "Y", bu_tr("下载整季", "DL Season") },
            { "START", bu_tr("续播", "Resume") },
            { "B", bu_tr("返回", "Back") }
        };
        draw_footer_hints(hints, 5, rinfo);
    }
}

static void render_detail(void) {
    bu_gfx_clear(COL_BG);
    draw_header();

    int top_h = jf_topbar_h();
    int py = top_h + 14;
    const char *img_id = g_detail_item.image_id[0] ? g_detail_item.image_id : g_detail_item.id;
    int pw = 0, ph = 0;
    SDL_Texture *tex = poster_get(img_id, &pw, &ph);
    SDL_Renderer *ren = bu_gfx_renderer();
    jf_poster_frame(40, py, 260, 380);
    if (tex && ren && pw > 0 && ph > 0) {
        float sx = 240.0f / (float)pw;
        float sy = 360.0f / (float)ph;
        float s = (sx < sy) ? sx : sy;
        int dw = (int)((float)pw * s + 0.5f);
        int dh = (int)((float)ph * s + 0.5f);
        SDL_Rect dst = { 40 + (260 - dw) / 2, py + (380 - dh) / 2, dw, dh };
        SDL_RenderCopy(ren, tex, NULL, &dst);
    } else {
        jf_text_box(BU_FONT_L, "JF", 40, py, 260, 380, BU_ALIGN_CENTER, COL_DIM);
    }

    int rx = 330;
    int rw = WIN_W - rx - 40;
    char title[544];
    if (g_detail_item.series_name[0]) {
        snprintf(title, sizeof(title), "%s · E%02d %s",
                 g_detail_item.series_name, g_detail_item.episode_num, g_detail_item.name);
    } else {
        snprintf(title, sizeof(title), "%s", g_detail_item.name);
    }
    jf_text_box(BU_FONT_L, title, rx, top_h + 10, rw, 42, BU_ALIGN_LEFT, COL_WHITE);

    char dur[24], res[24], meta[160];
    fmt_time(g_detail_item.duration_sec, dur, sizeof(dur));
    fmt_time(g_detail_item.resume_sec, res, sizeof(res));
    int is_local = dl_has_local_video(g_detail_item.id);
    snprintf(meta, sizeof(meta), bu_tr("时长: %s   进度: %s   %s   %s", "Len: %s   Pos: %s   %s   %s"),
             dur, g_detail_item.resume_sec > 5.0 ? res : "00:00",
             is_local ? bu_tr("[已缓存]", "[Cached]") : bu_tr("[在线]", "[Stream]"),
             g_detail_item.played ? bu_tr("[已看]", "[Seen]") : "");
    jf_text_box(BU_FONT_S, meta, rx, top_h + 56, rw, 30, BU_ALIGN_LEFT, COL_ACCENT);

    if (g_detail_item.overview[0]) {
        bu_draw_text_wrap(BU_FONT_XS, g_detail_item.overview, rx, top_h + 92, rw, 126,
                          BU_ALIGN_LEFT, COL_GRAY);
    }

    const char *a_label = bu_tr("默认", "Default");
    if (g_detail_audio_pos >= 0 && g_detail_audio_pos < g_detail_item.audio_count) {
        a_label = g_detail_item.audios[g_detail_audio_pos].title;
    }
    const char *s_label = bu_tr("无字幕 (关闭)", "None (Off)");
    if (g_detail_sub_pos >= 0 && g_detail_sub_pos < g_detail_item.sub_count) {
        s_label = g_detail_item.subs[g_detail_sub_pos].title;
    }

    char rows[6][320];
    snprintf(rows[0], sizeof(rows[0]), "%s (%s)",
             g_detail_item.resume_sec > 5.0 ? bu_tr("继续播放", "Resume") : bu_tr("从头播放", "Play"),
             is_local ? bu_tr("优先本地", "Local") : jf_quality_label(g_detail_quality));
    snprintf(rows[1], sizeof(rows[1]), bu_tr("音轨: %s", "Audio: %s"), a_label);
    snprintf(rows[2], sizeof(rows[2]), bu_tr("字幕 (硬编码): %s", "Subtitles: %s"), s_label);
    snprintf(rows[3], sizeof(rows[3]), bu_tr("在线画质: %s", "Quality: %s"),
             jf_quality_label(g_detail_quality));
    snprintf(rows[4], sizeof(rows[4]), "%s",
             is_local ? bu_tr("删除本地缓存", "Delete Local Cache") :
             (dl_is_item_downloading(g_detail_item.id) ? bu_tr("正在后台下载中...", "Downloading...")
                                                       : bu_tr("离线下载到 TF 卡", "Download to SD")));
    snprintf(rows[5], sizeof(rows[5]), "%s",
             g_detail_item.played ? bu_tr("标记为未看", "Mark Unwatched")
                                  : bu_tr("标记为已看", "Mark Watched"));

    for (int i = 0; i < 6; i++) {
        int y = top_h + 236 + i * 58;
        int sel = (i == g_detail_row);
        int is_cycle = (i >= 1 && i <= 3);
        bu_fill_round_rect(rx, y, rw, 50, jf_radius(10), sel ? COL_CARD_SEL : COL_CARD);
        if (sel) bu_draw_round_outline(rx, y, rw, 50, jf_radius(10), 2, COL_RING);
        jf_text_box(BU_FONT_S, rows[i], rx + 18, y, rw - (is_cycle && sel ? 84 : 36), 50,
                    BU_ALIGN_LEFT, (i == 0) ? COL_GREEN : (sel ? COL_WHITE : COL_GRAY));
        if (is_cycle && sel) {
            jf_text_box(BU_FONT_S, "< >", rx + rw - 64, y, 48, 50, BU_ALIGN_RIGHT, COL_ACCENT);
        }
    }

    const BuHintItem hints[3] = {
        { "A", bu_tr("确认/播放", "Select/Play") },
        { "←/→", bu_tr("切换选项", "Switch") },
        { "B", bu_tr("返回", "Back") }
    };
    draw_footer_hints(hints, 3, NULL);
}

static void render_player(void) {
    vplayer_render(bu_gfx_renderer(), WIN_W, WIN_H);
    char serr[192] = "";
    if (vplayer_take_shader_error(serr, sizeof(serr))) {
        g_shader_idx = 0;
        g_shader_file[0] = '\0';
        settings_save();
        show_toast_tone(serr[0] ? serr : bu_tr("着色器编译失败", "Shader compile failed"),
                        BU_TOAST_ERR);
    }
    VPlayerState vp;
    vplayer_get_state(&vp);

    if (vp.has_error) {
        int can_direct = (!g_play_is_local && g_play_quality != JF_QUAL_DIRECT);
        bu_fill_round_rect(192, 314, 640, 140, 14, COL_ERR_BG);
        bu_draw_round_outline(192, 314, 640, 140, 14, 2, COL_ERR);
        jf_text_box(BU_FONT_M, vp.error[0] ? vp.error : bu_tr("播放失败", "Playback failed"),
                    212, 336, 600, 44, BU_ALIGN_CENTER, COL_WHITE);
        jf_text_box(BU_FONT_S,
                    can_direct ? bu_tr("按 A 切换原画直连重试 · 按 B 返回", "A: Retry DirectPlay · B: Back")
                               : bu_tr("按 B 返回", "Press B to go back"),
                    212, 394, 600, 36, BU_ALIGN_CENTER, can_direct ? COL_ACCENT : COL_GRAY);
    } else if (vp.buffering || g_seek_pending) {
        bu_fill_round_rect(342, 344, 340, 80, 12, COL_PANEL);
        bu_draw_round_outline(342, 344, 340, 80, 12, 2, COL_ACCENT);
        if (g_seek_pending) {
            char jt[24], msg[64];
            fmt_time(g_seek_target, jt, sizeof(jt));
            snprintf(msg, sizeof(msg), bu_tr("跳转至 %s ...", "Seeking %s ..."), jt);
            jf_text_box(BU_FONT_M, msg, 342, 344, 340, 80, BU_ALIGN_CENTER, COL_WHITE);
        } else {
            jf_text_box(BU_FONT_M, bu_tr("正在缓冲加载...", "Buffering..."),
                        342, 344, 340, 80, BU_ALIGN_CENTER, COL_WHITE);
        }
    }

    uint32_t now = bp_now_ms();
    if (g_next_countdown) {
        int32_t rem_ms = (int32_t)(g_next_deadline - now);
        int rem = (rem_ms > 0) ? (int)((rem_ms + 999) / 1000) : 0;
        char msg[128];
        snprintf(msg, sizeof(msg), bu_tr("%d 秒后自动播放下一集 (A: 立即   B: 返回)",
                                         "Next episode in %ds (A: Now   B: Back)"), rem);
        bu_fill_round_rect(212, 310, 600, 140, 14, COL_PANEL);
        bu_draw_round_outline(212, 310, 600, 140, 14, 2, COL_ACCENT);
        jf_text_box(BU_FONT_M, bu_tr("本集已播放完毕", "Episode finished"),
                    232, 330, 560, 44, BU_ALIGN_CENTER, COL_WHITE);
        jf_text_box(BU_FONT_S, msg, 232, 386, 560, 40, BU_ALIGN_CENTER, COL_ACCENT);
    }

    if (vp.paused || (int32_t)(now - g_osd_until) < 0 || g_seek_pending) {
        BuColor osd_bg = { 10, 12, 20, 210 };
        bu_fill_rect(0, 0, WIN_W, 54, osd_bg);
        char top[544];
        if (g_play_item.series_name[0]) {
            snprintf(top, sizeof(top), "%s E%02d · %s",
                     g_play_item.series_name, g_play_item.episode_num, g_play_item.name);
        } else {
            snprintf(top, sizeof(top), "%s", g_play_item.name);
        }
        int title_x = jf_osd_mark();
        jf_text_box(BU_FONT_S, top, title_x, 0, 744 - title_x, 54, BU_ALIGN_LEFT, COL_WHITE);

        char tag[96];
        snprintf(tag, sizeof(tag), "%s · [%s] · %s",
                 route_short_label(),
                 vp.dec_label[0] ? vp.dec_label : "SW",
                 g_play_is_local ? bu_tr("本地", "Local") : jf_quality_label(g_play_quality));
        jf_text_box(BU_FONT_XS, tag, WIN_W - 320, 0, 296, 54, BU_ALIGN_RIGHT, COL_ACCENT);

        bu_fill_rect(0, WIN_H - 96, WIN_W, 96, osd_bg);
        double cur = g_seek_pending ? g_seek_target : vp.position_sec;
        double dur = vp.duration_sec > 0.0 ? vp.duration_sec : cur;
        float ratio = (dur > 0.0) ? (float)(cur / dur) : 0.0f;
        if (ratio < 0.0f) ratio = 0.0f;
        if (ratio > 1.0f) ratio = 1.0f;

        jf_osd_progress(ratio);

        char ct[24], dt[24], tm[64];
        fmt_time(cur, ct, sizeof(ct));
        fmt_time(vp.duration_sec, dt, sizeof(dt));
        snprintf(tm, sizeof(tm), "%s  %s / %s",
                 vp.paused ? bu_tr("[暂停]", "[Paused]") : bu_tr("[播放]", "[Playing]"), ct, dt);
        jf_text_box(BU_FONT_S, tm, 28, WIN_H - 56, 300, 40, BU_ALIGN_LEFT, COL_WHITE);
        jf_text_box(BU_FONT_XS,
                    bu_tr("A:暂停  ←/→:±10s  L1/R1:选集  X:菜单  Y:缩放  SELECT:暗屏  B:退出",
                          "A:Pause  ←/→:±10s  L1/R1:Ep  X:Menu  Y:Scale  SEL:Dim  B:Exit"),
                    336, WIN_H - 56, WIN_W - 364, 40, BU_ALIGN_RIGHT, COL_GRAY);
    }
}

/* ---------------- Playback dim page: video hidden, audio keeps going ---------------- */
static uint32_t g_dim_hint_until = 0;

static void player_dim_model(BuDimModel *m, uint32_t now) {
    static char episode[320];
    VPlayerState vp;
    vplayer_get_state(&vp);
    memset(m, 0, sizeof(*m));
    const BuTheme *th = app_theme();
    m->layout = (int)th->layout.home_layout;
    m->video = 1;
    m->accent = COL_ACCENT;
    int hh = 0, mm = 0;
    if (sscanf(g_sys_status.clock_str, "%d:%d", &hh, &mm) == 2) { m->hour = hh; m->minute = mm; }
    m->bat_pct = g_sys_status.bat_pct;
    m->charging = g_sys_status.charging;
    if (g_play_item.series_name[0]) {
        snprintf(episode, sizeof(episode), "E%02d \xC2\xB7 %s", g_play_item.episode_num, g_play_item.name);
        m->title = g_play_item.series_name;
        m->artist = episode;
    } else {
        m->title = g_play_item.name;
    }
    m->elapsed = g_seek_pending ? g_seek_target : vp.position_sec;
    m->duration = vp.duration_sec;
    m->paused = vp.paused;
    if ((int32_t)(g_dim_hint_until - now) > 0)
        m->hint = bu_tr("A 暂停  \xC2\xB7  SELECT / B 退出暗屏", "A Pause  \xC2\xB7  SELECT / B Exit");
}

/* ---------------- Main Loop ---------------- */
static void handle_browse_open(const JfItem *it) {
    if (!it || !it->id[0]) return;
    if (strcmp(it->type, "Series") == 0) {
        if (!g_online) { show_toast(bu_tr("离线模式请直接播放剧集文件", "Play episodes directly in offline mode")); return; }
        open_series(it);
    } else if (is_container_item(it)) {
        if (!g_online) { show_toast(bu_tr("离线模式无法浏览服务端目录", "Cannot browse folders offline")); return; }
        open_folder(it->id, it->name);
    } else {
        open_detail_for(it, 0, -1);
    }
}

static void grid_move(int *sel, int cnt, BpButton btn) {
    jf_nav(sel, cnt, btn);
}

static void on_sig(int sig) { (void)sig; g_sig_quit = 1; }

static void handle_quick_key(BpQuickKeyAction act) {
    if (act == BP_QK_DIM_TOGGLE) {
        bp_dim_set(!bp_dim_is_active(), 20, 120);
    } else if (act == BP_QK_ROUTE_CYCLE) {
        poll_ipc_telemetry();
        BiAudioRoute next_r = BI_ROUTE_BUILTIN;
        int next_ov = 1;
        if (!g_route_st.manual_override) {
            next_r = BI_ROUTE_USB;
        } else if (g_route_st.manual_route == BI_ROUTE_USB) {
            next_r = BI_ROUTE_BT;
        } else if (g_route_st.manual_route == BI_ROUTE_BT) {
            next_r = BI_ROUTE_BUILTIN;
        } else {
            next_ov = 0;
        }
        bi_common_route_set(next_ov, next_r);
        poll_ipc_telemetry();
        show_toast(next_ov ? route_short_label() : bu_tr("自动路由", "Auto Route"));
        if (g_scr == SCR_PLAYER) {
            VPlayerState vp;
            vplayer_get_state(&vp);
            int rate_ch = 0;
            if (vplayer_sync_audio_route(&rate_ch) > 0 && rate_ch) {
                int wp = vp.paused;
                start_video_at(vp.position_sec);
                if (wp) vplayer_set_paused(1);
            }
        }
    } else if (act == BP_QK_SKIN_CYCLE) {
        BuSkinMeta skins[BU_MAX_SKINS];
        int cnt = bu_theme_list_skins(skins, BU_MAX_SKINS);
        if (cnt > 1) {
            const BuTheme *cur = bu_theme_get_active();
            int idx = 0;
            for (int i = 0; i < cnt; i++) {
                if (strcmp(skins[i].id, cur->meta.id) == 0) {
                    idx = (i + 1) % cnt;
                    break;
                }
            }
            bu_theme_set_active_skin(skins[idx].id);
            show_toast(bu_skin_display_name(&skins[idx]));
        }
    } else if (act == BP_QK_PALETTE_CYCLE) {
        BuPaletteMeta pals[BU_MAX_PALETTES];
        int pc = bu_palette_list(pals, BU_MAX_PALETTES);
        if (pc > 1) {
            const char *cur = bu_palette_active_id();
            int idx = 0;
            for (int i = 0; i < pc; i++) {
                if (cur && strcmp(pals[i].id, cur) == 0) { idx = (i + 1) % pc; break; }
            }
            if (bu_palette_set_active(pals[idx].id) == 0) show_toast(bu_palette_display_name(&pals[idx]));
        }
    } else if (act == BP_QK_SCREEN_OFF) {
        bu_screen_off();
    } else if (act == BP_QK_PLAY_TOGGLE && g_scr == SCR_PLAYER) {
        VPlayerState vp;
        vplayer_get_state(&vp);
        vplayer_set_paused(!vp.paused);
    } else if (act == BP_QK_PLAY_TOGGLE || act == BP_QK_NEXT_TRACK || act == BP_QK_PREV_TRACK) {
        /* Outside the video player these drive the background music player */
        BiPlayerState ps;
        if (bi_player_get_active(&ps)) {
            (void)bi_player_send_cmd(ps.player, act == BP_QK_PLAY_TOGGLE ? "toggle"
                                              : (act == BP_QK_NEXT_TRACK ? "next" : "prev"));
        }
    }
    /* RESUME_PLAYER / QUICK_MENU / MTP_TOGGLE are desktop-only */
}

int main(void) {
    srand((unsigned)time(NULL));
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (bp_init(BP_INIT_ALL_UI | BP_INIT_PMIC | BP_INIT_LED) < 0) {
        fprintf(stderr, "bp_init warning\n");
    }
    bp_led_claim_owner("jellyfin", 30);

    {
        char ca_path[256];
        const char *cur_ca = getenv("SSL_CERT_FILE");
        if (!cur_ca || !cur_ca[0]) {
            if (http_resolve_cacert(ca_path, sizeof(ca_path)) == 0 && ca_path[0]) {
                setenv("SSL_CERT_FILE", ca_path, 1);
            }
        }
    }

    jf_config_init_defaults(&g_cfg);
    jf_load_config("config.ini", &g_cfg);
    settings_load();
    jf_load_session("session.ini", &g_sess);

    if (bu_gfx_init("Jellyfin") < 0) {
        fprintf(stderr, "bu_gfx_init failed\n");
        bp_led_release_owner("jellyfin");
        bp_shutdown();
        return 1;
    }

    g_dark_theme_ok = (bu_theme_load_skin("hifi-dark", &g_dark_theme) == 0);
    if (!g_dark_theme_ok) {
        bu_theme_init_default(&g_dark_theme);
        g_dark_theme_ok = 1;
    }

    vplayer_init();
    vplayer_set_scale_mode(g_scale_mode);
    refresh_shader_list();
    apply_selected_shader(0);
    dl_init(&g_cfg, &g_sess, g_cfg.download_dir);
    poster_init();
    jf_api_init();
    reporter_init();
    poll_ipc_telemetry();

    g_offline_cnt = dl_list_items(g_offline_items, 256);
    g_offline_gen = dl_index_generation();
    rebuild_offline_groups();
    nav_reset(SCR_LOGIN);
    try_auto_login_async(1);

    uint32_t now = bp_now_ms();
    g_last_theme_poll_ms = now;
    g_last_route_poll_ms = now;
    uint32_t last_local_pos_tick = now;
    uint32_t last_dl_poll = now;
    uint32_t last_busy_anim_ms = now;
    uint32_t last_poster_rev = poster_rev_get();
    uint32_t last_dl_gen = dl_index_generation();
    int held_dir = -1;
    ScreenMode prev_scr = g_scr;
    uint32_t next_repeat_ms = 0;
    int needs_redraw = 1;
    int running = 1;
    int do_poweroff = 0;
    uint32_t last_present_ms = 0;
    uint32_t last_present_dur = 16;

    while (running && !g_sig_quit && !g_want_quit) {
        now = bp_now_ms();

        if (jf_api_poll_results()) needs_redraw = 1;
        if (g_api_busy && (int32_t)(now - last_busy_anim_ms) >= 350) {
            last_busy_anim_ms = now;
            needs_redraw = 1;
        }

        BpPowerKeyEvent pke = bp_powerkey_poll(now);
        if (pke == BP_PWRKEY_SHORT_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            else bu_screen_off();
            needs_redraw = 1;
        } else if (pke == BP_PWRKEY_LONG_PRESS) {
            if (bp_is_screen_off()) bp_screen_wake();
            bu_modal_open_poweroff(&g_modal);
            g_modal_target = MODAL_POWEROFF;
            needs_redraw = 1;
        }

        if ((int32_t)(now - g_last_theme_poll_ms) >= 1000) {
            g_last_theme_poll_ms = now;
            int th_chg = bu_theme_reload_if_changed();
            int lg_chg = bu_lang_reload();
            if (th_chg > 0) {
                (void)bu_font_reload(bu_theme_get_active());
            }
            if (th_chg || lg_chg) {
                needs_redraw = 1;
            }
            if (poll_ipc_telemetry() && g_scr != SCR_PLAYER) needs_redraw = 1;
        }

        if (g_scr == SCR_PLAYER && (int32_t)(now - g_last_route_poll_ms) >= 800) {
            g_last_route_poll_ms = now;
            VPlayerState vp_snap;
            vplayer_get_state(&vp_snap);
            if (vp_snap.active) {
                int rate_ch = 0;
                if (vplayer_sync_audio_route(&rate_ch) > 0) {
                    poll_ipc_telemetry();
                    if (rate_ch) {
                        int wp = vp_snap.paused;
                        start_video_at(vp_snap.position_sec);
                        if (wp) vplayer_set_paused(1);
                    }
                    needs_redraw = 1;
                }
            }
        }

        uint32_t cur_dl_gen = dl_index_generation();
        if (cur_dl_gen != g_offline_gen) {
            g_offline_cnt = dl_list_items(g_offline_items, 256);
            g_offline_gen = cur_dl_gen;
            rebuild_offline_groups();
            if (g_scr == SCR_EPISODES && g_ep_is_offline) {
                populate_offline_episodes(g_offline_series_key, g_offline_series_by_id);
                if (g_episodes.count <= 0) {
                    g_ep_is_offline = 0;
                    nav_pop();
                } else if (g_ep_sel >= g_episodes.count) {
                    g_ep_sel = g_episodes.count - 1;
                }
            }
            poster_clear_failed();
            needs_redraw = 1;
        }
        if (cur_dl_gen != last_dl_gen) {
            last_dl_gen = cur_dl_gen;
            needs_redraw = 1;
        }

        uint32_t cur_prev = poster_rev_get();
        if (cur_prev != last_poster_rev) {
            last_poster_rev = cur_prev;
            needs_redraw = 1;
        }

        if (g_scr == SCR_BROWSE && g_tab == TAB_DOWNLOADS && (int32_t)(now - last_dl_poll) >= 300) {
            DlStats dst;
            dl_get_stats(&dst);
            if (dst.active_jobs > 0 || dst.queued_jobs > 0) needs_redraw = 1;
            last_dl_poll = now;
        }

        /* Quick Connect polling (async via jf_api_worker) */
        if (g_scr == SCR_LOGIN && g_qc_secret[0] && !g_api_busy &&
            (int32_t)(now - g_qc_last_poll) >= 2000) {
            g_qc_last_poll = now;
            needs_redraw = 1;
            JfApiReq r;
            memset(&r, 0, sizeof(r));
            r.kind = JF_JOB_QC_POLL;
            snprintf(r.qc_secret, sizeof(r.qc_secret), "%s", g_qc_secret);
            jf_api_post_req(&r);
        }

        /* Player periodic updates: seek debounce, progress reporting, natural EOF */
        if (g_scr == SCR_PLAYER) {
            if (g_seek_pending && !g_menu.open && (int32_t)(now - g_seek_deadline) >= 0) {
                int wp = g_seek_was_paused;
                g_seek_pending = 0;
                g_seek_was_paused = 0;
                if (start_video_at(g_seek_target) == 0 && wp) {
                    vplayer_set_paused(1);
                }
            }
            VPlayerState vp;
            vplayer_get_state(&vp);
            if (vplayer_take_hw_fallback() && !g_play_force_sw) {
                g_play_force_sw = 1;
                show_toast(bu_tr("硬解不支持该视频，已自动切换软解", "HW decode unsupported, falling back to SW"));
                start_video_at(vp.position_sec > 0.5 ? vp.position_sec : g_play_base_sec);
                vplayer_get_state(&vp);
            }
            if (vp.active && !vp.paused && (int32_t)(now - g_last_rep_tick) >= 15000) {
                g_last_rep_tick = now;
                report_async("progress", &g_play_item, vp.position_sec, 0,
                             g_play_quality == JF_QUAL_DIRECT, g_play_session_id);
            }
            if (g_play_is_local && vp.active && !vp.paused && (int32_t)(now - last_local_pos_tick) >= 30000) {
                last_local_pos_tick = now;
                dl_update_local_pos(g_play_item.id, vp.position_sec, -1);
            }
            if (vp.ended && !vp.has_error && !g_next_countdown) {
                int near_end = (vp.duration_sec <= 10.0) || (vp.position_sec >= vp.duration_sec - 15.0);
                if (near_end) {
                    if (g_play_from_eps && g_play_ep_idx + 1 < g_episodes.count) {
                        g_next_countdown = 1;
                        g_next_deadline = now + 8000;
                    } else {
                        stop_video_and_exit(g_play_from_eps);
                        show_toast(bu_tr("播放已完成", "Playback finished"));
                    }
                }
            }
            if (g_next_countdown && (int32_t)(now - g_next_deadline) >= 0) {
                g_next_countdown = 0;
                switch_episode_offset(1);
            }
            needs_redraw = 1;
        }

        BpInputEvent evs[32];
        int dirty = 0;
        int wait_ms;
        if (bp_is_screen_off()) {
            wait_ms = 80;
        } else if (g_scr == SCR_PLAYER && bp_dim_is_active() && !g_menu.open) {
            wait_ms = 80; /* same cadence as screen-off: frames are only consumed, not drawn */
        } else if (g_scr == SCR_PLAYER) {
            /* Paused picture is static; active playback lets SDL_RenderPresent(VSYNC) pace cleanly */
            VPlayerState vp_idle;
            vplayer_get_state(&vp_idle);
            if (vp_idle.active && vp_idle.paused && !g_seek_pending && !g_menu.open) {
                wait_ms = 50;
            } else if (last_present_dur >= 8u) {
                wait_ms = 0;
            } else {
                int rem = 16 - (int)(now - last_present_ms);
                wait_ms = (rem > 0) ? rem : 0;
            }
        } else {
            /* Buttons wake bu_loop_wait() immediately, so an idle list may sleep longer */
            int moving = held_dir >= 0 || needs_redraw || g_menu.open || g_modal.open || g_kbd.open ||
                         bu_toast_is_active(now);
            wait_ms = moving ? 16 : 60;
        }
        int nev = bu_loop_wait(wait_ms, evs, 32, &dirty);
        if (dirty) needs_redraw = 1;
        now = bp_now_ms();
        {
            static BpEcoMode s_eco = BP_ECO_OFF;
            static uint32_t s_eco_ms = 0;
            if (!s_eco_ms || (uint32_t)(now - s_eco_ms) >= 1000u) {
                s_eco_ms = now ? now : 1u;
                current_power_modes(NULL, &s_eco);
            }
            if (bp_led_screen_follow("jellyfin", 30, s_eco != BP_ECO_OFF))
                bp_led_claim_owner("jellyfin", 30);
        }

        /* ffmpeg keeps decoding the picture behind a dark panel: screen-off eco must not starve it */
        int floor_khz = 0;
        if (g_scr == SCR_PLAYER && bp_is_screen_off()) {
            VPlayerState vp_floor;
            vplayer_get_state(&vp_floor);
            if (vp_floor.active && !vp_floor.paused) floor_khz = 1608000;
        }
        bi_powertuner_audio_floor(floor_khz, 4);

        /* Adaptive clock: full speed for video (decoded even behind a dark panel), little for lists */
        {
            int need_khz = 408000, need_cores = 2;
            if (g_scr == SCR_PLAYER) {
                VPlayerState vp_need;
                vplayer_get_state(&vp_need);
                if (vp_need.active && !vp_need.paused) { need_khz = 1608000; need_cores = 4; }
            }
            bi_powertuner_adapt(need_khz, need_cores, 1);
            if (nev > 0) bi_powertuner_adapt_boost(1200000, 1500);
        }

        if (bp_is_screen_off() || g_scr == SCR_PLAYER || g_scr != prev_scr || bp_input_is_hold_active()) {
            held_dir = -1;
            prev_scr = g_scr;
        }
        if (nev == 0 && held_dir >= 0 && !bp_is_screen_off() && g_scr != SCR_PLAYER &&
            !g_modal.open && !g_kbd.open && !g_menu.open &&
            (int32_t)(now - next_repeat_ms) >= 0) {
            evs[0].kind = BP_EV_DIR_PRESS;
            evs[0].btn = (BpButton)held_dir;
            evs[0].value = 1;
            nev = 1;
            next_repeat_ms = now + BP_REPEAT_STEP_MS;
        }

        for (int ei = 0; ei < nev; ei++) {
            BpInputEvent ev = evs[ei];
            needs_redraw = 1;
            if (ev.kind == BP_EV_QUIT) {
                running = 0;
                break;
            }
            if (ev.kind == BP_EV_DIR_RELEASE && held_dir == (int)ev.btn) {
                held_dir = -1;
            }
            if (ev.kind == BP_EV_FN_CHANGED) {
                held_dir = -1;
                BpInputConfig icfg;
                bp_input_get_config(&icfg);
                bp_input_set_hold(bp_fn_action_holds(icfg.fn_action) ? ev.value : 0);
                if (bp_fn_action_dims(icfg.fn_action)) {
                    bp_dim_set(ev.value ? 1 : 0, 20, 120);
                }
                if (bp_fn_action_blanks(icfg.fn_action)) {
                    if (ev.value) bu_screen_off();
                    else if (bp_is_screen_off()) bp_screen_wake();
                }
                if (bp_fn_action_pauses(icfg.fn_action)) {
                    if (g_scr == SCR_PLAYER) vplayer_set_paused(ev.value ? 1 : 0);
                    else (void)bi_fn_pause_apply(ev.value);
                }
                continue;
            }
            if (ev.kind != BP_EV_PRESS && ev.kind != BP_EV_DIR_PRESS) continue;
            if (ev.kind == BP_EV_DIR_PRESS && ev.value == 1 && !bp_is_screen_off() &&
                g_scr != SCR_PLAYER && !bp_input_is_hold_active()) {
                if (held_dir != (int)ev.btn) {
                    held_dir = (int)ev.btn;
                    next_repeat_ms = now + BP_REPEAT_DELAY_MS;
                }
            }
            BpButton btn = ev.btn;

            if (bp_is_screen_off()) {
                if (ev.kind == BP_EV_PRESS && (btn == BP_BTN_SELECT || btn == BP_BTN_MENU)) {
                    bp_screen_wake();
                }
                continue;
            }

            if (ev.kind == BP_EV_PRESS && (btn == BP_BTN_F1 || btn == BP_BTN_F2)) {
                BpInputConfig icfg;
                bp_input_get_config(&icfg);
                handle_quick_key((btn == BP_BTN_F1) ? icfg.f1_action : icfg.f2_action);
                continue;
            }

            /* 1. Modal dialog priority */
            if (g_modal.open) {
                BuModalResult mres = bu_modal_handle_input(&g_modal, &ev);
                if (mres != BU_MODAL_RES_PENDING) {
                    if (g_modal_target == MODAL_POWEROFF) {
                        if (mres == BU_MODAL_RES_PRIMARY) {
                            do_poweroff = 1;
                            running = 0;
                        } else if (mres == BU_MODAL_RES_TERTIARY) {
                            if (g_scr == SCR_PLAYER) stop_video_and_exit(0);
                            bi_player_preempt_others(BI_PLAYER_NONE);
                            bu_screen_off();
                            (void)bp_system_deep_sleep();
                            g_last_theme_poll_ms = 0;
                            g_last_route_poll_ms = 0;
                            needs_redraw = 1;
                            bu_toast_show(bu_tr("已从深度休眠唤醒", "Woke from Deep Sleep"), BU_TOAST_OK, 1800);
                        }
                    } else if (g_modal_target == MODAL_DEL_OFFLINE_SERIES &&
                               mres == BU_MODAL_RES_PRIMARY) {
                        if (g_modal_offline_card.is_series_group) {
                            int dc = delete_offline_series(&g_modal_offline_card);
                            load_tab_data(TAB_OFFLINE);
                            char msg[64];
                            if (dc > 0) snprintf(msg, sizeof(msg), bu_tr("已删除 %d 集离线缓存", "Deleted %d cached episodes"), dc);
                            else snprintf(msg, sizeof(msg), "%s", bu_tr("删除失败或正在下载中", "Delete failed or downloading"));
                            show_toast(msg);
                        }
                    }
                    g_modal_target = MODAL_NONE;
                    memset(&g_modal_offline_card, 0, sizeof(g_modal_offline_card));
                }
                continue;
            }

            /* 2. Virtual keyboard priority */
            if (g_kbd.open) {
                BuKbdResult kres = bu_kbd_handle_input(&g_kbd, &ev);
                if (kres == BU_KBD_RES_SUBMITTED) {
                    if (g_kbd_target == KBD_LOGIN_SERVER) {
                        pthread_mutex_lock(&g_auth_mu);
                        int idx = jf_config_add_server(&g_cfg, g_kbd.buf);
                        if (idx >= 0) {
                            jf_config_select_server(&g_cfg, idx);
                        } else {
                            snprintf(g_cfg.server, sizeof(g_cfg.server), "%s", g_kbd.buf);
                            size_t sl = strlen(g_cfg.server);
                            while (sl > 0 && g_cfg.server[sl - 1] == '/') g_cfg.server[--sl] = '\0';
                        }
                        JfConfig cfg = g_cfg;
                        pthread_mutex_unlock(&g_auth_mu);
                        jf_save_config("config.ini", &cfg);
                        show_toast_tone(bu_tr("已保存服务器地址", "Server URL saved"), BU_TOAST_OK);
                    } else if (g_kbd_target == KBD_LOGIN_USER) {
                        pthread_mutex_lock(&g_auth_mu);
                        snprintf(g_cfg.username, sizeof(g_cfg.username), "%.*s",
                                 (int)(sizeof(g_cfg.username) - 1), g_kbd.buf);
                        JfConfig cfg = g_cfg;
                        pthread_mutex_unlock(&g_auth_mu);
                        jf_save_config("config.ini", &cfg);
                    } else if (g_kbd_target == KBD_LOGIN_PASS) {
                        pthread_mutex_lock(&g_auth_mu);
                        snprintf(g_cfg.password, sizeof(g_cfg.password), "%.*s",
                                 (int)(sizeof(g_cfg.password) - 1), g_kbd.buf);
                        JfConfig cfg = g_cfg;
                        pthread_mutex_unlock(&g_auth_mu);
                        jf_save_config("config.ini", &cfg);
                    } else if (g_kbd_target == KBD_SEARCH) {
                        snprintf(g_search_term, sizeof(g_search_term), "%.*s",
                                 (int)(sizeof(g_search_term) - 1), g_kbd.buf);
                        g_search_active = (g_search_term[0] != '\0');
                        if (g_scr == SCR_FOLDER && g_folder_depth > 0) {
                            g_folders[g_folder_depth - 1].page = 0;
                            g_folders[g_folder_depth - 1].sel = 0;
                            load_current_folder();
                        } else if (g_search_active && g_online && g_folder_depth < FOLDER_STACK_MAX) {
                            FolderLevel *lv = &g_folders[g_folder_depth++];
                            memset(lv, 0, sizeof(*lv));
                            snprintf(lv->title, sizeof(lv->title), "%s", bu_tr("全库搜索", "Search"));
                            load_current_folder();
                            nav_push(SCR_FOLDER);
                        }
                    }
                    g_kbd_target = KBD_NONE;
                } else if (kres == BU_KBD_RES_CANCELLED) {
                    g_kbd_target = KBD_NONE;
                }
                continue;
            }

            /* 3. Unified BuMenu & R1 submenus priority */
            if (g_menu_kind != MENU_NONE && g_menu.open) {
                if (!g_menu.sub_open && ev.kind == BP_EV_PRESS && btn == BP_BTN_MENU) {
                    close_all_menus();
                    continue;
                }
                if (!g_menu.sub_open && g_menu.selected >= 0 && g_menu.selected < g_menu.count &&
                    g_menu.items[g_menu.selected].id == MI_AV_DELAY &&
                    ev.kind == BP_EV_PRESS && (btn == BP_BTN_L2 || btn == BP_BTN_R2)) {
                    step_av_delay((btn == BP_BTN_L2) ? 1 : -1);
                    continue;
                }
                int act_id = 0;
                bu_menu_handle_input(&g_menu, &ev, &act_id);
                if (!g_menu.open) {
                    if (g_menu_parent != MENU_NONE) {
                        if (g_menu_parent == MENU_PLAYER) open_player_menu();
                        else open_global_menu();
                    } else {
                        g_menu_kind = MENU_NONE;
                    }
                } else if (act_id != 0) {
                    handle_menu_activated(act_id);
                }
                continue;
            }

            if (g_scr == SCR_PLAYER && bp_dim_is_active()) g_dim_hint_until = now + BU_DIM_HINT_MS;

            /* In the player, B leaves the dim page first instead of stopping playback */
            if (ev.kind == BP_EV_PRESS && (btn == BP_BTN_SELECT ||
                                           (btn == BP_BTN_B && g_scr == SCR_PLAYER && bp_dim_is_active()))) {
                int on = !bp_dim_is_active();
                bp_dim_set(on, 20, 120);
                if (on && g_scr == SCR_PLAYER) g_dim_hint_until = now + BU_DIM_HINT_MS;
                else show_toast(on ? bu_tr("已开启暗屏模式", "Dim Mode ON")
                                   : bu_tr("已关闭暗屏模式", "Dim Mode OFF"));
                continue;
            }

            if (g_scr == SCR_PLAYER) {
                g_osd_until = now + 3500;
                VPlayerState vp_err_chk;
                vplayer_get_state(&vp_err_chk);
                if (vp_err_chk.has_error) {
                    if (btn == BP_BTN_A && !g_play_is_local && g_play_quality != JF_QUAL_DIRECT) {
                        g_play_quality = JF_QUAL_DIRECT;
                        show_toast(bu_tr("正在切换原画直连重试…", "Retrying with DirectPlay..."));
                        start_video_at(g_play_base_sec);
                    } else if (btn == BP_BTN_B) {
                        stop_video_and_exit(g_play_from_eps);
                    }
                    continue;
                }
                if (g_next_countdown) {
                    if (btn == BP_BTN_A) { g_next_countdown = 0; switch_episode_offset(1); }
                    else if (btn == BP_BTN_B) { g_next_countdown = 0; stop_video_and_exit(g_play_from_eps); }
                    continue;
                }
                if (btn == BP_BTN_B) {
                    stop_video_and_exit(0);
                } else if (btn == BP_BTN_A) {
                    vplayer_toggle_pause();
                    VPlayerState vp; vplayer_get_state(&vp);
                    report_async("progress", &g_play_item, vp.position_sec, vp.paused,
                                 g_play_quality == JF_QUAL_DIRECT, g_play_session_id);
                } else if (btn == BP_BTN_X || btn == BP_BTN_MENU) {
                    held_dir = -1;
                    open_player_menu();
                } else if (btn == BP_BTN_Y) {
                    g_scale_mode = (g_scale_mode + 1) % VP_SCALE_COUNT;
                    vplayer_set_scale_mode(g_scale_mode);
                    settings_save();
                    show_toast(vplayer_scale_mode_label(g_scale_mode));
                } else if (btn == BP_BTN_START) {
                    g_osd_until = now + 4500;
                } else if (btn == BP_BTN_LEFT || btn == BP_BTN_RIGHT ||
                           btn == BP_BTN_L2 || btn == BP_BTN_R2) {
                    double delta = (btn == BP_BTN_LEFT) ? -10.0 : (btn == BP_BTN_RIGHT) ? 10.0 :
                                   (btn == BP_BTN_L2) ? -60.0 : 60.0;
                    if (!g_seek_pending) {
                        VPlayerState vp; vplayer_get_state(&vp);
                        g_seek_target = vp.position_sec;
                        g_seek_was_paused = vp.paused;
                    }
                    g_seek_target += delta;
                    if (g_seek_target < 0.0) g_seek_target = 0.0;
                    if (g_play_item.duration_sec > 2.0 && g_seek_target > g_play_item.duration_sec - 2.0) {
                        g_seek_target = g_play_item.duration_sec - 2.0;
                    }
                    g_seek_pending = 1;
                    g_seek_deadline = now + 500;
                } else if (btn == BP_BTN_L1) {
                    switch_episode_offset(-1);
                } else if (btn == BP_BTN_R1) {
                    switch_episode_offset(1);
                }
                continue;
            }

            if (btn == BP_BTN_MENU) {
                held_dir = -1;
                open_global_menu();
                continue;
            }

            if (g_scr == SCR_LOGIN) {
                if (g_qc_secret[0]) {
                    if (btn == BP_BTN_B) {
                        jf_api_cancel_pending();
                        g_qc_code[0] = '\0';
                        g_qc_secret[0] = '\0';
                        g_login_err[0] = '\0';
                    }
                } else if (btn == BP_BTN_UP && g_login_row > 0) {
                    g_login_row--;
                } else if (btn == BP_BTN_DOWN && g_login_row < 5) {
                    g_login_row++;
                } else if ((btn == BP_BTN_L1 || btn == BP_BTN_R1) && g_cfg.server_count > 1) {
                    jf_api_cancel_pending();
                    pthread_mutex_lock(&g_auth_mu);
                    jf_config_cycle_server(&g_cfg, btn == BP_BTN_L1 ? -1 : 1);
                    JfConfig cfg = g_cfg;
                    pthread_mutex_unlock(&g_auth_mu);
                    jf_save_config("config.ini", &cfg);
                    try_auto_login_async(0);
                } else if (g_login_row == 2 && (btn == BP_BTN_LEFT || btn == BP_BTN_RIGHT) && g_cfg.server_count > 1) {
                    jf_api_cancel_pending();
                    pthread_mutex_lock(&g_auth_mu);
                    jf_config_cycle_server(&g_cfg, btn == BP_BTN_LEFT ? -1 : 1);
                    JfConfig cfg = g_cfg;
                    pthread_mutex_unlock(&g_auth_mu);
                    jf_save_config("config.ini", &cfg);
                    show_toast(cfg.server);
                } else if (btn == BP_BTN_A) {
                    if (g_login_row == 0) {
                        if (g_api_busy && (g_ui_busy_kind == JF_JOB_AUTO_LOGIN || g_ui_busy_kind == JF_JOB_QC_INIT)) {
                            show_toast(bu_tr("正在连接，请稍候...", "Connecting, please wait..."));
                        } else {
                            g_login_err[0] = '\0';
                            JfApiReq r;
                            memset(&r, 0, sizeof(r));
                            r.kind = JF_JOB_QC_INIT;
                            jf_api_post_req(&r);
                        }
                    } else if (g_login_row == 1) {
                        if (g_api_busy && (g_ui_busy_kind == JF_JOB_AUTO_LOGIN || g_ui_busy_kind == JF_JOB_QC_INIT)) {
                            show_toast(bu_tr("正在连接，请稍候...", "Connecting, please wait..."));
                        } else {
                            try_auto_login_async(0);
                        }
                    } else if (g_login_row == 2) {
                        g_kbd_target = KBD_LOGIN_SERVER;
                        bu_kbd_init(&g_kbd, bu_tr("服务器地址 (http://...)", "Server URL"),
                                    g_cfg.server, sizeof(g_cfg.server) - 1, 0);
                    } else if (g_login_row == 3) {
                        g_kbd_target = KBD_LOGIN_USER;
                        bu_kbd_init(&g_kbd, bu_tr("用户名", "Username"),
                                    g_cfg.username, sizeof(g_cfg.username) - 1, 0);
                    } else if (g_login_row == 4) {
                        g_kbd_target = KBD_LOGIN_PASS;
                        bu_kbd_init(&g_kbd, bu_tr("密码", "Password"),
                                    g_cfg.password, sizeof(g_cfg.password) - 1, 1);
                    } else if (g_login_row == 5) {
                        auth_set_online(0);
                        g_tab = TAB_OFFLINE;
                        load_tab_data(TAB_OFFLINE);
                        nav_reset(SCR_BROWSE);
                    }
                } else if (btn == BP_BTN_X) {
                    JfConfig cfg;
                    auth_snapshot(&cfg, NULL, NULL);
                    jf_load_config("config.ini", &cfg);
                    pthread_mutex_lock(&g_auth_mu);
                    g_cfg = cfg;
                    pthread_mutex_unlock(&g_auth_mu);
                    settings_load();
                    try_auto_login_async(0);
                } else if (btn == BP_BTN_Y) {
                    auth_set_online(0);
                    g_tab = TAB_OFFLINE;
                    load_tab_data(TAB_OFFLINE);
                    nav_reset(SCR_BROWSE);
                } else if (btn == BP_BTN_B) {
                    g_want_quit = 1;
                }
            } else if (g_scr == SCR_BROWSE) {
                if (btn == BP_BTN_B) {
                    jf_api_cancel_pending();
                    g_want_quit = 1;
                } else if (btn == BP_BTN_L1) {
                    g_initial_home_fallback = 0;
                    g_tab = (UiTab)((g_tab + TAB_COUNT - 1) % TAB_COUNT);
                    load_tab_data_ex(g_tab, 0);
                } else if (btn == BP_BTN_R1) {
                    g_initial_home_fallback = 0;
                    g_tab = (UiTab)((g_tab + 1) % TAB_COUNT);
                    load_tab_data_ex(g_tab, 0);
                } else if (btn == BP_BTN_START) {
                    if (g_detail_item.id[0] &&
                        strcmp(g_detail_item.type, "Series") != 0 &&
                        !is_container_item(&g_detail_item)) {
                        launch_detail_playback();
                    } else if (g_resume_list.count > 0) {
                        const JfItem *ri = &g_resume_list.items[0];
                        if (strcmp(ri->type, "Series") != 0 && !is_container_item(ri)) {
                            open_detail_for(ri, 0, -1);
                            launch_detail_playback();
                        } else {
                            handle_browse_open(ri);
                        }
                    } else {
                        show_toast(bu_tr("暂无可继续播放的视频", "Nothing to resume"));
                    }
                } else if (g_tab == TAB_RESUME) {
                    grid_move(&g_grid_sel[TAB_RESUME], g_resume_list.count, btn);
                    if (btn == BP_BTN_X && g_online) {
                        g_kbd_target = KBD_SEARCH;
                        bu_kbd_init(&g_kbd, bu_tr("搜索媒体", "Search Media"),
                                    g_search_term, sizeof(g_search_term) - 1, 0);
                    } else if (btn == BP_BTN_Y) {
                        g_sort_mode = (g_sort_mode + 1) % JF_SORT_COUNT;
                        on_sort_changed(1);
                    } else if (btn == BP_BTN_A && g_grid_sel[TAB_RESUME] >= 0 && g_grid_sel[TAB_RESUME] < g_resume_list.count) {
                        handle_browse_open(&g_resume_list.items[g_grid_sel[TAB_RESUME]]);
                    }
                } else if (g_tab == TAB_LATEST) {
                    grid_move(&g_grid_sel[TAB_LATEST], g_latest_list.count, btn);
                    if (btn == BP_BTN_X && g_online) {
                        g_kbd_target = KBD_SEARCH;
                        bu_kbd_init(&g_kbd, bu_tr("搜索媒体", "Search Media"),
                                    g_search_term, sizeof(g_search_term) - 1, 0);
                    } else if (btn == BP_BTN_Y) {
                        g_sort_mode = (g_sort_mode + 1) % JF_SORT_COUNT;
                        on_sort_changed(1);
                    } else if (btn == BP_BTN_A && g_grid_sel[TAB_LATEST] >= 0 && g_grid_sel[TAB_LATEST] < g_latest_list.count) {
                        handle_browse_open(&g_latest_list.items[g_grid_sel[TAB_LATEST]]);
                    }
                } else if (g_tab == TAB_LIBRARIES) {
                    if (btn == BP_BTN_UP && g_lib_sel > 0) g_lib_sel--;
                    else if (btn == BP_BTN_DOWN && g_lib_sel + 1 < g_lib_cnt) g_lib_sel++;
                    else if (btn == BP_BTN_X && g_online) {
                        g_kbd_target = KBD_SEARCH;
                        bu_kbd_init(&g_kbd, bu_tr("搜索媒体", "Search Media"),
                                    g_search_term, sizeof(g_search_term) - 1, 0);
                    } else if (btn == BP_BTN_Y) load_tab_data(TAB_LIBRARIES);
                    else if (btn == BP_BTN_A && g_lib_sel >= 0 && g_lib_sel < g_lib_cnt) {
                        g_folder_depth = 0;
                        open_folder(g_libs[g_lib_sel].id, g_libs[g_lib_sel].name);
                    }
                } else if (g_tab == TAB_OFFLINE) {
                    grid_move(&g_grid_sel[TAB_OFFLINE], g_offline_card_cnt, btn);
                    if (btn == BP_BTN_A && g_grid_sel[TAB_OFFLINE] >= 0 && g_grid_sel[TAB_OFFLINE] < g_offline_card_cnt) {
                        const OfflineCard *card = &g_offline_cards[g_grid_sel[TAB_OFFLINE]];
                        if (card->is_series_group) {
                            open_offline_series(card);
                        } else {
                            open_detail_for(&card->item, 0, -1);
                        }
                    } else if (btn == BP_BTN_Y) {
                        g_sort_mode = (g_sort_mode + 1) % JF_SORT_COUNT;
                        on_sort_changed(1);
                    } else if (btn == BP_BTN_X && g_grid_sel[TAB_OFFLINE] >= 0 && g_grid_sel[TAB_OFFLINE] < g_offline_card_cnt) {
                        const OfflineCard *card = &g_offline_cards[g_grid_sel[TAB_OFFLINE]];
                        if (!card->is_series_group) {
                            if (dl_delete_item(card->item.id) == 0) {
                                show_toast(bu_tr("已删除本地视频", "Deleted cached video"));
                                load_tab_data(TAB_OFFLINE);
                            } else {
                                show_toast(bu_tr("删除失败或正在下载中", "Delete failed or downloading"));
                            }
                        } else {
                            char body[192];
                            snprintf(body, sizeof(body),
                                     bu_tr("确认删除剧集 \"%.96s\" 的全部 %d 集离线缓存吗？",
                                           "Delete cached series \"%.96s\" (%d episodes)?"),
                                     card->item.series_name[0] ? card->item.series_name : card->item.name,
                                     card->ep_count);
                            g_modal_target = MODAL_DEL_OFFLINE_SERIES;
                            g_modal_offline_card = *card;
                            bu_modal_open(&g_modal, BU_MODAL_CONFIRM,
                                          bu_tr("删除离线剧集", "Delete Cached Series"),
                                          body,
                                          bu_tr("确认删除", "Delete"),
                                          bu_tr("取消", "Cancel"));
                        }
                    }
                } else if (g_tab == TAB_DOWNLOADS) {
                    DlJobSnap jobs[64];
                    int jn = dl_get_jobs(jobs, 64);
                    if (btn == BP_BTN_UP && g_dl_sel > 0) g_dl_sel--;
                    else if (btn == BP_BTN_DOWN && g_dl_sel + 1 < jn) g_dl_sel++;
                    else if (btn == BP_BTN_X) {
                        dl_clear_finished_jobs();
                        g_dl_sel = 0;
                    } else if (btn == BP_BTN_A && g_dl_sel >= 0 && g_dl_sel < jn) {
                        if (jobs[g_dl_sel].state == DL_ST_RUNNING || jobs[g_dl_sel].state == DL_ST_QUEUED) {
                            dl_cancel_job(jobs[g_dl_sel].job_id);
                        } else if (jobs[g_dl_sel].state == DL_ST_FAILED || jobs[g_dl_sel].state == DL_ST_CANCELLED) {
                            dl_retry_job(jobs[g_dl_sel].job_id);
                        }
                    }
                }
            } else if (g_scr == SCR_FOLDER) {
                FolderLevel *cur = (g_folder_depth > 0) ? &g_folders[g_folder_depth - 1] : NULL;
                if (btn == BP_BTN_B) {
                    jf_api_cancel_pending();
                    if (g_search_active) {
                        g_search_active = 0;
                        g_search_term[0] = '\0';
                        if (cur && !cur->parent_id[0]) {
                            g_folder_depth = 0;
                            nav_pop();
                        } else {
                            load_current_folder();
                        }
                    } else if (g_folder_depth > 1) {
                        g_folder_depth--;
                        load_current_folder();
                    } else {
                        g_folder_depth = 0;
                        nav_pop();
                    }
                } else if (cur) {
                    grid_move(&cur->sel, g_folder_items.count, btn);
                    if (btn == BP_BTN_START) {
                        if (g_detail_item.id[0] && strcmp(g_detail_item.type, "Series") != 0 &&
                            !is_container_item(&g_detail_item)) {
                            launch_detail_playback();
                        } else if (g_resume_list.count > 0 && strcmp(g_resume_list.items[0].type, "Series") != 0) {
                            open_detail_for(&g_resume_list.items[0], 0, -1);
                            launch_detail_playback();
                        } else {
                            show_toast(bu_tr("暂无可继续播放的视频", "Nothing to resume"));
                        }
                    } else if (btn == BP_BTN_L2 && cur->page > 0) {
                        cur->page--;
                        cur->sel = 0;
                        load_current_folder();
                    } else if (btn == BP_BTN_R2 && (cur->page + 1) * LIB_PAGE_SIZE < g_folder_items.total) {
                        cur->page++;
                        cur->sel = 0;
                        load_current_folder();
                    } else if (btn == BP_BTN_X && g_online) {
                        g_kbd_target = KBD_SEARCH;
                        bu_kbd_init(&g_kbd, bu_tr("搜索当前目录", "Search Folder"),
                                    g_search_term, sizeof(g_search_term) - 1, 0);
                    } else if (btn == BP_BTN_Y) {
                        g_sort_mode = (g_sort_mode + 1) % JF_SORT_COUNT;
                        on_sort_changed(1);
                    } else if (btn == BP_BTN_A && cur->sel >= 0 && cur->sel < g_folder_items.count) {
                        handle_browse_open(&g_folder_items.items[cur->sel]);
                    }
                }
            } else if (g_scr == SCR_SEASONS) {
                if (btn == BP_BTN_B) {
                    jf_api_cancel_pending();
                    nav_pop();
                } else if (btn == BP_BTN_UP && g_season_sel > 0) g_season_sel--;
                else if (btn == BP_BTN_DOWN && g_season_sel + 1 < g_seasons.count) g_season_sel++;
                else if (btn == BP_BTN_START) {
                    if (g_detail_item.id[0] && strcmp(g_detail_item.type, "Series") != 0 &&
                        !is_container_item(&g_detail_item)) {
                        launch_detail_playback();
                    } else if (g_resume_list.count > 0 && strcmp(g_resume_list.items[0].type, "Series") != 0) {
                        open_detail_for(&g_resume_list.items[0], 0, -1);
                        launch_detail_playback();
                    } else {
                        show_toast(bu_tr("暂无可继续播放的视频", "Nothing to resume"));
                    }
                } else if (btn == BP_BTN_A && g_season_sel >= 0 && g_season_sel < g_seasons.count) {
                    g_cur_season = g_seasons.items[g_season_sel];
                    jf_item_list_free(&g_episodes);
                    g_ep_is_offline = 0;
                    g_ep_sel = 0;
                    g_ep_scroll = 0;
                    poster_clear_queue();
                    nav_push(SCR_EPISODES);
                    JfApiReq r;
                    memset(&r, 0, sizeof(r));
                    r.kind = JF_JOB_EPISODES;
                    snprintf(r.series_id, sizeof(r.series_id), "%s", g_cur_series.id);
                    snprintf(r.season_id, sizeof(r.season_id), "%s", g_cur_season.id);
                    jf_api_post_req(&r);
                }
            } else if (g_scr == SCR_EPISODES) {
                if (btn == BP_BTN_B) {
                    jf_api_cancel_pending();
                    if (g_ep_is_offline) {
                        load_tab_data(TAB_OFFLINE);
                        g_ep_is_offline = 0;
                    }
                    nav_pop();
                } else if (btn == BP_BTN_UP && g_ep_sel > 0) g_ep_sel--;
                else if (btn == BP_BTN_DOWN && g_ep_sel + 1 < g_episodes.count) g_ep_sel++;
                else if (btn == BP_BTN_A && g_ep_sel >= 0 && g_ep_sel < g_episodes.count) {
                    open_detail_for(&g_episodes.items[g_ep_sel], 1, g_ep_sel);
                } else if (btn == BP_BTN_X && g_ep_sel >= 0 && g_ep_sel < g_episodes.count) {
                    const JfItem *ep = &g_episodes.items[g_ep_sel];
                    if (g_ep_is_offline) {
                        if (dl_delete_item(ep->id) == 0) {
                            show_toast(bu_tr("已删除本地视频", "Deleted cached video"));
                            load_tab_data(TAB_OFFLINE);
                            populate_offline_episodes(g_offline_series_key, g_offline_series_by_id);
                            if (g_episodes.count <= 0) {
                                g_ep_is_offline = 0;
                                nav_pop();
                            } else if (g_ep_sel >= g_episodes.count) {
                                g_ep_sel = g_episodes.count - 1;
                            }
                        } else {
                            show_toast(bu_tr("删除失败或正在下载中", "Delete failed or downloading"));
                        }
                    } else {
                        int rc = dl_enqueue_item(ep, jf_pick_default_audio(ep),
                                                 jf_pick_default_sub(ep, g_cfg.sub_lang),
                                                 g_cfg.quality, g_cfg.download_mode);
                        show_toast(rc > 0 ? bu_tr("已加入下载队列", "Added to download queue")
                                          : bu_tr("已在下载队列中", "Already in queue"));
                    }
                } else if (btn == BP_BTN_Y && !g_ep_is_offline && g_episodes.count > 0) {
                    int n = dl_enqueue_season(&g_episodes, g_cfg.quality, g_cfg.download_mode, g_cfg.sub_lang);
                    char m[64];
                    snprintf(m, sizeof(m), bu_tr("已添加 %d 集到下载队列", "Queued %d episodes"), n > 0 ? n : 0);
                    show_toast(m);
                } else if (btn == BP_BTN_START) {
                    if (g_detail_item.id[0] && strcmp(g_detail_item.type, "Series") != 0 &&
                        !is_container_item(&g_detail_item)) {
                        launch_detail_playback();
                    } else if (g_resume_list.count > 0 && strcmp(g_resume_list.items[0].type, "Series") != 0) {
                        open_detail_for(&g_resume_list.items[0], 0, -1);
                        launch_detail_playback();
                    } else {
                        show_toast(bu_tr("暂无可继续播放的视频", "Nothing to resume"));
                    }
                }
            } else if (g_scr == SCR_DETAIL) {
                if (btn == BP_BTN_B) {
                    if (g_play_from_eps && g_play_ep_idx >= 0 && g_play_ep_idx < g_episodes.count &&
                        strcmp(g_episodes.items[g_play_ep_idx].id, g_detail_item.id) == 0) {
                        g_episodes.items[g_play_ep_idx].played = g_detail_item.played;
                        g_episodes.items[g_play_ep_idx].resume_sec = g_detail_item.resume_sec;
                    }
                    nav_pop();
                } else if (btn == BP_BTN_UP && g_detail_row > 0) {
                    g_detail_row--;
                } else if (btn == BP_BTN_DOWN && g_detail_row < 5) {
                    g_detail_row++;
                } else if (btn == BP_BTN_START) {
                    launch_detail_playback();
                } else if (btn == BP_BTN_A || btn == BP_BTN_LEFT || btn == BP_BTN_RIGHT) {
                    int dir = (btn == BP_BTN_LEFT) ? -1 : 1;
                    if (g_detail_row == 0 && btn == BP_BTN_A) {
                        launch_detail_playback();
                    } else if (g_detail_row == 1 && g_detail_item.audio_count > 0) {
                        g_detail_audio_pos = (g_detail_audio_pos + dir + g_detail_item.audio_count) % g_detail_item.audio_count;
                    } else if (g_detail_row == 2) {
                        int total = g_detail_item.sub_count + 1;
                        int cur = g_detail_sub_pos + 1;
                        cur = (cur + dir + total) % total;
                        g_detail_sub_pos = cur - 1;
                    } else if (g_detail_row == 3) {
                        g_detail_quality = (g_detail_quality + dir + JF_QUAL_COUNT) % JF_QUAL_COUNT;
                    } else if (g_detail_row == 4 && btn == BP_BTN_A) {
                        if (dl_has_local_video(g_detail_item.id)) {
                            if (dl_delete_item(g_detail_item.id) == 0)
                                show_toast(bu_tr("已删除本地缓存", "Local cache deleted"));
                        } else if (g_online) {
                            int aidx = (g_detail_audio_pos >= 0 && g_detail_audio_pos < g_detail_item.audio_count)
                                       ? g_detail_item.audios[g_detail_audio_pos].index : -1;
                            int sidx = (g_detail_sub_pos >= 0 && g_detail_sub_pos < g_detail_item.sub_count)
                                       ? g_detail_item.subs[g_detail_sub_pos].index : -1;
                            int rc = dl_enqueue_item(&g_detail_item, aidx, sidx,
                                                     g_detail_quality, g_cfg.download_mode);
                            show_toast(rc > 0 ? bu_tr("已加入离线下载队列", "Added to download queue")
                                              : bu_tr("已在下载队列中", "Already in queue"));
                        }
                    } else if (g_detail_row == 5 && btn == BP_BTN_A && g_online) {
                        int np = !g_detail_item.played;
                        g_detail_item.played = np;
                        if (np) g_detail_item.resume_sec = 0.0;
                        set_played_async(g_detail_item.id, np);
                        show_toast(np ? bu_tr("已标记为已看", "Marked watched")
                                      : bu_tr("已标记为未看", "Marked unwatched"));
                    }
                }
            }
        }

        if (bp_is_screen_off()) {
            if (g_scr == SCR_PLAYER) {
                vplayer_tick_headless();
            }
            continue;
        }

        int toast_anim = (g_toast_redraw_until != 0 && (int32_t)(now - g_toast_redraw_until) < 0);
        if (!toast_anim && g_toast_redraw_until != 0) {
            g_toast_redraw_until = 0;
            needs_redraw = 1;
        }
        int menu_anim = (g_menu.open && ((uint32_t)(now - g_menu.open_ms) < 350u ||
                                         (g_menu.sub_open && (uint32_t)(now - g_menu.sub_open_ms) < 350u)));
        int modal_anim = (g_modal.open && (uint32_t)(now - g_modal.open_ms) < 350u);
        int player_active = 0;
        if (g_scr == SCR_PLAYER) {
            VPlayerState pvp;
            vplayer_get_state(&pvp);
            player_active = (!pvp.paused || g_seek_pending || g_next_countdown ||
                             (int32_t)(now - g_osd_until) < 0);
        }
        static uint32_t dim_drawn_sig = 0;
        int dim_page = 0;
        if (g_scr == SCR_PLAYER && bp_dim_is_active() && !g_menu.open && !g_kbd.open && !g_modal.open) {
            VPlayerState dvp;
            vplayer_get_state(&dvp);
            dim_page = !dvp.has_error;
        }
        if (dim_page) {
            vplayer_tick_headless();
            BuDimModel dm;
            player_dim_model(&dm, now);
            static int shown_toast;
            int toast = bu_toast_is_active(now);
            uint32_t sig = bu_dim_signature(&dm);
            needs_redraw = 0;
            if (sig == dim_drawn_sig && toast == shown_toast) continue;
            dim_drawn_sig = sig;
            shown_toast = toast;
            bu_gfx_clear(COL_BG);
            bu_dim_draw_gfx(&dm);
            bu_toast_render(now);
            bu_gfx_present();
            continue;
        }
        dim_drawn_sig = 0;

        if (!needs_redraw && !player_active && !menu_anim && !modal_anim && !toast_anim) {
            continue;
        }
        needs_redraw = 0;

        if (g_scr == SCR_LOGIN) render_login();
        else if (g_scr == SCR_BROWSE) render_browse();
        else if (g_scr == SCR_FOLDER) render_folder();
        else if (g_scr == SCR_SEASONS) render_seasons();
        else if (g_scr == SCR_EPISODES) render_episodes();
        else if (g_scr == SCR_DETAIL) render_detail();
        else if (g_scr == SCR_PLAYER) render_player();

        if (g_menu.open) bu_menu_render(&g_menu, now);
        if (g_kbd.open) bu_kbd_render(&g_kbd);
        if (g_modal.open) bu_modal_render(&g_modal, now);
        bu_toast_render(now);

        uint32_t pt0 = bp_now_ms();
        bu_gfx_present();
        uint32_t pt1 = bp_now_ms();
        last_present_dur = pt1 - pt0;
        last_present_ms = pt1;
    }

    if (!do_poweroff) bi_splash_cover(NULL, NULL, BI_SPLASH_HOLD_RETURN);
    if (g_scr == SCR_PLAYER) stop_video_and_exit(0);
    http_set_abort(1);
    reporter_shutdown();
    jf_api_shutdown();
    poster_shutdown();
    dl_shutdown();
    vplayer_shutdown();
    jf_item_list_free(&g_resume_list);
    jf_item_list_free(&g_latest_list);
    jf_item_list_free(&g_folder_items);
    jf_item_list_free(&g_seasons);
    jf_item_list_free(&g_episodes);
    bp_led_release_owner("jellyfin");
    bu_gfx_shutdown();
    bp_shutdown();
    if (do_poweroff) bp_system_poweroff();
    return 0;
}

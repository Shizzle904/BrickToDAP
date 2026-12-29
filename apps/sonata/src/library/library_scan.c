#define _GNU_SOURCE
#include "library.h"
#include "cue_parser.h"
#include "orphan.h"
#include "brick_file.h"
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

Song *g_songs;
int   g_nsongs;

typedef struct { Song s; long long mt, sz; } Rec;
typedef struct {
    char      cue_path[512];
    long long cue_mt;
    long long cue_sz;
    char      audio_path[512];
    long long audio_mt;
    long long audio_sz;
    uint16_t  track_no;
} CueCacheRec;

typedef struct { char *path; struct stat st; } ScanFile;
typedef struct { dev_t dev; ino_t ino; } ExpFileId;

typedef struct {
    Rec          *recs;
    int           nrecs, caprecs;
    Rec          *cache;
    int           ncache;
    CueCacheRec  *cue_cache;
    int           ncue_cache, capcue_cache;
    CueCacheRec  *new_cues;
    int           nnew_cues, capnew_cues;
    ScanFile     *audio_files;
    int           naudio, capaudio;
    char        **cue_files;
    int           ncue, capcue;
    ExpFileId    *expanded;
    int           nexp, capexp;
    int           dirty;
    int           cue_cache_hits;
    int           recover;
    int           aborted;
    size_t        rootlen;
    ScanCB        cb;
    volatile int *abort_flag;
} ScanCtx;

static int s_last_cue_cache_hits = 0;
/* Only the first scan of a run repairs interrupted tag saves: no save can be in flight then. */
static int s_recover_once = 1;

void lib_init(void) { av_log_set_level(AV_LOG_QUIET); }

int lib_scan_last_cue_cache_hits(void) {
    return __atomic_load_n(&s_last_cue_cache_hits, __ATOMIC_RELAXED);
}

/* ---------- helpers ---------- */
static int scan_aborted(ScanCtx *ctx) {
    if (ctx->aborted) return 1;
    if (ctx->abort_flag && __atomic_load_n(ctx->abort_flag, __ATOMIC_RELAXED)) {
        ctx->aborted = 1;
        return 1;
    }
    return 0;
}

static void cpy(char *d, size_t n, const char *s) {
    snprintf(d, n, "%s", s ? s : "");
    for (; *d; d++) if (*d == '\t' || *d == '\n' || *d == '\r') *d = ' ';
}

static const char *tagget(AVFormatContext *fc, const char *k) {
    AVDictionaryEntry *e = av_dict_get(fc->metadata, k, NULL, 0);
    if (e && e->value[0]) return e->value;
    for (unsigned i = 0; i < fc->nb_streams; i++) {   /* ogg/opus keep tags per stream */
        e = av_dict_get(fc->streams[i]->metadata, k, NULL, 0);
        if (e && e->value[0]) return e->value;
    }
    return NULL;
}

static void read_tags(const char *path, Song *s) {
    AVFormatContext *fc = NULL;
    snprintf(s->path, sizeof s->path, "%s", path);
    s->title[0] = s->artist[0] = s->album[0] = s->albumartist[0] = 0;
    if (avformat_open_input(&fc, path, NULL, NULL) == 0) {
        const char *aa = tagget(fc, "album_artist");
        if (!aa) aa = tagget(fc, "albumartist");
        const char *a = tagget(fc, "artist");
        if (!a) a = aa;
        cpy(s->albumartist, sizeof s->albumartist, aa);
        cpy(s->title,  sizeof s->title,  tagget(fc, "title"));
        cpy(s->artist, sizeof s->artist, a);
        cpy(s->album,  sizeof s->album,  tagget(fc, "album"));
        avformat_close_input(&fc);
    }
    if (!s->title[0]) {
        const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
        cpy(s->title, sizeof s->title, b);
        char *d = strrchr(s->title, '.'); if (d) *d = 0;
    }
}

/* Natural, case-insensitive compare; '/' sorts lowest so folders group together. */
static int natcmp(const char *a, const char *b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            const char *pa = a, *pb = b;
            while (isdigit((unsigned char)*pa)) pa++;
            while (isdigit((unsigned char)*pb)) pb++;
            long la = pa - a, lb = pb - b;
            if (la != lb) return la < lb ? -1 : 1;
            int c = strncmp(a, b, (size_t)la);
            if (c) return c < 0 ? -1 : 1;
            a = pa; b = pb;
        } else {
            int ca = *a == '/' ? 1 : tolower((unsigned char)*a);
            int cb = *b == '/' ? 1 : tolower((unsigned char)*b);
            if (ca != cb) return ca < cb ? -1 : 1;
            a++; b++;
        }
    }
    return (*a ? 1 : 0) - (*b ? 1 : 0);
}

static size_t norm_rootlen(const char *root, char *buf, size_t cap) {
    snprintf(buf, cap, "%s", root ? root : "");
    size_t n = strlen(buf);
    while (n > 1 && buf[n - 1] == '/') buf[--n] = 0;
    return (n == 1 && buf[0] == '/') ? 1 : (n + 1);
}

static const char *rel_for_sort(const char *path, size_t rootlen) {
    size_t plen = strlen(path);
    return plen > rootlen ? path + rootlen : path;
}

#if defined(__GLIBC__) && defined(_GNU_SOURCE)
static int cmp_nat_r(const void *a, const void *b, void *arg) {
    size_t rlen = *(const size_t *)arg;
    const Rec *x = (const Rec *)a, *y = (const Rec *)b;
    int c = natcmp(rel_for_sort(x->s.path, rlen),
                   rel_for_sort(y->s.path, rlen));
    if (c) return c;
    return (int)x->s.cue_track - (int)y->s.cue_track;
}

static void sort_recs_nat(Rec *arr, int n, size_t rootlen) {
    if (n <= 1) return;
    qsort_r(arr, (size_t)n, sizeof(Rec), cmp_nat_r, &rootlen);
}
#else
static size_t s_sort_rootlen = 0;
static int cmp_nat_global(const void *a, const void *b) {
    const Rec *x = (const Rec *)a, *y = (const Rec *)b;
    int c = natcmp(rel_for_sort(x->s.path, s_sort_rootlen),
                   rel_for_sort(y->s.path, s_sort_rootlen));
    if (c) return c;
    return (int)x->s.cue_track - (int)y->s.cue_track;
}

static void sort_recs_nat(Rec *arr, int n, size_t rootlen) {
    if (n <= 1) return;
    s_sort_rootlen = rootlen;
    qsort(arr, (size_t)n, sizeof(Rec), cmp_nat_global);
}
#endif

static int cmp_path(const void *a, const void *b) {
    const Rec *x = (const Rec *)a, *y = (const Rec *)b;
    int c = strcmp(x->s.path, y->s.path);
    if (c) return c;
    return (int)x->s.cue_track - (int)y->s.cue_track;
}

static int cmp_cue_cache(const void *a, const void *b) {
    const CueCacheRec *x = (const CueCacheRec *)a;
    const CueCacheRec *y = (const CueCacheRec *)b;
    int c = strcmp(x->cue_path, y->cue_path);
    if (c) return c;
    return (int)x->track_no - (int)y->track_no;
}

static int cmp_strptr(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static int cmp_exp_file_id(const void *a, const void *b) {
    const ExpFileId *x = (const ExpFileId *)a;
    const ExpFileId *y = (const ExpFileId *)b;
    if (x->dev != y->dev) return x->dev < y->dev ? -1 : 1;
    if (x->ino != y->ino) return x->ino < y->ino ? -1 : 1;
    return 0;
}

static int ext_ok(const char *name) {
    static const char *const e[] = { "mp3", "flac", "opus", "ogg", "oga", "m4a", "wav", NULL };
    const char *d = strrchr(name, '.');
    if (!d) return 0;
    for (int i = 0; e[i]; i++) if (!strcasecmp(d + 1, e[i])) return 1;
    return 0;
}

static int is_cue_ext(const char *name) {
    const char *d = strrchr(name, '.');
    return d && strcasecmp(d + 1, "cue") == 0;
}

/* ---------- cache ---------- */
static void push_cue_cache(CueCacheRec **arr, int *n, int *cap, const CueCacheRec *item) {
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 64;
        CueCacheRec *na = realloc(*arr, (size_t)nc * sizeof(CueCacheRec));
        if (!na) return;
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*n)++] = *item;
}

static void cache_load(ScanCtx *ctx, const char *file, int load_cues) {
    FILE *fp = fopen(file, "r");
    if (!fp) return;
    char line[2048];
    int cap = 0;
    while (fgets(line, sizeof line, fp)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        if (line[0] == '#') {
            if (load_cues && strncmp(line, "#CUE\t", 5) == 0) {
                char *fld[8], *p = line;
                int n = 0;
                while (n < 8) {
                    fld[n++] = p;
                    char *t = strchr(p, '\t');
                    if (!t) break;
                    *t = 0;
                    p = t + 1;
                }
                if (n == 8 && fld[1][0] && fld[4][0]) {
                    CueCacheRec cc;
                    memset(&cc, 0, sizeof(cc));
                    snprintf(cc.cue_path, sizeof(cc.cue_path), "%s", fld[1]);
                    cc.cue_mt = atoll(fld[2]);
                    cc.cue_sz = atoll(fld[3]);
                    snprintf(cc.audio_path, sizeof(cc.audio_path), "%s", fld[4]);
                    cc.audio_mt = atoll(fld[5]);
                    cc.audio_sz = atoll(fld[6]);
                    cc.track_no = (uint16_t)strtoul(fld[7], NULL, 10);
                    push_cue_cache(&ctx->cue_cache, &ctx->ncue_cache, &ctx->capcue_cache, &cc);
                }
            }
            continue;
        }
        char *fld[12], *p = line; int n = 0;
        while (n < 12) {
            fld[n++] = p;
            char *t = strchr(p, '\t');
            if (!t) break;
            *t = 0; p = t + 1;
        }
        if (n < 7) continue;
        if (ctx->ncache == cap) {
            int ncap = cap ? cap * 2 : 1024;
            Rec *nc = realloc(ctx->cache, (size_t)ncap * sizeof(Rec));
            if (!nc) break;
            ctx->cache = nc;
            cap = ncap;
        }
        Rec *c = &ctx->cache[ctx->ncache++];
        memset(c, 0, sizeof *c);
        snprintf(c->s.path,        sizeof c->s.path,        "%s", fld[0]);
        c->mt = atoll(fld[1]); c->sz = atoll(fld[2]);
        snprintf(c->s.title,       sizeof c->s.title,       "%s", fld[3]);
        snprintf(c->s.artist,      sizeof c->s.artist,      "%s", fld[4]);
        snprintf(c->s.album,       sizeof c->s.album,       "%s", fld[5]);
        snprintf(c->s.albumartist, sizeof c->s.albumartist, "%s", fld[6]);
        c->s.added = n >= 8 ? atoll(fld[7]) : 0;     /* older caches have no such column */
        if (n >= 12) {
            c->s.cue_track    = (uint16_t)strtoul(fld[8], NULL, 10);
            c->s.cue_start_ms = (uint32_t)strtoul(fld[9], NULL, 10);
            c->s.cue_end_ms   = (uint32_t)strtoul(fld[10], NULL, 10);
            c->s.flags        = (uint16_t)strtoul(fld[11], NULL, 10);
        }
    }
    fclose(fp);
    if (ctx->ncache > 1) qsort(ctx->cache, (size_t)ctx->ncache, sizeof(Rec), cmp_path);
    if (ctx->ncue_cache > 1) qsort(ctx->cue_cache, (size_t)ctx->ncue_cache, sizeof(CueCacheRec), cmp_cue_cache);
}

static void cache_save(const ScanCtx *ctx, const char *file) {
    char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", file);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    for (int i = 0; i < ctx->nrecs; i++) {
        const Rec *r = &ctx->recs[i];
        if (song_is_cue(&r->s)) {
            fprintf(fp, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\t%lld\t%u\t%u\t%u\t%u\n",
                    r->s.path, r->mt, r->sz,
                    r->s.title, r->s.artist, r->s.album, r->s.albumartist, r->s.added,
                    (unsigned)r->s.cue_track, (unsigned)r->s.cue_start_ms,
                    (unsigned)r->s.cue_end_ms, (unsigned)r->s.flags);
        } else {
            fprintf(fp, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\t%lld\n",
                    r->s.path, r->mt, r->sz,
                    r->s.title, r->s.artist, r->s.album, r->s.albumartist, r->s.added);
        }
    }
    for (int i = 0; i < ctx->nnew_cues; i++) {
        const CueCacheRec *cc = &ctx->new_cues[i];
        fprintf(fp, "#CUE\t%s\t%lld\t%lld\t%s\t%lld\t%lld\t%u\n",
                cc->cue_path, cc->cue_mt, cc->cue_sz,
                cc->audio_path, cc->audio_mt, cc->audio_sz,
                (unsigned)cc->track_no);
    }
    bi_file_commit(fp, tmp, file);
}

/* ---------- scan context helpers ---------- */
static int has_exp_file_id(const ExpFileId *arr, int n, dev_t dev, ino_t ino) {
    for (int i = 0; i < n; i++) {
        if (arr[i].dev == dev && arr[i].ino == ino) return 1;
    }
    return 0;
}

static void push_exp_file_id(ScanCtx *ctx, dev_t dev, ino_t ino) {
    if (ctx->nexp == ctx->capexp) {
        int nc = ctx->capexp ? ctx->capexp * 2 : 64;
        ExpFileId *na = realloc(ctx->expanded, (size_t)nc * sizeof(ExpFileId));
        if (!na) return;
        ctx->expanded = na;
        ctx->capexp = nc;
    }
    ctx->expanded[ctx->nexp].dev = dev;
    ctx->expanded[ctx->nexp].ino = ino;
    ctx->nexp++;
}

static void push_str(char ***arr, int *n, int *cap, const char *s) {
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 64;
        char **na = realloc(*arr, (size_t)nc * sizeof(char *));
        if (!na) return;
        *arr = na;
        *cap = nc;
    }
    char *dup = strdup(s);
    if (dup) (*arr)[(*n)++] = dup;
}

static void push_audio(ScanCtx *ctx, const char *path, const struct stat *st) {
    if (ctx->naudio == ctx->capaudio) {
        int nc = ctx->capaudio ? ctx->capaudio * 2 : 256;
        ScanFile *na = realloc(ctx->audio_files, (size_t)nc * sizeof(ScanFile));
        if (!na) return;
        ctx->audio_files = na;
        ctx->capaudio = nc;
    }
    char *dup = strdup(path);
    if (!dup) return;
    ctx->audio_files[ctx->naudio].path = dup;
    ctx->audio_files[ctx->naudio].st = *st;
    ctx->naudio++;
}

static void free_scan_ctx(ScanCtx *ctx) {
    for (int i = 0; i < ctx->naudio; i++) free(ctx->audio_files[i].path);
    free(ctx->audio_files);
    for (int i = 0; i < ctx->ncue; i++) free(ctx->cue_files[i]);
    free(ctx->cue_files);
    free(ctx->expanded);
    free(ctx->recs);
    free(ctx->cache);
    free(ctx->cue_cache);
    free(ctx->new_cues);
    memset(ctx, 0, sizeof(*ctx));
}

static int grow_recs(ScanCtx *ctx) {
    if (ctx->nrecs < ctx->caprecs) return 1;
    int ncap = ctx->caprecs ? ctx->caprecs * 2 : 1024;
    Rec *nr = realloc(ctx->recs, (size_t)ncap * sizeof(Rec));
    if (!nr) return 0;
    ctx->recs = nr;
    ctx->caprecs = ncap;
    return 1;
}

static void add_rec(ScanCtx *ctx, const char *path, const struct stat *st) {
    if (!grow_recs(ctx)) return;
    Rec *r = &ctx->recs[ctx->nrecs];
    memset(r, 0, sizeof *r);
    r->mt = st->st_mtime; r->sz = st->st_size;
    Rec *hit = NULL;
    if (ctx->ncache) {
        Rec key;
        memset(&key, 0, sizeof key);
        snprintf(key.s.path, sizeof key.s.path, "%s", path);
        hit = bsearch(&key, ctx->cache, (size_t)ctx->ncache, sizeof(Rec), cmp_path);
    }
    if (hit && hit->mt == r->mt && hit->sz == r->sz && !song_is_cue(&hit->s)) r->s = hit->s;
    else { read_tags(path, &r->s); ctx->dirty = 1; }
    /* ctime, not mtime: copying a file keeps its old mtime. Remembered from then on, so that
       editing tags does not make a song look new. */
    if (hit && hit->s.added > 0) r->s.added = hit->s.added;
    else { r->s.added = st->st_ctime; ctx->dirty = 1; }
    ctx->nrecs++;
    if (ctx->cb) ctx->cb(ctx->nrecs);
}

static int try_cue_cache(ScanCtx *ctx, const char *cue_path, const struct stat *cst) {
    if (!ctx->ncue_cache || !ctx->ncache) return 0;
    /* Find contiguous range for cue_path in sorted ctx->cue_cache */
    int lo = 0, hi = ctx->ncue_cache - 1, first = -1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int c = strcmp(ctx->cue_cache[mid].cue_path, cue_path);
        if (c < 0) lo = mid + 1;
        else if (c > 0) hi = mid - 1;
        else { first = mid; hi = mid - 1; }
    }
    if (first < 0) return 0;

    int end = first;
    while (end < ctx->ncue_cache && strcmp(ctx->cue_cache[end].cue_path, cue_path) == 0) end++;
    int count = end - first;
    if (count <= 0) return 0;

    /* Validate every cached entry against current stat() and cached track Recs */
    struct stat *ast = malloc((size_t)count * sizeof(struct stat));
    Rec **hits = malloc((size_t)count * sizeof(Rec *));
    if (!ast || !hits) { free(ast); free(hits); return 0; }

    int prev_exp = ctx->nexp;
    int valid = 1;
    for (int i = 0; i < count; i++) {
        const CueCacheRec *cc = &ctx->cue_cache[first + i];
        if (cc->cue_mt != (long long)cst->st_mtime || cc->cue_sz != (long long)cst->st_size) {
            valid = 0; break;
        }
        if (!ext_ok(cc->audio_path) || stat(cc->audio_path, &ast[i]) != 0 || !S_ISREG(ast[i].st_mode)) {
            valid = 0; break;
        }
        if ((long long)ast[i].st_mtime != cc->audio_mt || (long long)ast[i].st_size != cc->audio_sz) {
            valid = 0; break;
        }
        Rec key;
        memset(&key, 0, sizeof(key));
        snprintf(key.s.path, sizeof(key.s.path), "%s", cc->audio_path);
        key.s.cue_track = cc->track_no;
        Rec *hit = bsearch(&key, ctx->cache, (size_t)ctx->ncache, sizeof(Rec), cmp_path);
        if (!hit || !song_is_cue(&hit->s) || hit->mt != cc->audio_mt || hit->sz != cc->audio_sz) {
            valid = 0; break;
        }
        hits[i] = hit;
    }

    if (valid) {
        for (int i = 0; i < count; i++) {
            const CueCacheRec *cc = &ctx->cue_cache[first + i];
            if (has_exp_file_id(ctx->expanded, prev_exp, ast[i].st_dev, ast[i].st_ino)) continue;
            if (!grow_recs(ctx)) break;
            ctx->recs[ctx->nrecs++] = *hits[i];
            if (!has_exp_file_id(ctx->expanded + prev_exp, ctx->nexp - prev_exp, ast[i].st_dev, ast[i].st_ino)) {
                push_exp_file_id(ctx, ast[i].st_dev, ast[i].st_ino);
            }
            push_cue_cache(&ctx->new_cues, &ctx->nnew_cues, &ctx->capnew_cues, cc);
            if (ctx->cb) ctx->cb(ctx->nrecs);
        }
        ctx->cue_cache_hits++;
    }

    free(ast);
    free(hits);
    return valid;
}

static void process_cue_file(ScanCtx *ctx, const char *cue_path) {
    struct stat cst;
    if (stat(cue_path, &cst) != 0 || !S_ISREG(cst.st_mode)) return;
    if (try_cue_cache(ctx, cue_path, &cst)) return;

    CueSheet sheet;
    if (cue_parse_file(cue_path, &sheet) <= 0) return;

    int prev_exp = ctx->nexp;
    int had_new = 0;
    for (int i = 0; i < sheet.ntracks; i++) {
        const CueTrack *t = &sheet.tracks[i];
        char audio_path[512];
        if (cue_resolve_audio_path(cue_path, t->file, audio_path, sizeof(audio_path)) != 0) continue;
        if (!ext_ok(audio_path)) continue;          /* no decoder for it (APE, WavPack, ...) */
        struct stat st;
        if (stat(audio_path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        /* Skip physical audio image already expanded by an earlier valid CUE sheet. */
        if (has_exp_file_id(ctx->expanded, prev_exp, st.st_dev, st.st_ino)) continue;
        if (!grow_recs(ctx)) break;

        Rec *r = &ctx->recs[ctx->nrecs];
        memset(r, 0, sizeof *r);
        r->mt = st.st_mtime;
        r->sz = st.st_size;
        snprintf(r->s.path, sizeof r->s.path, "%s", audio_path);
        cpy(r->s.title, sizeof r->s.title, t->title);
        cpy(r->s.artist, sizeof r->s.artist, t->artist);
        cpy(r->s.album, sizeof r->s.album, t->album);
        cpy(r->s.albumartist, sizeof r->s.albumartist, t->albumartist);
        r->s.cue_track = t->track_no;
        r->s.cue_start_ms = t->start_ms;
        r->s.cue_end_ms = t->end_ms;
        r->s.flags = SONG_FLAG_CUE;

        Rec *hit = NULL;
        if (ctx->ncache) {
            Rec key;
            memset(&key, 0, sizeof key);
            snprintf(key.s.path, sizeof key.s.path, "%s", audio_path);
            key.s.cue_track = t->track_no;
            hit = bsearch(&key, ctx->cache, (size_t)ctx->ncache, sizeof(Rec), cmp_path);
        }
        if (hit && hit->s.added > 0) r->s.added = hit->s.added;
        else { r->s.added = st.st_ctime; ctx->dirty = 1; }
        if (!hit || hit->mt != r->mt || hit->sz != r->sz ||
            hit->s.cue_start_ms != r->s.cue_start_ms || hit->s.cue_end_ms != r->s.cue_end_ms ||
            strcmp(hit->s.title, r->s.title) != 0 || strcmp(hit->s.album, r->s.album) != 0) {
            ctx->dirty = 1;
        }
        ctx->nrecs++;
        had_new = 1;
        if (!has_exp_file_id(ctx->expanded + prev_exp, ctx->nexp - prev_exp, st.st_dev, st.st_ino)) {
            push_exp_file_id(ctx, st.st_dev, st.st_ino);
        }
        CueCacheRec cc;
        memset(&cc, 0, sizeof(cc));
        snprintf(cc.cue_path, sizeof(cc.cue_path), "%s", cue_path);
        cc.cue_mt = (long long)cst.st_mtime;
        cc.cue_sz = (long long)cst.st_size;
        snprintf(cc.audio_path, sizeof(cc.audio_path), "%s", audio_path);
        cc.audio_mt = (long long)st.st_mtime;
        cc.audio_sz = (long long)st.st_size;
        cc.track_no = t->track_no;
        push_cue_cache(&ctx->new_cues, &ctx->nnew_cues, &ctx->capnew_cues, &cc);
        if (ctx->cb) ctx->cb(ctx->nrecs);
    }
    if (had_new) ctx->dirty = 1; /* ensure #CUE entries are persisted when cache lacked them */
}

typedef struct { ScanCtx *ctx; } RecoverArg;
static void add_recovered(const char *path, void *user) {
    ScanCtx *ctx = ((RecoverArg *)user)->ctx;
    struct stat st;
    if (strlen(path) < 512 && ext_ok(path) && !stat(path, &st)) push_audio(ctx, path, &st);
}

static void scan_dir(ScanCtx *ctx, const char *dir) {
    if (scan_aborted(ctx)) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    int orphans = 0;
    while ((e = readdir(d))) {
        if (scan_aborted(ctx)) break;
        if (!strncmp(e->d_name, ".vibe_", 6)) orphans = 1;
        if (e->d_name[0] == '.') continue;           /* skips ._AppleDouble junk too */
#ifdef DT_REG
        if (e->d_type == DT_REG && !ext_ok(e->d_name) && !is_cue_ext(e->d_name)) continue;
#endif
        char p[512];
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        struct stat st;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) scan_dir(ctx, p);
        else if (S_ISREG(st.st_mode) && is_cue_ext(e->d_name)) push_str(&ctx->cue_files, &ctx->ncue, &ctx->capcue, p);
        else if (S_ISREG(st.st_mode) && ext_ok(e->d_name)) push_audio(ctx, p, &st);
    }
    closedir(d);
    if (!scan_aborted(ctx) && orphans && ctx->recover) {
        RecoverArg ra = { ctx };
        lib_recover_dir(dir, add_recovered, &ra);   /* after the listing: no double add */
    }
}

int lib_load_cached(const char *root, const char *cache_file) {
    ScanCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    char r[512];
    ctx.rootlen = norm_rootlen(root, r, sizeof(r));
    cache_load(&ctx, cache_file, 0);
    sort_recs_nat(ctx.cache, ctx.ncache, ctx.rootlen);

    Song *ns = malloc((ctx.ncache ? (size_t)ctx.ncache : 1) * sizeof(Song));
    if (ns) {
        for (int i = 0; i < ctx.ncache; i++) ns[i] = ctx.cache[i].s;
        free(g_songs);
        g_songs = ns;
        g_nsongs = ctx.ncache;
    }
    free_scan_ctx(&ctx);
    return g_nsongs;
}

int lib_scan_build(const char *root, const char *cache_file, ScanCB cb,
                   volatile int *abort_flag, Song **out_songs, int *out_nsongs) {
    if (!out_songs || !out_nsongs) return -1;
    *out_songs = NULL;
    *out_nsongs = 0;

    ScanCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cb = cb;
    ctx.abort_flag = abort_flag;
    ctx.recover = __atomic_exchange_n(&s_recover_once, 0, __ATOMIC_ACQ_REL);

    cache_load(&ctx, cache_file, 1);
    char r[512];
    ctx.rootlen = norm_rootlen(root, r, sizeof(r));
    scan_dir(&ctx, r);
    if (scan_aborted(&ctx)) { free_scan_ctx(&ctx); return -1; }

    /* Phase 1: sort CUE sheets for deterministic priority, then expand valid sheets. */
    if (ctx.ncue > 1) qsort(ctx.cue_files, (size_t)ctx.ncue, sizeof(char *), cmp_strptr);
    for (int i = 0; i < ctx.ncue; i++) {
        if (scan_aborted(&ctx)) { free_scan_ctx(&ctx); return -1; }
        process_cue_file(&ctx, ctx.cue_files[i]);
    }
    if (ctx.nexp > 1) qsort(ctx.expanded, (size_t)ctx.nexp, sizeof(ExpFileId), cmp_exp_file_id);

    /* Phase 2: add standalone audio files, skipping full-disc images already indexed by a valid CUE. */
    for (int i = 0; i < ctx.naudio; i++) {
        if (scan_aborted(&ctx)) { free_scan_ctx(&ctx); return -1; }
        ExpFileId key = { ctx.audio_files[i].st.st_dev, ctx.audio_files[i].st.st_ino };
        if (ctx.nexp > 0 && bsearch(&key, ctx.expanded, (size_t)ctx.nexp, sizeof(ExpFileId), cmp_exp_file_id) != NULL) {
            continue;
        }
        add_rec(&ctx, ctx.audio_files[i].path, &ctx.audio_files[i].st);
    }

    sort_recs_nat(ctx.recs, ctx.nrecs, ctx.rootlen);
    __atomic_store_n(&s_last_cue_cache_hits, ctx.cue_cache_hits, __ATOMIC_RELAXED);
    if (ctx.dirty || ctx.nrecs != ctx.ncache || ctx.nnew_cues != ctx.ncue_cache) {
        cache_save(&ctx, cache_file);
    }

    Song *ns = malloc((ctx.nrecs ? (size_t)ctx.nrecs : 1) * sizeof(Song));
    if (!ns) {
        free_scan_ctx(&ctx);
        return -1;
    }
    for (int i = 0; i < ctx.nrecs; i++) ns[i] = ctx.recs[i].s;
    *out_songs = ns;
    *out_nsongs = ctx.nrecs;
    free_scan_ctx(&ctx);
    return *out_nsongs;
}

int lib_scan(const char *root, const char *cache_file, ScanCB cb) {
    artwork_cache_clear();
    Song *ns = NULL;
    int nn = 0;
    if (lib_scan_build(root, cache_file, cb, NULL, &ns, &nn) == 0 || ns) {
        free(g_songs);
        g_songs = ns;
        g_nsongs = nn;
    }
    return g_nsongs;
}

int lib_cache_update_song(const char *cache_file, int song_idx) {
    if (!cache_file || song_idx < 0 || song_idx >= g_nsongs) return -1;
    const Song *sg = &g_songs[song_idx];
    if (song_is_cue(sg)) return -1;                  /* CUE virtual tracks are read-only */
    struct stat st;
    if (stat(sg->path, &st) != 0) return -1;

    char s_title[128], s_artist[128], s_album[128], s_aa[128];
    cpy(s_title, sizeof(s_title), sg->title);
    cpy(s_artist, sizeof(s_artist), sg->artist);
    cpy(s_album, sizeof(s_album), sg->album);
    cpy(s_aa, sizeof(s_aa), sg->albumartist);
    size_t path_len = strlen(sg->path);

    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", cache_file);
    FILE *in = fopen(cache_file, "r");
    FILE *out = fopen(tmp, "w");
    if (!out) {
        if (in) fclose(in);
        return -1;
    }

    int replaced = 0;
    if (in) {
        char line[2048];
        while (fgets(line, sizeof(line), in)) {
            char *tab = strchr(line, '\t');
            if (tab && (size_t)(tab - line) == path_len &&
                strncmp(line, sg->path, path_len) == 0) {
                fprintf(out, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\t%lld\n",
                        sg->path, (long long)st.st_mtime, (long long)st.st_size,
                        s_title, s_artist, s_album, s_aa, sg->added);
                replaced = 1;
            } else {
                fputs(line, out);
            }
        }
        fclose(in);
    }
    if (!replaced) {
        fprintf(out, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\t%lld\n",
                sg->path, (long long)st.st_mtime, (long long)st.st_size,
                s_title, s_artist, s_album, s_aa, sg->added);
    }
    return bi_file_commit(out, tmp, cache_file);
}

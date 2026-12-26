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
static Rec *recs;  static int nrecs, caprecs;
static Rec *cache; static int ncache;
static int s_dirty;
static ScanCB s_cb;
static size_t rootlen;

void lib_init(void) { av_log_set_level(AV_LOG_QUIET); }

/* ---------- helpers ---------- */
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

static int cmp_nat(const void *a, const void *b) {
    const Rec *x = (const Rec *)a, *y = (const Rec *)b;
    int c = natcmp(x->s.path + rootlen, y->s.path + rootlen);
    if (c) return c;
    return (int)x->s.cue_track - (int)y->s.cue_track;
}

static int cmp_path(const void *a, const void *b) {
    const Rec *x = (const Rec *)a, *y = (const Rec *)b;
    int c = strcmp(x->s.path, y->s.path);
    if (c) return c;
    return (int)x->s.cue_track - (int)y->s.cue_track;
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
static void cache_load(const char *file) {
    FILE *fp = fopen(file, "r");
    if (!fp) return;
    char line[2048];
    int cap = 0;
    while (fgets(line, sizeof line, fp)) {
        char *fld[12], *p = line; int n = 0;
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        while (n < 12) {
            fld[n++] = p;
            char *t = strchr(p, '\t');
            if (!t) break;
            *t = 0; p = t + 1;
        }
        if (n < 7) continue;
        if (ncache == cap) {
            int ncap = cap ? cap * 2 : 1024;
            Rec *nc = realloc(cache, (size_t)ncap * sizeof(Rec));
            if (!nc) break;
            cache = nc;
            cap = ncap;
        }
        Rec *c = &cache[ncache++];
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
    if (ncache > 1) qsort(cache, (size_t)ncache, sizeof(Rec), cmp_path);
}

static void cache_save(const char *file) {
    char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", file);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    for (int i = 0; i < nrecs; i++) {
        Rec *r = &recs[i];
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
    bi_file_commit(fp, tmp, file);
}

/* ---------- scan ---------- */
typedef struct { char *path; struct stat st; } ScanFile;
typedef struct { dev_t dev; ino_t ino; } ExpFileId;
static ScanFile  *g_audio_files; static int g_naudio, g_capaudio;
static char     **g_cue_files;   static int g_ncue, g_capcue;
static ExpFileId *g_expanded;    static int g_nexp, g_capexp;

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

static int has_exp_file_id(const ExpFileId *arr, int n, dev_t dev, ino_t ino) {
    for (int i = 0; i < n; i++) {
        if (arr[i].dev == dev && arr[i].ino == ino) return 1;
    }
    return 0;
}

static void push_exp_file_id(dev_t dev, ino_t ino) {
    if (g_nexp == g_capexp) {
        int nc = g_capexp ? g_capexp * 2 : 64;
        ExpFileId *na = realloc(g_expanded, (size_t)nc * sizeof(ExpFileId));
        if (!na) return;
        g_expanded = na;
        g_capexp = nc;
    }
    g_expanded[g_nexp].dev = dev;
    g_expanded[g_nexp].ino = ino;
    g_nexp++;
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

static void push_audio(const char *path, const struct stat *st) {
    if (g_naudio == g_capaudio) {
        int nc = g_capaudio ? g_capaudio * 2 : 256;
        ScanFile *na = realloc(g_audio_files, (size_t)nc * sizeof(ScanFile));
        if (!na) return;
        g_audio_files = na;
        g_capaudio = nc;
    }
    char *dup = strdup(path);
    if (!dup) return;
    g_audio_files[g_naudio].path = dup;
    g_audio_files[g_naudio].st = *st;
    g_naudio++;
}

static void free_scan_lists(void) {
    for (int i = 0; i < g_naudio; i++) free(g_audio_files[i].path);
    free(g_audio_files); g_audio_files = NULL; g_naudio = g_capaudio = 0;
    for (int i = 0; i < g_ncue; i++) free(g_cue_files[i]);
    free(g_cue_files); g_cue_files = NULL; g_ncue = g_capcue = 0;
    free(g_expanded); g_expanded = NULL; g_nexp = g_capexp = 0;
}

static int grow_recs(void) {
    if (nrecs < caprecs) return 1;
    int ncap = caprecs ? caprecs * 2 : 1024;
    Rec *nr = realloc(recs, (size_t)ncap * sizeof(Rec));
    if (!nr) return 0;
    recs = nr;
    caprecs = ncap;
    return 1;
}

static void add_rec(const char *path, const struct stat *st) {
    if (!grow_recs()) return;
    Rec *r = &recs[nrecs];
    memset(r, 0, sizeof *r);
    r->mt = st->st_mtime; r->sz = st->st_size;
    Rec *hit = NULL;
    if (ncache) {
        Rec key;
        memset(&key, 0, sizeof key);
        snprintf(key.s.path, sizeof key.s.path, "%s", path);
        hit = bsearch(&key, cache, (size_t)ncache, sizeof(Rec), cmp_path);
    }
    if (hit && hit->mt == r->mt && hit->sz == r->sz && !song_is_cue(&hit->s)) r->s = hit->s;
    else { read_tags(path, &r->s); s_dirty = 1; }
    /* ctime, not mtime: copying a file keeps its old mtime. Remembered from then on, so that
       editing tags does not make a song look new. */
    if (hit && hit->s.added > 0) r->s.added = hit->s.added;
    else { r->s.added = st->st_ctime; s_dirty = 1; }
    nrecs++;
    if (s_cb) s_cb(nrecs);
}

static void process_cue_file(const char *cue_path) {
    CueSheet sheet;
    if (cue_parse_file(cue_path, &sheet) <= 0) return;

    int prev_exp = g_nexp;
    int added_any = 0;
    for (int i = 0; i < sheet.ntracks; i++) {
        const CueTrack *t = &sheet.tracks[i];
        char audio_path[512];
        if (cue_resolve_audio_path(cue_path, t->file, audio_path, sizeof(audio_path)) != 0) continue;
        if (!ext_ok(audio_path)) continue;          /* no decoder for it (APE, WavPack, ...) */
        struct stat st;
        if (stat(audio_path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        /* Skip physical audio image already expanded by an earlier valid CUE sheet. */
        if (has_exp_file_id(g_expanded, prev_exp, st.st_dev, st.st_ino)) continue;
        if (!grow_recs()) break;

        Rec *r = &recs[nrecs];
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
        if (ncache) {
            Rec key;
            memset(&key, 0, sizeof key);
            snprintf(key.s.path, sizeof key.s.path, "%s", audio_path);
            key.s.cue_track = t->track_no;
            hit = bsearch(&key, cache, (size_t)ncache, sizeof(Rec), cmp_path);
        }
        if (hit && hit->s.added > 0) r->s.added = hit->s.added;
        else { r->s.added = st.st_ctime; s_dirty = 1; }
        if (!hit || hit->mt != r->mt || hit->sz != r->sz ||
            hit->s.cue_start_ms != r->s.cue_start_ms || hit->s.cue_end_ms != r->s.cue_end_ms ||
            strcmp(hit->s.title, r->s.title) != 0 || strcmp(hit->s.album, r->s.album) != 0) {
            s_dirty = 1;
        }
        nrecs++;
        added_any = 1;
        if (!has_exp_file_id(g_expanded + prev_exp, g_nexp - prev_exp, st.st_dev, st.st_ino)) {
            push_exp_file_id(st.st_dev, st.st_ino);
        }
        if (s_cb) s_cb(nrecs);
    }
    (void)added_any;
}

/* Only the first scan of a run repairs interrupted tag saves: no save can be in flight then. */
static int s_recover = 1;

static void add_recovered(const char *path, void *user) {
    (void)user;
    struct stat st;
    if (strlen(path) < 512 && ext_ok(path) && !stat(path, &st)) push_audio(path, &st);
}

static void scan_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    int orphans = 0;
    while ((e = readdir(d))) {
        if (!strncmp(e->d_name, ".vibe_", 6)) orphans = 1;
        if (e->d_name[0] == '.') continue;           /* skips ._AppleDouble junk too */
#ifdef DT_REG
        if (e->d_type == DT_REG && !ext_ok(e->d_name) && !is_cue_ext(e->d_name)) continue;
#endif
        char p[512];
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        struct stat st;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) scan_dir(p);
        else if (S_ISREG(st.st_mode) && is_cue_ext(e->d_name)) push_str(&g_cue_files, &g_ncue, &g_capcue, p);
        else if (S_ISREG(st.st_mode) && ext_ok(e->d_name)) push_audio(p, &st);
    }
    closedir(d);
    if (orphans && s_recover) lib_recover_dir(dir, add_recovered, NULL);   /* after the listing: no double add */
}

int lib_scan(const char *root, const char *cache_file, ScanCB cb) {
    artwork_cache_clear();
    s_cb = cb;
    nrecs = 0; caprecs = 0; ncache = 0; s_dirty = 0;     /* allow rescans */
    free_scan_lists();
    cache_load(cache_file);
    char r[512]; snprintf(r, sizeof r, "%s", root);
    size_t n = strlen(r); while (n > 1 && r[n - 1] == '/') r[--n] = 0;
    rootlen = n + 1;
    scan_dir(r);
    s_recover = 0;
    /* Phase 1: sort CUE sheets for deterministic priority, then expand valid sheets. */
    if (g_ncue > 1) qsort(g_cue_files, (size_t)g_ncue, sizeof(char *), cmp_strptr);
    for (int i = 0; i < g_ncue; i++) process_cue_file(g_cue_files[i]);
    if (g_nexp > 1) qsort(g_expanded, (size_t)g_nexp, sizeof(ExpFileId), cmp_exp_file_id);
    /* Phase 2: add standalone audio files, skipping full-disc images already indexed by a valid CUE. */
    for (int i = 0; i < g_naudio; i++) {
        ExpFileId key = { g_audio_files[i].st.st_dev, g_audio_files[i].st.st_ino };
        if (g_nexp > 0 && bsearch(&key, g_expanded, (size_t)g_nexp, sizeof(ExpFileId), cmp_exp_file_id) != NULL) {
            continue;
        }
        add_rec(g_audio_files[i].path, &g_audio_files[i].st);
    }
    free_scan_lists();
    if (nrecs > 1) qsort(recs, (size_t)nrecs, sizeof(Rec), cmp_nat);
    if (s_dirty || nrecs != ncache) cache_save(cache_file);
    Song *ns = malloc((nrecs ? (size_t)nrecs : 1) * sizeof(Song));
    if (ns) {
        for (int i = 0; i < nrecs; i++) ns[i] = recs[i].s;
        free(g_songs);
        g_songs = ns;
        g_nsongs = nrecs;
    }
    free(recs); recs = NULL; caprecs = 0;
    free(cache); cache = NULL; ncache = 0;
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

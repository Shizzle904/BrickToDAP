#define _GNU_SOURCE
#include "browse.h"
#include "browse_internal.h"
#include "cjk_initial.h"
#include "library.h"
#include "i18n.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <ctype.h>

int *g_sorted;
static int *g_by_path;
Album *g_albums;   int g_nalbums;
Artist *g_artists; int g_nartists;
static struct { SortKey key; int reversed; } g_sort[SORT_LIST_COUNT];

typedef struct { int idx; char album[128]; char group[256]; } K;
static int cmpk(const void *a, const void *b) {
    const K *x = a, *y = b;
    int c = strcasecmp(x->album, y->album);
    if (c) return c;
    c = strcasecmp(x->group, y->group);
    return c ? c : x->idx - y->idx;
}

static void album_group_key(const Song *s, char *out, size_t n) {
    if (s->albumartist[0]) {
        snprintf(out, n, "AA:%s", s->albumartist);
        return;
    }
    const char *sl = strrchr(s->path, '/');
    if (sl && sl > s->path) {
        size_t len = (size_t)(sl - s->path);
        if (len >= n - 4) len = n - 5;
        snprintf(out, n, "DIR:%.*s", (int)len, s->path);
        return;
    }
    snprintf(out, n, "DIR:");
}

/* Album tag, or the song's parent folder name when untagged. */
static void album_name(const Song *s, char *out, size_t n) {
    if (s->album[0]) { snprintf(out, n, "%s", s->album); return; }
    const char *e = strrchr(s->path, '/');
    if (!e) { snprintf(out, n, "%s", TR("未知专辑", "Unknown album")); return; }
    const char *q = e;
    while (q > s->path && q[-1] != '/') q--;
    snprintf(out, n, "%.*s", (int)(e - q), q);
    if (!out[0]) snprintf(out, n, "%s", TR("未知专辑", "Unknown album"));
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static int cmp_ll(long long a, long long b) { return (a > b) - (a < b); }

/* Comparators: only the chosen key is reversed; ties always keep their natural order, so the
 * tracks of an album stay 1, 2, 3 in both directions. */
static int directed(SortList list, int r) { return g_sort[list].reversed ? -r : r; }

static int bucket_rank(char b) {
    if (b == '#') return 0;
    if (b >= 'A' && b <= 'Z') return 1 + (b - 'A');
    return 27;
}

static int name_cmp(const char *a, const char *b) {
    int ra = bucket_rank(browse_letter_bucket(a));
    int rb = bucket_rank(browse_letter_bucket(b));
    if (ra != rb) return ra - rb;
    return strcasecmp(a ? a : "", b ? b : "");
}

static int cmp_song_sort(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b, r = 0;
    const Song *s = &g_songs[x], *t = &g_songs[y];
    SortKey key = g_sort[SORT_LIST_SONGS].key;
    switch (key) {
    case SORT_ARTIST: r = name_cmp(s->artist, t->artist); break;
    case SORT_ALBUM:  r = name_cmp(s->album, t->album); break;
    case SORT_ADDED:  r = cmp_ll(t->added, s->added); break;
    case SORT_PATH:   r = x - y; break;             /* g_songs is in natural path order */
    default:          r = name_cmp(s->title, t->title); break;
    }
    if (r) return directed(SORT_LIST_SONGS, r);
    if (key == SORT_ARTIST && (r = name_cmp(s->title, t->title)) != 0) return r;
    return x - y;
}

static int cmp_album_sort(const void *a, const void *b) {
    const Album *x = (const Album *)a, *y = (const Album *)b;
    int r = 0;
    switch (g_sort[SORT_LIST_ALBUMS].key) {
    case SORT_ARTIST: r = name_cmp(x->artist, y->artist); break;
    case SORT_ADDED:  r = cmp_ll(y->added, x->added); break;
    case SORT_AMOUNT: r = y->n - x->n; break;
    default:          r = name_cmp(x->name, y->name); break;
    }
    if (r) return directed(SORT_LIST_ALBUMS, r);
    r = name_cmp(x->name, y->name);
    return r ? r : name_cmp(x->artist, y->artist);
}

static int cmp_artist_sort(const void *a, const void *b) {
    const Artist *x = (const Artist *)a, *y = (const Artist *)b;
    int r = 0;
    switch (g_sort[SORT_LIST_ARTISTS].key) {
    case SORT_ADDED:  r = cmp_ll(y->added, x->added); break;
    case SORT_AMOUNT: r = y->nalb - x->nalb; break;
    default:          r = name_cmp(x->name, y->name); break;
    }
    if (r) return directed(SORT_LIST_ARTISTS, r);
    r = name_cmp(x->name, y->name);
    return r ? r : strcmp(x->name, y->name);
}

static int cmp_album_idx(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int r = cmp_album_sort(&g_albums[x], &g_albums[y]);
    return r ? r : x - y;
}

static int cmp_by_path(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int c = strcmp(g_songs[x].path, g_songs[y].path);
    if (c) return c;
    return (int)g_songs[x].cue_track - (int)g_songs[y].cue_track;
}

static int cmp_path_key(const void *key, const void *elem) {
    return strcmp((const char *)key, g_songs[*(const int *)elem].path);
}

static int parse_cue_key(const char *key, char *base, size_t base_sz, uint16_t *out_track) {
    const char *tag = strrchr(key, '#');
    if (!tag || tag[1] != 'T' || !isdigit((unsigned char)tag[2])) return 0;
    const char *d = tag + 2;
    while (isdigit((unsigned char)*d)) d++;
    if (*d != '\0') return 0;
    long tno = strtol(tag + 2, NULL, 10);
    if (tno < 1 || tno > 99) return 0;
    size_t blen = (size_t)(tag - key);
    if (blen == 0 || blen >= base_sz) return 0;
    memcpy(base, key, blen);
    base[blen] = '\0';
    *out_track = (uint16_t)tno;
    return 1;
}

int browse_find_song_by_path(const char *path) {
    if (!path || !path[0] || !g_by_path || g_nsongs <= 0) return -1;
    char base[512];
    uint16_t want_track = 0;
    int is_cue_key = parse_cue_key(path, base, sizeof(base), &want_track);
    const char *lookup = is_cue_key ? base : path;
    const int *hit = bsearch(lookup, g_by_path, (size_t)g_nsongs, sizeof(int), cmp_path_key);
    if (!hit) return -1;
    int pos = (int)(hit - g_by_path);
    while (pos > 0 && strcmp(g_songs[g_by_path[pos - 1]].path, lookup) == 0) pos--;
    int first = g_by_path[pos];
    for (int i = pos; i < g_nsongs && strcmp(g_songs[g_by_path[i]].path, lookup) == 0; i++) {
        int idx = g_by_path[i];
        if (is_cue_key) {
            if (g_songs[idx].cue_track == want_track) return idx;
        } else {
            if (g_songs[idx].cue_track == 0) return idx;
        }
    }
    return is_cue_key ? -1 : first;
}

static void build_artists(void) {
    browse_build_artists();
    for (int i = 0; i < g_nartists; i++)
        for (int j = 0; j < g_artists[i].nalb; j++) {
            long long t = g_albums[g_artists[i].albums[j]].added;
            if (t > g_artists[i].added) g_artists[i].added = t;
        }
}

void browse_build(void) {
    g_sorted = malloc((g_nsongs ? (size_t)g_nsongs : 1) * sizeof(int));
    g_by_path = malloc((g_nsongs ? (size_t)g_nsongs : 1) * sizeof(int));
    for (int i = 0; i < g_nsongs; i++) {
        if (g_sorted) g_sorted[i] = i;
        if (g_by_path) g_by_path[i] = i;
    }
    if (g_nsongs > 1 && g_by_path) qsort(g_by_path, (size_t)g_nsongs, sizeof(int), cmp_by_path);

    int n = g_nsongs;
    K *k = malloc((n ? (size_t)n : 1) * sizeof(K));
    if (k) {
        for (int i = 0; i < n; i++) {
            k[i].idx = i;
            album_name(&g_songs[i], k[i].album, sizeof k[i].album);
            album_group_key(&g_songs[i], k[i].group, sizeof k[i].group);
        }
        if (n > 1) qsort(k, (size_t)n, sizeof(K), cmpk);
    }

    g_albums = calloc(n ? (size_t)n : 1, sizeof(Album));
    g_nalbums = 0;
    if (g_albums && k) {
        for (int i = 0; i < n;) {
            int j = i;
            while (j < n && !strcasecmp(k[j].album, k[i].album) && !strcasecmp(k[j].group, k[i].group)) j++;
            Album *a = &g_albums[g_nalbums++];
            snprintf(a->name, sizeof a->name, "%s", k[i].album);
            a->n = j - i;
            a->songs = malloc((size_t)a->n * sizeof(int));
            if (a->songs) {
                for (int t = 0; t < a->n; t++) {
                    a->songs[t] = k[i + t].idx;
                    if (g_songs[a->songs[t]].added > a->added) a->added = g_songs[a->songs[t]].added;
                }
                const Song *s0 = &g_songs[a->songs[0]];
                if (s0->albumartist[0]) snprintf(a->artist, sizeof a->artist, "%s", s0->albumartist);
                else {
                    int various = 0;
                    for (int t = 1; t < a->n; t++) if (strcasecmp(g_songs[a->songs[t]].artist, s0->artist)) { various = 1; break; }
                    snprintf(a->artist, sizeof a->artist, "%s", various ? TR("群星合辑", "Various artists") : s0->artist);
                }
            } else {
                a->n = 0;
            }
            if (!a->artist[0]) snprintf(a->artist, sizeof a->artist, "%s", TR("未知艺人", "Unknown artist"));
            i = j;
        }
    }
    free(k);

    /* artists: every name credited on an album's songs gets the album. A credit such as "A x B" or "A feat. B"
       is split into its names, and names that differ only in word order ("Kiara Takanashi" / "Takanashi Kiara")
       are one artist. */
    build_artists();
    browse_apply_sort(SORT_LIST_ALBUMS);
    browse_apply_sort(SORT_LIST_ARTISTS);
    browse_apply_sort(SORT_LIST_SONGS);
}

int browse_sort_keys(SortList list, const SortKey **keys) {
    static const SortKey albums[]  = { SORT_NAME, SORT_ARTIST, SORT_ADDED, SORT_AMOUNT };
    static const SortKey artists[] = { SORT_NAME, SORT_ADDED, SORT_AMOUNT };
    static const SortKey songs[]   = { SORT_NAME, SORT_ARTIST, SORT_ALBUM, SORT_ADDED, SORT_PATH };
    static const SortKey folders[] = { SORT_NAME, SORT_ADDED, SORT_AMOUNT };
    switch (list) {
    case SORT_LIST_ALBUMS:  *keys = albums;  return (int)(sizeof albums / sizeof albums[0]);
    case SORT_LIST_ARTISTS: *keys = artists; return (int)(sizeof artists / sizeof artists[0]);
    case SORT_LIST_SONGS:   *keys = songs;   return (int)(sizeof songs / sizeof songs[0]);
    case SORT_LIST_FOLDERS: *keys = folders; return (int)(sizeof folders / sizeof folders[0]);
    default:                *keys = NULL;    return 0;
    }
}

void browse_set_sort(SortList list, SortKey key, int reversed) {
    const SortKey *keys;
    int n = browse_sort_keys(list, &keys);
    for (int i = 0; i < n; i++)
        if (keys[i] == key) {
            g_sort[list].key = key;
            g_sort[list].reversed = reversed != 0;
            return;
        }
}

SortKey browse_get_sort(SortList list, int *reversed) {
    if (reversed) *reversed = g_sort[list].reversed;
    return g_sort[list].key;
}

const char *browse_sort_label(SortList list, SortKey key) {
    switch (key) {
    case SORT_ARTIST: return TR("艺人", "Artist");
    case SORT_ALBUM:  return TR("专辑", "Album");
    case SORT_ADDED:  return TR("最近添加", "Recently Added");
    case SORT_AMOUNT: return list == SORT_LIST_ARTISTS ? TR("专辑数量", "Album Count") : TR("歌曲数量", "Track Count");
    case SORT_PATH:   return TR("文件夹顺序", "Folder Order");
    default:          return TR("名称", "Name");
    }
}

static void sort_albums(void) {
    if (g_nalbums < 2 || !g_albums) return;
    int *order = malloc((size_t)g_nalbums * sizeof(int));
    int *old_to_new = malloc((size_t)g_nalbums * sizeof(int));
    Album *sorted = malloc((size_t)g_nalbums * sizeof(Album));
    if (order && old_to_new && sorted) {
        for (int i = 0; i < g_nalbums; i++) order[i] = i;
        qsort(order, (size_t)g_nalbums, sizeof(int), cmp_album_idx);
        for (int i = 0; i < g_nalbums; i++) {
            old_to_new[order[i]] = i;
            sorted[i] = g_albums[order[i]];
        }
        free(g_albums);
        g_albums = sorted;
        sorted = NULL;
        /* Artists refer to albums by index */
        for (int a = 0; a < g_nartists; a++) {
            Artist *ar = &g_artists[a];
            for (int j = 0; j < ar->nalb; j++) ar->albums[j] = old_to_new[ar->albums[j]];
            if (ar->nalb > 1) qsort(ar->albums, (size_t)ar->nalb, sizeof(int), cmp_int);
        }
    }                                                /* out of memory: keep the old order */
    free(order);
    free(old_to_new);
    free(sorted);
}

void browse_apply_sort(SortList list) {
    switch (list) {
    case SORT_LIST_ALBUMS: sort_albums(); break;
    case SORT_LIST_ARTISTS:
        if (g_nartists > 1 && g_artists) qsort(g_artists, (size_t)g_nartists, sizeof(Artist), cmp_artist_sort);
        break;
    case SORT_LIST_SONGS:
        if (g_nsongs > 1 && g_sorted) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_sort);
        break;
    default: break;
    }
}

static int cmp_folder_entry(const void *a, const void *b) {
    const FolderEntry *x = (const FolderEntry *)a;
    const FolderEntry *y = (const FolderEntry *)b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir; /* dirs first */
    int r = 0;
    switch (g_sort[SORT_LIST_FOLDERS].key) {
    case SORT_ADDED:  r = cmp_ll(y->added, x->added); break;
    case SORT_AMOUNT: r = y->song_count - x->song_count; break;
    default:          r = strcasecmp(x->name, y->name); break;
    }
    if (r) return directed(SORT_LIST_FOLDERS, r);
    r = strcasecmp(x->name, y->name);
    return r ? r : x->song_idx - y->song_idx;
}

static size_t build_dir_prefix(const char *music_root, const char *rel_dir, char *out, size_t out_sz) {
    char root[512];
    snprintf(root, sizeof(root), "%s", music_root ? music_root : "");
    size_t rlen = strlen(root);
    while (rlen > 1 && root[rlen - 1] == '/') root[--rlen] = '\0';
    if (rel_dir && rel_dir[0]) {
        snprintf(out, out_sz, "%s/%s/", root, rel_dir);
    } else {
        snprintf(out, out_sz, "%s/", root);
    }
    return strlen(out);
}

/* First index in g_by_path whose path is >= prefix (by prefix length plen). */
static int lower_bound_prefix(const char *prefix, size_t plen) {
    int lo = 0, hi = g_nsongs;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strncmp(g_songs[g_by_path[mid]].path, prefix, plen) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

int browse_list_dir(const char *music_root, const char *rel_dir, FolderEntry **out_entries) {
    *out_entries = NULL;
    if (g_nsongs <= 0 || !g_by_path) return 0;

    char prefix[600];
    size_t plen = build_dir_prefix(music_root, rel_dir, prefix, sizeof(prefix));
    int lo = lower_bound_prefix(prefix, plen);

    FolderEntry *arr = NULL;
    int n = 0, cap = 0;
    int last_dir_idx = -1;

    for (int idx = lo; idx < g_nsongs; idx++) {
        int i = g_by_path[idx];
        const char *p = g_songs[i].path;
        if (strncmp(p, prefix, plen) != 0) break;
        const char *rest = p + plen;
        const char *sl = strchr(rest, '/');
        if (sl) {
            /* Subdirectory: in g_by_path lexicographical order, all songs under <prefix><dname>/ are contiguous */
            size_t dlen = (size_t)(sl - rest);
            if (dlen == 0) continue;
            char dname[160];
            if (dlen >= sizeof(dname)) dlen = sizeof(dname) - 1;
            memcpy(dname, rest, dlen);
            dname[dlen] = '\0';

            if (last_dir_idx >= 0 && strcmp(arr[last_dir_idx].name, dname) == 0) {
                arr[last_dir_idx].song_count++;
                if (i < arr[last_dir_idx].song_idx) arr[last_dir_idx].song_idx = i;
                if (g_songs[i].added > arr[last_dir_idx].added) arr[last_dir_idx].added = g_songs[i].added;
            } else {
                if (n == cap) {
                    int ncap = cap ? cap * 2 : 32;
                    FolderEntry *na = realloc(arr, (size_t)ncap * sizeof(FolderEntry));
                    if (!na) break;
                    arr = na;
                    cap = ncap;
                }
                FolderEntry *e = &arr[n++];
                memset(e, 0, sizeof(*e));
                e->is_dir = 1;
                snprintf(e->name, sizeof(e->name), "%s", dname);
                if (rel_dir && rel_dir[0]) snprintf(e->rel_path, sizeof(e->rel_path), "%s/%s", rel_dir, dname);
                else snprintf(e->rel_path, sizeof(e->rel_path), "%s", dname);
                e->song_idx = i;
                e->song_count = 1;
                e->added = g_songs[i].added;
                last_dir_idx = n - 1;
            }
        } else {
            /* Direct audio file in this directory */
            last_dir_idx = -1;
            if (n == cap) {
                int ncap = cap ? cap * 2 : 32;
                FolderEntry *na = realloc(arr, (size_t)ncap * sizeof(FolderEntry));
                if (!na) break;
                arr = na;
                cap = ncap;
            }
            FolderEntry *e = &arr[n++];
            memset(e, 0, sizeof(*e));
            e->is_dir = 0;
            snprintf(e->name, sizeof(e->name), "%s", g_songs[i].title[0] ? g_songs[i].title : rest);
            e->song_idx = i;
            e->song_count = 1;
            e->added = g_songs[i].added;
        }
    }

    if (n > 1) qsort(arr, (size_t)n, sizeof(FolderEntry), cmp_folder_entry);
    *out_entries = arr;
    return n;
}

int browse_collect_dir_songs(const char *music_root, const char *rel_dir, int **out_songs) {
    *out_songs = NULL;
    if (g_nsongs <= 0 || !g_by_path) return 0;
    char prefix[600];
    size_t plen = build_dir_prefix(music_root, rel_dir, prefix, sizeof(prefix));
    int lo = lower_bound_prefix(prefix, plen);
    int *arr = NULL, n = 0, cap = 0;
    for (int idx = lo; idx < g_nsongs; idx++) {
        int i = g_by_path[idx];
        if (strncmp(g_songs[i].path, prefix, plen) != 0) break;
        if (n == cap) {
            int ncap = cap ? cap * 2 : 64;
            int *na = realloc(arr, (size_t)ncap * sizeof(int));
            if (!na) break;
            arr = na;
            cap = ncap;
        }
        arr[n++] = i;
    }
    if (n > 1) qsort(arr, (size_t)n, sizeof(int), cmp_int);
    *out_songs = arr;
    return n;
}

static uint32_t utf8_next_cp(const char **p) {
    const unsigned char *s = (const unsigned char *)(*p);
    if (!s || !*s) return 0;
    if (s[0] < 0x80u) { (*p) += 1; return s[0]; }
    if ((s[0] & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(s[0] & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        (*p) += 2;
        return cp;
    }
    if ((s[0] & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u && (s[2] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(s[0] & 0x0Fu) << 12) |
                      ((uint32_t)(s[1] & 0x3Fu) << 6) |
                      (uint32_t)(s[2] & 0x3Fu);
        (*p) += 3;
        return cp;
    }
    if ((s[0] & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(s[0] & 0x07u) << 18) |
                      ((uint32_t)(s[1] & 0x3Fu) << 12) |
                      ((uint32_t)(s[2] & 0x3Fu) << 6) |
                      (uint32_t)(s[3] & 0x3Fu);
        (*p) += 4;
        return cp;
    }
    (*p) += 1;
    return s[0];
}

static int is_leading_punct(uint32_t cp) {
    return cp == ' ' || cp == '\t' || cp == '[' || cp == '(' || cp == '"' || cp == '\'' ||
           cp == 0x3000u || cp == 0x300Cu || cp == 0x300Eu || cp == 0x300Au ||
           cp == 0x3010u || cp == 0xFF08u || cp == 0xFF3Bu || cp == 0x201Cu || cp == 0x2018u;
}

char browse_letter_bucket(const char *s) {
    if (!s || !s[0]) return '#';
    const char *p = s;
    uint32_t cp = 0;
    while (*p) {
        cp = utf8_next_cp(&p);
        if (!is_leading_punct(cp)) break;
        cp = 0;
    }
    if (cp == 0) return '#';
    char init = cjk_codepoint_initial(cp);
    if (init >= 'A' && init <= 'Z') return init;
    if (cp >= 0x80u) return '*'; /* unmapped CJK / symbol */
    return '#';
}

void browse_free(void) {
    for (int i = 0; i < g_nalbums; i++) free(g_albums[i].songs);
    for (int i = 0; i < g_nartists; i++) free(g_artists[i].albums);
    free(g_albums); free(g_artists); free(g_sorted); free(g_by_path);
    g_albums = NULL; g_artists = NULL; g_sorted = NULL; g_by_path = NULL; g_nalbums = g_nartists = 0;
}

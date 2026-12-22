#pragma once
typedef struct { char name[128]; char artist[128]; int *songs; int n; int rep; long long added; } Album;
typedef struct { char name[128]; int *albums; int nalb; int nsongs; long long added; } Artist;
extern Album  *g_albums;  extern int g_nalbums;
extern Artist *g_artists; extern int g_nartists;
extern int *g_sorted;   /* song indices sorted by current song sort mode */
void browse_build(void);
void browse_free(void);   /* call after lib_scan */

/* Sorting: every library list remembers its own key. Values are stored in settings.cfg. */
typedef enum { SORT_LIST_ALBUMS, SORT_LIST_ARTISTS, SORT_LIST_SONGS, SORT_LIST_FOLDERS, SORT_LIST_COUNT } SortList;
typedef enum {
    SORT_NAME = 0,
    SORT_ARTIST,
    SORT_ALBUM,          /* songs: album, then track order */
    SORT_ADDED,          /* newest first */
    SORT_AMOUNT,         /* most first: tracks (albums, folders) or albums (artists) */
    SORT_PATH,           /* songs: folder order */
    SORT_KEY_COUNT
} SortKey;

int         browse_sort_keys(SortList list, const SortKey **keys);        /* the keys a list offers */
void        browse_set_sort(SortList list, SortKey key, int reversed);    /* ignored if the list lacks the key */
SortKey     browse_get_sort(SortList list, int *reversed);
const char *browse_sort_label(SortList list, SortKey key);
void        browse_apply_sort(SortList list);                             /* folders are sorted when listed */

typedef struct {
    int  is_dir;         /* 1 = subdirectory, 0 = song */
    char name[160];      /* display name (folder basename or song title) */
    char rel_path[512];  /* relative path from music_root (for folders) */
    int  song_idx;       /* song index in g_songs (for songs), or rep song (for folders) */
    int  song_count;     /* total songs inside this folder (for folders) */
    long long added;     /* newest song inside (for folders) */
} FolderEntry;

/* Lists immediate children (folders first, then songs) under rel_dir ("" = music_root). */
int browse_list_dir(const char *music_root, const char *rel_dir, FolderEntry **out_entries);
/* Collects all song indices recursively inside rel_dir into malloc'd array. Returns count. */
int browse_collect_dir_songs(const char *music_root, const char *rel_dir, int **out_songs);
/* First-letter / bucket helper for quick jump (returns 'A'..'Z', '#', or '*' for CJK/non-ASCII). */
char browse_letter_bucket(const char *s);
int  browse_find_song_by_path(const char *path); /* O(log N) lookup by exact path, -1 if not found */

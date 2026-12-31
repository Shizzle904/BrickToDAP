#define _POSIX_C_SOURCE 200809L

#include "art_cache.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>

static void rm_dir(const char *dir) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    int rc = system(cmd);
    (void)rc;
}

int main(void) {
    char dir[128], thumbs[160];
    snprintf(dir, sizeof(dir), "/tmp/test_art_cache_%ld", (long)getpid());
    snprintf(thumbs, sizeof(thumbs), "%s/thumbs", dir);
    rm_dir(dir);
    assert(mkdir(dir, 0755) == 0);
    assert(mkdir(thumbs, 0755) == 0);

    /* 1. Album deduplication key: two tracks in same dir + album share same key */
    char k1[256], k2[256], k3[256];
    assert(art_cache_thumb_key("/music/AlbumA/01.flac", "AlbumA", 64, thumbs, k1, sizeof(k1)) == 1);
    assert(art_cache_thumb_key("/music/AlbumA/02.flac", "AlbumA", 64, thumbs, k2, sizeof(k2)) == 1);
    assert(art_cache_thumb_key("/music/AlbumB/01.flac", "AlbumB", 64, thumbs, k3, sizeof(k3)) == 1);
    assert(strcmp(k1, k2) == 0);
    assert(strcmp(k1, k3) != 0);

    /* 2. Save / load roundtrip */
    const int sz = 16;
    size_t nbytes = (size_t)sz * (size_t)sz * 4u;
    uint8_t *px = (uint8_t *)malloc(nbytes);
    assert(px != NULL);
    for (size_t i = 0; i < nbytes; i++) px[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
    assert(art_cache_sampled_hash(px, sz) != 0);

    assert(art_cache_save_raw(k1, px, sz) == 0);
    uint8_t *rd = NULL;
    assert(art_cache_load(k1, sz, &rd) == 0);
    assert(rd != NULL && memcmp(rd, px, nbytes) == 0);
    free(rd);

    /* Wrong requested size rejected */
    assert(art_cache_load(k1, 32, &rd) != 0);

    /* Corrupt file rejected */
    char bad[256];
    snprintf(bad, sizeof(bad), "%s/corrupt.thb", thumbs);
    FILE *bf = fopen(bad, "wb");
    assert(bf != NULL);
    fputs("BAD!", bf);
    fclose(bf);
    assert(art_cache_load(bad, sz, &rd) != 0);
    unlink(bad);
    unlink(k1);
    free(px);

    /* 3. mtime LRU pruning removes oldest files first */
    const char *names[4] = { "a_oldest.thb", "b_old.thb", "c_mid.thb", "d_newest.thb" };
    const time_t mtimes[4] = { 1000, 2000, 3000, 4000 };
    char payload[1000];
    memset(payload, 0x5A, sizeof(payload));
    for (int i = 0; i < 4; i++) {
        char fp[256];
        snprintf(fp, sizeof(fp), "%s/%s", thumbs, names[i]);
        FILE *f = fopen(fp, "wb");
        assert(f != NULL);
        assert(fwrite(payload, 1, sizeof(payload), f) == sizeof(payload));
        fclose(f);
        struct utimbuf ut = { mtimes[i], mtimes[i] };
        assert(utime(fp, &ut) == 0);
    }

    int removed = art_cache_prune_dir(thumbs, 3500, 2000);
    assert(removed == 2);
    char check[256];
    snprintf(check, sizeof(check), "%s/a_oldest.thb", thumbs);
    assert(access(check, F_OK) != 0);
    snprintf(check, sizeof(check), "%s/b_old.thb", thumbs);
    assert(access(check, F_OK) != 0);
    snprintf(check, sizeof(check), "%s/c_mid.thb", thumbs);
    assert(access(check, F_OK) == 0);
    snprintf(check, sizeof(check), "%s/d_newest.thb", thumbs);
    assert(access(check, F_OK) == 0);

    rm_dir(dir);
    printf("ALL test_art_cache TESTS PASSED\n");
    return 0;
}

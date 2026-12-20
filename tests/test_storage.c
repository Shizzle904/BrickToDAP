/* Save-commit and interrupted-tag-save recovery (brick_file.h, sonata/library/orphan.c). */
#define _GNU_SOURCE
#include "brick_file.h"
#include "orphan.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    assert(f);
    fputs(text, f);
    fclose(f);
}

static int has(const char *path, const char *text) {
    char buf[64] = "";
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return !strcmp(buf, text);
}

static char last_found[600];
static void on_found(const char *path, void *user) {
    (*(int *)user)++;
    snprintf(last_found, sizeof last_found, "%s", path);
}

int main(void) {
    char dir[] = "/tmp/test_storage_XXXXXX";
    assert(mkdtemp(dir));
    assert(chdir(dir) == 0);

    /* a good write replaces the old file */
    put("dst", "old");
    FILE *f = fopen("dst.tmp", "w");
    assert(f);
    fputs("new", f);
    assert(bi_file_commit(f, "dst.tmp", "dst") == 0);
    assert(has("dst", "new") && access("dst.tmp", F_OK) != 0);

    /* a write that cannot reach the disk leaves the old file alone */
    f = fopen("/dev/full", "w");
    if (f) {
        fputs("truncated", f);
        put("dst.tmp", "partial");
        assert(bi_file_commit(f, "dst.tmp", "dst") != 0);
        assert(has("dst", "new") && access("dst.tmp", F_OK) != 0);
    }

    /* interrupted tag save: the backup becomes visible, the half-written copy goes */
    put(".vibe_bak.flac", "original");
    put(".vibe_edit.flac", "half");
    put("recovered_1.flac", "earlier");
    put(".vibe_other", "keep");
    int found = 0;
    assert(lib_recover_dir(".", on_found, &found) == 1);
    assert(found == 1 && !strcmp(last_found, "./recovered_2.flac"));
    assert(has("recovered_2.flac", "original") && has("recovered_1.flac", "earlier"));
    assert(access(".vibe_bak.flac", F_OK) != 0 && access(".vibe_edit.flac", F_OK) != 0);
    assert(access(".vibe_other", F_OK) == 0);
    assert(lib_recover_dir(".", on_found, &found) == 0);

    unlink("dst");
    unlink("recovered_1.flac");
    unlink("recovered_2.flac");
    unlink(".vibe_other");
    assert(chdir("/") == 0);
    rmdir(dir);
    printf("test_storage: ALL PASSED\n");
    return 0;
}

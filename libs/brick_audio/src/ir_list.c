#include "ir_list.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static int by_name(const void *a, const void *b) { return strcasecmp(a, b); }

int irlist_scan(const char *dir, char (*names)[IRFX_NAME_MAX], int max) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int n = 0;
    if (!d) return 0;
    while (n < max && (e = readdir(d))) {
        size_t len = strlen(e->d_name);
        if (e->d_name[0] == '.' || len < 5 || len >= IRFX_NAME_MAX || strcasecmp(e->d_name + len - 4, ".wav")) continue;
        memcpy(names[n++], e->d_name, len + 1);
    }
    closedir(d);
    qsort(names, (size_t)n, IRFX_NAME_MAX, by_name);
    return n;
}

int irlist_find(char (*names)[IRFX_NAME_MAX], int count, const char *name) {
    for (int i = 0; i < count; i++)
        if (!strcmp(names[i], name)) return i;
    return -1;
}

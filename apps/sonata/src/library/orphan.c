#define _GNU_SOURCE
#include "orphan.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define BAK_PREFIX  ".vibe_bak"
#define EDIT_PREFIX ".vibe_edit"

int lib_recover_dir(const char *dir, void (*found)(const char *path, void *user), void *user) {
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    int recovered = 0;
    while ((e = readdir(d))) {
        int is_bak  = !strncmp(e->d_name, BAK_PREFIX ".", sizeof BAK_PREFIX);
        int is_edit = !strncmp(e->d_name, EDIT_PREFIX ".", sizeof EDIT_PREFIX);
        if (!is_bak && !is_edit) continue;
        char from[600], to[600];
        if (snprintf(from, sizeof from, "%s/%s", dir, e->d_name) >= (int)sizeof from) continue;
        if (is_edit) { unlink(from); continue; }         /* never complete enough to keep */
        const char *ext = e->d_name + sizeof BAK_PREFIX - 1;
        for (int i = 1; i <= 99; i++) {
            if (snprintf(to, sizeof to, "%s/recovered_%d%s", dir, i, ext) >= (int)sizeof to) break;
            if (access(to, F_OK) == 0) continue;
            if (rename(from, to) == 0) {
                recovered++;
                if (found) found(to, user);
            }
            break;
        }
    }
    closedir(d);
    return recovered;
}

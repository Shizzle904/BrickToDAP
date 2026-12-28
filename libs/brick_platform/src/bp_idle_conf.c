/* Idle auto-sleep settings, shared by SettingsUI (writer) and brick_idle (reader). */
#define _POSIX_C_SOURCE 200809L

#include "brick_platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void idle_conf_path(char *out, size_t n) {
    const char *dir = getenv("BRICK_CONFIG_DIR");
    if (!dir || !dir[0]) dir = "/mnt/SDCARD/System/bricktodap";
    snprintf(out, n, "%s/idle.conf", dir);
}

static int clamp_min(int v) {
    return v < 0 ? 0 : v > 720 ? 720 : v;
}

void bp_idle_config_load(BpIdleConfig *cfg) {
    if (!cfg) return;
    cfg->takeover = 1;
    cfg->dim_min = BP_IDLE_DEFAULT_DIM_MIN;
    cfg->sleep_min = BP_IDLE_DEFAULT_SLEEP_MIN;
    char path[512];
    idle_conf_path(path, sizeof(path));
    FILE *fp = fopen(path, "r");
    if (!fp) return;
    char line[64];
    int v;
    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "takeover=%d", &v) == 1) cfg->takeover = v != 0;
        else if (sscanf(line, "dim_min=%d", &v) == 1) cfg->dim_min = clamp_min(v);
        else if (sscanf(line, "sleep_min=%d", &v) == 1) cfg->sleep_min = clamp_min(v);
    }
    fclose(fp);
}

int bp_idle_config_save(const BpIdleConfig *cfg) {
    if (!cfg) return -1;
    char path[512], tmp[544];
    idle_conf_path(path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
    FILE *fp = fopen(tmp, "w");
    if (!fp) return -1;
    int ok = fprintf(fp, "takeover=%d\ndim_min=%d\nsleep_min=%d\n", cfg->takeover ? 1 : 0,
                     clamp_min(cfg->dim_min), clamp_min(cfg->sleep_min)) > 0;
    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0) ok = 0;
    if (fclose(fp) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

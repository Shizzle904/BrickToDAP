#define _POSIX_C_SOURCE 200809L

#include "app_registry.h"
#include "home_view.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"
#include "cJSON.h"

#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    const char *id;
    const char *fallback_label;
    BtAppCat    cat;
    int         order;
} BtFallbackAppRule;

static const BtFallbackAppRule g_fallback_rules[] = {
    { "SonataBrick",   "Sonata",       BT_CAT_MEDIA,  1  },
    { "Kikoeru",       "Kikoeru",      BT_CAT_MEDIA,  2  },
    { "Jellyfin",      "Jellyfin",     BT_CAT_MEDIA,  3  },
    { "BrickDAC",      "DAC 模式",     BT_CAT_MEDIA,  4  },
    { "BrickBT",       "蓝牙接收",     BT_CAT_MEDIA,  5  },
    { "BrickGamepad",  "蓝牙手柄",     BT_CAT_TOOL,   6  },
    { "BrickBootBoost","开机加速",     BT_CAT_HIDDEN, 99 },
    { "SettingsUI",    "系统设置",     BT_CAT_HIDDEN, 5  },
    { "PowerTuner",    "PowerTuner",   BT_CAT_TOOL,   10 },
    { "BtAudio",       "BT Audio HD",  BT_CAT_TOOL,   11 },
    { "UsbAudio",      "USB Audio EQ", BT_CAT_TOOL,   12 },
    { "Tailscale",     "Tailscale",    BT_CAT_TOOL,   13 },
    { "FileManager",   "File Manager", BT_CAT_TOOL,   20 },
    { "SDLReader",     "SDLReader",    BT_CAT_TOOL,   21 },
    { "BootRetroArch", "RetroArch",    BT_CAT_TOOL,   22 },
    { "BrickTools",    "BrickTools",   BT_CAT_TOOL,   30 },
    { "BrickDemo",     "BrickDemo",    BT_CAT_TOOL,   90 },
    { "BrickToDAP",    "BrickToDAP",   BT_CAT_HIDDEN, 99 },
    { "bak",           "bak",          BT_CAT_HIDDEN, 99 },
    { "user_guide",    "User Guide",   BT_CAT_HIDDEN, 99 }
};

static const BtFallbackAppRule *find_fallback_rule(const char *id) {
    size_t n = sizeof(g_fallback_rules) / sizeof(g_fallback_rules[0]);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(g_fallback_rules[i].id, id) == 0) return &g_fallback_rules[i];
    }
    return NULL;
}

static char *read_small_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 65536L) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1u);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static int cmp_app_entry(const void *a, const void *b) {
    const BtAppEntry *ea = (const BtAppEntry *)a;
    const BtAppEntry *eb = (const BtAppEntry *)b;
    if (ea->cat != eb->cat) return (int)ea->cat - (int)eb->cat;
    if (ea->order != eb->order) return ea->order - eb->order;
    return strcmp(ea->label, eb->label);
}

int app_registry_scan(BtAppEntry *out, int max_n) {
    if (!out || max_n <= 0) return 0;
    DIR *dp = opendir("/mnt/SDCARD/Apps");
    if (!dp) return 0;

    int count = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL && count < max_n) {
        if (de->d_name[0] == '.') continue;

        char app_dir[300];
        snprintf(app_dir, sizeof(app_dir), "/mnt/SDCARD/Apps/%s", de->d_name);
        struct stat st;
        if (stat(app_dir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        const BtFallbackAppRule *rule = find_fallback_rule(de->d_name);
        if (rule && rule->cat == BT_CAT_HIDDEN) continue;

        char cfg_path[340];
        snprintf(cfg_path, sizeof(cfg_path), "%s/config.json", app_dir);
        char *raw = read_small_file(cfg_path);
        if (!raw) continue;

        cJSON *root = cJSON_Parse(raw);
        free(raw);
        if (!root) continue;

        const cJSON *j_launch = cJSON_GetObjectItemCaseSensitive(root, "launch");
        const char *launch = cJSON_IsString(j_launch) ? j_launch->valuestring : "launch.sh";
        if (!launch || !launch[0]) launch = "launch.sh";

        char launch_path[600];
        if (launch[0] == '/') {
            snprintf(launch_path, sizeof(launch_path), "%s", launch);
        } else {
            snprintf(launch_path, sizeof(launch_path), "%s/%s", app_dir, launch);
        }
        if (access(launch_path, F_OK) != 0) {
            cJSON_Delete(root);
            continue;
        }

        BtAppEntry e;
        memset(&e, 0, sizeof(e));
        snprintf(e.id, sizeof(e.id), "%.63s", de->d_name);
        snprintf(e.dir, sizeof(e.dir), "%s", app_dir);
        snprintf(e.launch_path, sizeof(e.launch_path), "%s", launch_path);

        const cJSON *j_lbl_zh = cJSON_GetObjectItemCaseSensitive(root, "label.ch.lang");
        const cJSON *j_lbl    = cJSON_GetObjectItemCaseSensitive(root, "label");
        const char *lbl = (cJSON_IsString(j_lbl_zh) && j_lbl_zh->valuestring[0])
                        ? j_lbl_zh->valuestring
                        : (cJSON_IsString(j_lbl) && j_lbl->valuestring[0]
                           ? j_lbl->valuestring
                           : (rule ? rule->fallback_label : de->d_name));
        snprintf(e.label, sizeof(e.label), "%.95s", lbl);

        const cJSON *j_desc = cJSON_GetObjectItemCaseSensitive(root, "description");
        if (cJSON_IsString(j_desc)) {
            snprintf(e.desc, sizeof(e.desc), "%s", j_desc->valuestring);
        }

        e.cat = rule ? rule->cat : BT_CAT_TOOL;
        e.order = rule ? rule->order : 50;

        const cJSON *j_cat = cJSON_GetObjectItemCaseSensitive(root, "brick_category");
        if (cJSON_IsString(j_cat)) {
            if (strcmp(j_cat->valuestring, "media") == 0) e.cat = BT_CAT_MEDIA;
            else if (strcmp(j_cat->valuestring, "hidden") == 0) e.cat = BT_CAT_HIDDEN;
            else if (strcmp(j_cat->valuestring, "tools") == 0) e.cat = BT_CAT_TOOL;
        }
        const cJSON *j_ord = cJSON_GetObjectItemCaseSensitive(root, "brick_order");
        if (cJSON_IsNumber(j_ord)) {
            e.order = j_ord->valueint;
        }

        e.splash = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "brick_splash"));

        cJSON_Delete(root);
        if (e.cat == BT_CAT_HIDDEN) continue;
        out[count++] = e;
    }
    closedir(dp);

    if (count > 1) {
        qsort(out, (size_t)count, sizeof(out[0]), cmp_app_entry);
    }
    return count;
}

int app_registry_find_by_id(const BtAppEntry *list, int count, const char *id) {
    if (!list || !id) return -1;
    for (int i = 0; i < count; i++) {
        if (strcmp(list[i].id, id) == 0) return i;
    }
    return -1;
}

int app_launch_handoff(const BtAppEntry *app, const char *arg1, const BiSplashFrom *from, const char *glyph) {
    if (!app || !app->launch_path[0]) return -1;

    /* First, so the card is already growing while the rest of this runs */
    bi_splash_set_face(glyph, app->label);
    bi_splash_open(from, glyph, app->label, app->splash ? BI_SPLASH_HOLD_APP : BI_SPLASH_HOLD_OTHER);

    char theme_dir[BI_MAX_PATH] = "";
    char font_dir[BI_MAX_PATH]  = "";
    char cacert[BI_MAX_PATH]    = "";
    (void)bi_resolve_asset_path(BI_ASSET_THEME_DIR, "/mnt/SDCARD/System/bricktodap/themes",
                                theme_dir, sizeof(theme_dir));
    (void)bi_resolve_asset_path(BI_ASSET_FONT_DIR, "/mnt/SDCARD/System/fonts",
                                font_dir, sizeof(font_dir));
    (void)bi_resolve_asset_path(BI_ASSET_CACERT, "/mnt/SDCARD/System/certs/cacert.pem",
                                cacert, sizeof(cacert));

    bp_led_release_owner("bricktodap");
    bp_led_shutdown();
    bp_fg_leave();
    home_view_shutdown(); /* Its textures die with the renderer; rebuilt lazily on resume */
    bu_gfx_shutdown();
    malloc_trim(0);

    pid_t pid = fork();
    int child_rc = -1;
    if (pid == 0) {
        setenv("SDL_NOMOUSE", "1", 1);
        setenv("LD_LIBRARY_PATH", "/usr/trimui/lib:/lib64:/usr/lib64", 1);
        if (theme_dir[0]) setenv("BRICK_THEME_DIR", theme_dir, 1);
        if (font_dir[0])  setenv("BRICK_FONT_DIR", font_dir, 1);
        if (cacert[0] && access(cacert, R_OK) == 0) setenv("SSL_CERT_FILE", cacert, 1);
        if (chdir(app->dir) != 0) _exit(126);
        if (arg1 && arg1[0]) {
            execl("/bin/sh", "sh", app->launch_path, arg1, (char *)NULL);
        } else {
            execl("/bin/sh", "sh", app->launch_path, (char *)NULL);
        }
        _exit(127);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (WIFEXITED(st)) child_rc = WEXITSTATUS(st);
        else child_rc = 1;
    }

    /* Apps that know about the transition have covered the screen themselves */
    if (!bi_splash_is_active()) bi_splash_cover(glyph, app->label, BI_SPLASH_HOLD_RETURN);
    /* Reload lang/theme before bu_gfx_init so it opens fonts once for the active theme */
    (void)bu_lang_reload();
    (void)bu_theme_reload_if_changed();
    if (bu_gfx_init("BrickToDAP") != 0) {
        fprintf(stderr, "[bricktodap] bu_gfx_init failed on resume\n");
        return -2;
    }
    {
        BpInputConfig icfg;
        if (bp_input_config_load(NULL, &icfg) == 0) {
            bp_input_set_config(&icfg);
            bp_input_set_hold(bp_input_fn_state() && bp_fn_action_holds(icfg.fn_action));
        }
    }
    bp_fg_enter();
    bp_js0_drain();
    (void)bp_led_claim_owner("bricktodap", 20);
    return child_rc;
}

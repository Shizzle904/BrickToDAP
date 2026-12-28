/*
 * brick_osd: draws the system pop-ups (volume, brightness, charger, battery, messages)
 * instead of the stock trimui_osdd.
 *
 * keymon keeps handling the keys and the levels; it only hands each pop-up over as a JSON
 * file. While this daemon runs, trimui_osdd is frozen with SIGSTOP and resumed on exit, so
 * the stock OSD (including its MENU+SELECT panel) comes back by stopping this daemon.
 * It also draws the app-launch transition (osd_splash_ctl.c), asked for in the same folder.
 * Idle cost: one blocking poll on an inotify descriptor.
 */
#define _DEFAULT_SOURCE

#include "brick_ipc.h"
#include "brick_ui.h"
#include "osd_internal.h"
#include "osd_toast.h"

#include <SDL.h>
#include <SDL_ttf.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define TOAST_NAME "osd_toast_msg"
#define TOAST_PATH OSD_DIR "/" TOAST_NAME
#define PID_PATH   "/tmp/brick_osd.pid"
#define STOCK_OSD  "trimui_osdd"

#define PANEL_H     72
#define PANEL_VOL_H 100
#define PANEL_MAX_H 104
#define PANEL_MAX_W 960

/* The stock OSD's toast layer (free while it is frozen), with our own buffers behind it */
#define OV_CHAN       3u
#define OV_LAYER      0u
#define OV_ZORDER     12u

static volatile sig_atomic_t g_quit;
static volatile sig_atomic_t g_stock_pid;

/* ---------------- Stock OSD freeze / resume ---------------- */

static int comm_is(int pid, const char *name) {
    char path[64], comm[32] = "";
    snprintf(path, sizeof(path), "/proc/%d/comm", pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, comm, sizeof(comm) - 1);
    close(fd);
    if (n <= 0) return 0;
    comm[n] = '\0';
    comm[strcspn(comm, "\n")] = '\0';
    return strcmp(comm, name) == 0;
}

static int find_pid(const char *name) {
    DIR *d = opendir("/proc");
    if (!d) return 0;
    struct dirent *e;
    int found = 0;
    while (!found && (e = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        int pid = atoi(e->d_name);
        if (comm_is(pid, name)) found = pid;
    }
    closedir(d);
    return found;
}

/* Called again for every pop-up: something else (e.g. a wake-up script) may have resumed it. */
void freeze_stock_osd(void) {
    int pid = (int)g_stock_pid;
    if (pid <= 0 || !comm_is(pid, STOCK_OSD)) pid = find_pid(STOCK_OSD);
    g_stock_pid = pid;
    if (pid > 0) (void)kill(pid, SIGSTOP);
}

static void resume_stock_osd(void) {
    if (g_stock_pid > 0) (void)kill((pid_t)g_stock_pid, SIGCONT);
}

static void on_quit(int sig) {
    (void)sig;
    g_quit = 1;
}

static void on_crash(int sig) {
    splash_crash();                     /* a stuck cover would hide every app */
    resume_stock_osd();                 /* never leave the device without any OSD */
    signal(sig, SIG_DFL);
    raise(sig);
}

/* ---------------- Display layer ---------------- */

static int       g_disp_fd = -1;
uint64_t         g_fb_phys;
uint32_t         g_fb_len;
static uint64_t  g_phys;
static uint8_t  *g_slots;
static int       g_flip;

int ov_init(void) {
    if (g_slots) return 0;
    int fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    if (fb < 0) return -1;
    struct fb_fix_screeninfo fi;
    memset(&fi, 0, sizeof(fi));
    if (ioctl(fb, FBIOGET_FSCREENINFO, &fi) != 0 || !fi.smem_start ||
        fi.smem_len < OV_BASE_OFF + 2u * OV_SLOT_BYTES) {
        close(fb);
        return -1;
    }
    void *mp = mmap(NULL, 2u * OV_SLOT_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fb, (off_t)OV_BASE_OFF);
    close(fb);                                      /* the mapping outlives the descriptor */
    if (mp == MAP_FAILED) return -1;
    g_disp_fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (g_disp_fd < 0) {
        munmap(mp, 2u * OV_SLOT_BYTES);
        return -1;
    }
    g_slots = mp;
    g_fb_phys = (uint64_t)fi.smem_start;
    g_fb_len = fi.smem_len;
    g_phys = g_fb_phys + OV_BASE_OFF;
    return 0;
}

int layer_set(SunxiDispLayerCfg *cfg) {
    unsigned long args[4] = { 0UL, (unsigned long)cfg, 1UL, 0UL };
    return ioctl(g_disp_fd, SUNXI_DISP_LAYER_SET_CONFIG, args);
}

int layer_get(SunxiDispLayerCfg *cfg, uint32_t chan, uint32_t layer) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->channel = chan;
    cfg->layer_id = layer;
    unsigned long args[4] = { 0UL, (unsigned long)cfg, 1UL, 0UL };
    int rc = ioctl(g_disp_fd, SUNXI_DISP_LAYER_GET_CONFIG, args);
    cfg->channel = chan;
    cfg->layer_id = layer;
    return rc;
}

/* Show w x h ARGB pixels stored at phys, unscaled */
int layer_show(uint32_t chan, uint32_t layer, uint32_t zorder, uint64_t phys,
               int w, int h, int x, int y, int alpha) {
    SunxiDispLayerCfg cfg;
    (void)layer_get(&cfg, chan, layer);
    cfg.mode = 0;
    cfg.zorder = (uint8_t)zorder;
    cfg.alpha_mode = 2;                             /* pixel alpha x global alpha */
    cfg.alpha_value = (uint8_t)alpha;
    cfg.win_x = x;
    cfg.win_y = y;
    cfg.win_w = (uint32_t)w;
    cfg.win_h = (uint32_t)h;
    cfg.fb_addr[0] = phys;
    cfg.fb_addr[1] = cfg.fb_addr[2] = 0;
    for (int i = 0; i < 3; i++) {
        cfg.fb_size[i].w = (uint32_t)w;
        cfg.fb_size[i].h = (uint32_t)h;
    }
    cfg.fb_format = 0;                              /* ARGB8888 */
    cfg.fb_pre_multiply = 0;
    cfg.crop_x = cfg.crop_y = 0;
    cfg.crop_w = (int64_t)w << 32;
    cfg.crop_h = (int64_t)h << 32;
    cfg.enable = 1;
    int rc = layer_set(&cfg);
    if (rc != 0) fprintf(stderr, "[brick_osd] layer %u config failed: %s\n", chan, strerror(errno));
    return rc;
}

static void ov_hide(void) {
    if (!g_slots) return;
    SunxiDispLayerCfg cfg;
    (void)layer_get(&cfg, OV_CHAN, OV_LAYER);
    cfg.enable = 0;
    cfg.alpha_mode = 0;
    cfg.alpha_value = 0;
    cfg.zorder = OV_ZORDER;
    (void)layer_set(&cfg);
}

static void ov_show(const uint32_t *px, int w, int h, int x, int y) {
    if (ov_init() != 0) return;
    int slot = g_flip;
    g_flip ^= 1;
    memcpy(g_slots + (size_t)slot * OV_SLOT_BYTES, px, (size_t)w * (size_t)h * 4u);
    __sync_synchronize();

    (void)layer_show(OV_CHAN, OV_LAYER, OV_ZORDER, g_phys + (uint64_t)slot * OV_SLOT_BYTES, w, h, x, y, 255);
}

/* ---------------- Drawing (straight-alpha ARGB8888) ---------------- */

typedef struct {
    int w, h;
    uint32_t px[PANEL_MAX_W * PANEL_MAX_H];
} Canvas;

static Canvas g_cv;

static void blend(int x, int y, BuColor c, float cov) {
    if (x < 0 || y < 0 || x >= g_cv.w || y >= g_cv.h || cov <= 0.f) return;
    if (cov > 1.f) cov = 1.f;
    float sa = (float)c.a / 255.f * cov;
    uint32_t d = g_cv.px[y * g_cv.w + x];
    float da = (float)(d >> 24) / 255.f;
    float oa = sa + da * (1.f - sa);
    if (oa <= 0.f) return;
    float kd = da * (1.f - sa);
    uint32_t r = (uint32_t)(((float)c.r * sa + (float)((d >> 16) & 0xFF) * kd) / oa + 0.5f);
    uint32_t g = (uint32_t)(((float)c.g * sa + (float)((d >> 8) & 0xFF) * kd) / oa + 0.5f);
    uint32_t b = (uint32_t)(((float)c.b * sa + (float)(d & 0xFF) * kd) / oa + 0.5f);
    g_cv.px[y * g_cv.w + x] = ((uint32_t)(oa * 255.f + 0.5f) << 24) | (r << 16) | (g << 8) | b;
}

/* Anti-aliased rounded rectangle from its signed distance field. */
static void round_rect(float x, float y, float w, float h, float r, BuColor col) {
    if (w <= 0.f || h <= 0.f) return;
    if (r > w / 2.f) r = w / 2.f;
    if (r > h / 2.f) r = h / 2.f;
    float hx = w / 2.f - r, hy = h / 2.f - r, mx = x + w / 2.f, my = y + h / 2.f;
    for (int py = (int)y; py < (int)ceilf(y + h); py++) {
        for (int px = (int)x; px < (int)ceilf(x + w); px++) {
            float dx = fabsf((float)px + 0.5f - mx) - hx, dy = fabsf((float)py + 0.5f - my) - hy;
            float ox = dx > 0.f ? dx : 0.f, oy = dy > 0.f ? dy : 0.f;
            float inner = dx > dy ? dx : dy;
            float d = sqrtf(ox * ox + oy * oy) + (inner < 0.f ? inner : 0.f) - r;
            blend(px, py, col, 0.5f - d);
        }
    }
}

static void disc(float cx, float cy, float r, BuColor col) {
    round_rect(cx - r, cy - r, r * 2.f, r * 2.f, r, col);
}

static void line(float x0, float y0, float x1, float y1, float width, BuColor col) {
    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int ax = (int)floorf((x0 < x1 ? x0 : x1) - width), bx = (int)ceilf((x0 > x1 ? x0 : x1) + width);
    int ay = (int)floorf((y0 < y1 ? y0 : y1) - width), by = (int)ceilf((y0 > y1 ? y0 : y1) + width);
    for (int y = ay; y <= by; y++) {
        for (int x = ax; x <= bx; x++) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float t = len2 > 0.f ? ((px - x0) * dx + (py - y0) * dy) / len2 : 0.f;
            t = t < 0.f ? 0.f : t > 1.f ? 1.f : t;
            float ex = px - (x0 + t * dx), ey = py - (y0 + t * dy);
            blend(x, y, col, width / 2.f + 0.5f - sqrtf(ex * ex + ey * ey));
        }
    }
}

/* Icons are drawn into a 32x32 box whose top-left corner is (x, y). */
static void icon_speaker(float x, float y, BuColor c, int level) {
    round_rect(x + 2, y + 11, 7, 10, 1, c);
    for (int i = 0; i < 9; i++) line(x + 8 + i, y + 11 - i, x + 8 + i, y + 21 + i, 1.4f, c);
    int waves = level <= 0 ? 0 : level < 34 ? 1 : level < 67 ? 2 : 3;
    for (int k = 0; k < waves; k++) {
        float r = 6.f + 5.f * (float)k, px = 0.f, py = 0.f;
        for (int s = 0; s <= 8; s++) {
            float a = -0.8f + 0.2f * (float)s;
            float nx = x + 17 + r * cosf(a), ny = y + 16 + r * sinf(a);
            if (s) line(px, py, nx, ny, 2.2f, c);
            px = nx; py = ny;
        }
    }
    if (!waves) {
        line(x + 21, y + 11, x + 31, y + 21, 2.4f, c);
        line(x + 31, y + 11, x + 21, y + 21, 2.4f, c);
    }
}

static void icon_sun(float x, float y, BuColor c) {
    disc(x + 16, y + 16, 6.5f, c);
    for (int k = 0; k < 8; k++) {
        float a = (float)k * 0.7853982f;
        line(x + 16 + 10 * cosf(a), y + 16 + 10 * sinf(a), x + 16 + 15 * cosf(a), y + 16 + 15 * sinf(a), 2.6f, c);
    }
}

static void icon_battery(float x, float y, BuColor frame, BuColor fill, int pct, int bolt) {
    line(x + 2, y + 9, x + 27, y + 9, 2.2f, frame);
    line(x + 2, y + 23, x + 27, y + 23, 2.2f, frame);
    line(x + 2, y + 9, x + 2, y + 23, 2.2f, frame);
    line(x + 27, y + 9, x + 27, y + 23, 2.2f, frame);
    round_rect(x + 28, y + 13, 3, 6, 1, frame);
    if (pct > 0) round_rect(x + 5, y + 12, 19.f * (float)pct / 100.f, 8, 1, fill);
    if (bolt) {
        BuColor edge = { 0, 0, 0, 200 };
        line(x + 17, y + 5, x + 10, y + 17, 5.0f, edge);
        line(x + 17, y + 15, x + 12, y + 27, 5.0f, edge);
        line(x + 17, y + 5, x + 11, y + 16, 2.4f, frame);
        line(x + 11, y + 16, x + 18, y + 16, 2.4f, frame);
        line(x + 18, y + 16, x + 12, y + 27, 2.4f, frame);
    }
}

/* Device icons drawn into a 32x32 box whose top-left corner is (x, y). */
static void icon_device(float x, float y, BuColor c, const char *dev_kind, int connected) {
    if (dev_kind && strcmp(dev_kind, "bt") == 0) {
        /* Classic Bluetooth rune */
        line(x + 15, y + 4,  x + 15, y + 28, 2.4f, c);
        line(x + 15, y + 4,  x + 23, y + 10, 2.2f, c);
        line(x + 23, y + 10, x + 9,  y + 21, 2.2f, c);
        line(x + 15, y + 28, x + 23, y + 22, 2.2f, c);
        line(x + 23, y + 22, x + 9,  y + 11, 2.2f, c);
    } else if (dev_kind && strcmp(dev_kind, "usb") == 0) {
        /* USB plug / DAC dongle */
        round_rect(x + 10, y + 4,  12, 8,  1.5f, c);
        round_rect(x + 8,  y + 12, 16, 11, 3.0f, c);
        line(x + 16, y + 23, x + 16, y + 29, 2.6f, c);
        BuColor notch = { 0, 0, 0, 140 };
        round_rect(x + 12.5f, y + 6.5f, 2.5f, 3.0f, 0.5f, notch);
        round_rect(x + 17.0f, y + 6.5f, 2.5f, 3.0f, 0.5f, notch);
    } else {
        /* Wired headphones / default audio device */
        float px = 0.f, py = 0.f;
        for (int s = 0; s <= 12; s++) {
            float a = 3.14159265f + (3.14159265f * (float)s / 12.f);
            float nx = x + 16 + 10.5f * cosf(a);
            float ny = y + 16 + 10.0f * sinf(a);
            if (s) line(px, py, nx, ny, 2.4f, c);
            px = nx; py = ny;
        }
        round_rect(x + 3.5f,  y + 15, 5.5f, 11, 2.5f, c);
        round_rect(x + 23.0f, y + 15, 5.5f, 11, 2.5f, c);
    }
    if (!connected) {
        BuColor slash_bg = { 0, 0, 0, 180 };
        line(x + 4, y + 27, x + 28, y + 5, 4.6f, slash_bg);
        line(x + 4, y + 27, x + 28, y + 5, 2.3f, c);
    }
}

/* Wi-Fi fan icon drawn into a 32x32 box whose top-left corner is (x, y). */
static void icon_wifi(float x, float y, BuColor c, BuColor bg, int slashed) {
    float cx = x + 16.f, cy = y + 24.f;
    disc(cx, cy, 2.6f, c);
    static const float RADS[3] = { 7.5f, 13.0f, 18.5f };
    for (int k = 0; k < 3; k++) {
        float r = RADS[k], px = 0.f, py = 0.f;
        for (int s = 0; s <= 12; s++) {
            float a = -2.3561945f + (1.5707963f * (float)s / 12.f); /* -135 deg to -45 deg */
            float nx = cx + r * cosf(a), ny = cy + r * sinf(a);
            if (s) line(px, py, nx, ny, 2.4f, c);
            px = nx; py = ny;
        }
    }
    if (slashed) {
        BuColor slash_bg = bg;
        slash_bg.a = 235;
        line(x + 4, y + 27, x + 28, y + 5, 4.6f, slash_bg);
        line(x + 4, y + 27, x + 28, y + 5, 2.3f, c);
    }
}

/* ---------------- Text ---------------- */

static TTF_Font *g_font;
static TTF_Font *g_sub_font;
static char g_font_theme[BU_PATH_MAX];

TTF_Font *osd_open_font(const char *want, int px) {
    static const char *const PATHS[] = {
        "/mnt/SDCARD/System/bricktodap/fonts/font.otf",
        "/mnt/SDCARD/System/fonts/font.otf",
        "/usr/trimui/res/full.ttf",
        "/usr/trimui/res/regular.ttf",
        "/usr/trimui/osd/regular.ttf",
    };
    if (!TTF_WasInit() && TTF_Init() != 0) return NULL;
    TTF_Font *f = want[0] ? TTF_OpenFont(want, px) : NULL;
    for (size_t i = 0; !f && i < sizeof(PATHS) / sizeof(PATHS[0]); i++) f = TTF_OpenFont(PATHS[i], px);
    return f;
}

static void osd_reload_fonts(void) {
    const char *want = bu_theme_get_active()->typo.font_primary;
    if (g_font && g_sub_font && strcmp(want, g_font_theme) == 0) return;
    if (g_font) TTF_CloseFont(g_font);
    if (g_sub_font) TTF_CloseFont(g_sub_font);
    g_font = osd_open_font(want, 26);
    g_sub_font = osd_open_font(want, 19);
    snprintf(g_font_theme, sizeof(g_font_theme), "%s", want);
}

static TTF_Font *osd_font(void) {
    osd_reload_fonts();
    return g_font;
}

static TTF_Font *osd_sub_font(void) {
    osd_reload_fonts();
    return g_sub_font ? g_sub_font : g_font;
}

static int text_width_font(TTF_Font *f, const char *s) {
    int w = 0, h = 0;
    if (!f || !s || !s[0] || TTF_SizeUTF8(f, s, &w, &h) != 0) return 0;
    return w;
}

static int text_width(const char *s) {
    return text_width_font(osd_font(), s);
}

/* Vertically centred on cy, truncated with UTF-8 ellipsis if wider than max_w. */
static void draw_text_font(TTF_Font *f, const char *s, int x, int cy, int max_w, BuColor col) {
    if (!f || !s || !s[0] || max_w <= 0) return;
    char disp[256];
    snprintf(disp, sizeof(disp), "%s", s);
    if (text_width_font(f, disp) > max_w) {
        size_t len = strlen(disp);
        static const char ELL[] = "\xE2\x80\xA6";
        while (len > 0) {
            len--;
            while (len > 0 && ((unsigned char)disp[len] & 0xC0) == 0x80) len--;
            char cand[264];
            memcpy(cand, disp, len);
            memcpy(cand + len, ELL, sizeof(ELL));
            if (text_width_font(f, cand) <= max_w || len == 0) {
                snprintf(disp, sizeof(disp), "%s", cand);
                break;
            }
        }
    }
    SDL_Color sc = { col.r, col.g, col.b, 255 };
    SDL_Surface *raw = TTF_RenderUTF8_Blended(f, disp, sc);
    if (!raw) return;
    SDL_Surface *sf = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_ARGB8888, 0);
    SDL_FreeSurface(raw);
    if (!sf) return;
    int y = cy - sf->h / 2, w = sf->w < max_w ? sf->w : max_w;
    for (int j = 0; j < sf->h; j++) {
        const uint32_t *row = (const uint32_t *)(const void *)((const uint8_t *)sf->pixels + (size_t)j * (size_t)sf->pitch);
        for (int i = 0; i < w; i++) blend(x + i, y + j, col, (float)(row[i] >> 24) / 255.f);
    }
    SDL_FreeSurface(sf);
}

static void draw_text(const char *s, int x, int cy, int max_w, BuColor col) {
    draw_text_font(osd_font(), s, x, cy, max_w, col);
}

static void resolve_active_device_label(char *out, size_t out_sz) {
    static BiFileCache route_cache, usb_cache, bt_cache;
    static BiAudioRouteState route_st;
    static BiUsbAudioState usb_st;
    static BiBtState bt_st;
    static int route_ok = 0, usb_ok = 0, bt_ok = 0;

    int rrc = bi_audio_route_read(&route_st, &route_cache);
    if (rrc == 0) route_ok = 1;
    else if (rrc < 0) { route_ok = 0; memset(&route_st, 0, sizeof(route_st)); }

    int urc = bi_usbaudio_state_read(&usb_st, &usb_cache);
    if (urc == 0) usb_ok = 1;
    else if (urc < 0) { usb_ok = 0; memset(&usb_st, 0, sizeof(usb_st)); }

    int brc = bi_bt_state_read(&bt_st, &bt_cache);
    if (brc == 0) bt_ok = 1;
    else if (brc < 0) { bt_ok = 0; memset(&bt_st, 0, sizeof(bt_st)); }

    int is_zh = strcmp(bu_tr("zh", "en"), "zh") == 0;
    osd_format_audio_device(route_ok ? (int)route_st.effective : 0, route_ok,
                            usb_ok && usb_st.connected, usb_st.card_name,
                            usb_ok ? usb_st.hp_plugged : 0,
                            bt_ok && bt_st.connected, bt_st.dev_name,
                            is_zh, out, out_sz);
}

/* ---------------- Panel layout ---------------- */

static BuColor with_alpha(BuColor c, uint8_t a) {
    c.a = a;
    return c;
}

/* Renders into g_cv and returns the panel's screen position. */
static void compose(const OsdToast *t, int *out_x, int *out_y) {
    (void)bu_theme_reload_if_changed();
    const BuTheme *th = bu_theme_get_active();
    BuColor bg = with_alpha(th->colors[BU_COL_MODAL_BG], 232);
    BuColor border = with_alpha(th->colors[BU_COL_FOCUS_RING], 190);
    BuColor text = with_alpha(th->colors[BU_COL_TEXT], 255);
    BuColor track = with_alpha(th->colors[BU_COL_TEXT], 60);
    BuColor accent = with_alpha(th->colors[BU_COL_ACCENT], 255);
    BuColor warn = with_alpha(th->colors[BU_COL_DANGER], 255);
    BuColor ok = with_alpha(th->colors[BU_COL_OK], 255);

    int level = (t->kind == OSD_T_VOLUME || t->kind == OSD_T_BRIGHTNESS) && t->max > 0;
    int battery = t->kind >= OSD_T_CHARGER_ON && t->kind <= OSD_T_BATTERY_LOW;
    int device = t->kind == OSD_T_DEVICE_ON || t->kind == OSD_T_DEVICE_OFF;
    int wifi = t->kind == OSD_T_WIFI;
    int is_zh = strcmp(bu_tr("zh", "en"), "zh") == 0;

    char dev_label[96] = "";
    char dev_msg[192] = "";
    int h = PANEL_H;
    int w;
    if (level) {
        if (t->kind == OSD_T_VOLUME) {
            if (t->subtitle[0]) osd_clean_device_name(t->subtitle, dev_label, sizeof(dev_label));
            else resolve_active_device_label(dev_label, sizeof(dev_label));
        }
        if (dev_label[0]) {
            h = PANEL_VOL_H;
            int need = text_width_font(osd_sub_font(), dev_label) + 60;
            w = need > 400 ? need : 400;
            if (w > 480) w = 480;
        } else {
            w = 380;
        }
    } else if (device) {
        if (t->dev_kind[0]) {
            osd_format_device_toast(t->kind == OSD_T_DEVICE_ON, t->dev_kind,
                                    t->subtitle[0] ? t->subtitle : t->text,
                                    is_zh, dev_msg, sizeof(dev_msg));
        } else {
            snprintf(dev_msg, sizeof(dev_msg), "%s", t->text);
        }
        w = text_width(dev_msg) + 96;
        if (w < 240) w = 240;
        if (w > PANEL_MAX_W) w = PANEL_MAX_W;
    } else if (wifi) {
        w = text_width(t->text) + 96;
        if (w < 240) w = 240;
        if (w > PANEL_MAX_W) w = PANEL_MAX_W;
    } else {
        w = text_width(t->text) + (battery ? 100 : 56);
        if (w < 200) w = 200;
        if (w > PANEL_MAX_W) w = PANEL_MAX_W;
    }
    g_cv.w = w;
    g_cv.h = h;
    memset(g_cv.px, 0, (size_t)w * (size_t)h * 4u);
    round_rect(0, 0, (float)w, (float)h, 18, border);
    round_rect(2, 2, (float)w - 4, (float)h - 4, 16, bg);

    int cy = h / 2;
    if (level) {
        if (dev_label[0]) {
            disc(26, 25, 3.5f, accent);
            draw_text_font(osd_sub_font(), dev_label, 38, 25, w - 58, with_alpha(text, 210));
            cy = 68;
        }
        int pct = t->value * 100 / t->max;
        if (t->kind == OSD_T_VOLUME) icon_speaker(22, (float)cy - 16, text, t->value ? (pct ? pct : 1) : 0);
        else icon_sun(22, (float)cy - 16, text);
        const float bx = 72, bw = (float)(w - 158), bh = 12;
        round_rect(bx, (float)cy - bh / 2, bw, bh, bh / 2, track);
        if (t->value > 0) {
            float fw = bw * (float)t->value / (float)t->max;
            round_rect(bx, (float)cy - bh / 2, fw < bh ? bh : fw, bh, bh / 2, accent);
        }
        char num[16];
        snprintf(num, sizeof(num), "%d", t->value);
        draw_text(num, w - 22 - text_width(num), cy, 60, text);
    } else if (device) {
        int conn = t->kind == OSD_T_DEVICE_ON;
        icon_device(22, (float)cy - 16, conn ? ok : warn, t->dev_kind, conn);
        draw_text(dev_msg, 68, cy, w - 88, text);
    } else if (wifi) {
        BuColor wcol = accent;
        int slashed = 0;
        if (t->wifi_state == 1)      wcol = ok;
        else if (t->wifi_state == 2) { wcol = with_alpha(th->colors[BU_COL_WARN], 255); slashed = 1; }
        else if (t->wifi_state == 3) { wcol = warn; slashed = 1; }
        icon_wifi(22, (float)cy - 16, wcol, bg, slashed);
        draw_text(t->text, 68, cy, w - 88, text);
    } else if (battery) {
        BuColor fill = t->kind == OSD_T_BATTERY_LOW ? warn : ok;
        icon_battery(22, (float)cy - 16, text, fill, t->value < 0 ? 0 : t->value, t->kind == OSD_T_CHARGER_ON);
        draw_text(t->text, 72, cy, w - 90, t->kind == OSD_T_BATTERY_LOW ? warn : text);
    } else {
        int tw = text_width(t->text);
        draw_text(t->text, tw < w - 40 ? (w - tw) / 2 : 20, cy, w - 40, text);
    }

    /* Keep the writer's placement for levels and battery; device/wifi/text messages are centred. */
    int x = (level || battery) && t->x >= 0 ? t->x : (SCREEN_W - w) / 2;
    int y = (!device && !wifi && t->y >= 0) ? t->y : 620;
    if (x + w > SCREEN_W - 16) x = SCREEN_W - 16 - w;
    if (x < 16) x = 16;
    if (y + h > SCREEN_H - 16) y = SCREEN_H - 16 - h;
    if (y < 16) y = 16;
    *out_x = x;
    *out_y = y;
}

/* ---------------- Main loop ---------------- */

uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Reads and removes the toast file; writers treat its removal as "consumed". */
static int take_toast(OsdToast *t) {
    int fd = open(TOAST_PATH, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[2048];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) return -1;                  /* still being written: its close wakes us again */
    unlink(TOAST_PATH);
    return osd_toast_parse(buf, (size_t)n, t);
}

/* "brick_osd --dump out.ppm '<json>'": render one toast to a file, for checking the look. */
static int dump_one(const char *path, const char *json) {
    OsdToast t;
    if (osd_toast_parse(json, strlen(json), &t) != 0) return 1;
    int x, y;
    compose(&t, &x, &y);
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    fprintf(f, "P6\n%d %d\n255\n", g_cv.w, g_cv.h);
    for (int i = 0; i < g_cv.w * g_cv.h; i++) {
        uint32_t p = g_cv.px[i], a = p >> 24;
        for (int s = 16; s >= 0; s -= 8) fputc((int)((((p >> s) & 0xFF) * a + 96u * (255u - a)) / 255u), f);
    }
    fclose(f);
    printf("%d %d %d %d\n", x, y, g_cv.w, g_cv.h);
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 4 && strcmp(argv[1], "--dump") == 0) return dump_one(argv[2], argv[3]);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_quit;                /* no SA_RESTART: poll() must return */
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGSEGV, on_crash);
    signal(SIGBUS, on_crash);
    signal(SIGABRT, on_crash);
    signal(SIGFPE, on_crash);
    signal(SIGILL, on_crash);

    (void)mkdir(OSD_DIR, 0755);
    int ino = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (ino < 0 || inotify_add_watch(ino, OSD_DIR, IN_CLOSE_WRITE | IN_MOVED_TO) < 0) {
        fprintf(stderr, "[brick_osd] cannot watch %s: %s\n", OSD_DIR, strerror(errno));
        return 1;
    }
    if (ov_init() != 0) {                   /* no overlay, no takeover: the stock OSD stays */
        fprintf(stderr, "[brick_osd] display overlay unavailable\n");
        return 1;
    }
    freeze_stock_osd();
    unlink(TOAST_PATH);
    ov_hide();                              /* drop whatever it left on the shared layer */
    FILE *pf = fopen(PID_PATH, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }
    splash_init();

    uint64_t hide_at = 0;
    while (!g_quit) {
        int timeout = -1;
        if (hide_at) {
            uint64_t now = now_ms();
            if (now >= hide_at) {
                ov_hide();
                hide_at = 0;
            } else {
                timeout = (int)(hide_at - now);
            }
        }
        int sp = splash_tick();
        if (sp >= 0 && (timeout < 0 || sp < timeout)) timeout = sp;
        struct pollfd p = { ino, POLLIN, 0 };
        if (poll(&p, 1, timeout) <= 0) continue;

        char ev[1024] __attribute__((aligned(__alignof__(struct inotify_event))));
        int mine = 0, splash = 0;
        ssize_t n;
        while ((n = read(ino, ev, sizeof(ev))) > 0) {
            for (char *q = ev; q < ev + n;) {
                const struct inotify_event *ie = (const struct inotify_event *)(const void *)q;
                if (ie->len && strcmp(ie->name, TOAST_NAME) == 0) mine = 1;
                if (ie->len && strcmp(ie->name, SP_NAME) == 0) splash = 1;
                q += sizeof(*ie) + ie->len;
            }
        }
        if (splash) splash_take();
        OsdToast t;
        if (!mine || take_toast(&t) != 0) continue;
        freeze_stock_osd();
        int x, y;
        compose(&t, &x, &y);
        ov_show(g_cv.px, g_cv.w, g_cv.h, x, y);
        hide_at = now_ms() + (uint64_t)t.duration_ms;
    }

    ov_hide();
    splash_end();
    unlink("/tmp/show_osdd");               /* don't pop the stock panel on resume */
    unlink(OSD_DIR "/osdd_show_up");
    resume_stock_osd();
    unlink(PID_PATH);
    return 0;
}

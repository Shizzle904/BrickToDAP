#ifndef SONATA_APP_STATE_H
#define SONATA_APP_STATE_H

#include <SDL.h>
#include <SDL_ttf.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stddef.h>
#include "library.h"
#include "engine.h"
#include "browse.h"
#include "dl.h"
#include "platform.h"
#include "usbaudio_link.h"
#include "lyrics.h"
#include "i18n.h"
#include "sysfs_util.h"

/* ============================ IPC & App Constants ============================ */
#define CTL_PATH      "/tmp/vibe.ctl"
#define PID_PATH      "/tmp/vibe.pid"
#define UI_PATH       "/tmp/vibe.ui"
#define WAKE_PATH     "/tmp/vibe.wake"   /* launch.sh waits on it while we own the screen */
#define DEFAULT_MUSIC "/mnt/SDCARD/Music"
#define FAV_PL_NAME   "Favorites"
#define TINT_ALPHA    204
#define USB_OPT_COUNT 6
#define NTABS         7
#define THUMB_CAP     150
#define NFB           10

#define S(x) ((int)((x) * sc + 0.5f))

extern SDL_Color WHITE;
extern SDL_Color GRAY;
extern SDL_Color DIM;
extern SDL_Color ACCENT;

typedef struct {
    SDL_Color bg;
    SDL_Color bg_alt;
    SDL_Color bar;
    SDL_Color modal_bg;
    SDL_Color modal_scrim;
    SDL_Color card;
    SDL_Color card_sel;
    SDL_Color card_border;
    SDL_Color focus_ring;
    SDL_Color accent;
    SDL_Color accent2;
    SDL_Color text;
    SDL_Color text_sub;
    SDL_Color text_muted;
    SDL_Color pill_bg;
    SDL_Color ok;
    SDL_Color warn;
    SDL_Color danger;
    SDL_Color prog_track;
    SDL_Color prog_fill;
    SDL_Color vu_low;
    SDL_Color vu_peak;
    int       card_radius;
    int       panel_radius;
    int       scrim_alpha;
    int       light;        /* 1 = light palette (dark text on pale ground) */
    int       placement;    /* BuPopupPlacement of the active skin */
} SonataStyle;

/* ============================ Layout skins (ui/skin.c) ============================ */
/* Skins follow the desktop theme (active_theme.conf) unless Sonata has its own override.
 * Colours always come from the resolved palette; the skin decides layout and motion. */
enum { SK_CLASSIC = 0, SK_TURNTABLE, SK_CD, SK_CASSETTE, SK_MAGAZINE, SK_PETAL, SK_COUNT };
typedef struct {
    Uint32   last_ms;
    double   spin_ms;      /* advances only while the platter / reels turn */
    double   amb_ms;       /* ambient clock (petals), frozen when dimmed */
    float    spin_v;       /* 0..1 motor speed with spin-up / coast-down inertia */
    float    arm, lid, tilt, insert, head, kplay, kpause, flash[5];
    float    focus;        /* 0..1 browse focus transition */
    int      playing, active, allowed, last_song, last_focus;
    uint32_t album_hash;
} SkinClock;
extern SkinClock g_sk;
extern char      g_skin_ovr[48], g_pal_ovr[48];   /* "" = follow the desktop */
extern int       anim_slow;                        /* request ~30 fps redraws (spinning) */

/* ============================ Shared Enums ============================ */
enum { F_S, F_M, F_L, F_XL, F_NOTE, NF };
enum { BT_UP, BT_DOWN, BT_LEFT, BT_RIGHT, BT_A, BT_B, BT_X, BT_Y, BT_L1, BT_R1, BT_SELECT, BT_START, BT_MENU, BT_L2, BT_R2, BT_COUNT };
enum { HK_PAUSE, HK_NEXT, HK_PREV, HK_N };
enum { SCR_GRID, SCR_NOW, SCR_SEARCH, SCR_SOUND, SCR_TAGS, SCR_PLNAME, SCR_USB_AUDIO, SCR_USB_DAC_DETAIL, SCR_HW, SCR_COUNT };
enum {
    M_RESUME, M_RESUME_LAST, M_BG, M_QUIT, M_USB_MTP, M_THEME, M_RESCAN, M_SEARCH,
    M_TAGS, M_ADDPL, M_LANG,
    M_QUEUE, M_SLEEP, M_FAV, M_LYRICS, M_LRC_OFFSET,
    M_KEEP_AWAKE, M_ECO, M_CPU, M_CPU_UV, M_LED, M_DIM,
    M_SOUND, M_SUB_HW, M_SUB_BT, M_CONTROLS,
    M_BT_CONN, M_BT_DEV, M_BT_CODEC, M_BT_SETTINGS, M_HW_CENTER, M_POWER_SETTINGS,
    M_SLEEP_END
};
enum { SLEEP_END_PAUSE = 0, SLEEP_END_DEEP, SLEEP_END_POWEROFF, SLEEP_END_COUNT };   /* what the timer does */
enum { SLEEP_OFF = 0, SLEEP_15M, SLEEP_30M, SLEEP_45M, SLEEP_60M, SLEEP_TRACK, SLEEP_ALBUM, SLEEP_COUNT };
enum { VK_ALBUMS, VK_ARTISTS, VK_SONGS, VK_FOLDERS, VK_ARTIST_ALBUMS, VK_ALBUM_SONGS, VK_DOWNLOAD, VK_PLAYLISTS, VK_PL_SONGS, VK_SMART, VK_SMART_SONGS };
enum { KR_NONE, KR_CHANGED, KR_SUBMIT, KR_CANCEL, KR_RIGHT };
enum { DS_HOME, DS_KEYS, DS_SEARCH, DS_QUEUE };

/* ============================ Shared Structs ============================ */
typedef struct { unsigned mask; int hold, armed, fired; Uint32 t0; } Hotkey;
typedef struct { char name[40]; uint32_t color, bg, bar, color2; int has_bg, has_bar, has_c2; } Theme;
typedef struct { char name[64]; char **p; int n, cap; } Playlist;
typedef struct { int kind, param, sel, top; float fy, oy; int has_o; int csel, psel; float camt, pamt; } View;
typedef struct { char text[200]; int layer, x, y, cur; } Kbd;

typedef struct {
    void (*draw)(void);
    void (*on_press)(int bt);
} ScreenOps;

/* ============================ Shared Global State (defined in main.c / owners) ============================ */
/* Graphics core (owned by ui_gfx.c) */
extern TTF_Font     *fonts[NF];
extern SDL_Window   *win;
extern SDL_Renderer *ren;
extern int           W, H;
extern float         sc;
extern float         gcol[3];
extern int           gtarget[3];
extern Uint32        g_marquee_next_ms;
extern Theme         themes[64];
extern int           nthemes, theme_cur;

/* Art loader state (owned by art_loader.c) */
extern SDL_Texture **th_tex;
extern uint8_t      *th_state;
extern uint32_t     *th_used;
extern uint32_t     *th_col;
extern int           th_n;
extern uint32_t      frame_no;
extern SDL_Texture  *now_tex;
extern SDL_Texture  *now_round_tex;   /* circular copy of now_tex for spinning discs */
extern SDL_Texture  *blur_tex;
extern uint32_t      now_col;

/* Input & config (owned by config.c / input_ctl.c) */
extern int    bl_default;
extern int    jmap[BT_COUNT];
extern int    jsmap[BT_COUNT];
extern Hotkey hks[HK_N];
extern int    audio_log;
extern int    start_dim;
extern int    toast_on;
extern int    clock_12h;
extern int    vis_ms;
extern int    axis_l2, axis_r2;

/* Core app state (owned by main.c) */
extern int           scr, dirty, pending_song, anim;
extern int           bg, dbg;
extern volatile int  g_child_ui_active;
extern int           g_fn_hold_lock;
extern volatile sig_atomic_t want_quit;
extern int           g_keep_awake_cfg;
extern int           menu_open, menu_col, menu_sel;
extern int           menu_l_ids[14], menu_l_n, menu_r_ids[14], menu_r_n;
extern int           menu_target_song;
extern int           sub_open, sub_sel, sub_ids[16], sub_n;
extern int           controls_open, controls_scroll;
extern int           theme_open, theme_sel, theme_top, theme_orig;
extern int           pick_open, pick_sel, pick_top;
extern int           queue_open, queue_sel, queue_top;
extern int          *g_qbuf, g_qbuf_n, g_qbuf_cur;
extern int           g_poweroff_modal, g_poweroff_sel;
extern Uint32        g_now_active_ms, g_clean_last_ms;
extern float         g_clean_t;
extern int           g_clean_animating;
extern Uint32        g_dim_last_a_ms;
extern char          g_dim_eq_saved_id[32];
extern UsbLinkConfig g_usb_cfg;
extern OsOutMode     g_os_out_mode;
extern OsFilter      g_os_filter;
extern OsMult        g_os_mult;
extern int           g_os_avoid_352k;
extern OsDsdMode     g_os_dsd_mode;
extern int           g_os_headroom;
extern int           g_bt_gain_mode;
extern UsbDacDetail  g_dac_detail;
extern int           g_dac_detail_scroll;
extern int           g_usb_sel, g_usb_prev_scr;
extern const char   *music_root;
extern int           q_kind;
extern char          q_pl_name[64], rs_pl_name[64];
extern char          q_folder_dir[512], rs_folder_dir[512];
extern int           rs_valid, rs_kind, rs_shuffle, rs_repeat;
extern double        rs_pos;
extern char          rs_path[560];
extern Uint32        last_input;
extern int           usb_on, usb_dirty;
extern int           g_usb_toggling;
extern int           vis_mode;
extern int           g_sleep_mode;
extern Uint32        g_sleep_end_ms;
extern int           g_sleep_end;          /* SLEEP_END_* */
extern int           g_poweroff_pending;   /* power off once cleanup() has run */
const char *sleep_end_label(int v);
void        sonata_deep_sleep(void);
extern Lyrics        g_lrc;
extern int           g_lrc_song, g_lrc_view, g_lrc_scroll;
extern int           g_lrc_manual, g_lrc_manual_idx;
extern Uint32        g_lrc_manual_until;
extern float         g_lrc_offset;
extern int           g_usb_launching, g_usb_launch_enter_scr;
extern volatile int  g_tag_saving;
extern volatile int  g_tag_save_rc;
extern char          g_tag_save_err[160];
extern pthread_t     g_tag_thr;
extern int           g_tag_thr_active;
extern char          g_dir_stack[8][512];
extern FolderEntry  *g_fent;
extern int           g_nfent;
extern char          g_fent_dir[512];
extern char          g_jump_char[48];
extern Uint32        g_jump_t;
extern Snap          sn;
extern Uint32        ev_base;
extern int           g_cols, g_rows, g_T, g_gx, g_x0, g_rowh, g_vis, g_lrow, g_lvis;

/* Playlists (owned by playlist.c) */
extern Playlist *pls;
extern int       npl;
extern int      *plv_song, *plv_pi;
extern int       plv_n;

/* Browse view stack (owned by scr_browse.c) */
extern View vs[8], saved_root[NTABS];
extern int  vd, tab;

/* Seek debounce state (owned by scr_now.c) */
extern int    g_seek_pending;
extern int    g_seek_song;
extern double g_seek_target;

/* Toast state (owned by ui_widgets.c) */
extern char   toast_msg[120];
extern Uint32 toast_t;

/* Status bar (owned by sys_status.c) */
extern int bat_pct, bat_chg;

/* ============================ Module Prototypes ============================ */
/* ui/ui_gfx.c */
uint32_t fnv1a_str(const char *s);
int      chain_width(int f, const char *s);
void     tc_clear(void);
int      draw_text_a(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c, int alpha);
int      draw_text(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c);
int      draw_text_vcenter_a(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c, int alpha);
int      draw_text_vcenter(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c);
int      draw_text_marquee(int f, const char *s, int x, int y, int maxw, SDL_Color c);
int      draw_text_marquee_box(int f, const char *s, int x, int y, int w, int align, SDL_Color c);
int      draw_text_wrap(int f, const char *s, int x, int y, int w, int maxh, SDL_Color c);
int      text_line_count(int f, const char *s, int w, int max_lines);
/* Wraps to max_lines, truncating the last; x is the left edge, align 0 left / 1 centre */
int      draw_text_lines(int f, const char *s, int x, int y, int w, int max_lines, int align, SDL_Color c);
/* Wraps to max_lines, horizontally scrolling the last line if it overflows w */
int      draw_text_lines_marquee(int f, const char *s, int x, int y, int w, int max_lines, int align, SDL_Color c);
void     fill(int x, int y, int w, int h, int r, int g, int b, int a);
void     circle_a(int cx, int cy, int rad, int r, int g, int b, int a);
void     circle(int cx, int cy, int rad, int r, int g, int b);
void     tri_a(int cx, int cy, int h, int dir, int r, int g, int b, int a);
void     tri(int cx, int cy, int h, int dir, int r, int g, int b);
void     fill_round(int x, int y, int w, int h, int rad, int r, int g, int b, int a);
void     draw_round_outline(int x, int y, int w, int h, int rad, int thick, int r, int g, int b, int a);
void     draw_round_glow(int x, int y, int w, int h, int rad, int spread, int r, int g, int b, int a);
void     draw_placeholder(int x, int y, int s, int rad);
void     fmt_time(double s, char *o);
void     glow_target(uint32_t c);
void     glow_step(void);
int      grad_on(void);
void     grad_rgb(float t, int *r, int *g, int *b);
void     glow_round(int x, int y, int w, int h, int r);
void     glow_rect(int x, int y, int w, int h);
void     draw_big_glow(int cx, int cy, int Ts, float amt);
void     themes_init(void);
const char *theme_alias(const char *n);
void     theme_sync_palette(void);
void     theme_get_style(SonataStyle *out);
const char *theme_display_name(int idx, char *buf, size_t n);
uint32_t pick_color(uint32_t art);
void     theme_rgb(int kind, int dr, int dg, int db, int *r, int *g, int *b);
int      gfx_init(void);
void     gfx_reload_fonts(void);
void     gfx_shutdown(void);

/* ui/ui_widgets.c */
void ui_toast(const char *m);
void draw_toast(void);
void draw_scrollbar(int x, int y, int h, float top_pos, int vis_count, int total_count);
void draw_footer_pills_a(const char *hint, int y_bar, int bar_h, int draw_bg, int alpha);
void draw_footer(const char *hint);
void draw_title_header(const char *title, const char *right);
int  draw_pill_badge(int x, int y, int maxw, const char *txt, SDL_Color fg,
                     int bg_r, int bg_g, int bg_b, int bg_a,
                     int bd_r, int bd_g, int bd_b, int bd_a);
void draw_card_frame(int x, int y, int w, int h, int rad, int sel,
                     int br, int bg_, int bb, int ar, int ag, int ab);
void kbd_box(const Kbd *k, int x, int y, int w, int h, int focused, const char *placeholder);
void kbd_draw(const Kbd *k, int x0, int y0, int kw, int kh, int focused, const char *a3, const char *a4);
int  kbd_press(Kbd *k, int bt, int edges);

/* Reusable multi-option popup picker modal (owned by ui/ui_widgets.c) */
#define OPT_POPUP_MAX 32
void opt_popup_open(int tag, const char *title, const char *const *labels, int count, int cur_idx);
int  opt_popup_is_open(void);
int  opt_popup_tag(void);
void opt_popup_close(void);
void opt_popup_draw(void);
void opt_popup_mute(int on);
int  opt_popup_press(int bt, int *out_idx); /* 1=confirmed, -1=cancelled, 0=nav */

/* ui/art_loader.c (P7: worker-side pixel ops, upload cap, O(150) LRU) */
void     art_loader_start(void);
void     art_loader_stop(void);
void     art_loader_quiesce(void);
void     art_loader_clear_thumbs(void);
void     art_loader_thumbs_realloc(void);
void     art_loader_gfx_shutdown(void);
void     art_loader_free_all(void);
int      art_loader_poll(void);
int      art_loader_busy(void);
void     request_thumb(int song, int size);
void     request_now(int song, int size);
int      now_art_size(void);
void     update_now_art(int song);
void     art_loader_refresh_now(void);   /* re-request now-playing art (skin changed corner style) */
uint32_t th_color(int song);
int      art_missing(int song);                                /* no artwork: th_tex holds a generated cover */
int      art_generated_cover(const char *title, int size, Img *im); /* 0 = ok; cached on disk; any thread */
void     art_album_title(int song, char *out, size_t n);       /* title the generated cover is made from */

/* app/cover_export.c: now-playing cover -> /tmp/vibe_cover.rgba for the desktop shell */
void     cover_export_song(int song);   /* main thread; no-op if unchanged; -1 clears */
void     cover_export_retry(void);      /* main thread; re-export if the cover is a generated one */
uint32_t cover_export_rev(void);        /* rev of the exported cover, 0 = none yet */
void     cover_export_shutdown(void);

/* ui/skin.c */
int         sonata_skin(void);
int         skin_from_id(const char *id);
const char *skin_id_of(int sk);
const char *skin_name_of(int sk);
void        sonata_theme_invalidate(void);
void        sonata_theme_apply(void);          /* after an override change: fonts, palette, cover art */
void        skin_clock_update(void);
void        skin_request_frames(int sk, int on_now);
void        skin_key_flash(int k);             /* cassette deck keys: 0 REW .. 4 FF */
SDL_Color   sk_mix(SDL_Color a, SDL_Color b, float t);
SDL_Color   sk_a(SDL_Color c, int a);
void        sk_fill(int x, int y, int w, int h, SDL_Color c);
void        sk_fill_round(int x, int y, int w, int h, int r, SDL_Color c);
void        sk_outline(int x, int y, int w, int h, int r, int t, SDL_Color c);
int         sk_text(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c);
int         sk_text_vc(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c);
void        sk_quad(float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3, SDL_Color c);
void        sk_line(float x0, float y0, float x1, float y1, float w, SDL_Color c);
void        sk_disc(int cx, int cy, int r, SDL_Color c);
void        sk_ring(int cx, int cy, int r, int t, SDL_Color c);
void        sk_round_mask(int cx, int cy, int r, SDL_Color outside);
void        sk_rot_rect(int x, int y, int w, int h, float deg, SDL_Color c);
void        sk_tex(SDL_Texture *t, int x, int y, int w, int h, float deg, int alpha);
SDL_Texture *sk_vinyl_tex(void);
SDL_Texture *sk_cd_tex(void);
SDL_Texture *sk_sheen_tex(void);
float       sk_ease_io(float t);
float       sk_ease_oc(float t);
float       sk_ease_back(float t);
void        skin_gfx_shutdown(void);

/* screens/skin_now.c + screens/skin_browse.c */
void draw_now_skin(int sk);
void skin_now_gfx_shutdown(void);
void draw_header_skin(int sk, const View *v, int n);
void draw_mini_player_skin(int sk);
int  draw_browse_skin(int sk, View *v, int n, int top, int area_h);   /* 1 = handled */
int  skin_browse_press(int sk, View *v, int n, int bt);               /* 1 = handled */
int  skin_list_page(int sk);
int  skin_grid_kind(int sk);                                           /* 0 grid, 1 flow, 2 stack, 3 index */

/* ui/visualizer.c */
void vis_levels_stereo(float *out_l, float *out_r, int nb); /* smoothed per-channel spectrum 0..1 */
void vis_lut_init(void);
void thick_line(int x0, int y0, int x1, int y1, float nx, float ny);
void draw_visualizer(int cx, int cy, int A);

/* app/playlist.c */
void pl_save(void);
void pl_load(void);
int  pl_new(const char *name);
int  pl_add_path(int pi, const char *path);
void pl_remove_at(int pi, int j);
void pl_delete(int pi);
void pl_free_all(void);
void plv_rebuild(int pi);
void fav_invalidate(void);
int  fav_is_song(int song);
int  fav_toggle_song(int song);

/* app/config.c */
void load_buttons(void);
void settings_save(void);
void settings_load(void);
void resume_save(void);
void resume_load(void);
void resume_tick(void);
void queue_save(void);
int  queue_load(int **out_songs);

/* app/sys_status.c */
void bat_update(void);
void radio_update(void);
int  draw_clock_battery(void);
void sys_status_gfx_shutdown(void);
void alog(const char *fmt, ...);
void cpu_state(char *out, size_t n);
void led_tick(void);

/* app/input_ctl.c */
void input_threads_start(void);
void input_threads_stop(void);
void app_wake_main(void);                       /* Async-signal-safe main-loop wakeup */
int  app_wait_event(SDL_Event *e, int timeout_ms);
int  any_held(void);
void input_reset_state(void);
void input_poll_repeat(Uint32 now);
void process_event(const SDL_Event *e);
void press(int bt);
void osd_toast(const char *text);

/* app/app_actions.c */
void        wake(void);
void        screen_off_enter(void);
void        close_all_modals_safe(void);
void        enter_bg(void);
void        leave_bg(void);
void        return_to_desktop_or_bg(void);
void        sonata_open_now_playing_or_resume(void);
void        usb_toggle(void);
void        usb_toggle_poll(Uint32 now);
void        rescan_library(void);
void        scan_cb(int n);
void        bg_scan_start(void);
void        bg_scan_stop(void);
void        bg_scan_poll(void);
int         bg_scan_active(int *out_count);
void        play_album_seek(int album, int track, double seek);
void        play_album(int album, int track);
void        resume_playback(void);
void        sonata_preempt_bg_streams(void);
void        sonata_start_queue_seek(const int *songs, int n, int startpos, double seek);
int         sonata_shuffle_queue(const int *songs, int n);
void        sonata_next(void);
void        sonata_prev(void);
void        sonata_jump_queue(int idx);
void        sonata_queue_play_next(int song);
void        sonata_queue_append(int song);
void        sonata_queue_append_many(const int *songs, int n, int insert_next);
void        sonata_set_pause(int paused);
void        sonata_toggle_pause(void);
void        open_album_of(int song);
const char *sleep_mode_label(int m);
void        sleep_set_mode(int m);
void        sleep_fmt_badge(Uint32 now, char *out, size_t n);
void        sleep_tick(Uint32 now);
void        lyrics_sync_for_song(int song);
void        folder_invalidate(void);
void        folder_ensure_loaded(const char *rel_dir);
void        sync_builtin_eq_bypass(void);
float       app_base_master_gain(void);
void        sync_bt_master_gain(void);
void        set_bluealsa_bg_yield(int enable);
void        apply_usb_audio_route(int force_pause);
void        set_dim_mode_with_eq(int on);
void        sonata_launch_settings_ui(const char *page);

/* screens/ (A8: ScreenOps + unified screen modules) */
extern const ScreenOps *const g_screens[SCR_COUNT];
extern int ds;
void cleanup(void);

/* scr_browse.c */
void grid_layout(void);
void reset_roots(void);
int  on_dl(void);
int  mini_bar_active(void);
int  view_n(const View *v);
int  album_of(const View *v, int i);
int  song_of(const View *v, int i);
int  browse_visible_rows(void);
void smart_invalidate(void);             /* the library changed: rebuild on next use */
const char *smart_title(int kind);       /* a PsList value */
void switch_tab(int d);
void draw_header(const View *v, int n);
void draw_browse(void);
void browse_press(int bt);
void plname_open(int song, int ret);
void draw_plname(void);
void plname_press(int bt);

/* scr_now.c */
void seek_cancel(void);
void seek_queue_delta(double delta);
void seek_commit_if_due(Uint32 now);
void draw_now(void);
void sonata_dim_poke(void);     /* show the dim page key hint for a few seconds */
int  sonata_dim_changed(void);  /* 1 if the dim page on screen is out of date */
void now_press(int bt);

/* scr_dl.c */
void dl_flash_msg(const char *m);
int  dl_has_flash(void);
void draw_dl(void);
void dl_press(int bt);

/* scr_search.c */
void search_reset(void);
void search_open(void);
int  search_selected_song(void);
void search_poll_debounce(Uint32 now);
void draw_search(void);
void search_press(int bt);

/* scr_sound.c: all audio settings on one signal-chain panel */
void draw_sound(void);
void sound_press(int bt);
void sound_open(void);
void sound_toggle(void);                 /* MENU+Y */
void sound_panel_close(void);            /* closes its modals, saving pending changes */

/* scr_tags.c */
void tags_open_song(int song);
void tags_save_finish(void);
void draw_tags(void);
void tags_press(int bt);

/* scr_usb.c */
void open_usb_dac_detail(void);
void draw_usb_audio(void);
void usb_audio_press(int bt);
void draw_usb_dac_detail(void);
void usb_dac_detail_press(int bt);

/* scr_hw.c */
void hw_screen_open(int initial_tab);
void draw_hw_screen(void);
void hw_screen_press(int bt);

/* ui_menu.c */
void open_menu(void);
void draw_menu(void);
void menu_press(int bt);
void draw_poweroff_modal(void);
void poweroff_modal_press(int bt);

#endif /* SONATA_APP_STATE_H */

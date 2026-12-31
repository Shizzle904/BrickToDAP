#define _GNU_SOURCE
#include "../app_state.h"
#include "ba_fade.h"
#include "brick_ipc.h"
#include "brick_platform.h"
#include "brick_ui.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* ============================ screen & background lifecycle ============================ */
void wake(void) {
    if (!platform_is_screen_off()) return;
    platform_screen_wake();
    g_now_active_ms = SDL_GetTicks();
    dirty = 1;
}

void close_all_modals_safe(void) {
    if (theme_open) {
        opt_popup_close();
        menu_press(BT_B);                          /* theme modal: revert the unsaved skin/palette preview */
        theme_open = 0;
    }
    sound_panel_close();
    menu_open = 0;
    sub_open = 0;
    controls_open = 0;
    pick_open = 0;
    queue_open = 0;
    opt_popup_close();
}

void screen_off_enter(void) {
    close_all_modals_safe();
    platform_screen_off(ren);
}

/* In-place swap of bind-mounted /tmp/btaudio_rt/20-bluealsa.conf (MUST preserve inode!).
 * enable=1: pcm.bluealsa -> type null while SonataBrick streams LDAC on pcm.bluealsa_direct,
 *           so MainUI never deadlocks/crash-loops opening pcm.bluealsa on return to desktop.
 * enable=0: restore normal pcm.bluealsa -> bluealsa for MainUI/emulators. */
static int sonata_need_bg_audio_yield(void) {
#ifdef BRICK_STANDALONE_STOCK
    return 1;
#else
    return (access("/tmp/bricktodap.pid", F_OK) != 0);
#endif
}

void set_bluealsa_bg_yield(int enable) {
#ifdef BRICK_STANDALONE_STOCK
    const char *src = enable ? "/tmp/btaudio_rt/20-bluealsa.bg.conf"
                             : "/tmp/btaudio_rt/20-bluealsa.normal.conf";
    const char *dst = "/tmp/btaudio_rt/20-bluealsa.conf";
    FILE *in = fopen(src, "rb");
    if (!in) return;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf), in);
    fclose(in);
    if (n == 0 || n >= sizeof(buf)) return;
    FILE *out = fopen(dst, "wb");
    if (!out) return;
    (void)fwrite(buf, 1, n, out);
    fflush(out);
    fclose(out);
#else
    (void)enable;
#endif
}

static int g_bg_yielded_dmix = 0;

void enter_bg(void) {
    bi_splash_cover(NULL, NULL, BI_SPLASH_HOLD_RETURN);   /* fades in while the audio is handed over */
    close_all_modals_safe();
    g_poweroff_modal = 0;
    __atomic_store_n(&bg, 1, __ATOMIC_RELEASE);
    input_reset_state();
    if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
    /* Release exclusive built-in audiocodec lock BEFORE MainUI restarts so desktop/games keep audio.
     * For Bluetooth background playback, switch pcm.bluealsa in-place to type null so MainUI opens
     * pcm.bluealsa cleanly in 0.1ms while SonataBrick continues streaming LDAC on pcm.bluealsa_direct! */
    g_bg_yielded_dmix = 0;
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT && sonata_need_bg_audio_yield()) {
        g_bg_yielded_dmix = 1;
        apply_usb_audio_route(0);
    } else if (ainfo.out_route == ENGINE_ROUTE_BT) {
        set_bluealsa_bg_yield(1);
    }
    platform_leave_foreground();
    art_loader_clear_thumbs();
    gfx_shutdown();
    artwork_cache_clear();
    unlink(UI_PATH);                       /* tells launch.sh to hand the screen back to the OS */
    (void)bi_send_ctl_cmd(WAKE_PATH, "bg");  /* ... now rather than at its next poll */
}

void leave_bg(void) {
    if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return;
    int need_reclaim = g_bg_yielded_dmix;
    g_bg_yielded_dmix = 0;
    bu_lang_reload();
    (void)bu_theme_reload_if_changed();
    g_ui_lang = (bu_lang_get() == BU_LANG_EN) ? LANG_EN : LANG_ZH;
    theme_sync_palette();
    if (gfx_init() < 0) {
        gfx_shutdown();
        usleep(80000);
        if (gfx_init() < 0) {
            gfx_shutdown();
            unlink(UI_PATH);               /* never strand launch.sh waiting on a black screen */
            return;
        }
    }
    input_reset_state();
    __atomic_store_n(&bg, 0, __ATOMIC_RELEASE);
    dirty = 1;
    menu_open = 0;
    platform_enter_foreground();
    set_bluealsa_bg_yield(0);
    /* MainUI has exited before launch.sh ran: reclaim built-in exclusive direct route only if yielded */
    if (need_reclaim) {
        EngineAudioInfo ainfo;
        engine_get_audio_info(&ainfo);
        if (ainfo.out_route == ENGINE_ROUTE_DMIX) {
            apply_usb_audio_route(0);
        }
    }
    scr = sn.valid ? SCR_NOW : SCR_GRID;
}

void return_to_desktop_or_bg(void) {
    resume_save();
    if (sn.valid && !sn.ended) {
        enter_bg();
    } else {
        settings_save();
        want_quit = 1;
    }
}

void sonata_open_now_playing_or_resume(void) {
    if (sn.valid || pending_song >= 0) {
        scr = SCR_NOW;
    } else if (rs_valid) {
        resume_playback();
    } else {
        ui_toast(TR("暂无正在播放的曲目", "No active track"));
    }
}

/* ============================ P8: non-blocking USB Music (MTP) toggle ============================ */
static Uint32 g_usb_toggle_t0 = 0;
static int    g_usb_toggle_starting = 0;
static int    g_usb_toggle_was_on = 0;

void usb_toggle(void) {
    if (g_usb_toggling) {
        ui_toast(g_usb_toggle_starting
                 ? TR("正在启动 USB 传歌模式...", "Starting USB Music mode...")
                 : TR("正在停止 USB 传歌模式...", "Stopping USB Music mode..."));
        return;
    }
    int starting = !usb_on;
    g_usb_toggle_was_on = usb_on;
    g_usb_toggle_starting = starting;
    g_usb_toggle_t0 = SDL_GetTicks();
    g_usb_toggling = 1;

    FILE *bf = fopen("/tmp/vibe.usbbusy", "w");
    if (bf) fclose(bf);
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gc = fork();
        if (gc == 0) {
            int log_fd = open("app.log", O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
            if (log_fd >= 0) {
                dup2(log_fd, STDOUT_FILENO);
                dup2(log_fd, STDERR_FILENO);
                if (log_fd > 2) close(log_fd);
            }
            execl("/bin/sh", "sh", "./usbmusic.sh", starting ? "start" : "stop", (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }

    ui_toast(starting ? TR("正在启动 USB 传歌模式...", "Starting USB Music mode...")
                      : TR("正在停止 USB 传歌模式...", "Stopping USB Music mode..."));
    dirty = 1;
}

void usb_toggle_poll(Uint32 now) {
    if (!g_usb_toggling) return;
    int busy = (access("/tmp/vibe.usbbusy", F_OK) == 0);
    int timed_out = ((Uint32)(now - g_usb_toggle_t0) >= 25000u);
    if (busy && !timed_out) return;

    g_usb_toggling = 0;
    if (timed_out && busy) unlink("/tmp/vibe.usbbusy");
    usb_on = (access("/tmp/vibe.usb", F_OK) == 0);
    if (g_usb_toggle_was_on && !usb_on) usb_dirty = 1;

    if (timed_out && busy) {
        ui_toast(TR("USB 传歌模式切换超时", "USB Music mode timed out"));
    } else if (usb_on) {
        ui_toast(TR("USB 传歌模式已开启", "USB Music mode enabled"));
    } else {
        ui_toast(TR("USB 传歌模式已关闭", "USB Music mode stopped"));
    }
    dirty = 1;
}

/* ============================ library scan & playback actions ============================ */
void scan_cb(int n) {
    static Uint32 last_ms = 0, first_ms = 0;
    Uint32 now = SDL_GetTicks();
    if (last_ms && now - last_ms < 120u) return;
    last_ms = now | 1;
    if (!first_ms) first_ms = last_ms;
    SDL_PumpEvents();
    SDL_SetRenderDrawColor(ren, 18, 18, 22, 255);
    SDL_RenderClear(ren);
    char b[64];
    snprintf(b, sizeof b, TR("正在扫描曲库... %d", "Scanning library... %d"), n);
    draw_text(F_L, b, W / 2, H / 2 - S(20), 0, 1, WHITE);
    SDL_RenderPresent(ren);
    /* A cached library loads behind the launch transition; only a real scan is worth showing */
    if (now - first_ms > 1200u) bi_splash_frame_done();
}

/* ============================ background incremental library scan ============================ */
static pthread_t     g_bg_scan_thr;
static int           g_bg_scan_thr_on = 0;
static volatile int  g_bg_scan_state = 0; /* 0 idle, 1 running, 2 done */
static volatile int  g_bg_scan_abort = 0;
static volatile int  g_bg_scan_count = 0;
static Uint32        g_bg_scan_wake_ms = 0;
static Song         *g_bg_scan_songs = NULL;
static int           g_bg_scan_nsongs = 0;
static Song         *g_pending_songs = NULL;
static int           g_pending_nsongs = 0;
static int           g_bg_scan_noticed_change = 0;

static void bg_scan_cb(int n) {
    __atomic_store_n(&g_bg_scan_count, n, __ATOMIC_RELAXED);
    Uint32 now = SDL_GetTicks();
    if (now - g_bg_scan_wake_ms >= 250u) {
        g_bg_scan_wake_ms = now;
        app_wake_main();
    }
}

static void *bg_scan_main(void *arg) {
    (void)arg;
    Song *ns = NULL;
    int nn = 0;
    int rc = lib_scan_build(music_root, "cache/library2.tsv", bg_scan_cb, &g_bg_scan_abort, &ns, &nn);
    if (rc >= 0 && ns) {
        g_bg_scan_songs = ns;
        g_bg_scan_nsongs = nn;
    } else {
        free(ns);
        g_bg_scan_songs = NULL;
        g_bg_scan_nsongs = -1;
    }
    __atomic_store_n(&g_bg_scan_state, 2, __ATOMIC_RELEASE);
    app_wake_main();
    return NULL;
}

static int song_arrays_equal(const Song *a, int na, const Song *b, int nb) {
    if (na != nb) return 0;
    for (int i = 0; i < na; i++) {
        if (strcmp(a[i].path, b[i].path) != 0 ||
            strcmp(a[i].title, b[i].title) != 0 ||
            strcmp(a[i].artist, b[i].artist) != 0 ||
            strcmp(a[i].album, b[i].album) != 0 ||
            strcmp(a[i].albumartist, b[i].albumartist) != 0 ||
            a[i].added != b[i].added ||
            a[i].cue_track != b[i].cue_track ||
            a[i].cue_start_ms != b[i].cue_start_ms ||
            a[i].cue_end_ms != b[i].cue_end_ms ||
            a[i].flags != b[i].flags) {
            return 0;
        }
    }
    return 1;
}

static void apply_library_swap(Song *ns, int nn, int show_toast) {
    art_loader_quiesce();
    lyrics_async_cancel();
    artwork_cache_clear();
    free(g_songs);
    g_songs = ns;
    g_nsongs = nn;
    browse_free();
    browse_build();
    fav_invalidate();
    folder_invalidate();
    smart_invalidate();
    lyrics_free(&g_lrc);
    g_lrc_song = -1;
    g_lrc_scroll = 0;
    seek_cancel();
    art_loader_thumbs_realloc();
    engine_resize();
    resume_load();
    for (int i = 0; i < NTABS; i++) {
        int cnt = view_n(&saved_root[i]);
        if (saved_root[i].sel >= cnt) saved_root[i].sel = cnt > 0 ? cnt - 1 : 0;
        if (saved_root[i].top > saved_root[i].sel) saved_root[i].top = saved_root[i].sel;
    }
    for (int i = 0; i <= vd && i < 8; i++) {
        int cnt = view_n(&vs[i]);
        if (vs[i].sel >= cnt) vs[i].sel = cnt > 0 ? cnt - 1 : 0;
        if (vs[i].top > vs[i].sel) vs[i].top = vs[i].sel;
    }
    usb_dirty = 0;
    g_bg_scan_noticed_change = 0;
    if (g_nsongs == 0 && !bg) {
        tab = NTABS - 1;
        vs[0] = saved_root[tab];
        ui_toast(TR("曲库为空：可使用「下载」或 MENU→USB 传歌导入音乐",
                    "No music yet: use Download tab or MENU > USB mode"));
    } else if (show_toast && !bg) {
        char msg[96];
        snprintf(msg, sizeof(msg), TR("曲库已更新 (%d 首)", "Library updated (%d tracks)"), g_nsongs);
        ui_toast(msg);
    }
    dirty = 1;
}

void bg_scan_start(void) {
    if (g_bg_scan_thr_on || __atomic_load_n(&g_bg_scan_state, __ATOMIC_RELAXED) == 1) return;
    free(g_pending_songs);
    g_pending_songs = NULL;
    g_pending_nsongs = 0;
    g_bg_scan_noticed_change = 0;
    __atomic_store_n(&g_bg_scan_abort, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_bg_scan_count, 0, __ATOMIC_RELAXED);
    g_bg_scan_wake_ms = SDL_GetTicks();
    __atomic_store_n(&g_bg_scan_state, 1, __ATOMIC_RELEASE);
    if (pthread_create(&g_bg_scan_thr, NULL, bg_scan_main, NULL) == 0) {
        g_bg_scan_thr_on = 1;
    } else {
        __atomic_store_n(&g_bg_scan_state, 0, __ATOMIC_RELEASE);
    }
}

void bg_scan_stop(void) {
    __atomic_store_n(&g_bg_scan_abort, 1, __ATOMIC_RELEASE);
    if (g_bg_scan_thr_on) {
        pthread_join(g_bg_scan_thr, NULL);
        g_bg_scan_thr_on = 0;
    }
    free(g_bg_scan_songs);
    g_bg_scan_songs = NULL;
    g_bg_scan_nsongs = 0;
    free(g_pending_songs);
    g_pending_songs = NULL;
    g_pending_nsongs = 0;
    g_bg_scan_noticed_change = 0;
    __atomic_store_n(&g_bg_scan_state, 0, __ATOMIC_RELEASE);
}

int bg_scan_active(int *out_count) {
    int act = (__atomic_load_n(&g_bg_scan_state, __ATOMIC_ACQUIRE) == 1);
    if (out_count) *out_count = __atomic_load_n(&g_bg_scan_count, __ATOMIC_RELAXED);
    return act;
}

void bg_scan_poll(void) {
    if (__atomic_load_n(&g_bg_scan_state, __ATOMIC_ACQUIRE) == 2) {
        if (g_bg_scan_thr_on) {
            pthread_join(g_bg_scan_thr, NULL);
            g_bg_scan_thr_on = 0;
        }
        Song *ns = g_bg_scan_songs;
        int nn = g_bg_scan_nsongs;
        g_bg_scan_songs = NULL;
        g_bg_scan_nsongs = 0;
        __atomic_store_n(&g_bg_scan_state, 0, __ATOMIC_RELEASE);
        if (ns && nn >= 0) {
            if (song_arrays_equal(ns, nn, g_songs, g_nsongs)) {
                free(ns);
                if (g_nsongs == 0 && !bg) {
                    tab = NTABS - 1;
                    vs[0] = saved_root[tab];
                    ui_toast(TR("曲库为空：可使用「下载」或 MENU→USB 传歌导入音乐",
                                "No music yet: use Download tab or MENU > USB mode"));
                }
            } else if (!sn.valid || sn.ended) {
                apply_library_swap(ns, nn, 1);
            } else {
                free(g_pending_songs);
                g_pending_songs = ns;
                g_pending_nsongs = nn;
                usb_dirty = 1;
                if (!g_bg_scan_noticed_change && !bg) {
                    g_bg_scan_noticed_change = 1;
                    ui_toast(TR("发现曲库变动，可在菜单重新扫描", "Library changed — Rescan in menu"));
                }
            }
        } else {
            free(ns);
        }
        dirty = 1;
    } else if (g_pending_songs && (!sn.valid || sn.ended)) {
        Song *ns = g_pending_songs;
        int nn = g_pending_nsongs;
        g_pending_songs = NULL;
        g_pending_nsongs = 0;
        apply_library_swap(ns, nn, 1);
    }
}

void rescan_library(void) {
    bg_scan_stop();
    lyrics_async_cancel();
    search_reset();
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    draw_text(F_L, TR("正在扫描曲库...", "Rescanning..."), W / 2, H / 2 - S(20), 0, 1, WHITE);
    SDL_RenderPresent(ren);
    engine_reset();                                   /* playback stops: song indices are about to change */
    art_loader_quiesce();
    lib_scan(music_root, "cache/library2.tsv", scan_cb);
    browse_free();
    browse_build();
    fav_invalidate();
    folder_invalidate();
    smart_invalidate();
    lyrics_free(&g_lrc);
    g_lrc_song = -1;
    g_lrc_scroll = 0;
    seek_cancel();
    art_loader_thumbs_realloc();
    engine_resize();
    vd = 0;
    pending_song = -1;
    scr = SCR_GRID;
    usb_dirty = 0;
    reset_roots();
    vs[0] = saved_root[tab];
    search_reset();
    dirty = 1;
}

void sonata_preempt_bg_streams(void) {
    int preempted = bi_player_preempt_others(BI_PLAYER_SONATA);
    if (preempted > 0 || !engine_has_open_device()) {
        usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
        apply_usb_audio_route(0);
    }
}

void sonata_start_queue_seek(const int *songs, int n, int startpos, double seek) {
    sonata_preempt_bg_streams();
    engine_start_queue_seek(songs, n, startpos, seek);
}

int sonata_shuffle_queue(const int *songs, int n) {
    sonata_preempt_bg_streams();
    return engine_shuffle_queue(songs, n);
}

void sonata_next(void) {
    sonata_preempt_bg_streams();
    if (sonata_skin() == SK_CASSETTE) skin_key_flash(4); /* cassette FF key */
    engine_next();
}

void sonata_prev(void) {
    sonata_preempt_bg_streams();
    if (sonata_skin() == SK_CASSETTE) skin_key_flash(0); /* cassette REW key */
    engine_prev();
}

void sonata_jump_queue(int idx) {
    sonata_preempt_bg_streams();
    engine_jump_queue(idx);
}

void sonata_queue_append_many(const int *songs, int n, int insert_next) {
    if (!songs || n <= 0) return;
    int cur = -1;
    int qn = engine_get_queue(NULL, 0, &cur);
    if (!sn.valid || sn.ended || qn <= 0) {
        pending_song = songs[0];
        sonata_start_queue_seek(songs, n, 0, 0.0);
        q_kind = 6;
        rs_valid = 0;
        queue_save();
        char msg[96];
        snprintf(msg, sizeof(msg), TR("已开始播放 (%d 首)", "Started queue (%d tracks)"), n);
        ui_toast(msg);
        return;
    }
    int added = 0;
    if (insert_next) {
        for (int i = n - 1; i >= 0; i--) {
            if (engine_queue_insert_next(songs[i]) >= 0) added++;
        }
    } else {
        for (int i = 0; i < n; i++) {
            if (engine_queue_append(songs[i]) >= 0) added++;
        }
    }
    if (added > 0) {
        q_kind = 6;
        queue_save();
        char msg[96];
        if (insert_next) snprintf(msg, sizeof(msg), TR("已插播 %d 首到下一首", "Queued %d next"), added);
        else snprintf(msg, sizeof(msg), TR("已追加 %d 首到队列末尾", "Appended %d to queue"), added);
        ui_toast(msg);
        dirty = 1;
    }
}

void sonata_queue_play_next(int song) {
    if (song < 0 || song >= g_nsongs) return;
    sonata_queue_append_many(&song, 1, 1);
}

void sonata_queue_append(int song) {
    if (song < 0 || song >= g_nsongs) return;
    sonata_queue_append_many(&song, 1, 0);
}

void sonata_set_pause(int p) {
    if (!p) sonata_preempt_bg_streams();
    engine_set_pause(p);
}

void sonata_toggle_pause(void) {
    Snap s;
    engine_snapshot(&s);
    if (!s.valid || s.paused || s.ended) {
        sonata_preempt_bg_streams();
    }
    engine_toggle_pause();
}

/* Play an album from track `startpos`; the queue then continues through the rest of the
   library (next albums...), and shuffle draws from the whole library. */
void play_album_seek(int album, int track, double seek) {
    if (g_nalbums <= 0 || g_nsongs <= 0 || album < 0 || album >= g_nalbums) return;
    if (g_albums[album].n <= 0) return;
    if (track < 0 || track >= g_albums[album].n) track = 0;
    int *q = malloc((size_t)g_nsongs * sizeof(int));
    if (!q) return;
    int k = 0;
    for (int t = 0; t < g_nalbums; t++) {
        Album *A = &g_albums[(album + t) % g_nalbums];
        for (int j = 0; j < A->n; j++) q[k++] = A->songs[j];
    }
    pending_song = g_albums[album].songs[track];
    sonata_start_queue_seek(q, k, track, seek);
    free(q);
    q_kind = 2;
    rs_valid = 0;
    scr = SCR_NOW;
}

void play_album(int album, int track) {
    play_album_seek(album, track, 0.0);
}

/* Resume what was playing when the Brick was switched off (Y on the browse screens, before playing anything else). */
void resume_playback(void) {
    if (g_nsongs <= 0) return;
    int song = browse_find_song_by_path(rs_path);
    rs_valid = 0;
    if (song < 0) return;
    engine_set_modes(rs_shuffle, rs_repeat);
    pending_song = song;
    if (rs_kind == 6) {
        int *qs = NULL;
        int qn = queue_load(&qs);
        if (qn > 0 && qs) {
            int p = 0;
            for (int j = 0; j < qn; j++) if (qs[j] == song) { p = j; break; }
            sonata_start_queue_seek(qs, qn, p, rs_pos);
            free(qs);
            q_kind = 6;
            scr = SCR_NOW;
            return;
        }
        free(qs);
    }
    if (rs_kind == 4 && rs_pl_name[0]) {
        for (int pi = 0; pi < npl; pi++) {
            if (!strcmp(pls[pi].name, rs_pl_name)) {
                plv_rebuild(pi);
                if (plv_n > 0) {
                    int p = 0;
                    for (int j = 0; j < plv_n; j++) if (plv_song[j] == song) { p = j; break; }
                    sonata_start_queue_seek(plv_song, plv_n, p, rs_pos);
                    q_kind = 4;
                    snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[pi].name);
                    scr = SCR_NOW;
                    return;
                }
            }
        }
    }
    if (rs_kind == 5) {
        int *dir_songs = NULL;
        int dn = browse_collect_dir_songs(music_root, rs_folder_dir, &dir_songs);
        if (dn > 0 && dir_songs) {
            int p = 0;
            for (int j = 0; j < dn; j++) if (dir_songs[j] == song) { p = j; break; }
            sonata_start_queue_seek(dir_songs, dn, p, rs_pos);
            free(dir_songs);
            q_kind = 5;
            snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", rs_folder_dir);
            scr = SCR_NOW;
            return;
        }
        free(dir_songs);
    }
    if (rs_kind == 2) {
        for (int a = 0; a < g_nalbums; a++)
            for (int t = 0; t < g_albums[a].n; t++)
                if (g_albums[a].songs[t] == song) { play_album_seek(a, t, rs_pos); return; }
    }
    if (rs_kind == 3) {
        sonata_start_queue_seek(NULL, 0, song, rs_pos);
        q_kind = 3;
    } else {
        int p = 0;
        while (p < g_nsongs && g_sorted[p] != song) p++;
        sonata_start_queue_seek(g_sorted, g_nsongs, p < g_nsongs ? p : 0, rs_pos);
        q_kind = 1;
    }
    scr = SCR_NOW;
}

/* Opens the album that contains `song` in the Albums tab (as if you had drilled into it). */
void open_album_of(int song) {
    for (int a = 0; a < g_nalbums; a++)
        for (int t = 0; t < g_albums[a].n; t++)
            if (g_albums[a].songs[t] == song) {
                saved_root[tab] = vs[0];
                tab = 0;
                vs[0] = saved_root[0];
                vs[0].kind = VK_ALBUMS;
                vs[0].sel = a;
                vd = 1;
                vs[1] = (View){ VK_ALBUM_SONGS, a, t, 0 };
                scr = SCR_GRID;
                return;
            }
}

/* ============================ U1: Sleep Timer ============================ */
const char *sleep_mode_label(int m) {
    switch (m) {
    case SLEEP_15M:   return TR("15 分钟", "15 min");
    case SLEEP_30M:   return TR("30 分钟", "30 min");
    case SLEEP_45M:   return TR("45 分钟", "45 min");
    case SLEEP_60M:   return TR("60 分钟", "60 min");
    case SLEEP_TRACK: return TR("播完本曲", "End of Track");
    case SLEEP_ALBUM: return TR("播完本专辑", "End of Album");
    default:          return TR("关闭", "Off");
    }
}

void sleep_set_mode(int m) {
    if (m < 0 || m >= SLEEP_COUNT) m = SLEEP_OFF;
    g_sleep_mode = m;
    g_sleep_end_ms = 0;
    engine_set_master_gain(app_base_master_gain());
    engine_set_stop_after(0, NULL);
    static const Uint32 MINS_MS[5] = { 0, 15u * 60000u, 30u * 60000u, 45u * 60000u, 60u * 60000u };
    if (m >= SLEEP_15M && m <= SLEEP_60M) {
        Uint32 dl = SDL_GetTicks() + MINS_MS[m];
        g_sleep_end_ms = dl ? dl : 1u;
    } else if (m == SLEEP_TRACK) {
        engine_set_stop_after(1, NULL);
    } else if (m == SLEEP_ALBUM) {
        const char *alb = (sn.valid && sn.song >= 0 && sn.song < g_nsongs) ? g_songs[sn.song].album : "";
        engine_set_stop_after(2, alb);
    }
}

void sleep_fmt_badge(Uint32 now, char *out, size_t n) {
    out[0] = '\0';
    if (g_sleep_mode == SLEEP_OFF) return;
    if (g_sleep_mode == SLEEP_TRACK) { snprintf(out, n, "%s", TR("定时: 本曲后", "Sleep: Track")); return; }
    if (g_sleep_mode == SLEEP_ALBUM) { snprintf(out, n, "%s", TR("定时: 本专后", "Sleep: Album")); return; }
    if (g_sleep_end_ms != 0 && (int32_t)(g_sleep_end_ms - now) > 0) {
        Uint32 rem = (g_sleep_end_ms - now + 999u) / 1000u;
        snprintf(out, n, "zzZ %u:%02u", (unsigned)(rem / 60u), (unsigned)(rem % 60u));
    }
}

const char *sleep_end_label(int v) {
    switch (v) {
    case SLEEP_END_DEEP:     return TR("深度休眠", "Deep Sleep");
    case SLEEP_END_POWEROFF: return TR("保存并关机", "Power Off");
    default:                 return TR("暂停并熄屏", "Pause, Screen Off");
    }
}

static void sleep_finish_now(void) {
    g_sleep_mode = SLEEP_OFF;
    g_sleep_end_ms = 0;
    engine_pause_silent();
    engine_set_master_gain(app_base_master_gain());
    resume_save();
    if (g_sleep_end == SLEEP_END_POWEROFF) {
        settings_save();
        g_poweroff_pending = 1;     /* main() powers off after its own cleanup */
        want_quit = 1;
        return;
    }
    if (g_sleep_end == SLEEP_END_DEEP) {
        sonata_deep_sleep();
        dirty = 1;
        return;
    }
    if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) {
        ui_toast(TR("睡眠定时已到，已暂停播放", "Sleep timer ended — paused"));
        if (!platform_is_screen_off()) screen_off_enter();
        dirty = 1;
    }
}

/* Sleep timer tick (30s fade-out, pause, LED/screen off) */
void sleep_tick(Uint32 now) {
    if (engine_consume_sleep_stop()) {
        sleep_finish_now();
        return;
    }
    if (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M && g_sleep_end_ms != 0) {
        if ((int32_t)(g_sleep_end_ms - now) <= 0) {
            sleep_finish_now();
        } else {
            Uint32 rem = g_sleep_end_ms - now;
            float base_g = app_base_master_gain();
            engine_set_master_gain(base_g * ba_sleep_fade_gain(rem));
        }
    }
}

/* ============================ U4: Lyrics helper ============================ */
void lyrics_sync_for_song(int song) {
    if (song == g_lrc_song) return;
    lyrics_free(&g_lrc);
    g_lrc_song = song;
    g_lrc_scroll = 0;
    g_lrc_manual = 0;
    g_lrc_manual_idx = 0;
    g_lrc_manual_until = 0;
    g_lrc_offset = 0.0f;
    if (song >= 0 && song < g_nsongs) {
        lyrics_async_request(song, &g_songs[song]);
    } else {
        lyrics_async_cancel();
    }
}

/* ============================ U6: Folder cache helper ============================ */
void folder_invalidate(void) {
    free(g_fent);
    g_fent = NULL;
    g_nfent = 0;
    g_fent_dir[0] = '\x01';
    g_fent_dir[1] = '\0';
}

void folder_ensure_loaded(const char *rel_dir) {
    const char *want = rel_dir ? rel_dir : "";
    if (strcmp(g_fent_dir, want) == 0) return;
    free(g_fent);
    g_fent = NULL;
    g_nfent = browse_list_dir(music_root, want, &g_fent);
    snprintf(g_fent_dir, sizeof(g_fent_dir), "%s", want);
}

/* ============================ U8: Audio route (USB / Built-in Direct / Bg Dmix) ============================ */

float app_base_master_gain(void) {
    static const float k_bt_gain_tbl[4] = { 1.0f, 1.41f, 2.0f, 2.82f };
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route != ENGINE_ROUTE_BT) return 1.0f;
    int idx = g_bt_gain_mode;
    if (idx < 0) idx = 0;
    if (idx > 3) idx = 3;
    return k_bt_gain_tbl[idx];
}

void sync_bt_master_gain(void) {
    /* Don't override active sleep fade-out; sleep_tick() scales from app_base_master_gain() */
    if (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M && g_sleep_end_ms != 0) {
        Uint32 now = SDL_GetTicks();
        if ((int32_t)(g_sleep_end_ms - now) > 0 && (g_sleep_end_ms - now) < BA_SLEEP_FADE_MS) return;
    }
    engine_set_master_gain(app_base_master_gain());
}

void sync_builtin_eq_bypass(void) {
    /* Unified EQ uses ALSA pcm_usbeq (bi_common_eq_*); keep Sonata internal engine_eq bypassed & flat
     * so double-EQ never stacks. */
    engine_set_eq_bypass(1);
}

void apply_usb_audio_route(int force_pause) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioConfig cfg;
    memset(&cfg, 0, sizeof(cfg));

    int can_usb = (g_usb_cfg.enabled && ust.daemon_alive && ust.connected && ust.card_index >= 0);
    int can_bt  = (ust.bt_connected && ust.bt_sample_rate >= 8000);
    BiAudioRoute want_r = can_usb ? BI_ROUTE_USB : (can_bt ? BI_ROUTE_BT : BI_ROUTE_BUILTIN);
    if (ust.route_valid) {
        if (ust.route_effective == BI_ROUTE_USB && can_usb)    want_r = BI_ROUTE_USB;
        else if (ust.route_effective == BI_ROUTE_BT && can_bt) want_r = BI_ROUTE_BT;
        else if (ust.route_effective == BI_ROUTE_BUILTIN)      want_r = BI_ROUTE_BUILTIN;
    }

    if (want_r == BI_ROUTE_USB) {
        /* Priority 1: External USB DAC exclusive direct (PCM up to 384 kHz + Native DSD / DoP) */
        if (os_out_meta(g_os_out_mode)->is_dsd && ust.eq_enabled && !ust.sw_vol_fallback) {
            usbaudio_link_set_eq_enabled_for(0, 0);
            ui_toast(TR("DSD 模式已自动旁路 USB EQ", "USB EQ auto-bypassed for DSD"));
        }
        cfg.out_route = ENGINE_ROUTE_USB;
        cfg.use_usb = 1;
        cfg.allow_dsd = 1;
        cfg.card_index = ust.card_index;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = g_usb_cfg.native_rate;
        cfg.sw_vol_fallback = ust.sw_vol_fallback;
        cfg.oversample_out_mode = g_os_out_mode;
        cfg.oversample_filter = g_os_filter;
        cfg.oversample_mult = g_os_mult;
        cfg.oversample_avoid_352k = g_os_avoid_352k;
        cfg.oversample_dsd_mode = g_os_dsd_mode;
        cfg.oversample_headroom = g_os_headroom;
        cfg.dac_fmt_mask = ust.dac_fmt_mask;
        cfg.max_native_dsd_osr = ust.max_native_dsd_osr;
        int nr = ust.num_supported_rates;
        if (nr > ENGINE_MAX_USB_RATES) nr = ENGINE_MAX_USB_RATES;
        cfg.num_supported_rates = nr;
        for (int i = 0; i < nr; i++) cfg.supported_rates[i] = ust.supported_rates[i];
    } else if (want_r == BI_ROUTE_BT) {
        /* Priority 2: Bluetooth HD Audio via BlueALSA (supports HQPlayer oversampling -> LDAC 96k/24b, aptX-HD 48k/24b) */
        cfg.out_route = ENGINE_ROUTE_BT;
        cfg.use_usb = 0;
        cfg.allow_dsd = 0;
        cfg.card_index = -1;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = 1;
        cfg.sw_vol_fallback = 0;
        cfg.oversample_out_mode = g_os_out_mode;
        cfg.oversample_filter = g_os_filter;
        cfg.oversample_mult = g_os_mult;
        cfg.oversample_avoid_352k = g_os_avoid_352k;
        cfg.oversample_dsd_mode = OS_DSD_MODE_NATIVE;
        cfg.oversample_headroom = g_os_headroom;
        cfg.bt_hw_bits = (ust.bt_bit_depth >= 24) ? 24 : 16;
        cfg.dac_fmt_mask = (cfg.bt_hw_bits >= 24)
            ? (ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24 | ENGINE_DAC_FMT_S32)
            : ENGINE_DAC_FMT_S16;
        cfg.max_native_dsd_osr = 0;
        cfg.supported_rates[0] = ust.bt_sample_rate;
        cfg.num_supported_rates = 1;
        snprintf(cfg.bt_codec, sizeof(cfg.bt_codec), "%s", ust.bt_codec[0] ? ust.bt_codec : "A2DP");
    } else if ((!__atomic_load_n(&bg, __ATOMIC_ACQUIRE) || !sonata_need_bg_audio_yield()) && ust.builtin_card_index >= 0) {
        /* Priority 3: Built-in audiocodec foreground exclusive lossless direct (Route A: S24_LE, no DSD) */
        cfg.out_route = ENGINE_ROUTE_BUILTIN_DIRECT;
        cfg.use_usb = 0;
        cfg.allow_dsd = 0;
        cfg.card_index = ust.builtin_card_index;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = g_usb_cfg.native_rate;
        cfg.sw_vol_fallback = 0;
        cfg.oversample_out_mode = g_os_out_mode;
        cfg.oversample_filter = g_os_filter;
        cfg.oversample_mult = g_os_mult;
        cfg.oversample_avoid_352k = g_os_avoid_352k;
        cfg.oversample_dsd_mode = OS_DSD_MODE_NATIVE;
        cfg.oversample_headroom = g_os_headroom;
        cfg.dac_fmt_mask = ust.builtin_fmt_mask ? ust.builtin_fmt_mask : (ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24);
        cfg.max_native_dsd_osr = 0;
        int nr = ust.num_builtin_rates;
        if (nr > ENGINE_MAX_USB_RATES) nr = ENGINE_MAX_USB_RATES;
        cfg.num_supported_rates = nr;
        for (int i = 0; i < nr; i++) cfg.supported_rates[i] = ust.builtin_rates[i];
        cfg.num_supported_rates = os_filter_builtin_rates(cfg.supported_rates, nr);
    } else {
        /* Priority 3: Background PlaybackDmix fallback (shared with MainUI & games) */
        cfg.out_route = ENGINE_ROUTE_DMIX;
        cfg.use_usb = 0;
        cfg.allow_dsd = 0;
        cfg.card_index = -1;
    }
    engine_reconfigure_audio(&cfg, force_pause);
    if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) {
        EngineAudioInfo post_info;
        engine_get_audio_info(&post_info);
        set_bluealsa_bg_yield(post_info.out_route == ENGINE_ROUTE_BT ? 1 : 0);
    }
    sync_builtin_eq_bypass();
    sync_bt_master_gain();
}

void set_dim_mode_with_eq(int on) {
    platform_set_dim_mode(on);
}

void sonata_launch_settings_ui(const char *page) {
    char launch_sh[BI_MAX_PATH];
    if (bi_settings_ui_launch_path(launch_sh, sizeof(launch_sh)) != 0) {
        ui_toast(TR("未检测到 SettingsUI 应用", "SettingsUI not installed"));
        return;
    }

    const char *safe_page = "equalizer";
    if (page) {
        if (strcmp(page, "bluetooth") == 0) safe_page = "bluetooth";
        else if (strcmp(page, "power") == 0) safe_page = "power";
        else if (strcmp(page, "tailscale") == 0) safe_page = "tailscale";
    }
    char page_arg[48];
    snprintf(page_arg, sizeof(page_arg), "--page=%s", safe_page);

    bi_splash_cover(TR("设", "S"), TR("系统设置", "System Settings"), BI_SPLASH_HOLD_APP);
    close_all_modals_safe();
    g_poweroff_modal = 0;
    __atomic_store_n(&g_child_ui_active, 1, __ATOMIC_RELEASE);
    input_reset_state();

    /* Release foreground hardware ownership while keeping audio + /tmp/vibe.ui intact */
    bp_led_shutdown();
    bp_led_release_owner("sonata");
    bp_fg_leave();
    gfx_shutdown();

    pid_t pid = fork();
    if (pid == 0) {
        for (int fd = 3; fd < 256; fd++) close(fd);
        execl("/bin/sh", "sh", launch_sh, page_arg, (char *)NULL);
        _exit(127);
    } else if (pid > 0) {
        int st = 0;
        for (;;) {
            pid_t w = waitpid(pid, &st, WNOHANG);
            if (w == pid || (w < 0 && errno != EINTR)) break;
            if (__atomic_load_n(&want_quit, __ATOMIC_ACQUIRE)) {
                kill(pid, SIGTERM);
                struct timespec ts = { 0, 80000000L };
                nanosleep(&ts, NULL);
                if (waitpid(pid, &st, WNOHANG) != pid) {
                    kill(pid, SIGKILL);
                    (void)waitpid(pid, &st, 0);
                }
                break;
            }
            struct timespec ts = { 0, 50000000L };
            nanosleep(&ts, NULL);
        }
    }

    /* Reclaim foreground display, theme/lang, input, and LEDs */
    bu_lang_reload();
    (void)bu_theme_reload_if_changed();
    g_ui_lang = (bu_lang_get() == BU_LANG_EN) ? LANG_EN : LANG_ZH;
    theme_sync_palette();

    if (gfx_init() < 0) {
        gfx_shutdown();
        usleep(80000);
        (void)gfx_init();
    }
    bp_fg_enter();
    bp_js0_drain();
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_KEYDOWN, SDL_KEYUP);
    SDL_FlushEvents(SDL_JOYAXISMOTION, SDL_JOYDEVICEREMOVED);
    input_reset_state();
    __atomic_store_n(&g_child_ui_active, 0, __ATOMIC_RELEASE);
    (void)bp_led_claim_owner("sonata", 40);

    /* Refresh IPC state & apply route if effective output changed */
    UsbLinkState ust;
    EngineAudioInfo ai;
    usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
    usbaudio_link_get_state(&ust);
    engine_get_audio_info(&ai);
    if (ust.route_valid) {
        BiAudioRoute cur_r = BI_ROUTE_BUILTIN;
        if (ai.out_route == ENGINE_ROUTE_USB) cur_r = BI_ROUTE_USB;
        else if (ai.out_route == ENGINE_ROUTE_BT) cur_r = BI_ROUTE_BT;
        if (cur_r != ust.route_effective) {
            apply_usb_audio_route(0);
        }
    }
    sync_builtin_eq_bypass();
    dirty = 1;
}

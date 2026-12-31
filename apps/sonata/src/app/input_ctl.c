#define _GNU_SOURCE
#include "../app_state.h"
#include "brick_platform.h"
#include "brick_ipc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* ---------- hold-to-repeat for the d-pad & joystick edge trackers ---------- */
static int    held[4];
static Uint32 nextfire[4];
static int    hat_prev = 0;
static int    ax_prev[2] = { 0, 0 };
static int    trig[2] = { 0, 0 };
int           g_fn_hold_lock = 0;

void input_reset_state(void) {
    memset(held, 0, sizeof(held));
    memset(nextfire, 0, sizeof(nextfire));
    hat_prev = 0;
    ax_prev[0] = ax_prev[1] = 0;
    trig[0] = trig[1] = 0;
    SDL_FlushEvents(SDL_JOYAXISMOTION, SDL_JOYDEVICEREMOVED);
}

static void dir_press(int d) {
    if (!held[d]) {
        held[d] = 1;
        press(d);
        /* Counted from here: re-opening the DAC inside press() can outlast the delay, and the release
         * waiting in the queue would come too late to stop a second step */
        nextfire[d] = SDL_GetTicks() + BP_REPEAT_DELAY_MS;
    }
}

static void dir_release(int d) {
    held[d] = 0;
}

int any_held(void) {
    return held[0] || held[1] || held[2] || held[3];
}

void input_poll_repeat(Uint32 now) {
    if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE) || g_fn_hold_lock) return;
    for (int d = 0; d < 4; d++) {
        if (held[d] && !platform_is_screen_off() && !platform_is_dim_mode() &&
            (int32_t)(now - nextfire[d]) >= 0) {
            press(d);
            nextfire[d] = SDL_GetTicks() + BP_REPEAT_STEP_MS;
        }
    }
}

/* ============================ button dispatch ============================ */
void press(int bt) {
    if (g_fn_hold_lock) return;
    dirty = 1;
    g_now_active_ms = SDL_GetTicks();
    if (platform_is_screen_off()) {
        if (bt == BT_SELECT && !platform_powerkey_active()) wake();
        return;
    }
    if (g_poweroff_modal) { poweroff_modal_press(bt); return; }
    if (platform_is_dim_mode()) {
        sonata_dim_poke();
        if (bt == BT_SELECT || bt == BT_B || bt == BT_MENU || bt == BT_START) {
            g_dim_last_a_ms = 0;
            set_dim_mode_with_eq(0);
            ui_toast(TR("已退出暗屏模式", "Dim Mode Off"));
        } else if (bt == BT_A) {
            Uint32 now = SDL_GetTicks();
            if (g_dim_last_a_ms != 0 && (now - g_dim_last_a_ms) <= 450u) {
                g_dim_last_a_ms = 0;
                sonata_toggle_pause();
                Snap s; engine_snapshot(&s);
                ui_toast(s.paused ? TR("已暂停", "Paused") : TR("继续播放", "Playing"));
            } else {
                g_dim_last_a_ms = now;
                if (scr != SCR_NOW) ui_toast(TR("再按一次 A 暂停/继续 (SELECT/B 退出暗屏)", "Press A again to pause/play (SELECT/B exit dim)"));
            }
        }
        return;
    }
    if (menu_open) {
        menu_press(bt);
        return;
    }
    if (bt == BT_MENU && scr != SCR_USB_AUDIO && scr != SCR_USB_DAC_DETAIL && scr != SCR_SOUND) { open_menu(); return; }
    if (bt == BT_SELECT) {
        g_dim_last_a_ms = 0;
        set_dim_mode_with_eq(1);
        sonata_dim_poke();
        if (scr != SCR_NOW) ui_toast(TR("已进入暗屏模式 (双击 A 暂停 / SELECT 或 B 退出)", "Dim Mode On (2xA Pause / SELECT or B Exit)"));
        return;
    }
    if (scr >= 0 && scr < SCR_COUNT && g_screens[scr] && g_screens[scr]->on_press) {
        g_screens[scr]->on_press(bt);
    }
}

/* ============================ control commands & SDL events ============================ */
static void handle_cmd_code(int code) {
    Snap s;
    switch (code) {
    case 1: sonata_toggle_pause(); break;
    case 2: sonata_set_pause(0); break;
    case 3: engine_set_pause(1); break;
    case 4: sonata_next(); break;
    case 5: sonata_prev(); break;
    case 6: leave_bg(); break;
    case 7: want_quit = 1; break;
    case 8: /* HK_NEXT */
    case 9: /* HK_PREV */
        if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) break;
        if (code == 8) sonata_next();
        else           sonata_prev();
        {
            int tgt = engine_get_target_song();
            if (tgt >= 0 && tgt < g_nsongs) {
                osd_toast(g_songs[tgt].title);
            } else {
                engine_snapshot(&s);
                if (s.valid && s.song >= 0 && s.song < g_nsongs) osd_toast(g_songs[s.song].title);
            }
        }
        break;
    case 10: /* HK_PAUSE */
        if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) break;
        sonata_toggle_pause();
        engine_snapshot(&s);
        osd_toast(s.paused ? TR("已暂停", "Paused") : TR("继续播放", "Playing"));
        break;
    case 11: /* MENU+START: sound panel */
        if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE) || platform_is_screen_off() || platform_is_dim_mode() ||
            g_fn_hold_lock || g_poweroff_modal) break;
        sound_toggle();
        break;
    case 12: screen_off_enter(); break;      /* ctl "screenoff" (test scripts) */
    case 13: wake(); break;                  /* ctl "screenon" */
    case 14: sonata_open_now_playing_or_resume(); break; /* ctl "resume" */
    }
    dirty = 1;
}

void process_event(const SDL_Event *e) {
    if (e->type == SDL_QUIT) { want_quit = 1; return; }
    if (e->type == ev_base) { handle_cmd_code(e->user.code); return; }
    if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return;
    last_input = SDL_GetTicks();
    bi_powertuner_adapt_boost(1200000, 1500); /* keeps the UI quick on the adaptive clock */
    if (dbg) {
        FILE *f = fopen("input.log", "a");
        if (f) {
            fprintf(f, "type=0x%x btn=%d hat=%d axis=%d/%d key=%d\n", e->type, e->jbutton.button, e->jhat.value,
                    e->jaxis.axis, e->jaxis.value, e->key.keysym.sym);
            fclose(f);
        }
    }
    /* The handheld's buttons arrive as joystick and hat events, a keyboard as key events. */
    if (!platform_is_screen_off() && !g_fn_hold_lock &&
        (e->type == SDL_JOYBUTTONDOWN || (e->type == SDL_JOYHATMOTION && e->jhat.value) ||
         (e->type == SDL_KEYDOWN && !e->key.repeat)))
        platform_led_note_key();
    switch (e->type) {
    case SDL_KEYDOWN: {
        if (e->key.repeat) break;
        if (platform_is_screen_off()) {
            if (e->key.keysym.sym == SDLK_TAB && !platform_powerkey_active()) wake();
            break;
        }
        int k = e->key.keysym.sym;
        if (k == SDLK_UP) dir_press(BT_UP); else if (k == SDLK_DOWN) dir_press(BT_DOWN);
        else if (k == SDLK_LEFT) dir_press(BT_LEFT); else if (k == SDLK_RIGHT) dir_press(BT_RIGHT);
        else if (k == SDLK_RETURN || k == SDLK_SPACE) press(BT_A);
        else if (k == SDLK_BACKSPACE) press(BT_B);
        else if (k == SDLK_ESCAPE || k == SDLK_AC_BACK || k == SDLK_m) press(BT_MENU);
        else if (k == SDLK_x) press(BT_X); else if (k == SDLK_y) press(BT_Y);
        else if (k == SDLK_l) press(BT_L1); else if (k == SDLK_r) press(BT_R1);
        else if (k == SDLK_PAGEUP) press(BT_L2); else if (k == SDLK_PAGEDOWN) press(BT_R2);
        else if (k == SDLK_s) press(BT_START);
        else if (k == SDLK_TAB) press(BT_SELECT);
        break;
    }
    case SDL_KEYUP: {
        int k = e->key.keysym.sym;
        if (k == SDLK_UP) dir_release(BT_UP); else if (k == SDLK_DOWN) dir_release(BT_DOWN);
        else if (k == SDLK_LEFT) dir_release(BT_LEFT); else if (k == SDLK_RIGHT) dir_release(BT_RIGHT);
        break;
    }
    case SDL_JOYBUTTONDOWN:
        if (platform_is_screen_off()) {
            if (jmap[BT_SELECT] == e->jbutton.button && !platform_powerkey_active()) wake();
            break;
        }
        if (e->jbutton.button == 9 || e->jbutton.button == 10) {
            int qk = platform_quick_key(e->jbutton.button == 9 ? 1 : 2);
            if (qk == QK_BRIGHTNESS_HANDLED) break;
            if (qk != QK_NONE) {
                /* Brightness checks hold / dim itself (bp_quick_key_brightness) */
                if (!g_fn_hold_lock && !g_poweroff_modal && !platform_is_dim_mode()) {
                    switch (qk) {
                    case QK_PLAY_TOGGLE: sonata_toggle_pause(); break;
                    case QK_NEXT_TRACK:  sonata_next(); break;
                    case QK_PREV_TRACK:  sonata_prev(); break;
                    case QK_DIM_TOGGLE:
                        g_dim_last_a_ms = 0;
                        set_dim_mode_with_eq(1);
                        ui_toast(TR("已进入暗屏模式 (双击 A 暂停 / SELECT 或 B 退出)", "Dim Mode On (2xA Pause / SELECT or B Exit)"));
                        break;
                    case QK_SCREEN_OFF:
                        screen_off_enter();
                        break;
                    default: break;
                    }
                    dirty = 1;
                }
                break;
            }
        }
        for (int i = BT_A; i < BT_COUNT; i++) if (jmap[i] == e->jbutton.button) { press(i); break; }
        break;
    case SDL_JOYHATMOTION: {
        int v = e->jhat.value;
        if (platform_is_screen_off()) { hat_prev = v; break; }
        static const int bits[4] = { SDL_HAT_UP, SDL_HAT_DOWN, SDL_HAT_LEFT, SDL_HAT_RIGHT };
        for (int d = 0; d < 4; d++) {
            if ((v & bits[d]) && !(hat_prev & bits[d])) dir_press(d);
            if (!(v & bits[d]) && (hat_prev & bits[d])) dir_release(d);
        }
        hat_prev = v;
        break;
    }
    case SDL_JOYAXISMOTION: {
        int a = e->jaxis.axis;
        if (a == axis_l2 || a == axis_r2) {
            int *st = &trig[a == axis_r2], pr = e->jaxis.value > 16000;
            if (pr && !*st) { *st = 1; if (!platform_is_screen_off()) press(a == axis_l2 ? BT_L2 : BT_R2); }
            else if (!pr) *st = 0;
            break;
        }
        if (a > 1) break;
        int v = e->jaxis.value, s = v > 16000 ? 1 : v < -16000 ? -1 : 0;
        if (platform_is_screen_off()) { ax_prev[a] = s; break; }
        int neg = a == 0 ? BT_LEFT : BT_UP, pos = a == 0 ? BT_RIGHT : BT_DOWN;
        if (s != ax_prev[a]) {
            if (ax_prev[a] == -1) dir_release(neg);
            if (ax_prev[a] == 1) dir_release(pos);
            if (s == -1) dir_press(neg);
            if (s == 1) dir_press(pos);
            ax_prev[a] = s;
        }
        break;
    }
    }
}

/* ============================ control FIFO & hotkey threads ============================ */
static int bg_thr_quit = 0;
static int g_ctl_wake[2] = { -1, -1 };
static int g_main_wake[2] = { -1, -1 };
#define HK_IDLE_POLL_MS 500   /* Nothing pressed: poll() wakes on the first js0 event anyway */
static pthread_t ctl_thr, hk_thr;
static int ctl_thr_ok = 0, hk_thr_ok = 0;

void app_wake_main(void) {
    if (g_main_wake[1] >= 0) {
        char b = 1;
        if (write(g_main_wake[1], &b, 1) < 0) {}
    }
}

static void app_push_event(SDL_Event *ev) {
    SDL_PushEvent(ev);
    app_wake_main(); /* After the push, so the woken loop is guaranteed to find the event */
}

/*
 * SDL_WaitEventTimeout() has no native wait on the Brick's video driver and degrades to a
 * SDL_Delay(1) polling loop (close to 1000 wakeups/s, even while paused in the background).
 * All real input arrives through app_push_event() or the power-key fd, so block on those instead.
 */
int app_wait_event(SDL_Event *e, int timeout_ms) {
    if (SDL_PollEvent(e)) return 1;
    Uint32 t0 = SDL_GetTicks();
    while (!want_quit) {
        int left = timeout_ms - (int)(SDL_GetTicks() - t0);
        if (left <= 0) return 0;
        struct pollfd p[2];
        nfds_t n = 0;
        int pwr = platform_powerkey_fd();
        if (g_main_wake[0] >= 0) { p[n].fd = g_main_wake[0]; p[n].events = POLLIN; p[n].revents = 0; n++; }
        int pwr_i = -1;
        if (pwr >= 0) { pwr_i = (int)n; p[n].fd = pwr; p[n].events = POLLIN; p[n].revents = 0; n++; }
        int pr = poll(p, n, left);
        if (pr > 0 && g_main_wake[0] >= 0 && (p[0].revents & POLLIN)) {
            char drain[64];
            while (read(g_main_wake[0], drain, sizeof(drain)) > 0) {}
        }
        if (SDL_PollEvent(e)) return 1;
        if (pr > 0 && pwr_i >= 0 && p[pwr_i].revents) return 0; /* Caller polls the key itself */
    }
    return 0;
}

static void *ctl_main(void *a) {
    (void)a;
    int fd = open(CTL_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    char buf[256];
    while (!__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
        struct pollfd p[2];
        nfds_t nfds = 1;
        p[0].fd = fd;
        p[0].events = POLLIN;
        p[0].revents = 0;
        if (g_ctl_wake[0] >= 0) {
            p[1].fd = g_ctl_wake[0];
            p[1].events = POLLIN;
            p[1].revents = 0;
            nfds = 2;
        }
        int pr = poll(p, nfds, 1000);
        if (pr <= 0) continue;
        if (nfds == 2 && (p[1].revents & (POLLIN | POLLHUP | POLLERR))) break;
        if (!(p[0].revents & POLLIN)) continue;
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (n <= 0) break;
        buf[n] = 0;
        char *saveptr = NULL;
        for (char *l = strtok_r(buf, "\r\n", &saveptr); l; l = strtok_r(NULL, "\r\n", &saveptr)) {
            int code = !strcmp(l, "toggle") ? 1 : !strcmp(l, "play") ? 2 : !strcmp(l, "pause") ? 3 :
                       !strcmp(l, "next") ? 4 : !strcmp(l, "prev") ? 5 : !strcmp(l, "show") ? 6 :
                       !strcmp(l, "quit") ? 7 : !strcmp(l, "screenoff") ? 12 :
                       !strcmp(l, "screenon") ? 13 : !strcmp(l, "resume") ? 14 : 0;
            if (code && !__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
                SDL_Event ev;
                SDL_zero(ev);
                ev.type = ev_base;
                ev.user.code = code;
                app_push_event(&ev);
            }
        }
    }
    close(fd);
    return NULL;
}

/* ---------- hotkey thread: reads the controller's /dev/input/js0 without grabbing it ---------- */
struct jsev { uint32_t time; int16_t value; uint8_t type, number; };

#define SONATA_OV_ACTIVE_PATH "/tmp/pt_overlay.active"
#define SONATA_OV_SEQ_PATH    "/tmp/pt_overlay.seq"
#define SONATA_MENU_TAP_MS    450u

static uint32_t sonata_read_ov_seq(void) {
    FILE *f = fopen(SONATA_OV_SEQ_PATH, "r");
    if (!f) return 0;
    char buf[32] = "";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return (uint32_t)strtoul(buf, NULL, 10);
}

static int pt_daemon_running(void) {
    return access("/tmp/powertuner_daemon.pid", F_OK) == 0;
}

void osd_toast(const char *text) {
    if (!toast_on || !text) return;
    char clean[80];
    size_t n = 0;
    for (const char *p = text; *p && n < 60; p++) {
        if (*p == '\n' || *p == '\r') continue;
        clean[n++] = *p;
    }
    if (n > 0 && (((unsigned char)clean[n - 1]) & 0x80) != 0) {
        size_t s = n - 1;
        while (s > 0 && (((unsigned char)clean[s]) & 0xC0) == 0x80) s--;
        unsigned char lead = (unsigned char)clean[s];
        size_t want = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
        if (n - s < want) n = s;
    }
    clean[n] = '\0';
    const char *script = n <= 12 ? "short" : n <= 30 ? "" : n <= 45 ? "long" : "extra_long";
    char script_path[128];
    snprintf(script_path, sizeof script_path, "/usr/trimui/osd/show_default_msg%s%s.sh",
             script[0] ? "_" : "", script);
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gc = fork();
        if (gc == 0) {
            setsid();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            execl("/bin/sh", "sh", script_path, clean, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }
}

static void fire_hotkey(int action) {
    if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return; /* while UI is visible, normal buttons apply */
    SDL_Event ev;
    SDL_zero(ev);
    ev.type = ev_base;
    if (action == HK_PAUSE) ev.user.code = 10;
    else if (action == HK_NEXT) ev.user.code = 8;
    else ev.user.code = 9;
    app_push_event(&ev);
}

static void js0_reset_fd(int *fd, unsigned *down, int *hat_x, int *hat_y, int *hat_val,
                         int *menu_pending, int *menu_chorded) {
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
    *down = 0;
    *hat_x = *hat_y = *hat_val = 0;
    *menu_pending = 0;
    *menu_chorded = 0;
    for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
    usleep(100000);
}

static void push_sdl_joy_btn(int sdl_btn, int pressed) {
    SDL_Event sev;
    SDL_zero(sev);
    sev.type = pressed ? SDL_JOYBUTTONDOWN : SDL_JOYBUTTONUP;
    sev.jbutton.which = 0;
    sev.jbutton.button = (Uint8)sdl_btn;
    sev.jbutton.state = pressed ? 1 : 0;
    app_push_event(&sev);
}

static void *hotkey_main(void *a) {
    (void)a;
    int fd = -1;
    unsigned down = 0;
    /* D-pad hat state, decoded from js0 axes 6/7 (ABS_HAT0X/ABS_HAT0Y). */
    int hat_x = 0, hat_y = 0;
    int hat_val = 0;
    int menu_pending = 0, menu_chorded = 0;
    Uint32 menu_down_ms = 0;
    uint32_t menu_down_seq = 0;
    uint32_t last_ov_seq = sonata_read_ov_seq();
    int prev_is_bg = __atomic_load_n(&bg, __ATOMIC_ACQUIRE);
    int prev_is_child = __atomic_load_n(&g_child_ui_active, __ATOMIC_ACQUIRE);

    while (!__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
        if (fd < 0) {
            fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                usleep(200000);
                continue;
            }
            down = 0;
            hat_x = hat_y = hat_val = 0;
            menu_pending = menu_chorded = 0;
            last_ov_seq = sonata_read_ov_seq();
        }
        struct pollfd p = { fd, POLLIN, 0 };
        /* 50 ms ticks only while a chord/long-press is being timed */
        int timing = (down != 0 || menu_pending);
        for (int k = 0; k < HK_N && !timing; k++) timing = hks[k].armed;
        int pr = poll(&p, 1, timing ? 50 : HK_IDLE_POLL_MS);
        if (pr > 0 || down != 0 || menu_pending) {
            uint32_t cur_ov_seq = sonata_read_ov_seq();
            if (cur_ov_seq != last_ov_seq && access(SONATA_OV_ACTIVE_PATH, F_OK) != 0) {
                last_ov_seq = cur_ov_seq;
                down = 0;
                menu_pending = menu_chorded = 0;
            }
        }
        if (pr > 0) {
            if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                js0_reset_fd(&fd, &down, &hat_x, &hat_y, &hat_val, &menu_pending, &menu_chorded);
                continue;
            }
            struct jsev e;
            while (!__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
                ssize_t nr = read(fd, &e, sizeof e);
                if (nr < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    js0_reset_fd(&fd, &down, &hat_x, &hat_y, &hat_val, &menu_pending, &menu_chorded);
                    break;
                }
                if (nr != (ssize_t)sizeof e) break;

                const int is_init = (e.type & 0x80) != 0;         /* JS_EVENT_INIT synthetic snapshot */
                const uint8_t et = e.type & 0x7f;
                const int is_bg = __atomic_load_n(&bg, __ATOMIC_ACQUIRE);
                const int is_child = __atomic_load_n(&g_child_ui_active, __ATOMIC_ACQUIRE);
                if (is_bg != prev_is_bg || is_child != prev_is_child) {
                    prev_is_bg = is_bg;
                    prev_is_child = is_child;
                    down = 0;
                    hat_x = hat_y = hat_val = 0;
                    menu_pending = menu_chorded = 0;
                    for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
                }
                if (is_child) continue;

                if (et == 1) {                                    /* ---- button ---- */
                    if (dbg && !is_init) {
                        FILE *f = fopen("input.log", "a");
                        if (f) { fprintf(f, "js button=%d value=%d\n", e.number, e.value); fclose(f); }
                    }
                    int sdl_btn = e.number;
                    int is_menu_btn = 0, is_start_or_sel = 0;
                    for (int i = BT_A; i < BT_COUNT; i++) {
                        if (jsmap[i] == e.number) {
                            if (e.value) down |= 1u << i; else down &= ~(1u << i);
                            if (jmap[i] >= 0) sdl_btn = jmap[i];
                            if (i == BT_MENU) is_menu_btn = 1;
                            if (i == BT_START || i == BT_SELECT) is_start_or_sel = 1;
                        }
                    }
                    if (!is_init && !is_bg) {
                        if (is_menu_btn) {
                            if (e.value) {
                                menu_pending  = 1;
                                menu_chorded  = 0;
                                menu_down_ms  = SDL_GetTicks();
                                menu_down_seq = sonata_read_ov_seq();
                            } else if (menu_pending) {
                                Uint32 held_ms = SDL_GetTicks() - menu_down_ms;
                                int ov_happened = (sonata_read_ov_seq() != menu_down_seq);
                                int should_fire = (!menu_chorded && !ov_happened && held_ms <= SONATA_MENU_TAP_MS);
                                menu_pending = menu_chorded = 0;
                                if (should_fire && access(SONATA_OV_ACTIVE_PATH, F_OK) != 0) {
                                    push_sdl_joy_btn(sdl_btn, 1);
                                    push_sdl_joy_btn(sdl_btn, 0);
                                }
                            }
                        } else {
                            if (e.value && menu_pending) menu_chorded = 1;
                            int menu_active = ((down & (1u << BT_MENU)) != 0) || menu_pending;
                            if (menu_active && jsmap[BT_START] == e.number) {
                                if (e.value && access(SONATA_OV_ACTIVE_PATH, F_OK) != 0) {
                                    SDL_Event sev; SDL_zero(sev);
                                    sev.type = ev_base;
                                    sev.user.code = 11;
                                    app_push_event(&sev);
                                }
                            } else if (!(menu_active && is_start_or_sel)) {
                                push_sdl_joy_btn(sdl_btn, e.value ? 1 : 0);
                            }
                        }
                    }
                } else if (et == 2) {                             /* ---- axis ---- */
                    if (e.number == 6 || e.number == 7) {
                        /* js0 maps ABS_HAT0X->axis 6 and ABS_HAT0Y->axis 7. Combine into one
                         * SDL_JOYHATMOTION so process_event() sees a real hat (skip redundant axis). */
                        if (e.number == 6) hat_x = e.value;
                        else               hat_y = e.value;
                        int hv = 0;
                        if (hat_x < 0) hv |= SDL_HAT_LEFT; else if (hat_x > 0) hv |= SDL_HAT_RIGHT;
                        if (hat_y < 0) hv |= SDL_HAT_UP;   else if (hat_y > 0) hv |= SDL_HAT_DOWN;
                        if (hv != hat_val) {
                            hat_val = hv;
                            if (hv != 0 && menu_pending) menu_chorded = 1;
                            if (!is_init && !is_bg) {
                                SDL_Event sev; SDL_zero(sev);
                                sev.type = SDL_JOYHATMOTION;
                                sev.jhat.which = 0;
                                sev.jhat.hat = 0;
                                sev.jhat.value = (Uint8)hv;
                                app_push_event(&sev);
                            }
                        }
                    } else if (!is_init && !is_bg) {
                        if ((e.value > 16000 || e.value < -16000) && menu_pending) menu_chorded = 1;
                        SDL_Event sev; SDL_zero(sev);
                        sev.type = SDL_JOYAXISMOTION;
                        sev.jaxis.which = 0;
                        sev.jaxis.axis = e.number;
                        sev.jaxis.value = e.value;
                        app_push_event(&sev);
                    }
                }
                if (!is_init && is_bg) {
                    const unsigned pt_mask = (1u << BT_MENU) | (1u << BT_SELECT);
                    for (int k = 0; k < HK_N; k++) {
                        Hotkey *h = &hks[k];
                        if (k == HK_PAUSE && h->mask == pt_mask && pt_daemon_running()) {
                            h->armed = h->fired = 0;
                            continue;
                        }
                        if (h->mask && down == h->mask) {
                            if (!h->armed) {
                                h->armed = 1; h->fired = 0; h->t0 = SDL_GetTicks();
                                if (h->hold == 0) { h->fired = 1; fire_hotkey(k); }
                            }
                        } else h->armed = h->fired = 0;
                    }
                } else if (!is_bg) {
                    for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
                }
            }
        }
        if (__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&g_child_ui_active, __ATOMIC_ACQUIRE)) {
            for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
            continue;
        }
        if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) {
            for (int k = 0; k < HK_N; k++) {                             /* long-press hotkeys */
                Hotkey *h = &hks[k];
                if (h->armed && !h->fired && h->hold > 0 && SDL_GetTicks() - h->t0 >= (Uint32)h->hold) {
                    h->fired = 1;
                    fire_hotkey(k);
                }
            }
        } else {
            for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
        }
    }
    if (fd >= 0) close(fd);
    return NULL;
}

void input_threads_start(void) {
    __atomic_store_n(&bg_thr_quit, 0, __ATOMIC_RELEASE);
    if (g_ctl_wake[0] < 0 && pipe(g_ctl_wake) == 0) {
        fcntl(g_ctl_wake[0], F_SETFD, FD_CLOEXEC);
        fcntl(g_ctl_wake[1], F_SETFD, FD_CLOEXEC);
        int fl = fcntl(g_ctl_wake[0], F_GETFL, 0);
        if (fl >= 0) fcntl(g_ctl_wake[0], F_SETFL, fl | O_NONBLOCK);
    }
    if (g_main_wake[0] < 0 && pipe(g_main_wake) == 0) {
        for (int i = 0; i < 2; i++) {
            fcntl(g_main_wake[i], F_SETFD, FD_CLOEXEC);
            int mfl = fcntl(g_main_wake[i], F_GETFL, 0);
            if (mfl >= 0) fcntl(g_main_wake[i], F_SETFL, mfl | O_NONBLOCK);
        }
    }
    unlink(CTL_PATH);
    mkfifo(CTL_PATH, 0666);
    if (pthread_create(&ctl_thr, NULL, ctl_main, NULL) == 0) ctl_thr_ok = 1;
    if (pthread_create(&hk_thr, NULL, hotkey_main, NULL) == 0) hk_thr_ok = 1;
}

void input_threads_stop(void) {
    __atomic_store_n(&bg_thr_quit, 1, __ATOMIC_RELEASE);
    if (g_ctl_wake[1] >= 0) {
        char b = 1;
        if (write(g_ctl_wake[1], &b, 1) < 0) {}
    }
    if (ctl_thr_ok) { pthread_join(ctl_thr, NULL); ctl_thr_ok = 0; }
    if (hk_thr_ok)  { pthread_join(hk_thr, NULL);  hk_thr_ok = 0; }
    if (g_ctl_wake[0] >= 0) { close(g_ctl_wake[0]); g_ctl_wake[0] = -1; }
    if (g_ctl_wake[1] >= 0) { close(g_ctl_wake[1]); g_ctl_wake[1] = -1; }
}
